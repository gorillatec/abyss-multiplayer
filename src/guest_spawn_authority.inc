/// Resolves guest spawn reports and nearby stock encounters in the host's actual world.
class GuestSpawnAuthority {
public:
    /// Rebuilds the stock territory set and runs at most one queued spawn per scan.
    bool update(AActor* player, UWorld* world, MapId map, const std::vector<RemotePlayer>& peers, ULONGLONG now,
                const std::vector<GuestSpawnRequest>& requests) {
        if (!usable(world) || !map || peers.empty()) {
            clear();
            return false;
        }
        if (world_ != world || map_ != map) {
            clear();
            world_ = world;
            map_ = map;
        }
        const auto current_peer = [&](const GuestSpawnRequest& request) -> const RemotePlayer* {
            if (request.map != map || !request.peer || !request.appearance || !request.placement) return nullptr;
            const auto peer = std::find_if(peers.begin(), peers.end(), [&](const RemotePlayer& player) {
                return player.peer == request.peer && player.map == map && player.appearance == request.appearance;
            });
            return peer != peers.end() ? &*peer : nullptr;
        };
        std::erase_if(pending_, [&](const Pending& row) { return now >= row.expires || !current_peer(row.request); });
        for (const auto& request : requests) {
            if (pending_.size() >= 16) break;
            if (current_peer(request) && finite(request.claimant) &&
                std::none_of(pending_.begin(), pending_.end(), [&](const Pending& row) {
                    return row.request.peer == request.peer && row.request.placement == request.placement;
                })) {
                pending_.push_back({request, now + 1500});
            }
        }
        if (now < next_scan_) return false;
        next_scan_ = now + 200;
        allowed_.clear();
        FWeakObjectPtr preferred; // A queued placement explicitly encountered by a same-map guest.
        std::uint64_t placement{};
        bool known_silkfang{};
        for_each_stock_actor(player, world, L"/Script/MadeInAbyss.MIASpawnBase", [&](AActor* spawner) {
            const bool ordinary = ordinary_spawner(spawner, world);
            const bool silkfang = !ordinary && !pending_.empty() &&
                shared_silkfang_spawner(spawner, world) && !silkfang_qte_in_progress(spawner);
            if (!ordinary && !silkfang) return;
            if (!preferred.Get() && !pending_.empty()) {
                const auto key = guest_spawn_placement_key(spawner);
                const auto requested = key && std::any_of(pending_.begin(), pending_.end(), [&](const Pending& row) {
                    if (row.request.placement != key) return false;
                    const auto* guest = current_peer(row.request);
                    return guest && inside(spawner, row.request.claimant) && inside(spawner, guest->pose);
                });
                if (requested && has_queued_guest_spawn(spawner, silkfang, /*vacant_only=*/true)) {
                    preferred = enemy_identity(spawner);
                    if (preferred.Get() == spawner) {
                        placement = key;
                        known_silkfang = silkfang;
                        return;
                    }
                }
            }
            if (!ordinary) return; // Scripted Silkfang never uses the passive proximity fallback.
            const bool occupied = std::any_of(peers.begin(), peers.end(), [&](const RemotePlayer& guest) {
                return guest.peer && guest.map == map && inside(spawner, guest.pose);
            });
            if (!occupied) return;
            const auto identity = enemy_identity(spawner); // Engine-owned weak reference to the exact placement.
            if (identity.Get() == spawner) allowed_.push_back(identity);
        });
        if (auto* spawner = static_cast<AActor*>(preferred.Get()); usable(spawner)) {
            const bool spawned = activate_guest_spawn(spawner, known_silkfang);
            if (spawned) std::erase_if(pending_, [placement](const Pending& row) {
                return row.request.placement == placement;
            });
            return spawned;
        }
        if (allowed_.empty()) return false;
        /// Rotate even after a failed native attempt. Stock collision and allocation still decide success.
        for (std::size_t index = 0; index < allowed_.size(); ++index) {
            const auto position = cursor_++ % allowed_.size();
            auto* spawner = static_cast<AActor*>(allowed_[position].Get());
            if (usable(spawner) && has_queued_guest_spawn(spawner)) {
                return activate_guest_spawn(spawner);
            }
        }
        return false;
    }

    /// Releases the current scope without modifying the stock spawners' queued records.
    void clear() {
        allowed_.clear();
        pending_.clear();
        world_ = nullptr;
        map_ = 0;
        cursor_ = 0;
        next_scan_ = 0;
    }

private:
    /// Retains authenticated requests only through a short host scan window.
    struct Pending {
        GuestSpawnRequest request;
        ULONGLONG expires{};
    };

    /// Tests the guest's last authenticated transform with the stock territory query.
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
    std::vector<Pending> pending_; // Bounded by live peer/placement and one short expiration.
    UWorld* world_{}; // Current verified native world, compared by identity.
    MapId map_{}; // Matching network map for requests in this native world.
    std::size_t cursor_{}; // Round-robin start for the next stock queue.
    ULONGLONG next_scan_{}; // Limits checks and spawn attempts to five per second.
};
