/// A surviving player lends vacant native Party slots to the deceased player's supporters.
/// The original network owner and the local saved HiredSupporter list remain unchanged.
class CompanionGuards {
    friend class LiveSupport;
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

    /// The first three event seats can be reserved before their characters finish spawning.
    static bool seat_matches(UWorld* world, std::size_t seat, std::uint16_t id, std::uint16_t exclude = 0) {
        auto* game = object_field(world, L"OwningGameInstance");
        auto* hired = stock_array_view(game, L"HiredSupporter", L"IntProperty", sizeof(int), MaxSavedCompanions);
        if (!hired || seat >= static_cast<std::size_t>(hired->Num()) ||
            static_cast<const int*>(hired->GetData())[seat] != id) return false;
        const auto* ids = static_cast<const int*>(hired->GetData());
        if (exclude && std::find(ids, ids + hired->Num(), exclude) != ids + hired->Num()) return false;
        auto* events = stock_array_view(game, L"EventValues", L"IntProperty", sizeof(int), 4096);
        if (!events || events->Num() < 5) return false;
        const auto* story = static_cast<const int*>(events->GetData()) + 2;
        if (exclude && std::find(story, story + 3, exclude) != story + 3) return false;
        const int reserved = seat < 3 ? story[seat] : 0;
        return !reserved || reserved == id;
    }

    static bool owns_native_seat(const Borrowed& loan, std::size_t seat) {
        auto* pawn = static_cast<AActor*>(loan.capture.actor.Get());
        auto* mode = static_cast<AActor*>(loan.mode.Get());
        if (!usable(pawn) || !usable(mode) || pawn->GetWorld() != mode->GetWorld() || !CompanionCapture::borrowed(pawn)) return false;
        const auto* seats = stock_party_slots(mode);
        return seats && static_cast<UObject* const*>(seats->GetData())[seat + 1] == pawn;
    }

    static bool duplicate_member(UObject* const* party, std::size_t seat, std::uint16_t id) {
        for (std::size_t i = 0; i < MaxStockCompanions; ++i) {
            auto* actor = party[i + 1];
            if (i != seat && usable(actor) &&
                animation_field<int>({actor->GetClassPrivate(), actor}, L"SupporterID", L"IntProperty") == id) return true;
        }
        return false;
    }

    static bool loan_valid(const Borrowed& loan, std::size_t seat, AActor* player, UWorld* world) {
        auto* pawn = static_cast<AActor*>(loan.capture.actor.Get());
        auto* mode = static_cast<AActor*>(loan.mode.Get());
        const auto* slots = stock_party_slots(mode);
        const auto* party = slots ? static_cast<UObject* const*>(slots->GetData()) : nullptr;
        if (!loan.peer || loan.leader.Get() != player || !usable(pawn) || pawn->GetWorld() != world ||
            !party || party[0] != player || party[seat + 1] != pawn || duplicate_member(party, seat, loan.id) ||
            !seat_matches(world, seat, 0, loan.id) || !CompanionCapture::borrowed(pawn)) return false;
        auto* controller = object_field(pawn, L"Controller");
        return controller && object_field(controller, L"Pawn") == pawn;
    }

    /// Remove only our exact temporary occupant. DeletePartyFromID could remove an unrelated local supporter.
    static void release(Borrowed& loan, std::size_t seat, bool retry = false) {
        const auto actor_key = loan.capture.actor, mode_key = loan.mode, leader_key = loan.leader;
        auto* pawn = static_cast<AActor*>(actor_key.Get());
        auto* mode = static_cast<AActor*>(mode_key.Get());
        if (!retry) loan = {};
        if (!usable(pawn) || !usable(mode) || !CompanionCapture::borrowed(pawn)) { loan = {}; return; }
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
        if (std::find(party, party + slots->Num(), pawn) == party + slots->Num() && usable(pawn)) {
            pawn->K2_DestroyActor(); // Stock unpossession also releases this pawn's AIController.
            loan = {};
        }
    }

