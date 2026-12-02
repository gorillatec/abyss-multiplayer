/// Draws remote stock Party companions as inert, independently owned mesh actors.
class CompanionDisplay {
    /// Verified cooked fallbacks for known identities if the in-game database is unavailable.
    struct Profile {
        std::uint16_t id;
        std::string_view motion;
    };
    static constexpr Profile Profiles[] = {
        {1, "Seeker_F"}, {2, "0020Reg"}, {3, "0140Jiruo"}, {5, "0160Nat"}, {6, "0180Marulk"},
        {7, "0190Simred"}, {8, "0210Yelme"}, {9, "0380Tiare"}, {10, "0390Dorothea"}, {11, "0400Raoul"},
        {150, "0150Shiggy"}, {490, "Seeker_M"}, {530, "0210Yelme"},
    };
    static constexpr std::string_view CharacterRoot = "/Game/MadeInAbyss/Characters/";

    /// A slot owns only transient render actors and an interpolator for this one instance.
    struct Replica {
        FWeakObjectPtr actor;
        FWeakObjectPtr held_actor{}; // Body-only effects never acquire a held-item actor.
        std::array<FWeakObjectPtr, static_cast<std::size_t>(MeshSlot::count)> parts;
        std::shared_ptr<const CharacterAppearance> assets;
        std::shared_ptr<const ActionAnimation> action;
        ActionPlayback playback; // Owns local sampling and the consumed native notify cue list.
        std::array<RemoteEffectSlot, 4> effects;
        PoseBuffer buffer;
        Pose pose{};
        std::uint32_t instance{};
        std::uint16_t stock_id{};
        std::uint8_t blend_percent{}; // Last native speed input. Idle companions incur no animation calls per frame.
        bool moving_blend{}; // Some stock models only author a neutral sample.
        bool restore_blend{}; // A one-shot action temporarily owns the single-node component.
        ULONGLONG renew_at{};
        ULONGLONG retry_at{};
    };

    /// Native slot numbers are distinct only within the authenticated owner's map visit.
    struct Owner {
        std::uint32_t appearance{};
        std::array<Replica, MaxStockCompanions> slots;
    };
    std::unordered_map<PeerId, Owner> owners_;
    MapId map_{};
    ULONGLONG next_spawn_{}; // Spreads new body and outfit construction across frames.

    static std::string blend_path(std::string_view stem) {
        const bool seeker = stem.starts_with("Seeker_");
        const auto leaf = "BS_" + std::string(seeker ? stem : stem.substr(0, 4)) + "_IdleWalkRun";
        return std::string(CharacterRoot) + (seeker ? "Seeker/BlendSpaces/Default/" : std::string(stem) + "/BlendSpaces/") +
            leaf + "." + leaf;
    }

    /// Hides and destroys only an actor created by this renderer.
    static void destroy(FWeakObjectPtr identity) {
        if (auto* actor = static_cast<AActor*>(identity.Get()); usable(actor)) {
            actor->SetActorHiddenInGame(true);
            actor->K2_DestroyActor();
        }
    }

    static void retire(Replica& replica) {
        for (auto& effect : replica.effects) if (effect.instance) stop_remote_effect(effect);
        for (auto& part : replica.parts) destroy(part);
        destroy(replica.actor);
        replica = Replica{};
    }

    /// Reuses the same stock mesh and attachment helpers as the remote seeker model.
    static AActor* mesh_actor(UWorld* world, UClass* type, Pose pose, UObject* asset) {
        auto* actor = spawn_actor(world, type, pose, true);
        if (!usable(actor)) return nullptr;
        actor->SetActorTickEnabled(false);
        auto* mesh = object_field(actor, L"SkeletalMeshComponent");
        if (mesh && bind_mesh(mesh, asset) && renew(actor)) return actor;
        actor->K2_DestroyActor();
        return nullptr;
    }

