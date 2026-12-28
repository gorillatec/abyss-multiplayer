// A visitor has no quest sublevel. Reuse the stock wall's own timelines,
// materials and Niagara systems without creating its enemy spawner or QTE.
class VisitorBossField {
    static constexpr auto Class = L"/Game/MadeInAbyss/Core/Event/BP_BossField.BP_BossField_C";
    static constexpr auto Placed = L"/Game/MadeInAbyss/Maps/19/Enemies/M19_Enemies_S4024.M19_Enemies_S4024:PersistentLevel.BossField_S4024";
    static constexpr auto Cage = "/Game/MadeInAbyss/Effects/Map/BossField/Meshes/S_BossField_S4024.S_BossField_S4024";
    FWeakObjectPtr owned_;
    std::uint32_t encounter_{};
    ULONGLONG next_{};

    static bool wall(AActor* actor, const wchar_t* name) {
        auto* fn = actor->GetFunctionByNameInChain(name);
        if (!usable(fn) || fn->GetNumParms() || fn->GetOuterPrivate() != actor->GetClassPrivate()) return false;
        actor->ProcessEvent(fn, nullptr);
        return true;
    }

    static AActor* create(UWorld* world) {
        auto* type = load_stock_class(Class);
        auto* asset = load_typed_asset(Cage, L"/Script/Engine.StaticMesh", L"StaticMesh");
        if (!usable(type) || !usable(asset) || type->GetPathName() != Class) return nullptr;
        auto* field = spawn_actor(world, type, OzenArena, true, nullptr, [asset](AActor* actor) {
            auto* radius = scalar(actor, L"Radius", L"FloatProperty", sizeof(float), actor->GetClassPrivate()->GetPropertiesSize());
            auto* mesh = object_field(actor, L"Mesh");
            auto* effect = object_field(actor, L"Effect");
            if (!radius || !mesh || !effect || mesh->GetOuterPrivate()!=actor || effect->GetOuterPrivate()!=actor) return false;
            *radius->ContainerPtrToValuePtr<float>(actor) = DeepOzen.radius;
            HeldItemAppearance ring, smoke;
            ring.location[2] = -173.0979f;
            smoke.rotation[0] = 5.f;
            return bind_item_static_mesh(mesh, asset) && apply_item_offset(mesh, ring) &&
                   make_movable(effect) && apply_item_offset(effect, smoke);
        });
        if (!usable(field)) return nullptr;
        if (!object_field(field, L"Effect_Mask") || !wall(field, L"BossWallIn")) {
            field->SetActorEnableCollision(false);
            field->K2_DestroyActor();
            return nullptr;
        }
        return field;
    }

public:
    void clear() {
        auto* field = static_cast<AActor*>(owned_.Get());
        owned_ = FWeakObjectPtr{};
        encounter_ = 0;
        next_ = 0;
        if (!usable(field) || !field->HasAnyFlags(RF_Transient)) return;
        field->SetActorEnableCollision(false);
        wall(field, L"BossWallOut");
        if (usable(field)) field->K2_DestroyActor();
    }

    void update(UWorld* world, std::uint32_t id, const Pose& player, ULONGLONG now, GameBridge::Log log) {
        auto* field = static_cast<AActor*>(owned_.Get());
        if (!id && !encounter_) return;
        if (!id || encounter_ != id || (field && field->GetWorld() != world)) {
            clear();
            if (!id) return;
            encounter_ = id;
            field = nullptr;
        }
        if (now < next_) return;
        next_ = now + 150;
        auto* stock = find(Placed);
        if (usable(stock) && stock->GetWorld() == world) { clear(); return; }
        if (!usable(field)) {
            field = create(world);
            if (!field) { next_ = now + 2000; return; }
            owned_ = field;
            if (owned_.Get() != field) { field->K2_DestroyActor(); return; }
            if (log) log("Visitor entered the shared Ozen arena with the stock boss field.");
        }
        // Never trap a spectator who hasn't actually entered the arena.
        const bool inside = in_ozen_arena(player);
        if (field->GetActorEnableCollision() != inside) field->SetActorEnableCollision(inside);
    }
};

// DeepEvent19 normally ends immediately on player zero's death. While
// another human is in this same fight, keep the actual encounter running.
// A companion, an idle visitor at the map gate or a prior visit cannot
// keep a fight alive. All fields below are used only on the game thread.
class OzenParty {
    FWeakObjectPtr pawn_, controller_, resident_, target_;
    std::uint32_t encounter_{};
    bool host_{}, down_{}, locked_{}, can_fall_{}, previous_damageable_{};
    bool owns_protection_{};
    ULONGLONG checked_{}, alone_since_{}, next_target_{};
    bool pending_{}, unavailable_{}, finishing_{};

