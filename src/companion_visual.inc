/// Draws remote stock Party companions as inert, independently owned mesh actors.
class CompanionDisplay {
    /// Verified cooked fallbacks for known identities if the in-game database is unavailable.
    struct Profile {
        std::uint16_t id;
        std::string_view motion;
    };
    static constexpr Profile Profiles[] = {
        {1, "Seeker_F"}, {3, "0140Jiruo"}, {5, "Seeker_M"}, {6, "0180Marulk"},
        {7, "0190Simred"}, {8, "0210Yelme"}, {9, "0380Tiare"}, {10, "0390Dorothea"}, {11, "0400Raoul"},
        {150, "Seeker_M"}, {490, "Seeker_M"}, {530, "0210Yelme"},
    };
    static constexpr std::string_view CharacterRoot = "/Game/MadeInAbyss/Characters/";
    static constexpr std::wstring_view RegBody = L"/Game/MadeInAbyss/Characters/0025Reg/Meshes/SK_0025_Body.SK_0025_Body";

    /// Secondary cosmetic follows the held actor and is retired with it.
    struct Attachment {
        FWeakObjectPtr held_actor{};
        std::shared_ptr<const HeldItemAppearance> held_item;
        ULONGLONG next_held_attempt{};
    };

    /// A slot owns only transient render actors and an interpolator for this one instance.
    struct Replica {
        Attachment attachment;
        FWeakObjectPtr actor;
        FWeakObjectPtr held_actor{}; // Owned inert mesh attached to the companion's stock tool socket.
        std::shared_ptr<const HeldItemAppearance> held_item{}; // Current native tool and its grip.
        ULONGLONG next_held_attempt{}; // Bounds retries when the stock tool asset is unavailable.
        RemotePlayerCollision collision; // Query-only capsule for local movement.
        CameraFade fade;
        std::optional<CompanionCapsule> capsule{}; // Latest checked native shape.
        ULONGLONG next_collision_attempt{}; // Retries only when the stock blocker was unavailable.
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
        std::shared_ptr<const std::string> locomotion; ///< Owner's last accepted AI stance.
        FWeakObjectPtr blend_asset; ///< Reuse the checked BlendSpace after each one-shot action.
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
        replica.collision.clear();
        retire_held_visual(replica.attachment);
        retire_held_visual(replica);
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

    /// A compatible authored blend and whether its speed axis includes a moving pose.
    struct StockBlend {
        UObject* asset{};
        bool moving{};
    };

