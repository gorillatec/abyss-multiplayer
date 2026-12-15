/// A surviving player lends vacant native Party slots to the deceased player's supporters.
/// The original network owner and the local saved HiredSupporter list remain unchanged.
class CompanionGuards {
    struct Attack {
        ActionAnimation clip;
        float damage{}, reach{};
        ULONGLONG contact{}, duration{}, retry_at{};
    };

    struct Guard {
        std::uint32_t instance{}, action{}, target{};
        std::uint16_t id{}, sequence{};
        Pose pose{}, waypoint{};
        ULONGLONG sampled{}, next_path{}, next_attack{}, contact{}, finish{}, blocked_until{};
        std::uint32_t blocked{};
        ULONGLONG next_native{};
        bool lost_fallen{};
        std::shared_ptr<const ActionAnimation> playing;
    };
    /// Dispatch at most one path request per frame. The oldest waiting slot goes first.
    struct Route { Guard* member{}; Pose destination{}; };

    struct Party {
        std::uint32_t appearance{};
        std::array<Guard, MaxStockCompanions> members{};
    };

    CompanionDisplay display_;
    std::unordered_map<PeerId, Party> parties_;
    std::unordered_map<std::uint16_t, Attack> attacks_;
    FWeakObjectPtr player_; // The possessed pawn scopes all transient actor and fallback state.
    MapId map_{};
    ULONGLONG next_profile_{};
    bool reported_{};

    /// Save only weak identities and a separate action sampler for a temporary local supporter.
    struct Borrowed {
        PeerId peer{};
        std::uint32_t appearance{}, instance{};
        std::uint16_t id{}, sequence{};
        std::size_t remote_slot{};
        FWeakObjectPtr mode{}, leader{};
        CompanionCapture::Slot capture;
        Pose pose{};
        ULONGLONG next_sample{};
        std::shared_ptr<const ActionAnimation> action;
        bool matches(const RemotePlayer& party, std::size_t slot) const {
            const auto& row = party.companions[slot];
            return peer == party.peer && appearance == party.appearance && remote_slot == slot &&
                   id == row.stock_id && instance == row.instance;
        }
    };
    std::array<Borrowed, MaxStockCompanions> borrowed_{};
    ULONGLONG next_admission_{};

    /// Reject a slot reserved in the save even when its local pawn has not finished spawning.
    static bool seat_available(UWorld* world, std::size_t seat) {
        auto* game = object_field(world, L"OwningGameInstance");
        if (!game || seat >= MaxStockCompanions) return false;
        auto* prop = scalar(game, L"HiredSupporter", L"ArrayProperty", sizeof(FScriptArray),
                            game->GetClassPrivate()->GetPropertiesSize());
        auto* inner = prop ? static_cast<FArrayProperty*>(prop)->GetInner() : nullptr;
        if (!inner || inner->GetClass().GetFName().ToString() != L"IntProperty" || inner->GetElementSize() != sizeof(int)) return false;
        const auto* list = prop->ContainerPtrToValuePtr<FScriptArray>(game);
        return list->Num() > static_cast<int>(seat) && list->Num() <= static_cast<int>(MaxSavedCompanions) &&
               list->Num() <= list->Max() && list->GetData() && !static_cast<const int*>(list->GetData())[seat];
    }

