// Adapts the verified stock loot actors without running a remote pawn through stock interaction scripts.
class SharedLootNative {
    static constexpr auto GimmickClass = L"/Script/MadeInAbyss.MIAGimmickBase";
    static constexpr auto CorpseClass =
        L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_DeadEnemy.BP_GM_DeadEnemy_C";
    static constexpr auto CorpseDefaults =
        L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_DeadEnemy.Default__BP_GM_DeadEnemy_C";
    static constexpr std::int32_t CorpseCutting = 1; // The stock BeginInteraction enters this phase.
    static constexpr std::int32_t CorpseFinished = 2; // The stock successful AddItems path enters this phase.
    static constexpr auto GroundClass =
        L"/Game/MadeInAbyss/Core/Gimmicks/BP_GimmickItemOnMapPickable.BP_GimmickItemOnMapPickable_C";
    static constexpr auto FecalClass =
        L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_OttobusFecal.BP_GM_OttobusFecal_C";
    static constexpr ULONGLONG SampleInterval = 250;
    static constexpr float ViewRange = 6000.0f; // Discover world loot up to 60 m from a same-map player.
    static constexpr float ClaimRange = 250.0f;

    struct Source {
        FWeakObjectPtr actor; // The authoritative stock actor, not its rendered replica.
        FWeakObjectPtr corpse; // The previously authenticated dead enemy referenced by this carcass.
        std::uint32_t id{};
        bool consumed{};
        std::optional<std::vector<LootStack>> rolled; // A retry must not reroll corpse materials.
    };

    struct BodyLease {
        FWeakObjectPtr actor; // The exact dead enemy whose mesh powers carcass overlap.
        bool hidden{};
        bool collision{};
    };

    struct VisibilityLease {
        FWeakObjectPtr actor;
        bool hidden{};
        bool collision{};
        bool interactable{};
        std::optional<BodyLease> body;
    };

    struct Drop {
        UObject* state{}; // A current loaded MIAGimmickState owned by the world.
        std::int32_t index{};
        std::int32_t item{};
    };

    struct Candidate {
        AActor* actor{};
        AActor* corpse{}; // A ground pickup has no referenced enemy.
        LootVisual visual;
        float distance{};
    };

    std::vector<Source> sources_;
    std::set<std::uint16_t> spent_mines_; // Retains observed stock states when their sublevels stream out.
    std::vector<VisibilityLease> hidden_;
    UWorld* host_world_{};
    UWorld* guest_world_{};
    MapId map_{};
    std::uint32_t next_id_{};
    ULONGLONG next_host_sample_{};
    ULONGLONG next_guest_sample_{};

    static std::int32_t* stock_integer(UObject* object, const wchar_t* name) {
        if (!usable(object)) return nullptr;
        auto* field = scalar(object, name, L"IntProperty", sizeof(std::int32_t),
                             object->GetClassPrivate()->GetPropertiesSize());
        return field ? field->ContainerPtrToValuePtr<std::int32_t>(object) : nullptr;
    }

    static std::optional<std::int32_t> stock_number(UObject* object, const wchar_t* name) {
        auto* number = stock_integer(object, name);
        return number ? std::optional(*number) : std::nullopt;
    }

    // Asks the native interaction gate without invoking the pickup or cutting animation.
    static std::optional<bool> stock_interaction(AActor* actor) {
        auto* call = actor->GetFunctionByNameInChain(L"IsInteractable");
        if (!usable(call) || call->GetNumParms() != 2 || call->GetParmsSize() > 8) return std::nullopt;
        auto* input = scalar(call, L"gimmickInput", L"EnumProperty", 1, call->GetParmsSize());
        auto* result = scalar(call, L"ReturnValue", L"BoolProperty", 1, call->GetParmsSize());
        if (!input || !result) return std::nullopt;
        alignas(16) std::array<std::byte, 8> frame{}; // EGimmickInput::Activate.
        actor->ProcessEvent(call, frame.data());
        return static_cast<FBoolProperty*>(result)->GetPropertyValueInContainer(frame.data());
    }

