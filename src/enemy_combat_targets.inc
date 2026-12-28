/// Host-only combat inputs. PlayerActor is synchronized across BB_AIBase users.
/// TargetActor is the stock decision local to one enemy controller.
class EnemyCombatTargets {
    static FName player_key() { static const FName key(L"PlayerActor", FNAME_Add); return key; }
    static FName target_key() { static const FName key(L"TargetActor", FNAME_Add); return key; }

    // Resolve IDs from the live root schema. UE numbers parent keys before child keys.
    // Both keys must be actor-compatible and the destination must be controller-local.
    struct Keys { std::uint8_t player{255}, target{255}; UClass* object{}; };
    static std::optional<Keys> combat_keys(UObject* tree) {
        auto* data = object_field(tree, L"BlackboardAsset");
        auto* type = static_cast<UClass*>(find(L"/Script/AIModule.BlackboardKeyType_Object"));
        if (!usable(type)) return {};
        for (int depth = 0; data && depth < 12; ++depth) {
            auto* parent = object_field(data, L"Parent");
            const auto rows = animation_rows({data->GetClassPrivate(), data}, L"Keys", L"/Script/AIModule.BlackboardEntry", 255);
            Keys ids;
            ids.object = type;
            for (int i = 0; i < rows.count; ++i) {
                const auto row = rows.row(i);
                const auto name = animation_field<FName>(row, L"EntryName", L"NameProperty");
                if (name != player_key() && name != target_key()) continue;
                auto* key = animation_field<UObject*>(row, L"KeyType", L"ObjectProperty").value_or(nullptr);
                if (parent || !usable(key) || key->GetClassPrivate() != type) return {};
                if (name == player_key()) ids.player = static_cast<std::uint8_t>(i);
                else {
                    auto* sync = scalar(row.type, L"bInstanceSynced", L"BoolProperty", 1, row.type->GetStructureSize());
                    if (!sync) sync = scalar(row.type, L"bInstanceSynced", L"BoolProperty",
                                             sizeof(std::uint32_t), row.type->GetStructureSize());
                    if (!sync || static_cast<FBoolProperty*>(sync)->GetPropertyValueInContainer(row.data)) return {};
                    ids.target = static_cast<std::uint8_t>(i);
                }
            }
            if (!parent && ids.player != 255 && ids.target != 255) return ids;
            data = parent;
        }
        return {};
    }

    // Use the same non-synchronized actor-key check for enemies and guest supporters.
    friend bool controller_combat_keys(UObject* tree) { return combat_keys(tree).has_value(); }

    // A freshly instanced UE node need not have a serial. Resolve its slot again
    // before restoring it and compare the address without dereferencing a stale pointer.
    struct Node : EffectIdentity {
        using EffectIdentity::EffectIdentity;
        UObject* get() const {
            if (serial_backed) return weak.Get();
            if (!address || index < 0 || index >= FUObjectArray::GetNumElements()) return nullptr;
            auto* slot = FUObjectArray::IndexToObject(index);
            auto* object = slot && slot->IsValid(false) ? slot->GetUObject() : nullptr;
            return usable(object) && matches(object) ? object : nullptr;
        }
    };

    struct Change {
        Node node;
        const wchar_t* field{};
        std::uint8_t original{};
        bool had_type{}, active{};

        void enable(Keys keys) {
            auto* object = node.get();
            if (!object || active) return;
            const auto key = actor_selector(object, field);
            if (!key || *key.name != player_key() || (*key.type && *key.type != keys.object) ||
                (*key.id != 255 && *key.id != keys.player)) return;
            original = *key.id;
            had_type = *key.type != nullptr;
            *key.name = target_key();
            *key.id = keys.target;
            *key.type = keys.object;
            active = true;
        }
        void restore(Keys keys) {
            if (!active) return;
            active = false;
            auto* object = node.get();
            if (!object) return;
            const auto key = actor_selector(object, field);
            if (key && *key.name == target_key() && *key.id == keys.target && *key.type == keys.object) {
                *key.name = player_key();
                *key.id = original;
                if (!had_type) *key.type = nullptr;
            }
        }
    };
    struct Tree {
        Node asset, root;
        Keys keys;
        std::vector<Change> guards;
        bool wanted{};
        void release() { for (auto& guard : guards) guard.restore(keys); }
    };
    std::vector<Tree> trees_;
    ULONGLONG next_sight_{};
    struct Call {
        Change change;
        Keys keys;
        UFunction* event{};
        void* frame{};
    };
    std::array<Call, 4> calls_{};
    std::size_t depth_{};