    /// Remove only our exact temporary occupant. DeletePartyFromID could remove an unrelated local supporter.
    static void release(Borrowed& loan, std::size_t seat) {
        const auto actor_key = loan.capture.actor, mode_key = loan.mode, leader_key = loan.leader;
        auto* pawn = static_cast<AActor*>(actor_key.Get());
        auto* mode = static_cast<AActor*>(mode_key.Get());
        loan = {};
        if (!usable(pawn) || !usable(mode) || !CompanionCapture::borrowed(pawn)) return;
        auto* world = mode->GetWorld();
        if (!world || pawn->GetWorld() != world) return;
        auto* slots = stock_party_slots(mode);
        if (!slots) return;
        auto* party = static_cast<UObject**>(slots->GetData());
        if (party[seat + 1] == pawn) {
            auto* clear = function(L"/Script/MadeInAbyss.MIAGameModeBase:AddParty", 2, 16);
            auto* index = clear ? scalar(clear, L"Index", L"IntProperty", sizeof(int), clear->GetParmsSize()) : nullptr;
            if (!index || !scalar(clear, L"Actor", L"ObjectProperty", sizeof(AActor*), clear->GetParmsSize())) return;
            alignas(16) std::array<std::byte, 16> args{};
            *index->ContainerPtrToValuePtr<int>(args.data()) = static_cast<int>(seat + 1);
            mode->ProcessEvent(clear, args.data());
            if (mode_key.Get() != mode) return;
            slots = stock_party_slots(mode);
            if (!slots) return;
            auto* leader = static_cast<AActor*>(leader_key.Get());
            party = static_cast<UObject**>(slots->GetData());
            if (!party[seat + 1] && party[0] == leader && usable(leader) && leader->GetWorld() == world) {
                auto* pc = object_field(leader, L"Controller");
                auto* hide = function(L"/Script/MadeInAbyss.MIAPlayerController:ReleaseSupporterPanel", 1, sizeof(int));
                if (pc && hide && pc->IsA(static_cast<UClass*>(hide->GetOuterPrivate())) &&
                    scalar(hide, L"Index", L"IntProperty", sizeof(int), hide->GetParmsSize())) {
                    auto value = static_cast<int>(seat);
                    pc->ProcessEvent(hide, &value);
                }
            }
        }
        // A HUD callback can rebuild the Party array or retire the actor synchronously.
        if (actor_key.Get() != pawn || mode_key.Get() != mode) return;
        slots = stock_party_slots(mode);
        if (!slots) return;
        party = static_cast<UObject**>(slots->GetData());
        if (std::find(party, party + slots->Num(), pawn) == party + slots->Num() && usable(pawn))
            pawn->K2_DestroyActor(); // Stock unpossession also releases this pawn's AIController.
    }

    /// ASPreloadActor.Spawn assigns SupporterID and Index before FinishSpawningActor.
    /// Native possession then assigns the AIController, its follow target and the vacant Party entry.
    Borrowed* admit(AActor* player, UWorld* world, const RemotePlayer& party, std::size_t remote_slot,
                    ULONGLONG now, ReplicaBudget& budget, GameBridge::Log log) {
        const auto& sample = party.companions[remote_slot];
        const auto profile = std::ranges::find(CompanionCapture::Stock, sample.stock_id, &CompanionCapture::Identity::wire);
        if (profile == std::end(CompanionCapture::Stock) || profile->wire == profile->character) return nullptr;
        auto* mode = stock_party_mode(player, world);
        const auto* slots = stock_party_slots(mode);
        if (!slots || static_cast<UObject* const*>(slots->GetData())[0] != player) return nullptr;
        const auto* entries = static_cast<UObject* const*>(slots->GetData());
        std::size_t seat = MaxStockCompanions;
        for (std::size_t i = 0; i < MaxStockCompanions; ++i) {
            if (!entries[i + 1] && !borrowed_[i].peer && seat_available(world, i)) {
                if (seat == MaxStockCompanions) seat = i;
            } else if (usable(entries[i + 1]) &&
                       animation_field<int>({entries[i + 1]->GetClassPrivate(), entries[i + 1]}, L"SupporterID", L"IntProperty") == sample.stock_id) {
                return nullptr; // The game has dedicated character references, notably for Reg.
            }
        }
        if (seat == MaxStockCompanions || !budget.take(ReplicaBudget::character)) return nullptr;
        next_admission_ = now + 120;
        if (database_supporter_character(sample.stock_id) != profile->character) return nullptr;
        const std::wstring stem(profile->stem);
        const auto path = L"/Game/MadeInAbyss/Characters/" + stem + L"/AI/BP_" + stem + L"AI.BP_" + stem + L"AI_C";
        auto* type = load_stock_class(path.c_str());
        auto* base = static_cast<UClass*>(find(CompanionCapture::SupporterBase));
        auto* set = function(L"/Script/Engine.Actor:SetOwner", 1, sizeof(UObject*));
        if (!usable(type) || !usable(base) || !type->IsChildOf(base) || (type->GetClassFlags() & CLASS_Abstract) ||
            !set || !scalar(set, L"NewOwner", L"ObjectProperty", sizeof(UObject*), set->GetParmsSize())) return nullptr;
        const auto mode_key = enemy_identity(mode), leader = enemy_identity(player);
        if (mode_key.Get() != mode || leader.Get() != player) return nullptr;
        const auto& offset = sample.capsule->offset;
        auto point = aligned(sample.pose, {offset[0],offset[1],offset[2]});
        point.yaw = sample.pose.yaw + 90.f;
        auto* pawn = spawn_actor(world, type, point, false, nullptr, [&](AActor* candidate) {
            auto* id = scalar(candidate, L"SupporterID", L"IntProperty", sizeof(int), type->GetPropertiesSize());
            auto* index = scalar(candidate, L"Index", L"IntProperty", sizeof(int), type->GetPropertiesSize());
            const auto* current = stock_party_slots(mode);
            if (!id || !index || !current || static_cast<UObject* const*>(current->GetData())[seat + 1] ||
                !seat_available(world, seat) || !CompanionCapture::borrowed(candidate, true)) return false;
            *id->ContainerPtrToValuePtr<int>(candidate) = sample.stock_id;
            *index->ContainerPtrToValuePtr<int>(candidate) = static_cast<int>(seat);
            auto* owner = player;
            candidate->ProcessEvent(set, &owner);
            return object_field(candidate, L"Owner") == player;
        });
        if (!usable(pawn)) return nullptr;
        auto& loan = borrowed_[seat];
        loan.peer = party.peer;
        loan.appearance = party.appearance;
        loan.remote_slot = remote_slot;
        loan.instance = sample.instance;
        loan.id = sample.stock_id;
        loan.sequence = sample.sequence;
        loan.pose = sample.pose;
        loan.mode = mode_key;
        loan.leader = leader;
        loan.capture.actor = enemy_identity(pawn);
        auto* controller = object_field(pawn, L"Controller");
        const auto* current = stock_party_slots(mode);
        if (loan.capture.actor.Get() != pawn || !current || static_cast<UObject* const*>(current->GetData())[seat + 1] != pawn ||
            !controller || object_field(controller, L"Pawn") != pawn || CompanionCapture::stock_identity(pawn) != loan.id ||
            !seat_available(world, seat)) {
            release(loan, seat);
            return nullptr;
        }
        if (log) log("Stock supporter joined the surviving player's party temporarily.");
        return &loan;
    }