    /// ASPreloadActor.Spawn assigns SupporterID and Index before FinishSpawningActor.
    /// Native possession then assigns the AIController, its follow target and the vacant Party entry.
    Borrowed* admit(AActor* player, UWorld* world, const RemotePlayer& party, std::size_t remote_slot,
                    ULONGLONG now, ReplicaBudget& budget, GameBridge::Log log, bool live = false) {
        const auto& sample = party.companions[remote_slot];
        const auto refuse = [&](const char* reason) -> Borrowed* {
            if (live && log) log(reason);
            return nullptr;
        };
        const auto free_seat = [&](std::size_t slot) {
            return live ? seat_matches(world, slot, 0, sample.stock_id) : seat_available(world, slot);
        };
        const auto profile = std::ranges::find(CompanionCapture::Stock, sample.stock_id, &CompanionCapture::Identity::wire);
        if (profile == std::end(CompanionCapture::Stock) || profile->wire == profile->character)
            return refuse("Live supporter rejected an unsupported or story-only identity.");
        auto* mode = stock_party_mode(player, world);
        const auto* slots = stock_party_slots(mode);
        if (!slots || static_cast<UObject* const*>(slots->GetData())[0] != player)
            return refuse("Live supporter could not verify the host Party leader.");
        const auto* entries = static_cast<UObject* const*>(slots->GetData());
        if (duplicate_member(entries, MaxStockCompanions, sample.stock_id))
            return refuse("Live supporter identity already exists in the host Party.");
        std::size_t seat = 0;
        while (seat < MaxStockCompanions && (entries[seat + 1] || borrowed_[seat].peer || !free_seat(seat))) ++seat;
        if (seat == MaxStockCompanions) return refuse("Live supporter found no free, unreserved Party seat.");
        if (!budget.take(ReplicaBudget::character)) return refuse("Live supporter deferred to the character budget.");
        next_admission_ = now + 120;
        if (database_supporter_character(sample.stock_id) != profile->character)
            return refuse("Live supporter database identity mismatch.");
        const std::wstring stem(profile->stem);
        const auto path = L"/Game/MadeInAbyss/Characters/" + stem + L"/AI/BP_" + stem + L"AI.BP_" + stem + L"AI_C";
        auto* type = load_stock_class(path.c_str());
        auto* base = static_cast<UClass*>(find(CompanionCapture::SupporterBase));
        auto* set = function(L"/Script/Engine.Actor:SetOwner", 1, sizeof(UObject*));
        if (!usable(type) || !usable(base) || !type->IsChildOf(base) || (type->GetClassFlags() & CLASS_Abstract) ||
            !set || !scalar(set, L"NewOwner", L"ObjectProperty", sizeof(UObject*), set->GetParmsSize()))
            return refuse("Live supporter class or ownership contract unavailable.");
        const auto mode_key = enemy_identity(mode), leader = enemy_identity(player);
        if (mode_key.Get() != mode || leader.Get() != player) return refuse("Live supporter leader identity expired.");
        const auto& offset = sample.capsule->offset;
        auto point = aligned(sample.pose, {offset[0],offset[1],offset[2]});
        point.yaw = sample.pose.yaw + 90.f;
        auto* pawn = spawn_actor(world, type, point, false, nullptr, [&](AActor* candidate) {
            auto* id = scalar(candidate, L"SupporterID", L"IntProperty", sizeof(int), type->GetPropertiesSize());
            auto* index = scalar(candidate, L"Index", L"IntProperty", sizeof(int), type->GetPropertiesSize());
            const auto* current = stock_party_slots(mode);
            if (!id || !index || !current || static_cast<UObject* const*>(current->GetData())[seat + 1] ||
                !free_seat(seat) || !CompanionCapture::borrowed(candidate, true)) return false;
            *id->ContainerPtrToValuePtr<int>(candidate) = sample.stock_id;
            *index->ContainerPtrToValuePtr<int>(candidate) = static_cast<int>(seat);
            auto* owner = player;
            candidate->ProcessEvent(set, &owner);
            return object_field(candidate, L"Owner") == player;
        });
        if (!usable(pawn)) return refuse("Live supporter transient spawn or seat recheck failed.");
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
            !free_seat(seat)) {
            release(loan, seat, live);
            return refuse("Live supporter failed possession, identity or Party readback.");
        }
        if (log && !live) log("Stock supporter joined the surviving player's party temporarily.");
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

/// Native Party seats are host-local. The guest's slot and instance stay attached to every handshake.
class LiveSupport {
    CompanionGuards native_; // Uses only checked seat admission, native sampling and exact release.
    CompanionDisplay display_;
    std::uint32_t serial_{};
    std::array<ULONGLONG, MaxStockCompanions> retry_{};
    static constexpr ULONGLONG Lease = 1800, Heartbeat = 500;

public:
    struct Binding {
        SupportMessage key;
        FWeakObjectPtr pawn;
        GuestEnemyView parked;
        ULONGLONG expires{}, next{}, heartbeat{}, show_deadline{};
        float hp{};
    };
    std::array<Binding, MaxStockCompanions> links{};
    std::array<FWeakObjectPtr, MaxStockCompanions> suspended{};