    static const FScriptArray* decorators(AnimRow row) {
        auto* field = scalar(row.type, L"Decorators", L"ArrayProperty", sizeof(FScriptArray), row.type->GetStructureSize());
        auto* inner = field ? static_cast<FArrayProperty*>(field)->GetInner() : nullptr;
        if (!inner || inner->GetElementSize() != sizeof(UObject*) ||
            inner->GetClass().GetFName().ToString() != L"ObjectProperty") return nullptr;
        const auto* list = field->ContainerPtrToValuePtr<FScriptArray>(row.data);
        return list->Num() >= 0 && list->Num() <= 32 && list->Num() <= list->Max() &&
               (!list->Num() || list->GetData()) ? list : nullptr;
    }

    // Instanced decorators keep the template's parent. ChildIndex isn't reflected,
    // so accept only an unambiguous inverted player range on the direct leave task.
    static bool departure_range(UObject* node) {
        static const FName range(L"BTDecorator_CheckRange_C", FNAME_Add);
        auto* type = node->GetClassPrivate();
        if (type->GetNamePrivate() != range || enemy_flag(node, L"bInverseCondition") != true ||
            type != find(L"/Game/MadeInAbyss/Enemies/1370HoudaiShokubutsu/AI/BTDecorator_CheckRange.BTDecorator_CheckRange_C")) return false;
        const auto key = actor_selector(node, L"TargetActorKey");
        auto* parent = object_field(node, L"ParentNode");
        if (!key || *key.name != player_key() || !parent ||
            object_field(parent, L"TreeAsset") != object_field(node, L"TreeAsset")) return false;
        const auto children = animation_rows({parent->GetClassPrivate(), parent}, L"Children", L"/Script/AIModule.BTCompositeChild", 64);
        bool found{};
        for (int i = 0; i < children.count; ++i) {
            const auto row = children.row(i);
            const auto* list = decorators(row);
            if (!list) return false;
            auto* const* guards = static_cast<UObject* const*>(list->GetData());
            for (int j = 0; j < list->Num(); ++j) {
                auto* guard = guards[j];
                if (!usable(guard) || guard->GetClassPrivate() != type || enemy_flag(guard, L"bInverseCondition") != true) continue;
                const auto input = actor_selector(guard, L"TargetActorKey");
                if (!input || *input.name != player_key()) continue;
                auto* task = animation_field<UObject*>(row, L"ChildTask", L"ObjectProperty").value_or(nullptr);
                auto* ops = scalar(row.type, L"DecoratorOps", L"ArrayProperty", sizeof(FScriptArray), row.type->GetStructureSize());
                if (found || !ops || ops->ContainerPtrToValuePtr<FScriptArray>(row.data)->Num() ||
                    !usable(task) || task->GetClassPrivate() != find(
                        L"/Game/MadeInAbyss/Core/AI/Tasks/BTTask_EnemyLeaves.BTTask_EnemyLeaves_C")) return false;
                found = true;
            }
        }
        return found;
    }

    /// Native decorators run before Blueprint conditions. UE duplicates them under
    /// the world's behavior tree manager. Only redirect combat inputs on that copy.
    /// The rule is shared by the tree, but each controller reads its own target.
    static void bind_guards(Tree& entry, UObject* manager, UObject* tree, UObject* root) {
        auto* range = find(L"/Script/MadeInAbyss.MIABTD_CheckSneakingRange");
        auto* cone = find(L"/Script/AIModule.BTDecorator_ConeCheck");
        const bool valid = visit_composites(root, manager, [&](UObject*, const AnimRows& children) {
            for (int i = 0; i < children.count; ++i) {
                const auto row = children.row(i);
                const auto* list = decorators(row);
                if (!list) return false;
                auto* const* nodes = static_cast<UObject* const*>(list->GetData());
                for (int j = 0; j < list->Num(); ++j) {
                    auto* node = nodes[j];
                    if (!usable(node) || node->GetOuterPrivate() != manager ||
                        object_field(node, L"TreeAsset") != tree || enemy_flag(node, L"bInverseCondition") != false) continue;
                    auto* cls = node->GetClassPrivate();
                    const wchar_t* input{};
                    if (cls == range) input = L"TargetKey";
                    if (cls == cone) {
                        auto origin = actor_selector(node, L"ConeOrigin");
                        if (origin && *origin.name == FName(L"SelfActor", FNAME_Find)) input = L"Observed";
                    }
                    if (!input || entry.guards.size() >= 16) continue;
                    const auto value = actor_selector(node, input);
                    if (value && *value.name == player_key()) entry.guards.push_back({Node(node), input});
                }
            }
            return true;
        });
        if (!valid) entry.guards.clear();
    }