    /// Supplies normalized motion to the owned stock single-node animation instance.
    static bool set_blend_input(UObject* mesh, std::uint8_t percent) {
        auto* animation = animation_object(mesh, L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance");
        auto* call = function(L"/Script/Engine.AnimSingleNodeInstance:SetBlendSpaceInput", 1, 16);
        using Vector = std::array<float, 3>;
        auto* input = call ? scalar(call, L"InBlendInput", L"StructProperty", sizeof(Vector), call->GetParmsSize()) : nullptr;
        if (!animation || !input || animation->GetClassPrivate() != call->GetOuterPrivate() ||
            static_cast<FStructProperty*>(input)->GetStruct().Get() != find(L"/Script/CoreUObject.Vector")) return false;
        alignas(16) std::array<std::byte, 16> frame{};
        *input->ContainerPtrToValuePtr<Vector>(frame.data()) = {percent * 0.01f, 0.0f, 0.0f};
        animation->ProcessEvent(call, frame.data());
        return true;
    }

    /// A compatible authored blend and whether its speed axis includes a moving pose.
    struct StockBlend {
        UObject* asset{};
        bool moving{};
    };

    /// Loads the same local stock locomotion selected by the database's authored character row.
    static std::optional<StockBlend> stock_blend(std::uint16_t stock_id, UObject* skeleton) {
        if (!usable(skeleton)) return std::nullopt;
        const auto compatible = [skeleton](std::string_view path) -> std::optional<StockBlend> {
            if (path.empty()) return std::nullopt;
            auto* blend = load_typed_asset(path, L"/Script/Engine.BlendSpace1D", L"BlendSpace1D");
            const auto samples = stance_samples(blend, skeleton);
            if (!samples || samples->front().first != 0.0f || !samples->front().second) return std::nullopt;
            return StockBlend{blend, (*samples)[1].second != nullptr};
        };
        const auto character = CompanionCapture::character_for_display(stock_id);
        if (character > 0) {
            if (auto blend = compatible(database_companion_blend(character))) return blend;
        }
        const auto profile = std::ranges::find(Profiles, stock_id, &Profile::id);
        return profile == std::end(Profiles) ? std::nullopt : compatible(blend_path(profile->motion));
    }

    /// Uses the buffered movement speed for the companion's native idle/walk/run blend.
    static std::uint8_t movement_percent(const Replica& replica, const Pose& pose) {
        if (!replica.moving_blend) return 0;
        constexpr float StockSpeed = 420.0f; // DefaultWalkSpeed on the cooked stock AI supporter base.
        const auto speed = std::hypot(pose.velocity.x, pose.velocity.y);
        return static_cast<std::uint8_t>(std::lround(100.0f * std::clamp(speed / StockSpeed, 0.0f, 1.0f)));
    }

    /// Reads Reg's exact stock swing SFX selectors without dispatching the animation notify.
    static void read_reg_sounds(Replica& replica, UObject* clip, const ActionAnimation& action) {
        constexpr std::string_view RegActions = "/Game/MadeInAbyss/Characters/0025Reg/Animations/";
        constexpr std::uint8_t RegSound = 7; // EActionSeKind::ACTION_REG.
        if (replica.stock_id != 2 || !action.asset.starts_with(RegActions)) return;
        const auto rows = animation_rows({clip->GetClassPrivate(), clip}, L"Notifies", L"/Script/Engine.AnimNotifyEvent", 128);
        const auto end = action_clip_end(action, replica.playback.length);
        for (std::int32_t index = 0; index < rows.count; ++index) {
            const auto event = rows.row(index);
            auto* notify = animation_field<UObject*>(event, L"Notify", L"ObjectProperty").value_or(nullptr);
            if (!usable(notify) || notify->GetClassPrivate()->GetPathName() != L"/Script/MadeInAbyss.MIAAN_SeekerActionSe") continue;
            const AnimRow data{notify->GetClassPrivate(), notify};
            const auto kind = animation_field<std::uint8_t>(data, L"Kind", L"EnumProperty")
                .value_or(animation_field<std::uint8_t>(data, L"Kind", L"ByteProperty").value_or(255));
            const auto id = animation_field<std::int32_t>(data, L"ID", L"IntProperty");
            const auto time = action_notify_time(event, action.clip_start, end);
            if (kind != RegSound || !id || *id < 0 || *id > 3 || !time) continue;
            const auto cue = std::ranges::find_if(replica.playback.sounds, [](const ActionSound& sound) {
                return sound.kind < 0 && sound.asset.empty();
            });
            if (cue == replica.playback.sounds.end()) break;
            cue->at = *time;
            cue->kind = RegSound;
            cue->id = *id;
        }
    }

    /// Replays local stock clip samples without firing any gameplay animation notifies on a replica.
    static bool show_action(Replica& replica, AActor* actor, const std::shared_ptr<const ActionAnimation>& action, ULONGLONG now) {
        const auto phase = [&] {
            return action_pose_time(presentation_timing(replica.playback, *replica.action), replica.playback.length,
                                    now - replica.playback.started_at);
        };
        if (action != replica.action) {
            const auto& old = replica.action;
            if (action && old && replica.playback.length > 0.0f && action->instance == old->instance &&
                action->asset == old->asset && action->clip_start == old->clip_start && action->clip_end == old->clip_end) {
                replica.playback.start_position = phase();
                replica.playback.started_at = now;
            } else {
                replica.playback = {};
                if (action && stock_action_path(action->asset)) {
                    auto* body = object_field(actor, L"SkeletalMeshComponent");
                    auto* skeleton = object_field(object_field(body, L"SkeletalMesh"), L"Skeleton");
                    auto* clip = load_typed_asset(action->asset, L"/Script/Engine.AnimSequence", L"AnimSequence");
                    const auto length = action_length(clip);
                    if (body && skeleton && length && object_field(clip, L"Skeleton") == skeleton &&
                        action->clip_start < action_clip_end(*action, *length)) {
                        replica.playback = prepare_action(body, clip, *length, now);
                        if (replica.playback.length > 0.0f) {
                            replica.restore_blend = true;
                            replica.playback.start_position = action_pose_time(*action, *length, 0);
                            read_action_sounds(replica.playback, clip, *action, nullptr, false);
                            for (auto& cue : replica.playback.sounds) {
                                // The shared player helper maps generic voice notifies to the custom Seeker bank.
                                if (cue.asset.find("/1000_PCM/") != std::string::npos ||
                                    cue.asset.find("/1001_PCF/") != std::string::npos) cue = {};
                            }
                            read_reg_sounds(replica, clip, *action);
                            read_action_particles(replica.playback, clip, *action, false, stock_companion_action_particle);
                        }
                    }
                }
            }
            replica.action = action;
        }
        if (!replica.action || replica.playback.length <= 0.0f) return false;
        const auto shown = phase();
        if (!seek_sequence(replica.playback, shown)) {
            replica.playback = {};
            return false;
        }
        for (auto& cue : replica.playback.sounds) {
            if (shown < cue.at || (cue.kind < 0 && cue.asset.empty())) continue;
            if (shown - cue.at <= 0.18f) play_action_sound(actor, cue);
            cue = {};
        }
        for (auto& cue : replica.playback.particles) play_action_particle(cue, actor, shown, replica.action->play_rate);
        return true;
    }

    /// Joins the received stock body to its exact stock identity's compatible locomotion blend.
    static bool spawn(UWorld* world, Replica& replica, const CompanionSample& sample, ULONGLONG now) {
        for (auto& effect : replica.effects) if (effect.instance) stop_remote_effect(effect);
        for (auto& part : replica.parts) destroy(std::exchange(part, FWeakObjectPtr{}));
        replica.action.reset();
        replica.playback = {};
        replica.restore_blend = false;
        const auto look = peer_appearance({}, *sample.assets);
        if (!usable(look.asset) || mesh_slot(look.asset) != MeshSlot::body) return false;
        auto* skeleton = object_field(look.asset, L"Skeleton");
        const auto blend = stock_blend(sample.stock_id, skeleton);
        if (!blend) return false;
        auto* type = static_cast<UClass*>(find(MeshActorClass));
        auto* actor = usable(type) ? mesh_actor(world, type, sample.pose, look.asset) : nullptr;
        if (!actor) return false;
        auto* body = object_field(actor, L"SkeletalMeshComponent");
        replica.actor = actor;
        if (!body || replica.actor.Get() != actor || !play(body, blend->asset) || !set_blend_input(body, 0)) {
            actor->K2_DestroyActor();
            replica.actor = FWeakObjectPtr{};
            return false;
        }
        for (std::size_t index = 1; index < look.parts.size(); ++index) {
            const auto& part = look.parts[index];
            auto* child = part.asset ? mesh_actor(world, type, sample.pose, part.asset) : nullptr;
            if (!child) continue;
            auto* mesh = object_field(child, L"SkeletalMeshComponent");
            if (mesh && attach_part(mesh, body, part.socket) && (!part.follow_pose || use_body_pose(mesh, body))) {
                replica.parts[index] = child;
                if (replica.parts[index].Get() == child) continue;
            }
            child->K2_DestroyActor();
        }
        replica.pose = sample.pose;
        replica.buffer.reset(RemotePlayer{0, 0, sample.pose, sample.instance, sample.sequence}, now);
        replica.renew_at = now + 3000;
        replica.retry_at = 0;
        replica.blend_percent = 0;
        replica.moving_blend = blend->moving;
        return true;
    }

    /// Updates owned stock blend input only when the buffered motion changes.
    static void update(UWorld* world, Replica& replica, const CompanionSample& sample, ULONGLONG now) {
        auto* actor = static_cast<AActor*>(replica.actor.Get());
        if (!usable(actor) || actor->GetWorld() != world) return;
        if (now >= replica.renew_at) {
            renew(actor);
            for (const auto& identity : replica.parts) {
                if (auto* part = static_cast<AActor*>(identity.Get()); usable(part)) renew(part);
            }
            replica.renew_at = now + 3000;
        }
        replica.buffer.push(RemotePlayer{0, 0, sample.pose, sample.instance, sample.sequence}, now);
        const auto pose = replica.buffer.sample(now);
        const auto dx = pose.x - replica.pose.x;
        const auto dy = pose.y - replica.pose.y;
        const auto dz = pose.z - replica.pose.z;
        const auto yaw = std::remainder(pose.yaw - replica.pose.yaw, 360.0f);
        if ((dx * dx + dy * dy + dz * dz >= 0.05f || std::abs(yaw) >= 0.02f) && set_pose(actor, pose)) replica.pose = pose;
        const bool playing_action = show_action(replica, actor, sample.action_animation, now);
        sync_remote_effects(replica, sample.effects, now, true);
        if (playing_action || now < replica.retry_at) return;
        const auto percent = movement_percent(replica, pose);
        if (!replica.restore_blend && percent == replica.blend_percent) return;
        auto* mesh = object_field(actor, L"SkeletalMeshComponent");
        const auto blend = replica.restore_blend ? stock_blend(replica.stock_id, object_field(object_field(mesh, L"SkeletalMesh"), L"Skeleton")) : std::nullopt;
        if (mesh && (!replica.restore_blend || (blend && play(mesh, blend->asset))) && set_blend_input(mesh, percent)) {
            if (blend) replica.moving_blend = blend->moving;
            replica.restore_blend = false;
            replica.blend_percent = percent;
        } else replica.retry_at = now + 1000;
    }

public:
    /// Exposes the transient mesh owners for scene captures that already show the local player.
    template <typename Visit>
    void visit_mesh_actors(Visit visit) const {
        for (const auto& [peer, owner] : owners_) {
            for (const auto& replica : owner.slots) {
                visit(replica.actor);
                for (const auto& part : replica.parts) visit(part);
            }
        }
    }

    /// Tests whether there are any current same-map companion owners.
    bool empty() const { return owners_.empty(); }

    /// Removes replicas on disconnect, travel, and UE4SS teardown.
    void clear() {
        for (auto& [peer, owner] : owners_) for (auto& replica : owner.slots) retire(replica);
        owners_.clear();
        map_ = 0;
        next_spawn_ = 0;
    }

    /// Presents same-map stock companions independently of their player owner's render actor.
    void show(UWorld* world, MapId map, const std::vector<RemotePlayer>& players, ULONGLONG now, GameBridge::Log log) {
        if (map_ != map || !map || !usable(world)) clear();
        if (!map || !usable(world)) return;
        map_ = map;
        for (auto it = owners_.begin(); it != owners_.end();) {
            const bool current = std::ranges::any_of(players, [&](const RemotePlayer& peer) {
                return peer.peer == it->first && peer.map == map && peer.appearance == it->second.appearance;
            });
            if (current) ++it;
            else {
                for (auto& replica : it->second.slots) retire(replica);
                it = owners_.erase(it);
            }
        }
        for (const auto& peer : players) {
            if (!peer.peer || !peer.appearance || peer.map != map) continue;
            if (!owners_.contains(peer.peer) && std::ranges::none_of(peer.companions, [](const CompanionSample& row) {
                return row.stock_id && row.instance && row.assets;
            })) continue;
            auto& owner = owners_[peer.peer];
            owner.appearance = peer.appearance;
            for (std::size_t index = 0; index < owner.slots.size(); ++index) {
                const auto& row = peer.companions[index];
                auto& replica = owner.slots[index];
                if (row.instance != replica.instance || row.stock_id != replica.stock_id || row.assets != replica.assets) {
                    retire(replica);
                    replica.instance = row.instance;
                    replica.stock_id = row.stock_id;
                    replica.assets = row.assets;
                }
                if (!row.stock_id || !row.instance || !row.assets || !finite(row.pose)) continue;
                if (usable(replica.actor.Get())) update(world, replica, row, now);
                else if (now >= next_spawn_ && now >= replica.retry_at) {
                    next_spawn_ = now + 150;
                    replica.retry_at = now + 1500;
                    if (spawn(world, replica, row, now) && log) log("Remote stock companion visual created.");
                }
            }
        }
    }
};