    static bool death_pose(const std::shared_ptr<const ActionAnimation>& action) {
        return action && !action->looping && action->asset.find("_Die_") != std::string::npos;
    }

    /// Reuse the original party slot's network identity and stock movement and action samplers.
    static void publish(Borrowed& loan, CompanionSample& sample, ULONGLONG now) {
        auto* pawn = static_cast<AActor*>(loan.capture.actor.Get());
        if (usable(pawn) && now >= loan.next_sample) {
            loan.next_sample = now + CompanionCapture::SampleInterval;
            if (const auto pose = CompanionCapture::mesh_pose(pawn, nullptr); pose && !(*pose == loan.pose)) {
                loan.pose = *pose;
                ++loan.sequence;
            }
            sample.action_animation = loan.action;
            CompanionCapture::sample_action(pawn, loan.capture, sample, now);
            // Only the original AI can resurrect its own pawn. Preserve the ending pose in other views.
            if (sample.action_animation || !death_pose(loan.action) || PeerHealthHud::living(pawn))
                loan.action = sample.action_animation;
        }
        sample.pose = loan.pose;
        sample.sequence = loan.sequence;
        sample.action_animation = loan.action;
        sample.effects.reset();
    }

    /// Look up only the two local stock combo tables. Borrowed rows never survive this call chain.
    template<class Key>
    static AnimRow combo_row(const wchar_t* path, const wchar_t* schema, const wchar_t* id, Key key) {
        auto* object = find(path);
        if (!usable(object) || object->GetClassPrivate()->GetPathName() != L"/Script/Engine.DataTable") return {};
        const auto* table = static_cast<UDataTable*>(object);
        auto* type = table->GetRowStruct().Get();
        if (!usable(type) || type->GetPathName() != schema) return {};
        auto* field = scalar(type, id, sizeof(Key) == 1 ? L"ByteProperty" : L"IntProperty", sizeof(Key), type->GetStructureSize());
        const auto& rows = table->GetRowMap();
        if (!field || rows.Num() < 1 || rows.Num() > 256) return {};
        for (const auto& row : rows)
            if (row.Value && *field->ContainerPtrToValuePtr<Key>(row.Value) == key) return {type, row.Value};
        return {};
    }