    // 10136809: seeker damage calls SetHealth virtually and then rechecks
    // actual life. Projectiles can bypass both Kismet damage functions.
    // Use just the verified native player slot while this encounter owns it.
    using SetHealth = void (*)(AActor*, float);
    static inline std::atomic<SetHealth> stock_health_{};
    static inline std::atomic<OzenParty*> active_{};
    static inline thread_local OzenParty* game_party_{};
    void** slot_{};

    static void set_health(AActor* pawn, float value) {
        const auto stock = stock_health_.load();
        auto* party = game_party_;
        if (value <= 0.f && party && active_.load() == party && party->pawn_.Get() == pawn &&
            hold_arena_defeat(value, party->down_ || party->pending_, party->can_fall_, game_time_ms()-party->checked_)) {
            // Defer UI, input and target changes until the normal pawn tick.
            // Never manufacture a second damage event or suppress a kill on a different pawn.
            party->pending_ = !party->down_;
            value = 1.f;
        }
        stock(pawn, value);
    }

    static bool exchange_slot(void** slot, SetHealth expected, SetHealth replacement) {
        DWORD old{};
        if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) return false;
        const auto previous = InterlockedCompareExchangePointer(slot, reinterpret_cast<void*>(replacement),
                                                                reinterpret_cast<void*>(expected));
        DWORD ignored{};
        VirtualProtect(slot, sizeof(void*), old, &ignored);
        return previous == reinterpret_cast<void*>(expected);
    }

    bool arm(AActor* player) {
        const auto* image = reinterpret_cast<const std::byte*>(guest_spawn_native::verified_executor().image);
        if (!image || !menu_ui::is_a(player, PlayerClass) ||
            pawn_.Get() != player || !locally_controlled(controller_.Get())) return false;
        const std::byte* table{};
        std::memcpy(&table, player, sizeof(table));
        constexpr auto PlayerTable = 0x35042b8, HealthSlot = 0x918, HealthSetter = 0xd14970;
        if (table != image + PlayerTable) return false;
        auto** slot = reinterpret_cast<void**>(const_cast<std::byte*>(table + HealthSlot));
        MEMORY_BASIC_INFORMATION page{};
        if (VirtualQuery(slot, &page, sizeof(page)) != sizeof(page) || page.AllocationBase != image ||
            page.State != MEM_COMMIT || page.Type != MEM_IMAGE || page.Protect != PAGE_READONLY ||
            *slot != image + HealthSetter) return false;
        const auto native = reinterpret_cast<SetHealth>(*slot);
        stock_health_.store(native);
        if (!exchange_slot(slot, native, &set_health)) return false;
        slot_ = slot;
        game_party_ = this;
        active_.store(this);
        return true;
    }

    static FBoolProperty* damageable(AActor* pawn) {
        auto* field = scalar(pawn, L"bCanBeDamaged", L"BoolProperty", 1, pawn->GetClassPrivate()->GetPropertiesSize());
        return static_cast<FBoolProperty*>(field);
    }

    // A projectile can go through the seeker's damage path even when the
    // ordinary actor flag is off. The stock seeker checks its own tags.
    void protect(AActor* player) {
        constexpr auto name = L"Flag.Seeker.Invincible";
        if (checkpoint_player_tag(player, name) != false) return;
        const FName tag(name, FNAME_Find);
        if (tag != FName{} && menu_ui::set(player, L"/Script/MadeInAbyss.MIACharacterBase:AddGameplayTag",
                                            L"Tag", L"StructProperty", tag))
            owns_protection_ = checkpoint_player_tag(player, name) == true;
    }

    void release() {
        if (slot_) {
            active_.store(nullptr);
            game_party_ = nullptr;
            exchange_slot(std::exchange(slot_,nullptr), &set_health, stock_health_.load());
        }
        auto* player = static_cast<AActor*>(pawn_.Get());
        auto* pc = controller_.Get();
        if (down_ && usable(player)) {
            if (owns_protection_ && checkpoint_player_tag(player, L"Flag.Seeker.Invincible") == true)
                menu_ui::set(player, L"/Script/MadeInAbyss.MIACharacterBase:RemoveGameplayTag",
                             L"Tag", L"StructProperty", FName(L"Flag.Seeker.Invincible", FNAME_Find));
            if (previous_damageable_)
                if (auto* flag = damageable(player)) flag->SetPropertyValueInContainer(player, true);
            if (locked_ && usable(pc) && object_field(player, L"Controller") == pc &&
                object_field(pc, L"Pawn") == player)
                menu_ui::set(player, L"/Script/Engine.Actor:EnableInput", L"PlayerController", L"ObjectProperty", pc);
        }
        down_ = locked_ = previous_damageable_ = owns_protection_ = false;
        target_ = FWeakObjectPtr{};
        pending_ = false;
        alone_since_ = 0;
    }

    // Use only this controller's TargetActor. PlayerActor is synchronized
    // across unrelated trees and must stay owned by the game.
    void redirect(AActor* boss, const EnemyGuestTargets& guests, std::span<const RemotePlayer> peers,
                  MapId map, ULONGLONG now) {
        if (now < next_target_) return;
        next_target_ = now + 100;
        auto* ai = object_field(boss, L"EnemyController");
        if (!ai || object_field(ai,L"Pawn") != boss || object_field(boss,L"Controller") != ai) return;
        auto* current = PlayerZeroEnemyTargets::blackboard_target(ai).value_or(nullptr);
        AActor* chosen{};
        float best{};
        const auto center = actor_pose(boss);
        for (const auto& peer : peers) {
            if (!fighting_in_arena(peer, map)) continue;
            const auto slot = guests.active_target(peer.peer);
            if (!slot || slot->map != map || slot->appearance != peer.appearance ||
                !usable(slot->pawn) || slot->pawn->GetWorld() != boss->GetWorld() || !PeerHealthHud::living(slot->pawn)) continue;
            const auto d = loot_distance_squared(center, peer.pose);
            if (!chosen || d < best || current == slot->pawn) { chosen = slot->pawn; best = d; }
            if (chosen == current) break;
        }
        target_ = chosen;
        if (chosen && chosen != current && (current == pawn_.Get() || !usable(current) || !PeerHealthHud::living(current)))
            PlayerZeroEnemyTargets::blackboard_target(ai, chosen, true);
    }

    // On a party wipe deliver the actual handled defeat callback once.
    // The stock script restores life, plays 402420 and unloads S4024.
    static bool defeat(UWorld* world, AActor* boss) {
        if (combat_story(boss, world) != &DeepOzen || !PeerHealthHud::living(boss)) return false;
        auto* level = resolve_script_level(world);
        auto* fn = level ? level->GetFunctionByNameInChain(L"DeathEvent") : nullptr;
        if (!usable(fn) || fn->GetNumParms() != 1 || fn->GetParmsSize() > 8) return false;
        auto* result = scalar(fn, L"ReturnValue", L"BoolProperty", 1, fn->GetParmsSize());
        if (!result) return false;
        alignas(8) std::array<std::byte,8> args{};
        level->ProcessEvent(fn, args.data());
        return static_cast<FBoolProperty*>(result)->GetPropertyValueInContainer(args.data());
    }