    bool active() const {
        return std::ranges::any_of(links, [](const Binding& link) { return link.key.token; }) ||
               std::ranges::any_of(native_.borrowed_, [](const auto& loan) { return loan.peer; });
    }

    void retire(std::size_t seat) {
        auto& link = links[seat];
        suspended[seat] = FWeakObjectPtr{};
        auto& loan = native_.borrowed_[seat];
        if (loan.peer) {
            link.key.phase = SupportPhase::release;
            CompanionGuards::release(loan, seat, true);
            if (loan.peer) {
                // Keep a failed removal inert until its exact weak identity can be released.
                if (!link.parked.count() && CompanionGuards::owns_native_seat(loan, seat))
                    link.parked.hold_supporter(static_cast<AActor*>(loan.capture.actor.Get()));
                return;
            }
        }
        link.parked.clear();
        link = {};
    }

    void clear() {
        for (std::size_t i = 0; i < links.size(); ++i) if (links[i].key.token || native_.borrowed_[i].peer) retire(i);
        if (!display_.empty()) display_.clear();
    }

    /// Preserve the owner's slot while its local actor is paused. Only copy host presentation.
    void present(CompanionRoster& roster) const {
        for (std::size_t i = 0; i < links.size(); ++i) {
            const auto& key = links[i].key;
            auto& row = roster[i];
            if (!suspended[i].Get() || key.phase != SupportPhase::state ||
                row.stock_id != key.id || row.instance != key.instance) continue;
            row.pose = key.pose;
            row.action_animation = key.action;
            row.effects.reset();
        }
    }

    // A restored AI brain alone does not mean the game has shown its supporter.
    // Give the stock reveal one attempt, scoped to the owner's exact map visit.
    static bool show_loan(AActor* pawn, const SupportMessage& key, const EnemyGuestTargets& targets) {
        const auto owner = targets.active_target(key.peer);
        if (!owner || owner->map != key.map || owner->appearance != key.appearance ||
            !usable(owner->pawn) || owner->pawn->GetWorld() != pawn->GetWorld() ||
            enemy_flag(pawn,L"bIsDisabled") != false) return false;
        auto* show = function(L"/Script/MadeInAbyss.MIAAISupporterBase:ShowAndTeleport", 1, 8);
        if (!show || !pawn->IsA(static_cast<UClass*>(show->GetOuterPrivate()))) return false;
        auto* target = scalar(show,L"Target",L"ObjectProperty",sizeof(AActor*),show->GetParmsSize());
        if (!target) return false;
        alignas(8) std::array<std::byte,8> args{};
        *target->ContainerPtrToValuePtr<AActor*>(args.data()) = owner->pawn;
        pawn->ProcessEvent(show,args.data());
        return true;
    }