    /// Use the supporter's authored level and native offensive stat, never a peer-supplied damage number.
    static float offensive(int id, int level) {
        auto* library = find(L"/Script/MadeInAbyss.Default__MIADatabaseFunctionLibrary");
        auto* call = function(L"/Script/MadeInAbyss.MIADatabaseFunctionLibrary:GetSupporterLvParameter", 3, 64, true);
        auto* type = static_cast<UScriptStruct*>(find(L"/Script/MadeInAbyss.MIALvParameter"));
        if (!call || !usable(library) || call->GetOuterPrivate() != library->GetClassPrivate() || !usable(type)) return 0;
        const auto size = call->GetParmsSize();
        auto* key = scalar(call, L"ID", L"IntProperty", sizeof(id), size);
        auto* lv = scalar(call, L"Level", L"IntProperty", sizeof(level), size);
        auto* out = scalar(call, L"ReturnValue", L"StructProperty", type->GetStructureSize(), size);
        if (!key || !lv || !out || static_cast<FStructProperty*>(out)->GetStruct().Get() != type) return 0;
        alignas(16) std::array<std::byte, 64> frame{};
        *key->ContainerPtrToValuePtr<int>(frame.data()) = id;
        *lv->ContainerPtrToValuePtr<int>(frame.data()) = level;
        library->ProcessEvent(call, frame.data());
        return animation_field<float>({type, out->ContainerPtrToValuePtr<void>(frame.data())}, L"Offensive", L"FloatProperty").value_or(0);
    }

    /// Resolve the opening strike of the highest-weight normal combo and its native contact marker.
    static Attack attack_for(std::uint16_t id) {
        if (!database_supporter_character(id)) return {};
        struct Style { int level{}, set{}, fires{}; };
        auto style = read_stock_row(L"/Script/MadeInAbyss.MIADatabaseFunctionLibrary:GetMIASupporterInfo",
            L"/Script/MadeInAbyss.MIASupporterInfo", id, [](AnimRow info) {
                Style value;
                value.level = animation_field<int>(info, L"ExplorerLevel", L"IntProperty").value_or(0);
                value.fires = animation_field<int>(info, L"Fires", L"IntProperty").value_or(0);
                const auto combos = animation_rows(info, L"ComboInfo", L"/Script/MadeInAbyss.MIASupporterComboAttackInfo", 16);
                float best{};
                for (int i = 0; i < combos.count; ++i) {
                    const auto row = combos.row(i);
                    const auto rate = animation_field<float>(row, L"Rate", L"FloatProperty").value_or(0);
                    const auto key = animation_field<int>(row, L"ID", L"IntProperty").value_or(0);
                    if (rate > best && key > 0) { best = rate; value.set = key; }
                }
                return value;
            });
        if (style.level <= 0 || style.level > 99) return {};
        const auto power = offensive(id, style.level);
        if (!(power > 0 && power <= 10000)) return {};
        UObject* montage{};
        float multiplier = 1.f;
        if (style.set) {
            const auto set = combo_row(L"/Game/MadeInAbyss/Core/Database/DT_SupporterComboSet.DT_SupporterComboSet",
                L"/Script/MadeInAbyss.MIASupporterComboSet", L"SetID", style.set);
            if (!set.type) return {};
            auto* list = scalar(set.type, L"MotionList", L"ArrayProperty", sizeof(FScriptArray), set.type->GetStructureSize());
            auto* inner = list ? static_cast<FArrayProperty*>(list)->GetInner() : nullptr;
            if (!inner || inner->GetClass().GetFName().ToString() != L"ByteProperty" || inner->GetElementSize() != 1) return {};
            const auto* ids = list->ContainerPtrToValuePtr<FScriptArray>(set.data);
            if (ids->Num() < 1 || ids->Num() > 32 || !ids->GetData()) return {};
            const auto motion = combo_row(L"/Game/MadeInAbyss/Core/Database/DT_SupporterComboInfo.DT_SupporterComboInfo",
                L"/Script/MadeInAbyss.MIASupporterComboInfo", L"MotionID", *static_cast<const std::uint8_t*>(ids->GetData()));
            if (!motion.type) return {};
            montage = animation_field<UObject*>(motion, L"Montage", L"ObjectProperty").value_or(nullptr);
            multiplier = animation_field<float>(motion, L"AttackDamage", L"FloatProperty").value_or(0);
        } else if (style.fires > 0) {
            // The ranged supporter has no melee combo table. Its stock shot uses MIAAN_Fire.
            montage = load_typed_asset("/Game/MadeInAbyss/Characters/Seeker/Montages/Bow/AM_Seeker_C_Bow_Aim_Shot.AM_Seeker_C_Bow_Aim_Shot",
                                       L"/Script/Engine.AnimMontage", L"AnimMontage");
        }
        if (!usable(montage) || !(multiplier > 0 && multiplier <= 10)) return {};
        const auto rows = animation_rows({montage->GetClassPrivate(), montage}, L"Notifies", L"/Script/Engine.AnimNotifyEvent", 128);
        for (int index = 0; index < rows.count; ++index) {
            const auto row = rows.row(index);
            auto* notify = animation_field<UObject*>(row, style.set ? L"NotifyStateClass" : L"Notify", L"ObjectProperty").value_or(nullptr);
            if (!usable(notify)) continue;
            const auto kind = notify->GetClassPrivate()->GetPathName();
            if (kind != L"/Script/MadeInAbyss.MIAANS_Seeker_WeaponAttack" &&
                kind != L"/Script/MadeInAbyss.MIAANS_RegAttack" && kind != L"/Script/MadeInAbyss.MIAAN_Fire") continue;
            const auto phase = action_notify_time(row, 0, 10);
            if (!phase) continue;
            const auto sample = sample_montage(montage, *phase, 1);
            if (!sample || !(sample->rate > 0)) continue;
            auto path = action_path(sample->sequence);
            const auto reach = supporter_attack_reach(path);
            if (!reach) continue;
            const auto duration = (sample->clip_end - sample->clip_start) / sample->rate;
            const auto strike = (sample->position - sample->clip_start) / sample->rate;
            if (!(duration > 0 && duration <= 10 && strike >= 0 && strike < duration)) continue;
            ActionAnimation clip{std::move(path), 0, sample->clip_start, sample->rate, sample->clip_start,
                                 sample->clip_end, montage_blend_out(montage), false};
            return {std::move(clip), power * multiplier, reach, static_cast<ULONGLONG>(strike * 1000),
                    static_cast<ULONGLONG>(duration * 1000)};
        }
        return {};
    }

