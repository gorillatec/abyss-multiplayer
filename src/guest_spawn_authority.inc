// Uses authenticated same-map guest proximity to authorize ordinary stock host spawners.
class GuestSpawnAuthority {
public:
    // Rebuilds the stock territory set and runs at most one queued spawn per scan.
    bool update(AActor* player, UWorld* world, MapId map, const std::vector<RemotePlayer>& peers, ULONGLONG now) {
        if (!usable(world) || !map || peers.empty()) {
            clear();
            return false;
        }
        if (world_ != world) {
            clear();
            world_ = world;
        }
        if (now < next_scan_) return false;
        next_scan_ = now + 200;
        allowed_.clear();
        for_each_stock_actor(player, world, L"/Script/MadeInAbyss.MIASpawnBase", [&](AActor* spawner) {
            if (!ordinary_spawner(spawner, world)) return;
            const bool occupied = std::any_of(peers.begin(), peers.end(), [&](const RemotePlayer& guest) {
                return guest.peer && guest.map == map && inside(spawner, guest.pose);
            });
            if (!occupied) return;
            const auto identity = enemy_identity(spawner); // Engine-owned weak reference to the exact placement.
            if (identity.Get() == spawner) allowed_.push_back(identity);
        });
        if (allowed_.empty()) return false;
        // Rotate even after a failed native attempt. Stock collision and allocation still decide success.
        for (std::size_t index = 0; index < allowed_.size(); ++index) {
            const auto position = cursor_++ % allowed_.size();
            auto* spawner = static_cast<AActor*>(allowed_[position].Get());
            if (usable(spawner) && has_queued_guest_spawn(spawner)) {
                return activate_guest_spawn(spawner);
            }
        }
        return false;
    }

    // Rejects automatic stock spawn checks unless a same-map guest occupies this exact placement.
    bool block(UObject* receiver, UFunction* event, void* frame) const {
        if (!usable(receiver) || !event || !frame) return false;
        static const FName condition(L"IsConditionMatch", FNAME_Add);
        if (event->GetNamePrivate() != condition || event->GetNumParms() != 1 || event->GetParmsSize() > 8 ||
            receiver->GetFunctionByNameInChain(L"IsConditionMatch") != event) return false;
        auto* world = receiver->GetWorld();
        if (!usable(world) || !world->GetPathName().starts_with(MapDirectory) ||
            !ordinary_spawner(receiver, world)) return false;
        if (guest_spawn_in_progress(static_cast<AActor*>(receiver))) return false;
        if (world == world_ && std::any_of(allowed_.begin(), allowed_.end(),
            [receiver](const auto& identity) { return identity.Get() == receiver; })) return false;
        auto* result = static_cast<FBoolProperty*>(
            scalar(event, L"ReturnValue", L"BoolProperty", 1, event->GetParmsSize()));
        if (!result || !result->GetPropertyValueInContainer(frame)) return false;
        result->SetPropertyValueInContainer(frame, false);
        return true;
    }

    // Releases the current scope without modifying the stock spawners' queued records.
    void clear() {
        allowed_.clear();
        world_ = nullptr;
        cursor_ = 0;
        next_scan_ = 0;
    }

private:
    // Tests the guest's last authenticated transform with the stock territory query.
    static bool inside(AActor* spawner, Pose pose) {
        if (!finite(pose)) return false;
        auto* call = function(L"/Script/MadeInAbyss.MIASpawnBase:IsTerritoryInside", 3, 32);
        if (!call || !spawner->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return false;
        const auto size = call->GetParmsSize();
        auto* point = scalar(call, L"TargetLocation", L"StructProperty", 3 * sizeof(float), size);
        auto* offset = scalar(call, L"Offset", L"FloatProperty", sizeof(float), size);
        auto* result = static_cast<FBoolProperty*>(scalar(call, L"ReturnValue", L"BoolProperty", 1, size));
        if (!point || !offset || !result) return false;
        alignas(16) std::array<std::byte, 32> frame{}; // Use the exact stock radius, with no extra margin.
        *point->ContainerPtrToValuePtr<std::array<float, 3>>(frame.data()) = {pose.x, pose.y, pose.z};
        spawner->ProcessEvent(call, frame.data());
        return result->GetPropertyValueInContainer(frame.data());
    }

    std::vector<FWeakObjectPtr> allowed_; // Loaded ordinary placements occupied by a guest.
    UWorld* world_{}; // Current verified native world, compared by identity.
    std::size_t cursor_{}; // Round-robin start for the next stock queue.
    ULONGLONG next_scan_{}; // Limits checks and spawn attempts to five per second.
};