    static UObject* runtime_root(UObject* manager, UObject* tree) {
        if (!manager) return nullptr;
        const auto templates = animation_rows({manager->GetClassPrivate(), manager}, L"LoadedTemplates",
                                              L"/Script/AIModule.BehaviorTreeTemplateInfo", 128);
        for (int i = 0; i < templates.count; ++i) {
            const auto row = templates.row(i);
            if (animation_field<UObject*>(row, L"Asset", L"ObjectProperty") != tree) continue;
            auto* root = animation_field<UObject*>(row, L"Template", L"ObjectProperty").value_or(nullptr);
            if (usable(root) && root->GetOuterPrivate() == manager && root != object_field(tree, L"RootNode")) return root;
        }
        return nullptr;
    }

    static bool selected(AActor* target, AActor* host, UWorld* world, MapId map, const EnemyGuestTargets& guests) {
        if (!usable(target) || target == host || target->GetWorld() != world ||
            !target->GetActorEnableCollision() || !PeerHealthHud::living(target)) return false;
        if (const auto guest = guests.target_for(target)) return guest->map == map && guest->pawn == target;
        auto* supporter = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAAISupporterBase"));
        if (!usable(supporter) || !target->IsA(supporter)) return false;
        const auto* slots = stock_party_slots(stock_party_mode(host, world));
        if (!slots) return false;
        auto* const* members = static_cast<UObject* const*>(slots->GetData());
        return members[0] == host && std::find(members+1, members+slots->Num(), target) != members+slots->Num();
    }

    static AActor* chosen(UObject* controller) {
        return PlayerZeroEnemyTargets::blackboard_target(controller).value_or(nullptr);
    }

    static bool hunting(UObject* controller, AActor* host) {
        using AI = PlayerZeroEnemyTargets;
        return AI::blackboard_target(controller, nullptr, false, L"PlayerActor") == host &&
               !AI::blackboard_target(controller, nullptr, false, L"TargetFood").value_or(nullptr) &&
               !AI::blackboard_target(controller, nullptr, false, L"EatTarget").value_or(nullptr);
    }

    // Native nodes are shared by all controllers of this tree. Leave the
    // selector stock if even one sibling needs an unrelated or absent target.
    static bool compatible(UObject* manager, UObject* tree, AActor* host, UWorld* world, MapId map,
                           const EnemyGuestTargets& guests) {
        const auto* list = stock_array_view(manager, L"ActiveComponents", L"ObjectProperty", sizeof(UObject*), 256);
        if (!list || !list->Num()) return false;
        std::array<UObject*,256> brains{};
        const auto count = list->Num();
        std::copy_n(static_cast<UObject* const*>(list->GetData()), count, brains.begin());
        bool found{};
        for (int i = 0; i < count; ++i) {
            auto* controller = object_field(brains[i], L"AIOwner");
            auto* enemy = static_cast<AActor*>(object_field(controller, L"Pawn"));
            if (object_field(enemy, L"BTAsset") != tree) continue;
            auto* target = chosen(controller);
            if (object_field(enemy, L"Controller") != controller || !enemy_has_no_qte(enemy) ||
                !stock_ambient_guest_damage_source(enemy, world) || !hunting(controller, host) ||
                (target != host && !selected(target, host, world, map, guests))) return false;
            found = true;
        }
        return found;
    }

public:
    /// Vine-blaster creates its delayed pollen at player zero even after
    /// selecting a guest. The stock explosion reads this actor's transform later.
    static void aim_pollen(AActor* pollen, AActor* plant, AActor* host, UWorld* world,
                           MapId map, const EnemyGuestTargets& guests) {
        auto* controller = object_field(plant, L"Controller");
        if (!controller || object_field(controller, L"Pawn") != plant || !guest_combat_world(host,world) ||
            !enemy_has_no_qte(plant) || !hunting(controller,host)) return;
        auto* target = chosen(controller);
        if (!selected(target, host, world, map, guests)) return;
        const auto pose = actor_pose(target);
        if (finite(pose) && chosen(controller) == target && pollen->GetWorld() == world &&
            loot_distance_squared(actor_pose(pollen), actor_pose(host)) < 100.f * 100.f)
            set_pose(pollen, pose);
    }