    /// Prefer the owner's active AI graph over a database preview that can be just one portrait pose.
    static std::optional<StockBlend> stock_blend(const CompanionSample& sample, UObject* mesh) {
        auto* skeleton = object_field(mesh, L"Skeleton");
        if (!usable(skeleton)) return std::nullopt;
        const auto compatible = [skeleton](UObject* blend) -> std::optional<StockBlend> {
            const auto samples = stance_samples(blend, skeleton);
            if (!samples || samples->front().first != 0.0f || !samples->front().second) return std::nullopt;
            return StockBlend{blend, (*samples)[1].second != nullptr};
        };
        const auto load_blend = [&](std::string_view path) {
            return path.empty() ? std::nullopt : compatible(load_typed_asset(path, L"/Script/Engine.BlendSpace1D", L"BlendSpace1D"));
        };
        const bool reg = sample.stock_id == 2 && mesh->GetPathName() == RegBody;
        if (sample.locomotion && valid_companion_locomotion(*sample.locomotion)) {
            const std::string_view key = *sample.locomotion;
            if (!reg || key.starts_with("0025Reg/")) {
                std::string path{CharacterRoot};
                path.append(key).append(".").append(key.substr(key.rfind('/') + 1));
                if (auto blend = load_blend(path); blend && blend->moving) return blend;
            }
        }
        if (reg) {
            // Reg's companion body uses the AI's 0025 bare-hands set. The 0020 blend can extend its arm bones.
            auto* set = load_typed_asset("/Game/MadeInAbyss/Characters/Supporter/Database/RegBareHands.RegBareHands",
                L"/Script/MadeInAbyss.MIAAIHumanBareHandsSet", L"MIAAIHumanBareHandsSet");
            if (auto blend = compatible(object_field(set, L"IdleWalkRun"))) return blend;
            return load_blend("/Game/MadeInAbyss/Characters/0025Reg/BlendSpaces/BS_0025_IdleWalkRun.BS_0025_IdleWalkRun");
        }
        const auto character = CompanionCapture::character_for_display(sample.stock_id);
        const auto authored = character > 0 ? load_blend(database_companion_blend(character)) : std::nullopt;
        if (authored && authored->moving) return authored;
        // Nat and Shiggy's portrait blends contain no steps. Their stock MaleBareHands set uses Seeker_M.
        const auto profile = std::ranges::find(Profiles, sample.stock_id, &Profile::id);
        if (profile != std::end(Profiles)) {
            if (auto fallback = load_blend(blend_path(profile->motion))) return fallback;
        }
        return authored;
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
    static bool show_action(Replica& replica, AActor* actor, const std::shared_ptr<const ActionAnimation>& action,
                            ULONGLONG now, bool moving) {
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
                        // Preparing a clip can replace the animation instance even if seeking fails.
                        replica.restore_blend = true;
                        replica.retry_at = 0;
                        replica.playback = prepare_action(body, clip, *length, now);
                        if (replica.playback.length > 0.0f) {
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
        // A completed strike can remain selected until the next weapon change.
        // Release the stopped single-node player once locomotion actually resumes.
        if (moving && !replica.action->looping && replica.action->play_rate > 0.f &&
            shown >= action_clip_end(*replica.action, replica.playback.length) &&
            replica.action->asset.find("_Die_") == std::string::npos) {
            replica.playback = {};
            replica.restore_blend = true;
            return false;
        }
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

    /// A tool and its transient visual child are supplied together in one reliable update.
    static void sync_tool(Replica& replica, UWorld* world, AActor* actor, const CompanionSample& sample, ULONGLONG now) {
        auto* previous = replica.held_actor.Get();
        sync_held_visual(replica, world, actor, replica.pose, sample.held_item, now);
        auto* tool = static_cast<AActor*>(replica.held_actor.Get());
        if (previous != tool) {
            retire_held_visual(replica.attachment);
            replica.attachment = {};
        }
        if (tool && (sample.attachment || replica.attachment.held_item))
            sync_held_visual(replica.attachment, world, tool, replica.pose, sample.attachment, now);
    }

    /// Joins the received stock body to its exact stock identity's compatible locomotion blend.
    static bool spawn(UWorld* world, Replica& replica, const CompanionSample& sample, ULONGLONG now) {
        for (auto& effect : replica.effects) if (effect.instance) stop_remote_effect(effect);
        replica.collision.clear();
        replica.next_collision_attempt = 0;
        retire_held_visual(replica.attachment);
        replica.attachment = {};
        retire_held_visual(replica);
        replica.next_held_attempt = 0;
        for (auto& part : replica.parts) destroy(std::exchange(part, FWeakObjectPtr{}));
        replica.action.reset();
        replica.playback = {};
        replica.restore_blend = false;
        auto look = peer_appearance({}, *sample.assets);
        if (!usable(look.asset) || mesh_slot(look.asset) != MeshSlot::body) return false;
        const auto blend = stock_blend(sample, look.asset);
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
        auto initial = sample.pose;
        initial.velocity.z = 0.f;
        replica.buffer.reset(RemotePlayer{0, 0, initial, sample.instance, sample.sequence}, now);
        replica.renew_at = now + 3000;
        replica.retry_at = 0;
        replica.blend_percent = 0;
        replica.locomotion = sample.locomotion;
        replica.blend_asset = blend->asset;
        replica.moving_blend = blend->moving;
        sync_tool(replica, world, actor, sample, now);
        return true;
    }

    /// Updates owned stock blend input only when the buffered motion changes.
    static void update(AActor* local, UWorld* world, Pose local_pose, Replica& replica,
                       const CompanionSample& sample, ULONGLONG now, bool contact, const PartyCamera& camera) {
        auto* actor = static_cast<AActor*>(replica.actor.Get());
        if (!usable(actor) || actor->GetWorld() != world) return;
        if (now >= replica.renew_at) {
            renew(actor);
            for (const auto& identity : replica.parts) {
                if (auto* part = static_cast<AActor*>(identity.Get()); usable(part)) renew(part);
            }
            if (auto* tool = static_cast<AActor*>(replica.held_actor.Get()); usable(tool)) renew(tool);
            if (auto* child = static_cast<AActor*>(replica.attachment.held_actor.Get()); usable(child)) renew(child);
            replica.collision.refresh();
            replica.renew_at = now + 3000;
        }
        // Interpolate measured height without predicting through a floor or over a cliff.
        auto observed = sample.pose;
        observed.velocity.z = 0.f;
        replica.buffer.push(RemotePlayer{0, 0, observed, sample.instance, sample.sequence}, now);
        const auto pose = replica.buffer.sample(now);
        const auto dx = pose.x - replica.pose.x;
        const auto dy = pose.y - replica.pose.y;
        const auto dz = pose.z - replica.pose.z;
        const auto yaw = std::remainder(pose.yaw - replica.pose.yaw, 360.0f);
        if ((dx * dx + dy * dy + dz * dz >= 0.05f || std::abs(yaw) >= 0.02f) && set_pose(actor, pose)) replica.pose = pose;
        if (replica.capsule != sample.capsule) {
            replica.collision.clear();
            replica.capsule = sample.capsule;
            replica.next_collision_attempt = 0;
        }
        auto center = replica.pose;
        if (replica.capsule) {
            const auto& shape = *replica.capsule;
            center = aligned(replica.pose, {shape.offset[0], shape.offset[1], shape.offset[2]});
            if (!replica.collision.ready() && now >= replica.next_collision_attempt) {
                replica.next_collision_attempt = now + 1000;
                replica.collision.start(world, local, center, &shape);
            }
            replica.collision.update(center, local_pose, contact);
        }
        auto* tool = replica.held_actor.Get();
        auto* attachment = replica.attachment.held_actor.Get();
        sync_tool(replica, world, actor, sample, now);
        fade_party_member(replica, camera, local_pose, center, now,
                          tool != replica.held_actor.Get() || attachment != replica.attachment.held_actor.Get());
        const bool playing_action = show_action(replica, actor, sample.action_animation, now,
            pose.stride.speed > .02f || std::hypot(pose.velocity.x, pose.velocity.y) > 5.f);
        sync_remote_effects(replica, sample.effects, now, true);
        if (playing_action || now < replica.retry_at) return;
        const bool changed = replica.locomotion != sample.locomotion &&
            (!replica.locomotion || !sample.locomotion || *replica.locomotion != *sample.locomotion);
        const auto percent = static_cast<std::uint8_t>(std::lround(100.f * pose.stride.speed));
        if (!changed && !replica.restore_blend && (!replica.moving_blend || percent == replica.blend_percent)) return;
        auto* mesh = object_field(actor, L"SkeletalMeshComponent");
        if (changed || replica.restore_blend) {
            auto* asset = changed ? nullptr : replica.blend_asset.Get();
            if (!usable(asset)) {
                const auto blend = stock_blend(sample, object_field(mesh, L"SkeletalMesh"));
                if (!blend) { replica.retry_at = now + 1000; return; }
                asset = blend->asset;
                replica.moving_blend = blend->moving;
            }
            if (!mesh || !play(mesh, asset)) { replica.retry_at = now + 1000; return; }
            replica.blend_asset = asset;
            replica.locomotion = sample.locomotion;
        }
        if (mesh && set_blend_input(mesh, replica.moving_blend ? percent * 0.01f : 0.f,
                                    replica.restore_blend ? std::optional<float>{1.f} : std::nullopt)) {
            replica.restore_blend = false;
            replica.blend_percent = percent;
        } else {
            replica.restore_blend = true;
            replica.retry_at = now + 1000;
        }
    }

public:
    /// Returns the exact visual and movement blocker for a matching remote supporter.
    std::pair<AActor*, AActor*> swoop_target(const RemotePlayer& peer, std::size_t slot) const {
        const auto owner = owners_.find(peer.peer);
        if (owner == owners_.end() || map_ != peer.map || owner->second.appearance != peer.appearance ||
            slot >= peer.companions.size()) return {};
        const auto& replica = owner->second.slots[slot];
        if (replica.instance != peer.companions[slot].instance) return {};
        return {static_cast<AActor*>(replica.actor.Get()), replica.collision.actor()};
    }

    /// Only actual party bodies, excluding held items, modular clothing and enemy replicas.
    template <typename Visit>
    void visit_bodies(Visit visit) const {
        for (const auto& [peer, owner] : owners_)
            for (const auto& replica : owner.slots)
                if (auto* body = static_cast<AActor*>(replica.actor.Get()); usable(body)) visit(body, replica.fade.alpha);
    }

    /// Exposes the transient mesh owners for scene captures that already show the local player.
    template <typename Visit>
    void visit_mesh_actors(Visit visit) const {
        for (const auto& [peer, owner] : owners_) {
            for (const auto& replica : owner.slots) visit_party_meshes(replica, visit);
        }
    }

    /// Tests whether there are any current same-map companion owners.
    bool empty() const { return owners_.empty(); }

    /// Let the stock game place the party without touching a replica's movement capsule.
    void suspend_contact() {
        for (auto& [peer, owner] : owners_) for (auto& replica : owner.slots) replica.collision.suspend();
    }

    /// Removes replicas on disconnect, travel, and UE4SS teardown.
    void clear() {
        for (auto& [peer, owner] : owners_) for (auto& replica : owner.slots) retire(replica);
        owners_.clear();
        map_ = 0;
    }

    /// Presents same-map stock companions independently of their player owner's render actor.
    void show(AActor* local, UWorld* world, MapId map, Pose local_pose, std::span<const RemotePlayer> players,
              ULONGLONG now, GameBridge::Log log, bool contact, ReplicaBudget& budget, const PartyCamera& camera) {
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
                const bool new_model = row.assets != replica.assets &&
                    (!row.assets || !replica.assets || *row.assets != *replica.assets);
                if (row.instance != replica.instance || row.stock_id != replica.stock_id || new_model) {
                    retire(replica);
                    replica.instance = row.instance;
                    replica.stock_id = row.stock_id;
                    replica.assets = row.assets;
                }
                if (!row.stock_id || !row.instance || !row.assets || !finite(row.pose)) continue;
                if (usable(replica.actor.Get())) update(local, world, local_pose, replica, row, now, contact, camera);
                else if (now >= replica.retry_at && budget.take(ReplicaBudget::character)) {
                    replica.retry_at = now + 1500;
                    if (spawn(world, replica, row, now) && log) log("Remote stock companion visual created.");
                }
            }
        }
    }
};