    /// Borrow the first reachable waypoint from UE's navigation path. Never move straight across missing navmesh.
    static Pose waypoint(AActor* player, Pose origin, Pose goal) {
        auto* library = find(L"/Script/NavigationSystem.Default__NavigationSystemV1");
        auto* call = function(L"/Script/NavigationSystem.NavigationSystemV1:FindPathToLocationSynchronously", 6, 64, true);
        if (!usable(library) || !call || call->GetOuterPrivate() != library->GetClassPrivate()) return origin;
        const auto size = call->GetParmsSize();
        using Vector = std::array<float, 3>;
        auto* context = scalar(call, L"WorldContextObject", L"ObjectProperty", sizeof(UObject*), size);
        auto* start = scalar(call, L"PathStart", L"StructProperty", sizeof(Vector), size);
        auto* end = scalar(call, L"PathEnd", L"StructProperty", sizeof(Vector), size);
        auto* out = scalar(call, L"ReturnValue", L"ObjectProperty", sizeof(UObject*), size);
        if (!context || !start || !end || !out) return origin;
        alignas(16) std::array<std::byte, 64> frame{};
        *context->ContainerPtrToValuePtr<UObject*>(frame.data()) = player;
        *start->ContainerPtrToValuePtr<Vector>(frame.data()) = {origin.x, origin.y, origin.z};
        *end->ContainerPtrToValuePtr<Vector>(frame.data()) = {goal.x, goal.y, goal.z};
        library->ProcessEvent(call, frame.data());
        auto* path = *out->ContainerPtrToValuePtr<UObject*>(frame.data());
        if (!usable(path)) return origin;
        const auto points = animation_rows({path->GetClassPrivate(), path}, L"PathPoints", L"/Script/CoreUObject.Vector", 128);
        if (!points.type || points.type->GetStructureSize() != sizeof(Vector)) return origin;
        for (int i = 1; i < points.count; ++i) {
            Vector point{};
            std::memcpy(point.data(), points.row(i).data, sizeof(point));
            const Pose destination{point[0], point[1], point[2]};
            if (finite(destination) && loot_distance_squared(origin, destination) > 10.f * 10.f) return destination;
        }
        return origin;
    }