    void clear() {
        while (depth_) {
            auto& call = calls_[--depth_];
            call.change.restore(call.keys);
        }
        for (auto& tree : trees_) tree.release();
        trees_.clear();
        next_sight_ = 0;
    }

    /// Reuse the host's bounded enemy census. Resolve at most once per active tree.
    template<class Mirror>
    void update(AActor* host, UWorld* world, MapId map, const EnemyGuestTargets& guests, const Mirror& enemies) {
        if (!guest_combat_world(host, world) || guests.active_targets().empty()) return clear();
        // The stock sight helper refreshes FoundPlayer only for pawn zero. Mirror that
        // timer for verified guest sightings, without rewriting the shared sight mask.
        const auto now = game_time_ms();
        const bool refresh = now >= next_sight_;
        if (refresh) next_sight_ = now + 400;
        std::array<FWeakObjectPtr, MaxSharedEnemies> sightings{};
        std::size_t count{};
        auto* manager = object_field(object_field(world, L"AISystem"), L"BehaviorTreeManager");
        for (auto& tree : trees_) tree.wanted = false;
        enemies.visit_living(world, [&](AActor* enemy) {
            auto* tree = object_field(enemy, L"BTAsset");
            if (!tree || !enemy_has_no_qte(enemy)) return;
            auto existing = std::ranges::find_if(trees_, [tree](const Tree& r) { return r.asset.matches(tree); });
            if (!refresh && existing != trees_.end() && existing->wanted) return;
            auto* controller = object_field(enemy, L"Controller");
            if (!controller || object_field(controller, L"Pawn") != enemy) return;
            auto* target = chosen(controller);
            if (!selected(target, host, world, map, guests)) return;
            // Several independent controllers can share a tree and one site can have
            // several residents. Validate each decision, refreshing each site once.
            if (refresh && count < sightings.size() && guests.target_for(target) &&
                stock_party_target(enemy) && hunting(controller, host)) {
                auto* site = object_field(enemy, L"OwnerSpawner");
                if (site && site->GetWorld() == world && enemy_flag(site, L"bInvokeEvent") == false &&
                    enemy_flag(site, L"bEventBattle") == false && spawner_tracks_enemy(site, enemy) &&
                    std::none_of(sightings.begin(), sightings.begin() + count, [site](const auto& id) { return id.Get() == site; }))
                    sightings[count++] = site;
            }
            if (existing != trees_.end()) { existing->wanted = true; return; }
            if (trees_.size() >= MaxSharedEnemies) return;
            auto& entry = trees_.emplace_back();
            entry.asset = Node(tree);
            entry.wanted = true;
            const auto keys = combat_keys(tree);
            if (!keys) return;
            entry.keys = *keys;
            if (!stock_party_target(enemy)) return;
            if (auto* root = runtime_root(manager, tree)) {
                entry.root = Node(root);
                bind_guards(entry, manager, tree, root);
            }
        });
        for (auto& entry : trees_) {
            auto* tree = entry.asset.get();
            if (!entry.wanted || !tree) { entry.release(); entry.wanted = false; continue; }
            if (entry.guards.empty()) continue;
            auto* root = entry.root.get();
            if (!root || !manager || root->GetOuterPrivate() != manager) {
                entry.release();
                entry.wanted = false;
                continue;
            }
            if (!compatible(manager, tree, host, world, map, guests)) entry.release();
            else for (auto& guard : entry.guards) guard.enable(entry.keys);
        }
        std::erase_if(trees_, [](const Tree& entry) { return !entry.wanted; });
        // The manager can play a reaction voice. Dispatch only after the census.
        for (std::size_t i = 0; i < count; ++i) {
            auto* site = sightings[i].Get();
            if (menu_ui::is_a(site, L"/Script/MadeInAbyss.MIASpawnBase") && site->GetWorld() == world)
                menu_ui::set(site, L"/Script/MadeInAbyss.MIASpawnBase:FoundPlayer", L"DurationTime", L"FloatProperty", 3.f);
        }
    }

private:
    struct Execution { AActor* enemy; UObject* controller; UObject* tree; };
    static std::optional<Execution> execution(UObject* node, UFunction* event, void* frame, AActor* host, UWorld* world) {
        if (!usable(node) || node->HasAnyFlags(static_cast<EObjectFlags>(RF_ClassDefaultObject | RF_ArchetypeObject))) return {};
        const auto size = event->GetParmsSize();
        auto* controlled = scalar(event, L"ControlledPawn", L"ObjectProperty", sizeof(AActor*), size);
        auto* owner = scalar(event, L"OwnerController", L"ObjectProperty", sizeof(UObject*), size);
        if (!controlled || !owner) return {};
        auto* enemy = *controlled->ContainerPtrToValuePtr<AActor*>(frame);
        auto* controller = *owner->ContainerPtrToValuePtr<UObject*>(frame);
        if (!usable(enemy) || !usable(controller) || !usable(host) || host->GetWorld() != world ||
            controller->GetWorld() != world || enemy->GetWorld() != world ||
            object_field(node, L"AIOwner") != controller || object_field(controller, L"Pawn") != enemy ||
            object_field(enemy, L"Controller") != controller) return {};
        auto* tree = object_field(enemy, L"BTAsset");
        if (!tree) return {};
        auto* outer = node->GetOuterPrivate();
        auto* branch = object_field(node, L"TreeAsset");
        if (!usable(outer) || !branch || (branch != tree && object_field(branch, L"BlackboardAsset") !=
            object_field(tree, L"BlackboardAsset")) || (outer != object_field(controller, L"BrainComponent") &&
            outer != object_field(controller, L"BehaviorTreeComponent"))) return {};
        return Execution{enemy, controller, tree};
    }