    template<class Send>
    void update(AActor* player, UWorld* world, MapId map, PeerId local, PeerId host, bool hosting,
                const EnemyGuestTargets& targets,
                const CompanionCapture& capture, std::vector<RemotePlayer>& peers, const std::vector<SupportMessage>& inbox,
                ULONGLONG now, ReplicaBudget& budget, GameBridge::Log log, const PartyCamera& camera, Send send) {
        std::optional<GuestEnemyView::Api> parked_api;
        const auto peer_for = [&](const SupportMessage& key) -> RemotePlayer* {
            const auto it = std::ranges::find(peers, key.peer, &RemotePlayer::peer);
            if (it == peers.end() || !it->combat_alive || it->map != map || key.map != map ||
                it->appearance != key.appearance || key.slot >= MaxStockCompanions || !key.token) return nullptr;
            const auto& row = hosting ? it->companions[key.slot] : capture.roster()[key.slot];
            return row.instance == key.instance && row.stock_id == key.id && row.assets && row.capsule &&
                   (hosting || it->peer == host) ? &*it : nullptr;
        };
        const auto release = [&](std::size_t seat) {
            auto& link = links[seat];
            if (link.key.phase != SupportPhase::release) {
                if (log && now >= link.expires) log("Live supporter binding timed out.");
                link.key.phase = SupportPhase::release;
                send(link.key);
            }
            retry_[seat] = now + Lease;
            retire(seat);
        };
        for (std::size_t i = 0; i < links.size(); ++i) {
            auto& link = links[i];
            auto* pawn = static_cast<AActor*>(link.pawn.Get());
            if (!link.key.token) {
                if (native_.borrowed_[i].peer) retire(i);
                continue;
            }
            if (link.parked.count() && !parked_api) parked_api.emplace();
            if (link.key.phase == SupportPhase::release || now >= link.expires) { release(i); continue; }
            if (!peer_for(link.key) || !usable(pawn) || pawn->GetWorld() != world) {
                if (log) log("Live supporter peer or actor left its visit.");
                release(i);
            } else if (hosting ? !CompanionGuards::loan_valid(native_.borrowed_[i], i, player, world) :
                       capture.party_pawn(static_cast<std::uint8_t>(i + 1), link.key.instance) != pawn ||
                       !CompanionGuards::seat_matches(world, i, link.key.id)) {
                if (log) log("Live supporter lost its original Party seat or reservation.");
                release(i);
            } else if (link.parked.count() && !link.parked.holds_supporter(pawn, *parked_api)) {
                if (log) log("Live supporter lost its actor or AI hold.");
                release(i);
            }
        }
        for (const auto& m : inbox) {
            auto* peer = peer_for(m);
            if (!peer) continue;
            auto it = std::ranges::find_if(links, [&](const auto& entry) {
                const auto& key = entry.key;
                return key.token && key.peer == m.peer && key.appearance == m.appearance && key.slot == m.slot;
            });
            if (hosting && m.phase == SupportPhase::request) {
                if (it != links.end()) continue;
                if (now < native_.next_admission_ && log) log("Live supporter admission is cooling down.");
                auto* loan = now >= native_.next_admission_ ?
                    native_.admit(player, world, *peer, m.slot, now, budget, log, true) : nullptr;
                if (!loan) {
                    auto rejected = m;
                    rejected.phase = SupportPhase::release;
                    send(rejected);
                    continue;
                }
                const auto seat = static_cast<std::size_t>(loan - native_.borrowed_.data());
                auto& link = links[seat];
                link.key = m;
                link.pawn = loan->capture.actor;
                link.expires = now + Lease;
                if (!link.parked.hold_supporter(static_cast<AActor*>(link.pawn.Get()), log)) { release(seat); continue; }
                link.key.phase = SupportPhase::offer;
                if (log) log("Host reserved a parked native supporter and offered the binding.");
                send(link.key);
                continue;
            }
            if (it == links.end() || it->key.token != m.token || it->key.id != m.id || it->key.instance != m.instance ||
                it->key.phase == SupportPhase::release) continue;
            const auto seat = static_cast<std::size_t>(it - links.begin());
            if (m.phase == SupportPhase::release) {
                it->key.phase = SupportPhase::release;
                release(seat);
            } else if (hosting && m.phase == SupportPhase::ack) {
                if (it->key.phase == SupportPhase::offer) {
                    if (!it->parked.resume_supporter(static_cast<AActor*>(it->pawn.Get()))) {
                        if (log) log("Host supporter activation readback failed.");
                        release(seat);
                        continue;
                    }
                    it->key.phase = SupportPhase::state;
                    if (log) log("Host activated one acknowledged native guest supporter.");
                }
                it->expires = now + Lease;
            } else if (!hosting && m.phase == SupportPhase::offer && it->key.phase == SupportPhase::request) {
                it->key = m;
                if (log && capture.roster()[seat].action_animation) log("Guest is waiting for the current supporter montage.");
            } else if (!hosting && m.phase == SupportPhase::state && suspended[seat].Get()) {
                if (log && it->key.phase == SupportPhase::ack) log("Guest received the first live supporter state.");
                it->key = m;
                it->hp = m.hp;
                it->expires = now + Lease;
            }
        }
        if (hosting) {
            for (std::size_t i = 0; i < links.size(); ++i) {
                auto& link = links[i];
                if (link.key.phase != SupportPhase::state) continue;
                auto* peer = peer_for(link.key);
                auto* pawn = static_cast<AActor*>(link.pawn.Get());
                if (!peer || !usable(pawn)) { release(i); continue; }
                auto& row = peer->companions[link.key.slot];
                if (now >= link.next) {
                    const auto hp = native_float(pawn, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth");
                    if (!hp || !(*hp >= 0)) { release(i); continue; }
                    if (*hp > 0 && (enemy_flag(pawn,L"bHidden") != false || !pawn->GetActorEnableCollision())) {
                        if (!link.show_deadline) {
                            if (!CompanionGuards::owns_native_seat(native_.borrowed_[i],i) ||
                                !show_loan(pawn, link.key, targets)) { release(i); continue; }
                            link.show_deadline = now + Heartbeat;
                        } else if (now >= link.show_deadline) {
                            if (log) log("Stock supporter stayed hidden after recall. Returning its original seat.");
                            release(i);
                        }
                        continue; // Recheck ownership, collision and life before advertising the pawn.
                    }
                    CompanionGuards::publish(native_.borrowed_[i], row, now);
                    if (now >= link.heartbeat || !(link.key.pose == row.pose) || link.key.action != row.action_animation ||
                        link.hp != *hp) {
                        link.key.pose = row.pose;
                        link.key.action = row.action_animation;
                        link.hp = link.key.hp = *hp;
                        link.heartbeat = now + Heartbeat;
                        send(link.key);
                    }
                    link.next = now + 67;
                }
                row = {}; // Only this display snapshot loses the inert double.
            }
            return;
        }
        const auto source = std::ranges::find(peers, host, &RemotePlayer::peer);
        if (source == peers.end() || !source->combat_alive) { clear(); return; }
        RemotePlayer visible{};
        visible.peer = local;
        visible.map = map;
        visible.appearance = source->appearance;
        bool has_body{};
        for (std::size_t i = 0; i < links.size(); ++i) {
            auto& link = links[i];
            const auto& row = capture.roster()[i];
            if (!link.key.token && now >= retry_[i] && row.stock_id && row.instance && row.capsule && row.assets &&
                CompanionGuards::seat_matches(world, i, row.stock_id)) {
                auto* pawn = capture.party_pawn(static_cast<std::uint8_t>(i + 1), row.instance);
                if (!usable(pawn) || pawn->GetWorld() != world) continue;
                if (!++serial_) ++serial_;
                link.key.peer = host;
                link.key.appearance = source->appearance;
                link.key.map = map;
                link.key.instance = row.instance;
                link.key.id = row.stock_id;
                link.key.slot = static_cast<std::uint8_t>(i);
                link.key.token = serial_;
                link.pawn = pawn;
                link.expires = now + Lease;
                if (log) log("Guest requested a live supporter binding.");
                send(link.key);
            }
            // A busy supporter keeps its current montage. The original handshake deadline still applies.
            if (link.key.phase == SupportPhase::offer && !row.action_animation) {
                auto* pawn = static_cast<AActor*>(link.pawn.Get());
                if (!parked_api) parked_api.emplace();
                // The last recorded segment can finish before the montage and its notify states finish blending.
                auto* anim = animation_object(object_field(pawn, L"Mesh"), L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance");
                if (parked_api->montage(anim) == true) continue;
                if (!link.parked.hold_supporter(pawn, now >= link.next ? log : nullptr)) {
                    link.next = link.expires; // Retry every frame, report only once per offer.
                    continue;
                }
                suspended[i] = link.pawn;
                link.key.phase = SupportPhase::ack;
                link.expires = now + Lease;
                link.next = now + Heartbeat;
                if (log) log("Guest paused the original supporter and acknowledged its host binding.");
                send(link.key);
            }
            if (!suspended[i].Get()) continue;
            if (now >= link.next && link.key.phase == SupportPhase::state) {
                auto ack = link.key;
                ack.phase = SupportPhase::ack;
                send(ack);
                link.next = now + Heartbeat;
            }
            visible.companions[i] = row;
            has_body = true;
        }
        if (has_body) {
            present(visible.companions);
            display_.show(player, world, map, actor_pose(player), std::span(&visible, 1), now, log, true, budget, camera);
        } else if (!display_.empty()) display_.clear();
    }
};