    /// Select a nearby living ally, then the nearest threat inside their combat area.
    static const EnemyVisual* threat(const EnemyView& roster, MapId map, Pose& ally, const Pose& origin,
                                     const std::vector<RemotePlayer>& allies, std::uint32_t skip, float reach) {
        for (const auto& peer : allies) {
            if (peer.map == map && peer.combat_alive && finite(peer.pose) &&
                loot_distance_squared(origin, peer.pose) < loot_distance_squared(origin, ally)) ally = peer.pose;
        }
        const EnemyVisual* best{};
        float distance = 1600.f * 1600.f;
        if (roster.map != map) return nullptr;
        for (const auto& row : roster.enemies) {
            if (!row.id || row.id == skip || !(row.health.current > 0) || !finite(row.pose) ||
                std::abs(row.pose.z - origin.z) > reach + 80.f ||
                loot_distance_squared(ally, row.pose) > 1200.f * 1200.f) continue;
            const auto range = loot_distance_squared(origin, row.pose);
            if (range < distance) { distance = range; best = &row; }
        }
        return best;
    }

    /// Only move on the current route. Never extrapolate a whole missed frame after a hitch.
    static void step(Guard& guard, float seconds) {
        auto& pose = guard.pose;
        const float x = guard.waypoint.x - pose.x, y = guard.waypoint.y - pose.y, z = guard.waypoint.z - pose.z;
        const auto distance = std::hypot(x, y, z);
        if (!(seconds > 0 && distance > 1.f)) return;
        const float scale = std::min(420.f / distance, 1.f / seconds);
        pose.velocity = {x * scale, y * scale, z * scale};
        pose.x += pose.velocity.x * seconds;
        pose.y += pose.velocity.y * seconds;
        pose.z += pose.velocity.z * seconds;
        pose.yaw = std::atan2(y, x) / DegreesToRadians - 90.f;
    }

    /// Check range and visibility again at the authored frame. The actor on the map owner settles the hit once.
    static bool strike(AActor* player, AActor* body, AActor* enemy, const Pose& center, const Attack& attack) {
        if (!usable(enemy) || !usable(body) || body->GetWorld() != player->GetWorld() ||
            enemy->GetWorld() != player->GetWorld() || !ordinary_enemy_damage_target(enemy) ||
            enemy_flag(enemy, L"bHidden").value_or(true)) return false;
        const std::array<float, 3> from{center.x, center.y, center.z};
        const auto box = actor_box(enemy);
        if (!box || box_distance_squared(*box, from) > attack.reach * attack.reach) return false;
        StockHitPoint hit;
        if (attack.reach <= 275.f) {
            if (!reachable_enemy(player, body, enemy, center, hit)) return false;
            if (hit.bone != FName{} && std::hypot(hit.point[0]-center.x, hit.point[1]-center.y,
                                                  hit.point[2]-center.z) > attack.reach) return false;
        } else if (!stock_visibility(player, from, box->center, std::array{player, enemy, body})) return false;
        // The real living map owner is a valid native damage causer. Never enroll the render actor in Party.
        return apply_stock_point_damage(enemy, player, object_field(player, L"Controller"), center, attack.damage, &hit);
    }