    // Match BTDecorator_CheckRange's own distance call, including its zero forward offset.
    static bool in_range(UObject* node, AActor* enemy, AActor* guest) {
        const auto radius = animation_field<float>({node->GetClassPrivate(), node}, L"AcceptableRadius", L"FloatProperty");
        const auto capsules = enemy_flag(node, L"IncludeCapsuleRadius");
        const auto planar = enemy_flag(node, L"Distance2D");
        auto* lib = find(L"/Script/MadeInAbyss.Default__LibMovement");
        auto* call = function(L"/Script/MadeInAbyss.LibMovement:GetDistanceToTarget", 6, 32, true);
        if (!radius || !std::isfinite(*radius) || *radius <= 0 || !capsules || !planar ||
            !call || !usable(lib) || call->GetOuterPrivate() != lib->GetClassPrivate()) return false;
        const auto size = call->GetParmsSize();
        auto* from = scalar(call, L"MyActor", L"ObjectProperty", sizeof(AActor*), size);
        auto* to = scalar(call, L"TargetActor", L"ObjectProperty", sizeof(AActor*), size);
        auto* include = scalar(call, L"bIncludeCapsuleRadius", L"BoolProperty", 1, size);
        auto* flat = scalar(call, L"bDistance2D", L"BoolProperty", 1, size);
        auto* result = scalar(call, L"ReturnValue", L"FloatProperty", sizeof(float), size);
        if (!from || !to || !include || !flat || !result ||
            !scalar(call, L"ForwardOffset", L"FloatProperty", sizeof(float), size)) return false;
        alignas(16) std::array<std::byte, 32> args{};
        *from->ContainerPtrToValuePtr<AActor*>(args.data()) = enemy;
        *to->ContainerPtrToValuePtr<AActor*>(args.data()) = guest;
        static_cast<FBoolProperty*>(include)->SetPropertyValueInContainer(args.data(), *capsules);
        static_cast<FBoolProperty*>(flat)->SetPropertyValueInContainer(args.data(), *planar);
        lib->ProcessEvent(call, args.data());
        const float distance = *result->ContainerPtrToValuePtr<float>(args.data());
        return std::isfinite(distance) && distance <= *radius;
    }

public:
    /// EnemyLeaves may start before the first Party scan. UE applies inversion after
    /// PerformConditionCheckAI returns, so a nearby guest can only veto departure.
    static void keep_nearby_guest(UObject* node, UFunction* event, void* frame, AActor* host, UWorld* world,
                                  MapId map, const EnemyGuestTargets& guests) {
        if (!map || !usable(node) || event->GetOuterPrivate() != node->GetClassPrivate() ||
            event->GetNumParms() != 3 || !event->HasAnyFunctionFlags(FUNC_BlueprintEvent) || !departure_range(node)) return;
        auto* result = static_cast<FBoolProperty*>(scalar(event, L"ReturnValue", L"BoolProperty", 1, event->GetParmsSize()));
        if (!result || result->GetPropertyValueInContainer(frame) || !guest_combat_world(host, world)) return;
        const auto context = execution(node, event, frame, host, world);
        if (!context || object_field(node, L"TreeAsset") != context->tree) return;
        const auto [enemy, controller, tree] = *context;
        auto* source = ordinary_enemy_spawner(enemy, world);
        if (!source || !stock_party_target(enemy) || !enemy_has_no_qte(enemy) ||
            !PeerHealthHud::living(host) || !PeerHealthHud::living(enemy) || !hunting(controller, host)) return;
        const StockSpawnTerritory territory;
        for (const auto& guest : guests.active_targets()) {
            if (guest.map != map || !guest.peer || !guest.appearance || !usable(guest.pawn) ||
                guest.pawn->GetWorld() != world || !guest.pawn->GetActorEnableCollision() ||
                !PeerHealthHud::living(guest.pawn) || !territory.contains(source, actor_pose(guest.pawn)) ||
                !in_range(node, enemy, guest.pawn)) continue;
            const auto live = guests.target_for(guest.pawn);
            if (live && live->map == map && live->peer == guest.peer && live->appearance == guest.appearance &&
                object_field(controller, L"Pawn") == enemy && object_field(enemy, L"Controller") == controller &&
                object_field(enemy, L"BTAsset") == tree) result->SetPropertyValueInContainer(frame, true);
            return;
        }
    }