public:
    bool down() const { return down_; }
    bool redirecting() const { return host_ && down_ && !finishing_; }
    void stop_guard() {
        auto* active = this;
        active_.compare_exchange_strong(active, nullptr);
    }
    void clear() { if (encounter_) { release(); *this = {}; } }

    // Two stock tasks obtain player zero directly instead of using the
    // selected blackboard target. Only redirect those callers, and never
    // replace the actual player used by the story, camera or throw victim.
    AActor* aim(UObject* caller, AActor* original, const EnemyGuestTargets& guests) const {
        if (!redirecting() || !usable(caller) || original != pawn_.Get()) return nullptr;
        auto* boss = static_cast<AActor*>(resident_.Get());
        auto* target = static_cast<AActor*>(target_.Get());
        if (!usable(boss) || !usable(target) || !guests.target_for(target) ||
            !in_ozen_arena(actor_pose(target)) || target->GetWorld() != boss->GetWorld()) return nullptr;
        // The inherited QTE graph also asks for player zero, even before the next tick.
        if (caller == boss) return enemy_has_no_qte(boss) && PeerHealthHud::living(boss) ? target : nullptr;
        if (caller->GetClassPrivate()->GetPathName() ==
               L"/Game/MadeInAbyss/Enemies/1650Ozen/AI/BTTask_OzenTackle.BTTask_OzenTackle_C" &&
            object_field(caller,L"RefMyActor") == boss) return target;
        return nullptr;
    }

    bool skip_catch(UObject* receiver, UFunction* fn, void* frame) const {
        if (!host_ || !down_ || !frame || !fn || receiver != resident_.Get()) return false;
        static const FName begin(L"ReceiveActorBeginOverlap", FNAME_Add);
        if (fn->GetNamePrivate() != begin || fn->GetNumParms() != 1) return false;
        auto* other = scalar(fn, L"OtherActor", L"ObjectProperty", sizeof(UObject*), fn->GetParmsSize());
        return other && *other->ContainerPtrToValuePtr<UObject*>(frame) == pawn_.Get();
    }

    void update(AActor* player, UWorld* world, MapId map, bool host, const EnemyView& view, std::uint32_t bound,
                const EnemyMirror& mirror, const EnemyGuestTargets& guests, std::span<const RemotePlayer> peers,
                bool scripted, ULONGLONG now, GameBridge::Log log) {
        const auto row = std::ranges::find(view.enemies, DeepOzenMesh, &EnemyVisual::mesh);
        const bool active = map && map == view.map && row != view.enemies.end() && row->id &&
                            row->health.current > 0 && (host || bound == row->id);
        auto* boss = active && host ? mirror.live_enemy(world, row->id) : nullptr;
        // live_enemy intentionally excludes hidden QTE actors. Retain only the
        // same encounter's existing down state while the stock outcome is pending.
        if (active && host && host_ && down_ && !boss && encounter_ == row->id && pawn_.Get() == player) {
            auto* held = static_cast<AActor*>(resident_.Get());
            if (story_resident(held, world) == &DeepOzen &&
                (!enemy_has_no_qte(held) || enemy_flag(held, L"bHidden") == true)) boss = held;
        }
        if (!active || !usable(player) || (host && (!usable(boss) || story_resident(boss,world) != &DeepOzen))) {
            if (encounter_) clear();
            return;
        }
        if (encounter_ != row->id || pawn_.Get() != player || host_ != host || (host && resident_.Get() != boss)) {
            clear();
            pawn_ = player;
            controller_ = object_field(player, L"Controller");
            resident_ = boss;
            host_ = host;
            encounter_ = row->id;
        }
        const bool partner = std::ranges::any_of(peers, [map](const auto& p) { return fighting_in_arena(p, map); });
        checked_ = now;
        can_fall_ = partner && !scripted && in_ozen_arena(actor_pose(player));
        if (can_fall_ && !slot_ && !unavailable_ && !arm(player)) {
            unavailable_ = true;
            if (log) log("Could not verify the native arena health guard. Using stock defeat.");
        }
        if (std::exchange(pending_, false) && !down_) enter_down(log);
        if (!down_) return;
        protect(player);
        if (host && (!enemy_has_no_qte(boss) || enemy_flag(boss, L"bHidden") == true || !PeerHealthHud::living(boss))) {
            finishing_ = true;
            target_ = FWeakObjectPtr{};
            return;
        }
        if (finishing_) {
            // A failed prompt restores Ozen and stock player input. The host is still down.
            if (scripted) return;
            finishing_ = false;
            if (locked_ && controller_.Get() && object_field(player, L"Controller") == controller_.Get())
                menu_ui::set(player, L"/Script/Engine.Actor:DisableInput", L"PlayerController", L"ObjectProperty", controller_.Get());
        }
        if (partner) {
            alone_since_ = 0;
            if (host && !scripted) redirect(boss, guests, peers, map, now);
            return;
        }
        if (!host || scripted || !enemy_has_no_qte(boss)) return;
        if (!alone_since_) alone_since_ = now;
        if (now - alone_since_ < 350) return; // Allow the same network batch to settle.
        clear();
        const bool handled = defeat(world, boss);
        if (log) log(handled ? "Last arena fighter fell. Ozen's native defeat scene started." :
                               "Ozen's defeat scene was unavailable. Returned control to the host.");
    }

    void enter_down(GameBridge::Log log) {
        auto* player = static_cast<AActor*>(pawn_.Get());
        auto* pc = controller_.Get();
        if (!usable(player) || !usable(pc) || object_field(player,L"Controller") != pc) return;
        const auto hp = native_float(player, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth");
        // A dodge or immunity can reject the entire stock hit.
        if (!hp || !(*hp > 0.f && *hp <= 1.001f)) return;
        down_ = true;
        protect(player);
        locked_ = menu_ui::set(player, L"/Script/Engine.Actor:DisableInput", L"PlayerController", L"ObjectProperty", pc);
        if (auto* flag = damageable(player)) {
            previous_damageable_ = flag->GetPropertyValueInContainer(player);
            flag->SetPropertyValueInContainer(player, false);
        }
        if (log) log("Fighter down. Keeping Ozen active for the remaining arena players.");
    }
};