    /// Simulate a bounded opening combo on the active map owner. Keep the original player and slot identity.
    void advance(AActor* player, const EnemyMirror& enemies, const RemotePlayer& party, std::size_t slot,
                 const std::vector<RemotePlayer>& allies, const Attack* attack, Guard& guard,
                 ULONGLONG now, Route& request, GameBridge::Log log, Pose ally) {
        const float elapsed = std::min(static_cast<float>(now - guard.sampled) * 0.001f, 0.1f);
        guard.sampled = now;
        auto& pose = guard.pose;
        pose.velocity = {};
        const auto& offset = party.companions[slot].capsule->offset;
        auto center = aligned(pose, {offset[0],offset[1],offset[2]});
        center.yaw = pose.yaw + 90.f;
        auto* body = display_.swoop_target(party, slot).first;
        if (guard.playing) {
            if (guard.contact && now >= guard.contact) {
                guard.contact = 0;
                if (attack && now < guard.finish && strike(player, body, enemies.live_enemy(player->GetWorld(), guard.target), center, *attack) &&
                    !reported_ && log) {
                    reported_ = true;
                    log("A retained supporter hit a native enemy while guarding a teammate.");
                }
            }
            if (now < guard.finish) return;
            guard.playing.reset();
        }
        auto* target = threat(enemies.roster(), map_, ally, center, allies,
                              now < guard.blocked_until ? guard.blocked : 0, attack ? attack->reach : 0);
        if (!attack) target = nullptr;
        if (target && target->id != guard.target) {
            // Held survivor meshes and scripted actors must not monopolize target selection.
            auto* actor = enemies.live_enemy(player->GetWorld(), target->id);
            if (!usable(actor) || !ordinary_enemy_damage_target(actor)) {
                guard.blocked = target->id;
                guard.blocked_until = now + 1000;
                target = nullptr;
            }
        }
        const auto aim = target ? target->pose : ally;
        Pose goal = aim;
        float stop = target ? attack->reach * 0.78f : 80.f;
        // Distinct slots approach an arc around the combatant instead of converging on the same point.
        const auto angle = static_cast<float>(slot) * 1.5707963f + static_cast<float>(party.peer % 29) * 0.21666f;
        if (!target) {
            goal.x += std::cos(angle) * 155.f;
            goal.y += std::sin(angle) * 155.f;
            goal.z -= 60.f;
        } else if (attack->reach < 300.f && std::ranges::count_if(party.companions, [](const auto& member) {
            return member.instance && member.capsule;
        }) > 1) {
            goal.x += std::cos(angle) * 90.f;
            goal.y += std::sin(angle) * 90.f;
            stop = 55.f;
        }
        const auto range = loot_distance_squared(pose, goal);
        if (guard.target != (target ? target->id : 0)) {
            guard.target = target ? target->id : 0;
            guard.waypoint = pose;
            guard.next_path = 0;
        }
        const bool stationary = loot_distance_squared(pose, guard.waypoint) < 16.f && guard.next_path;
        const bool can_hit = target && loot_distance_squared(pose, aim) < attack->reach * attack->reach;
        if (range > stop * stop && !(stationary && can_hit)) {
            if (now >= guard.next_path && (!request.member || guard.next_path < request.member->next_path))
                request = {&guard, goal};
            step(guard, elapsed);
            return;
        }
        if (!target) return;
        pose.yaw = std::atan2(aim.y-pose.y, aim.x-pose.x) / DegreesToRadians - 90.f;
        if (!usable(body) || now < guard.next_attack) return;
        guard.next_attack = now + 250;
        auto* enemy = enemies.live_enemy(player->GetWorld(), target->id);
        if (!usable(enemy) || !ordinary_enemy_damage_target(enemy) ||
            !stock_visibility(player, {center.x,center.y,center.z}, {aim.x,aim.y,aim.z+40.f},
                              std::array{player, enemy, body})) {
            guard.blocked = target->id;
            guard.blocked_until = now + 1000;
            return;
        }
        auto clip = std::make_shared<ActionAnimation>(attack->clip);
        if (!++guard.action) ++guard.action;
        clip->instance = guard.action;
        guard.playing = std::move(clip);
        guard.contact = now + attack->contact;
        guard.finish = now + attack->duration;
        guard.next_attack = guard.finish + 500;
    }

public:
    void clear() {
        for (std::size_t i = 0; i < borrowed_.size(); ++i)
            if (borrowed_[i].peer) release(borrowed_[i], i);
        next_admission_ = 0;
        display_.clear();
        parties_.clear();
        attacks_.clear();
        next_profile_ = map_ = 0;
        player_ = FWeakObjectPtr{};
        reported_ = false;
    }