    /// Blueprint selectors belong to the executing node instance. Scope the
    /// substitution to its call, including ticks that recompute a pursuit.
    void begin(UObject* node, UFunction* event, void* frame, AActor* host, UWorld* world, MapId map,
               EnemyGuestTargets& guests) {
        if (!map || depth_ == calls_.size() || !guests.has_active_lease()) return;
        const auto context = execution(node, event, frame, host, world);
        if (!context) return;
        const auto [enemy, controller, tree] = *context;
        // PlayerActorKey is an OUTPUT on BTTask_FindPlayer. Only the pivot task reads
        // it as an aim input. TurnTo uses TargetActor for either a player or a hit actor.
        static const FName pivot(L"BTTask_Interferer2PivotMove_C", FNAME_Add);
        static const FName turn(L"BTTask_TurnTo_C", FNAME_Add);
        const auto type = node->GetClassPrivate()->GetNamePrivate();
        const wchar_t* aim = type == pivot ? L"PlayerActorKey" : type == turn ? L"TargetActor" : nullptr;
        // Input selectors only. Do not modify observers, outputs, tags, comparison or lure keys.
        for (auto* field : {L"TargetActorKey", L"TargetKey", L"LookAtActorKey", L"AimTargetActorKey",
                            L"AimingTargetKey", L"MoveTarget", aim}) {
            if (!field) break;
            const auto input = actor_selector(node, field);
            if (!input || *input.name != player_key()) continue;
            if (departure_range(node)) return;
            auto* target = chosen(controller);
            if (!selected(target, host, world, map, guests) || !enemy_has_no_qte(enemy) ||
                !stock_ambient_guest_damage_source(enemy, world) || !hunting(controller, host)) return;
            // Party selection and task execution can occur together between the 200 ms
            // censuses. Resolve the schema now, before the task caches its first aim.
            const auto it = std::ranges::find_if(trees_, [tree](const Tree& r) { return r.asset.matches(tree); });
            const auto keys = it != trees_.end() && it->keys.object ? it->keys : combat_keys(tree).value_or(Keys{});
            if (!keys.object || !guest_combat_world(host, world) || chosen(controller) != target ||
                !usable(node) || object_field(controller, L"Pawn") != enemy ||
                object_field(enemy, L"BTAsset") != tree || depth_ == calls_.size()) return;
            auto& call = calls_[depth_];
            call.keys = keys;
            call.change = {Node(node), field};
            call.change.enable(call.keys);
            if (!call.change.active) return;
            call.event = event;
            call.frame = frame;
            ++depth_;
            static const FName execute(L"ReceiveExecuteAI", FNAME_Add);
            if (event->GetNamePrivate() == execute) guests.retain_aim_target(target, game_time_ms());
            return;
        }
    }

    void end(UObject* node, UFunction* event, void* frame) {
        if (!depth_) return;
        auto& call = calls_[depth_-1];
        if (call.event == event && call.frame == frame && call.change.node.address == reinterpret_cast<std::uintptr_t>(node)) {
            --depth_;
            call.change.restore(call.keys);
        }
    }
};