    // Stock pickup records are only eligible if their saved slot confirms the same live item.
    static std::optional<std::int32_t> dropped_id(UObject* state, std::int32_t index) {
        auto* query = function(L"/Script/MadeInAbyss.MIAGimmickState:GetDroppedItemState", 6, 64);
        if (!usable(state) || !query || !state->IsA(static_cast<UClass*>(query->GetOuterPrivate()))) {
            return std::nullopt;
        }
        const auto size = query->GetParmsSize();
        auto* in = scalar(query, L"Index", L"IntProperty", sizeof(index), size);
        auto* found = scalar(query, L"bFound", L"BoolProperty", 1, size);
        auto* item = scalar(query, L"ItemId", L"IntProperty", sizeof(std::int32_t), size);
        if (!in || !found || !item) return std::nullopt;
        alignas(16) std::array<std::byte, 64> frame{};
        *in->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = index;
        state->ProcessEvent(query, frame.data());
        return static_cast<FBoolProperty*>(found)->GetPropertyValueInContainer(frame.data()) ?
            *item->ContainerPtrToValuePtr<std::int32_t>(frame.data()) : 0;
    }

public:
    // Uses the stock database to choose the recipient's ordinary or important bag.
    static std::optional<bool> important_item(std::int32_t id) {
        auto* call = function(L"/Script/MadeInAbyss.MIADatabaseFunctionLibrary:IsImportantItem", 2, 8, true);
        auto* library = find(L"/Script/MadeInAbyss.Default__MIADatabaseFunctionLibrary");
        if (id <= 0 || !call || !usable(library) || call->GetOuterPrivate() != library->GetClassPrivate()) {
            return std::nullopt;
        }
        auto* item = scalar(call, L"Id", L"IntProperty", sizeof(id), call->GetParmsSize());
        auto* important = scalar(call, L"ReturnValue", L"BoolProperty", 1, call->GetParmsSize());
        if (!item || !important) return std::nullopt;
        alignas(16) std::array<std::byte, 8> frame{};
        *item->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = id;
        library->ProcessEvent(call, frame.data());
        return static_cast<FBoolProperty*>(important)->GetPropertyValueInContainer(frame.data());
    }

private:
    static bool ordinary_item(std::int32_t id) {
        return important_item(id) == false;
    }

    static std::optional<Drop> ground(AActor* actor, UWorld* world) {
        const auto type = actor->GetClassPrivate()->GetPathName();
        if (type != GroundClass && type != FecalClass) return std::nullopt;
        const auto item = stock_number(actor, L"ItemId");
        const auto index = stock_number(actor, L"GimmickIndex");
        auto* state = object_field(object_field(world, L"OwningGameInstance"), L"GimmickState");
        if (!item || !ordinary_item(*item) || !index || *index < 0 ||
            enemy_flag(actor, L"bInAdvance").value_or(true) || dropped_id(state, *index) != item) return std::nullopt;
        return Drop{state, *index, *item};
    }