    /// Only final death retains a party here. A returning player always owns the stock slot again.
    void update(AActor* player, UWorld* world, MapId map, std::vector<RemotePlayer>& retained,
                const std::vector<RemotePlayer>& allies, ULONGLONG now, bool owns_map, GameBridge::Log log,
                ReplicaBudget& budget, const EnemyMirror& enemies, const PartyCamera& camera) {
        if (player_.Get() != player || map_ != map || retained.empty()) {
            if (map_) clear();
            if (retained.empty()) return;
        }
        if (!map || !usable(world) || !usable(player) || player->GetWorld() != world) { clear(); return; }
        if (!map_) {
            player_ = enemy_identity(player);
            if (player_.Get() != player) return;
            map_ = map;
        }
        std::erase_if(retained, [&](const RemotePlayer& peer) {
            return !peer.peer || !peer.appearance || peer.combat_alive || peer.map != map ||
                std::ranges::any_of(allies, [&](const auto& living){ return living.peer == peer.peer && living.combat_alive; });
        });
        for (std::size_t i = 0; i < borrowed_.size(); ++i) {
            auto& loan = borrowed_[i];
            if (!loan.peer) continue;
            auto* pawn = static_cast<AActor*>(loan.capture.actor.Get());
            const auto* slots = stock_party_slots(static_cast<AActor*>(loan.mode.Get()));
            if (!owns_map || !usable(pawn) || pawn->GetWorld() != world || loan.leader.Get() != player ||
                !slots || static_cast<UObject* const*>(slots->GetData())[i + 1] != pawn ||
                std::ranges::none_of(retained, [&](const auto& party) { return loan.matches(party, loan.remote_slot); })) {
                const auto party = parties_.find(loan.peer);
                if (party != parties_.end() && death_pose(loan.action)) {
                    auto& guard = party->second.members[loan.remote_slot];
                    guard.lost_fallen = true;
                    guard.playing = loan.action;
                }
                release(loan, i);
            }
        }
        if (!owns_map) parties_.clear();
        std::erase_if(parties_, [&](const auto& pair) {
            return std::ranges::none_of(retained, [&](const auto& owner) {
                return owner.peer == pair.first && owner.appearance == pair.second.appearance;
            });
        });
        const auto local = actor_pose(player);
        Route request;
        std::size_t native_count{}, fallback_count{};
        if (owns_map) for (auto& party : retained) {
            auto& saved = parties_[party.peer];
            saved.appearance = party.appearance;
            for (std::size_t i = 0; i < party.companions.size(); ++i) {
                auto& sample = party.companions[i];
                auto& guard = saved.members[i];
                if (!sample.instance || !sample.assets || !sample.capsule || !valid_companion_capsule(*sample.capsule) ||
                    !stock_companion_id(sample.stock_id) || !finite(sample.pose)) {
                    sample = {};
                    guard = {};
                    continue;
                }
                if (guard.instance != sample.instance || guard.id != sample.stock_id) {
                    guard = {sample.instance, 0, 0, sample.stock_id, sample.sequence, sample.pose, sample.pose};
                    guard.sampled = now;
                }
                auto found = std::ranges::find_if(borrowed_, [&](const auto& loan){ return loan.matches(party, i); });
                auto* active = found == borrowed_.end() ? nullptr : &*found;
                if (!active && (guard.lost_fallen || death_pose(sample.action_animation))) {
                    // A lost corpse must not trigger a fresh native spawn or a synthetic attack.
                    if (guard.lost_fallen) sample.action_animation = guard.playing;
                    ++fallback_count;
                    continue;
                }
                if (!active && now >= next_admission_ && now >= guard.next_native) {
                    guard.next_native = now + 1500;
                    active = admit(player, world, party, i, now, budget, log);
                }
                if (active) {
                    ++native_count;
                    publish(*active, sample, now);
                    guard.pose = sample.pose;
                    guard.sequence = sample.sequence;
                    guard.sampled = now;
                    guard.playing.reset();
                    continue;
                }
                ++fallback_count;
                // Occupied local slots remain untouched. Keep the bounded visual fallback available.
                auto profile = attacks_.find(guard.id);
                if ((profile == attacks_.end() || (!profile->second.reach && now >= profile->second.retry_at)) &&
                    now >= next_profile_) {
                    next_profile_ = now + 100;
                    auto result = attack_for(guard.id);
                    result.retry_at = now + 5000; // A streamed table may be unavailable during the first census.
                    profile = attacks_.insert_or_assign(guard.id, std::move(result)).first;
                }
                const auto* attack = profile != attacks_.end() && profile->second.reach ? &profile->second : nullptr;
                if (now - guard.sampled >= 33) {
                    const auto previous = guard.pose;
                    advance(player, enemies, party, i, allies, attack, guard, now, request, log, local);
                    if (!(guard.pose == previous)) ++guard.sequence;
                }
                sample.sequence = guard.sequence;
                sample.pose = guard.pose;
                sample.action_animation = guard.playing;
                sample.effects.reset();
            }
        }
        if (auto* member = request.member) {
            member->waypoint = waypoint(player, member->pose, request.destination);
            member->next_path = now + 400;
        }
        if (native_count && !fallback_count) {
            if (!display_.empty()) display_.clear();
        } else if (native_count) {
            // Only the simulator has native actors. Keep complete samples for forwarding to everyone else.
            auto visuals = retained;
            for (auto& party : visuals) for (const auto& loan : borrowed_)
                if (loan.peer && loan.matches(party, loan.remote_slot)) party.companions[loan.remote_slot] = {};
            display_.show(player, world, map, local, visuals, now, log, true, budget, camera);
        } else display_.show(player, world, map, local, retained, now, log, true, budget, camera);
    }
};