    // The stock corpse holds the native enemy; its own mesh and rewards are not independent.
    static AActor* corpse_enemy(AActor* corpse, UWorld* world) {
        if (corpse->GetClassPrivate()->GetPathName() != CorpseClass) return nullptr;
        auto* enemy = object_field(corpse, L"DeadEnemy");
        auto* type = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAEnemyBase"));
        if (!usable(type) || !enemy || !enemy->IsA(type) || enemy->GetWorld() != world) return nullptr;
        auto* pawn = static_cast<AActor*>(enemy);
        const auto hp = native_float(enemy, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth");
        return hp && std::isfinite(*hp) && *hp <= 0.0f ? pawn : nullptr;
    }

    // Reads the shared native busy guard before a remotely requested stock pickup.
    static bool stock_idle(AActor* actor) {
        auto* busy = function(L"/Script/MadeInAbyss.MIAGimmickBase:IsBusy", 1, 8);
        if (!busy || !actor->IsA(static_cast<UClass*>(busy->GetOuterPrivate()))) return false;
        auto* busy_result = scalar(busy, L"ReturnValue", L"BoolProperty", 1, busy->GetParmsSize());
        if (!busy_result) return false;
        alignas(16) std::array<std::byte, 8> frame{};
        actor->ProcessEvent(busy, frame.data());
        return !static_cast<FBoolProperty*>(busy_result)->GetPropertyValueInContainer(frame.data());
    }

    // The stock carcass has its own Activate path; its default phase precedes any local cut.
    static bool corpse_ready(AActor* corpse) {
        auto* defaults = find(CorpseDefaults);
        if (!usable(defaults) || !defaults->HasAnyFlags(RF_ClassDefaultObject) ||
            defaults->GetClassPrivate() != corpse->GetClassPrivate()) return false;
        const auto idle = stock_number(defaults, L"InteractionPhase");
        return idle && *idle != CorpseCutting && *idle != CorpseFinished &&
               stock_number(corpse, L"InteractionPhase") == idle && !object_field(corpse, L"InteractingCharacter");
    }

    static bool interactable(AActor* actor) {
        return enemy_flag(actor, L"bInteractable").value_or(false) && stock_idle(actor) &&
               stock_interaction(actor).value_or(false);
    }

    static std::string mesh_path(UObject* component, const wchar_t* property) {
        auto* mesh = object_field(component, property);
        return mesh ? item_name(mesh->GetPathName()) : std::string{};
    }

    // Keeps the native mesh's full transform separate from the stock dismantle anchor.
    static std::optional<LootBodyTransform> corpse_body(AActor* enemy, UObject* mesh) {
        auto* type = static_cast<UClass*>(find(MeshComponentClass));
        if (!usable(type) || !usable(mesh) || !mesh->IsA(type) || mesh->GetOuterPrivate() != enemy) return std::nullopt;
        LootBodyTransform transform; // UE4's reflected FRotator stores Pitch, Yaw and Roll in order.
        if (!components(mesh, L"/Script/Engine.SceneComponent:K2_GetComponentLocation", transform.position) ||
            !components(mesh, L"/Script/Engine.SceneComponent:K2_GetComponentRotation", transform.rotation)) return std::nullopt;
        const auto bounded = [](const auto& values, float limit) {
            return std::all_of(values.begin(), values.end(), [limit](float value) { return std::abs(value) <= limit; });
        };
        if (!bounded(transform.position, 10'000'000.0f) || !bounded(transform.rotation, 360.0f)) return std::nullopt;
        return transform;
    }

    static std::string ground_mesh(AActor* actor) {
        auto* type = static_cast<UClass*>(find(L"/Script/Engine.StaticMeshComponent"));
        if (!usable(type)) return {};
        const auto components = actor->K2_GetComponentsByClass(type);
        if (components.Num() < 0 || components.Num() > 32) return {};
        for (auto* component : components) {
            if (usable(component) && component->IsA(type) && visible_part(component)) {
                if (auto mesh = mesh_path(component, L"StaticMesh"); !mesh.empty()) return mesh;
            }
        }
        return {};
    }

#include "shared_loot_resources.inc"
#include "shared_loot_quest.inc"

    static float distance_squared(const Pose& a, const Pose& b) {
        const auto dx = a.x - b.x;
        const auto dy = a.y - b.y;
        const auto dz = a.z - b.z;
        return dx * dx + dy * dy + dz * dz;
    }

    // Calls the stock corpse's GetItems once and copies only the reflected POD fields.
    static std::optional<std::vector<LootStack>> corpse_items(AActor* corpse) {
        auto* call = corpse->GetFunctionByNameInChain(L"GetItems");
        if (!usable(call) || call->GetNumParms() != 1 || call->GetParmsSize() > 32 ||
            call->GetOuterPrivate() != corpse->GetClassPrivate()) return std::nullopt;
        auto* out = scalar(call, L"OutItems", L"ArrayProperty", sizeof(FScriptArray), call->GetParmsSize());
        auto* inner = out ? static_cast<FArrayProperty*>(out)->GetInner() : nullptr;
        constexpr std::size_t stride = 16; // Retail FMIAItem includes four bytes of unreflected storage.
        if (!inner || inner->GetClass().GetFName().ToString() != L"StructProperty" ||
            inner->GetElementSize() != stride) return std::nullopt;
        auto* type = static_cast<FStructProperty*>(inner)->GetStruct();
        if (!usable(type) || type->GetPathName() != L"/Script/MadeInAbyss.MIAItem" ||
            type->GetStructureSize() != stride) return std::nullopt;
        auto* id = scalar(type, L"Id", L"IntProperty", sizeof(std::int32_t), stride);
        auto* num = scalar(type, L"Num", L"IntProperty", sizeof(std::int32_t), stride);
        auto* work = scalar(type, L"Work", L"IntProperty", sizeof(std::int32_t), stride);
        if (!id || !num || !work) return std::nullopt;
        alignas(16) std::array<std::byte, 32> frame{};
        corpse->ProcessEvent(call, frame.data());
        const auto release = [](FScriptArray* array) { array->Empty(0, stride, alignof(std::int32_t)); };
        const std::unique_ptr<FScriptArray, decltype(release)> list(out->ContainerPtrToValuePtr<FScriptArray>(frame.data()), release);
        auto* entries = static_cast<std::byte*>(list->GetData());
        if (list->Num() < 0 || list->Num() > static_cast<int>(MaxLootStacks) || (list->Num() && !entries)) {
            return std::nullopt;
        }
        std::vector<LootStack> result;
        for (int index = 0; index < list->Num(); ++index) {
            auto* entry = entries + index * stride;
            const auto item = *id->ContainerPtrToValuePtr<std::int32_t>(entry);
            const auto count = *num->ContainerPtrToValuePtr<std::int32_t>(entry);
            const auto value = *work->ContainerPtrToValuePtr<std::int32_t>(entry);
            // Stock MakeMIAItem resolves a -1 work parameter to the database default when present.
            if (item <= 0 || count != 1 || value < -1 || !ordinary_item(item)) return std::nullopt;
            result.push_back({static_cast<std::uint32_t>(item), static_cast<std::uint32_t>(count), value});
        }
        return result;
    }

    // Captures original guest state and uses the same controls for a committed host claim.
    static std::optional<VisibilityLease> hide(AActor* actor, bool check_interaction = true) {
        const auto hidden = enemy_flag(actor, L"bHidden");
        auto* field = scalar(actor, L"bInteractable", L"BoolProperty", 1,
                             actor->GetClassPrivate()->GetPropertiesSize());
        const auto identity = enemy_identity(actor);
        if (!hidden || !field || identity.Get() != actor) return std::nullopt;
        auto* enabled = static_cast<FBoolProperty*>(field);
        const VisibilityLease prior{identity, *hidden, actor->GetActorEnableCollision(),
                                    enabled->GetPropertyValueInContainer(actor), std::nullopt};
        enabled->SetPropertyValueInContainer(actor, false);
        actor->SetActorEnableCollision(false);
        actor->SetActorHiddenInGame(true);
        if (enabled->GetPropertyValueInContainer(actor) || actor->GetActorEnableCollision() ||
            !enemy_flag(actor, L"bHidden").value_or(false) ||
            (check_interaction && stock_interaction(actor).value_or(true))) {
            restore(prior);
            return std::nullopt;
        }
        return prior;
    }

    static void restore(const VisibilityLease& prior) {
        auto* actor = static_cast<AActor*>(prior.actor.Get());
        if (usable(actor)) {
            auto* field = scalar(actor, L"bInteractable", L"BoolProperty", 1,
                                 actor->GetClassPrivate()->GetPropertiesSize());
            if (field) static_cast<FBoolProperty*>(field)->SetPropertyValueInContainer(actor, prior.interactable);
            actor->SetActorEnableCollision(prior.collision);
            actor->SetActorHiddenInGame(prior.hidden);
        }
        if (prior.body) restore_body(*prior.body);
    }

    static void restore_body(const BodyLease& prior) {
        auto* body = static_cast<AActor*>(prior.actor.Get());
        if (!usable(body)) return;
        body->SetActorHiddenInGame(prior.hidden);
        body->SetActorEnableCollision(prior.collision);
    }

    // Stock carcass prompts register on the enemy mesh, which remains separate from the gimmick actor.
    static bool hide_body(AActor* body, std::optional<BodyLease>& saved) {
        const auto hidden = enemy_flag(body, L"bHidden");
        const auto identity = enemy_identity(body);
        if (!hidden || identity.Get() != body || (saved && saved->actor.Get() != body)) return false;
        const BodyLease prior{identity, *hidden, body->GetActorEnableCollision()};
        if (prior.hidden && !prior.collision) return true; // Another lease may already have hidden it.
        body->SetActorEnableCollision(false);
        body->SetActorHiddenInGame(true);
        if (!enemy_flag(body, L"bHidden").value_or(false) || body->GetActorEnableCollision()) {
            restore_body(prior);
            return false;
        }
        if (!saved) saved = prior;
        return true;
    }

    static bool consume_ground(AActor* actor, const Drop& drop) {
        const auto prior = hide(actor);
        if (!prior) return false;
        // Its own ReceiveDestroyed removes the verified dropped-item record.
        actor->K2_DestroyActor();
        if (dropped_id(drop.state, drop.index) != 0) {
            restore(*prior);
            return false;
        }
        return true;
    }

    static bool consume_corpse(AActor* corpse, AActor* enemy) {
        auto* call = enemy->GetFunctionByNameInChain(L"EventDestroy");
        auto* expected = find(L"/Game/MadeInAbyss/Core/Characters/Enemy/BP_EnemyCoreLogic.BP_EnemyCoreLogic_C:EventDestroy");
        auto* phase = stock_integer(corpse, L"InteractionPhase");
        if (!usable(call) || call != expected || call->GetNumParms() != 1 || call->GetParmsSize() > 8 ||
            !scalar(call, L"bInstantDeath", L"BoolProperty", 1, call->GetParmsSize()) || !phase ||
            !hide(corpse, false)) return false;
        *phase = CorpseFinished; // Close the native carcass before finalizing its own dead enemy.
        alignas(16) std::array<std::byte, 8> frame{};
        enemy->ProcessEvent(call, frame.data()); // The same finalization used by a successful stock cut.
        return true;
    }

    void clear_guest() {
        clear_mining();
        for (const auto& prior : hidden_) restore(prior);
        hidden_.clear();
        guest_world_ = nullptr;
        next_guest_sample_ = 0;
    }

    // Holds one reversible visibility lease when the current guest world owns a duplicate.
    void suppress_actor(AActor* actor) {
        if (!usable(actor) || actor->GetWorld() != guest_world_) return;
        auto* dead = corpse_enemy(actor, guest_world_);
        const auto state = std::find_if(hidden_.begin(), hidden_.end(), [actor](const auto& prior) {
            return prior.actor.Get() == actor;
        });
        if (state == hidden_.end()) {
            if (dead ? !ordinary_enemy(dead, guest_world_) || !corpse_ready(actor) :
                !ground(actor, guest_world_) && !gather(actor, guest_world_, false) &&
                    !quest_pickup(actor, guest_world_, false)) return;
            auto prior = hide(actor, !dead);
            if (!prior) return;
            if (!dead || hide_body(dead, prior->body)) hidden_.push_back(std::move(*prior));
            else restore(*prior);
            return;
        }
        if (state->body && state->body->actor.Get() != dead) {
            restore(*state);
            hidden_.erase(state);
            return;
        }
        if (dead) hide_body(dead, state->body);
        if (!enemy_flag(actor, L"bHidden").value_or(false) || actor->GetActorEnableCollision() ||
            enemy_flag(actor, L"bInteractable").value_or(false)) hide(actor, !dead);
    }

public:
    std::optional<LootView> capture(AActor* player, UWorld* world, MapId map,
                                    const std::vector<RemotePlayer>& peers, const EnemyMirror& enemies, ULONGLONG now) {
        if (!usable(world) || !map) return std::nullopt;
        if (host_world_ != world || map_ != map) {
            sources_.clear();
            spent_mines_.clear();
            host_world_ = world;
            map_ = map;
            next_host_sample_ = 0;
        }
        if (now < next_host_sample_) return std::nullopt;
        next_host_sample_ = now + SampleInterval;
        std::erase_if(sources_, [world](const Source& source) {
            auto* actor = source.actor.Get();
            return !usable(actor) || actor->GetWorld() != world;
        });
        const auto local = actor_pose(player);
        std::vector<Candidate> candidates;
        const bool ok = for_each_stock_actor(player, world, GimmickClass, [&](AActor* actor) {
            if (const auto mine = mining_node(actor, world); mine && mine->index <= UINT16_MAX) {
                const auto index = static_cast<std::uint16_t>(mine->index);
                if (!mine->depleted) spent_mines_.erase(index);
                else if (spent_mines_.size() < MaxDepletedMines) spent_mines_.insert(index);
                return;
            }
            const auto type = actor->GetClassPrivate()->GetPathName();
            const bool carcass = type == CorpseClass;
            if (!carcass && (enemy_flag(actor, L"bHidden").value_or(true) ||
                            !enemy_flag(actor, L"bInteractable").value_or(false))) return;
            const auto pose = actor_pose(actor);
            if (!finite(pose)) return;
            auto distance = distance_squared(pose, local);
            for (const auto& peer : peers) {
                if (peer.map == map && finite(peer.pose)) distance = std::min(distance, distance_squared(pose, peer.pose));
            }
            if (distance > ViewRange * ViewRange) return;
            if (carcass) {
                auto* enemy = corpse_enemy(actor, world);
                if (!enemy || !corpse_ready(actor)) return;
                const auto id = enemies.live_enemy_id(enemy);
                if (!id && !ordinary_enemy(enemy, world) &&
                    std::none_of(sources_.begin(), sources_.end(), [actor, enemy](const Source& source) {
                        return source.actor.Get() == actor && source.corpse.Get() == enemy && !source.consumed;
                    })) return;
                auto* component = object_field(enemy, L"Mesh");
                auto mesh = mesh_path(component, L"SkeletalMesh");
                if (stock_enemy_mesh(mesh) && mesh.size() <= MaxLootMeshPath) {
                    candidates.push_back({actor, enemy,
                        {0, LootKind::corpse, id, std::move(mesh), pose, corpse_body(enemy, component)}, distance});
                }
                return;
            }
            const auto node = gather(actor, world); // Only eligible stock nodes can replace guest gathering actors.
            if (!node && !ground(actor, world) && !quest_pickup(actor, world)) return;
            auto mesh = node ? mesh_path(gather_mesh(actor), L"StaticMesh") : ground_mesh(actor);
            if (mesh.empty() || mesh.size() > MaxLootMeshPath) return;
            const auto kind = node ? LootKind::gather : LootKind::ground;
            candidates.push_back({actor, nullptr, {0, kind, 0, std::move(mesh), pose, std::nullopt}, distance});
        });
        if (!ok) return std::nullopt;
        std::stable_sort(candidates.begin(), candidates.end(), [](const auto& left, const auto& right) {
            return left.distance < right.distance;
        });
        LootView view{map, {}};
        view.depleted_mines.assign(spent_mines_.begin(), spent_mines_.end());
        for (auto& entry : candidates) {
            if (view.items.size() >= MaxSharedLoot) break;
            auto source = std::find_if(sources_.begin(), sources_.end(), [&](const Source& row) {
                return row.actor.Get() == entry.actor;
            });
            if (source == sources_.end()) {
                const auto identity = enemy_identity(entry.actor);
                const auto corpse = entry.corpse ? enemy_identity(entry.corpse) : FWeakObjectPtr{};
                if (identity.Get() != entry.actor || corpse.Get() != entry.corpse) continue;
                if (++next_id_ == 0) ++next_id_;
                sources_.push_back({identity, corpse, next_id_, false, std::nullopt});
                source = std::prev(sources_.end());
            }
            if (source->consumed || source->corpse.Get() != entry.corpse) continue;
            entry.visual.id = source->id;
            view.items.push_back(std::move(entry.visual));
        }
        return view;
    }

    std::optional<LootGrant> claim(AActor* player, UWorld* world, const GuestLootClaim& claim,
                                   void (*report)(const char*) = nullptr) {
        const auto decline = [report](const char* reason) -> std::optional<LootGrant> {
            if (report) report(reason);
            return std::nullopt;
        };
        if (!usable(player) || player->GetWorld() != world || world != host_world_ || !claim.peer ||
            claim.map != map_ || !claim.id || !claim.appearance || !finite(claim.claimant)) {
            return decline("Host declined shared loot because the current map or claimant changed.");
        }
        const auto source = std::find_if(sources_.begin(), sources_.end(), [&](const Source& entry) {
            return entry.id == claim.id && !entry.consumed;
        });
        if (source == sources_.end()) return decline("Host declined shared loot because its source had expired.");
        auto* actor = static_cast<AActor*>(source->actor.Get());
        if (!usable(actor) || actor->GetWorld() != world) {
            return decline("Host declined shared loot because its native actor was unavailable.");
        }
        const auto pose = actor_pose(actor);
        if (!finite(pose) || distance_squared(pose, claim.claimant) > ClaimRange * ClaimRange) {
            return decline("Host declined shared loot because the native source was out of reach.");
        }
        if (auto* enemy = corpse_enemy(actor, world)) {
            if (source->corpse.Get() != enemy || !corpse_ready(actor) || !stock_idle(actor)) {
                return decline("Host declined shared loot because the native carcass was unavailable for cutting.");
            }
            if (!source->rolled) source->rolled = corpse_items(actor);
            if (!source->rolled) return decline("Host declined shared loot because the stock carcass items could not be read.");
            LootGrant grant{claim.peer, claim.map, claim.id, *source->rolled};
            if (!consume_corpse(actor, enemy)) return decline("Host could not finalize the stock carcass.");
            source->consumed = true;
            return grant;
        }
        if (const auto drop = ground(actor, world)) {
            if (!interactable(actor)) return decline("Host declined shared loot because the stock drop was busy.");
            LootGrant grant{claim.peer, claim.map, claim.id, {{static_cast<std::uint32_t>(drop->item), 1, -1}}};
            if (!consume_ground(actor, *drop)) return decline("Host could not remove the stock drop.");
            source->consumed = true;
            return grant;
        }
        if (const auto node = gather(actor, world)) {
            if (!consume_gather(actor, *node)) return decline("Host could not finalize the stock gathering node.");
            source->consumed = true;
            return LootGrant{claim.peer, claim.map, claim.id, {{static_cast<std::uint32_t>(node->item), 1, -1}}};
        }
        if (const auto pickup = quest_pickup(actor, world)) {
            if (!consume_quest_pickup(actor, *pickup)) return decline("Host could not finalize the authored floor pickup.");
            source->consumed = true;
            return LootGrant{claim.peer, claim.map, claim.id, {{static_cast<std::uint32_t>(pickup->item), 1, -1}}};
        }
        return decline("Host declined shared loot because its stock pickup state changed.");
    }

    void suppress(AActor* player, UWorld* world, const LootView* view, ULONGLONG now) {
        if (!view || !usable(world)) {
            clear_guest();
            return;
        }
        if (guest_world_ != world) {
            clear_guest();
            guest_world_ = world;
        }
        if (now < next_guest_sample_) return;
        next_guest_sample_ = now + SampleInterval;
        std::erase_if(hidden_, [](const VisibilityLease& prior) {
            if (usable(prior.actor.Get())) return false;
            restore(prior);
            return true;
        });
        for_each_stock_actor(player, world, GimmickClass, [this, view](AActor* actor) {
            if (const auto mine = mining_node(actor, guest_world_); mine && mine->index <= UINT16_MAX) {
                const auto index = static_cast<std::uint16_t>(mine->index);
                const auto& spent = view->depleted_mines;
                mirror_mining(actor, *mine, std::binary_search(spent.begin(), spent.end(), index));
            } else {
                suppress_actor(actor);
            }
        });
    }

    // Identifies a still-selected suppressed local pickup without claiming unrelated stock actions.
    bool suppressed_loot(UObject* actor) const {
        return guest_world_ && usable(actor) && actor->GetWorld() == guest_world_ &&
               std::any_of(hidden_.begin(), hidden_.end(), [actor](const VisibilityLease& prior) {
                   return prior.actor.Get() == actor;
               });
    }

    // Stock BeginPlay may precede pickup-state registration, so the bounded census retries discovery.
    void actor_started(AActor* actor) {
        if (guest_world_) suppress_actor(actor);
    }

    void clear() {
        clear_guest();
        sources_.clear();
        spent_mines_.clear();
        host_world_ = nullptr;
        map_ = 0;
        next_host_sample_ = 0;
    }
};
