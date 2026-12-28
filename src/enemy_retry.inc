    MapId retry_map_{}; ///< The retry checkpoint belongs to one map and its current ownership assignment.
    std::vector<EnemyRetryRecord> survivors_; ///< Unmatched animals, bounded by the published roster.
    bool retry_held_{}; ///< Set at owner death until a replacement pawn starts its first census.
    bool imported_retry_{}; ///< An authenticated handoff has no original native pawns on this computer.
    EnemyView pending_retry_; ///< Unbound survivors selected at the last census, ready for display between ticks.
    ULONGLONG retry_report_at_{}, next_retry_spawn_{}; ///< End of the display grace and next native queue check.
    std::size_t retry_cursor_{}; ///< Rotate queued stock spawn attempts among missing residents.

public:
    /// Stages the prior generation's survivors for a local stock census without loading remote asset paths.
    void import_retry(const EnemyView& seed) {
        retry_map_ = seed.map;
        retry_held_ = imported_retry_ = true;
        for (const auto& row : seed.enemies) {
            const auto* anchor = row.spawn_anchor.get();
            if (!anchor || !row.id || !(row.health.current > 0.0f) || survivors_.size() >= MaxSharedEnemies ||
                !anchor->placement.starts_with("/Game/MadeInAbyss/Maps/") ||
                !anchor->enemy_class.starts_with("/Game/MadeInAbyss/Enemies/") ||
                !stock_enemy_mesh(row.mesh) || !finite(anchor->actor_pose) || !finite(anchor->mesh_pose) ||
                loot_distance_squared(anchor->actor_pose, anchor->mesh_pose) > 1000.0f * 1000.0f ||
                std::ranges::any_of(survivors_, [&](const auto& saved) { return saved.enemy.id == row.id; })) continue;
            const auto position = enemy_retry_origin(anchor->actor_pose, anchor->mesh_pose, row.pose);
            if (!finite(position)) continue;
            auto paused = row;
            paused.carry = {};
            paused.carry_visit = 0;
            if (paused.animation && !paused.animation->looping) paused.animation.reset();
            paused.pose.velocity = {};
            survivors_.push_back({std::move(paused), position,
                std::wstring(anchor->placement.begin(), anchor->placement.end()),
                std::wstring(anchor->enemy_class.begin(), anchor->enemy_class.end()), false, true});
            next_id_ = std::max(next_id_, row.id);
        }
    }

    /// Local retry visuals last only through the initial stock spawn grace.
    bool show_pending_retry(UWorld* world, MapId map, ULONGLONG now, GameBridge::Log log, ReplicaBudget& budget) {
        if (pending_retry_.map != map || pending_retry_.enemies.empty()) return false;
        show(world, map, pending_retry_, nullptr, now, true, log, budget, 0, true);
        return true;
    }

    /// Save real, living residents before the engine tears down a dead owner's world.
    void hold_retry(UWorld* world, MapId map) {
        if (retry_held_ || !map || captured_.map != map) return;
        if (retry_map_ != map) survivors_.clear();
        retry_map_ = map;
        retry_held_ = true;
        const auto now = game_time_ms();
        for (auto row : captured_.enemies) {
            if (survivors_.size() >= MaxSharedEnemies) break;
            if (!(row.health.current > 0) || std::ranges::any_of(survivors_, [&](const auto& saved) {
                return saved.enemy.id == row.id;
            })) continue;
            const auto source = std::ranges::find(sources_, row.id, &Source::id);
            if (source == sources_.end() || !source->last_living_at || source->death_until) continue;
            auto position = source->last_origin;
            auto placement = source->last_placement;
            auto* actor = static_cast<AActor*>(source->live.Get());
            if (usable(actor)) {
                if (!usable(world) || actor->GetWorld() != world) continue;
                auto* spawner = authoritative_spawn_source(actor, world);
                const auto hp = native_float(actor, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth");
                if (!spawner || !hp || *hp <= 0 || enemy_leaving_play(actor)) continue;
                position = actor_pose(actor);
                placement = rope_raids.placement(spawner);
                row.health.current = std::min(*hp, row.health.maximum);
            } else if (now - source->last_living_at > 1000) continue; // Cleanup can precede the local death callback.
            if (!row.spawn_anchor || placement.empty() || source->last_class.empty() || !finite(position)) continue;
            row.pose.velocity = {};
            row.carry = {};
            row.carry_visit = 0;
            if (row.animation && !row.animation->looping) row.animation.reset();
            if (row.presentation && row.presentation->gauge_id) {
                auto paused = std::make_shared<EnemyPresentation>(*row.presentation);
                paused->gauge_id = paused->gauge_z = 0;
                paused->gauge_site = 0;
                row.presentation = std::move(paused);
            }
            survivors_.push_back({std::move(row), position, std::move(placement), source->last_class});
        }
    }

private:
    GuestEnemyView parked_flights_;
    bool transferred_flights_{};
    bool awaiting_flight_census_{};
    std::array<std::uint32_t, 3> flight_claims_{}; // Only checked, unique survivors get a longer display grace.

    // Reserve only. A temporary site can spawn synchronously inside FinishSpawning.
    void reserve_flights(UWorld* world) {
        if (!usable(world)) return;
        const auto path = world->GetPathName();
        if (!path.starts_with(MapDirectory)) return;
        const auto level = travel_level(std::wstring_view(path).substr(0, path.find(L'.')));
        std::array<unsigned,3> claims{};
        for (const auto& row : survivors_) {
            if (const auto* flight = madokajack_route(row, level)) ++claims[flight->group];
        }
        for (const auto& row : survivors_) {
            const auto* flight = madokajack_route(row, level);
            if (!flight || claims[flight->group] != 1 || row.original_present) continue;
            const auto key = guest_spawn_native::placement_key(row.placement);
            const auto box = std::ranges::find(enemy_labels::BoxSites, key, &enemy_labels::BoxSite::key);
            if (box == std::end(enemy_labels::BoxSites) || box->level != level ||
                loot_distance_squared(row.actor_pose, flight->origin) > 10000.f * 10000.f) continue;
            auto& slot = flight_sites[flight->group];
            slot.flight_route = flight;
            slot.route_key = key;
            flight_claims_[flight->group] = row.enemy.id;
            transferred_flights_ = awaiting_flight_census_ = true;
        }
    }

    // Run after a complete census. Only an unclaimed, originally verified route may start.
    void resume_flights(UWorld* world) {
        for (auto& slot : flight_sites) {
            if (!slot.pending_flight()) continue;
            const auto box = std::ranges::find(enemy_labels::BoxSites, slot.route_key, &enemy_labels::BoxSite::key);
            if (box == std::end(enemy_labels::BoxSites)) continue;
            const auto id = flight_claims_[slot.flight_route->group];
            const auto row = std::ranges::find_if(survivors_, [id](const auto& saved) { return saved.enemy.id == id; });
            if (row != survivors_.end()) slot.resume_flight(world, *row, *box);
        }
    }

    bool other_flight(AActor* actor, UWorld* world, bool& blocked) {
        static const FName bird(L"BP_1120Madokajaku_C", FNAME_Add);
        if (actor->GetClassPrivate()->GetNamePrivate() != bird) return false;
        auto* site = ordinary_enemy_spawner(actor, world);
        if (!site || !site->HasAnyFlags(RF_WasLoaded) || !specialized_resident(site,actor,world) ||
            !spawner_tracks_enemy(site,actor)) return false;
        const auto key = guest_spawn_native::placement_key(site->GetPathName());
        if (std::ranges::any_of(flight_sites, [key](const auto& flight) { return flight.route_key == key; }) ||
            std::ranges::find(enemy_labels::BoxSites, key, &enemy_labels::BoxSite::key) == std::end(enemy_labels::BoxSites))
            return false;
        // Do not publish a different roll at full health. If stock still owns
        // an active bite, defer temporary flights until this bird is really parked.
        if (native_float(actor, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth").value_or(1.f) > 0.f &&
            !parked_flights_.park_flight(actor)) blocked = true;
        return true;
    }

    /// Reserve surviving UE weak identities before matching any replacement of the same species.
    void prepare_retry(UWorld* world, MapId map, ULONGLONG now) {
        if (!retry_map_) return;
        if (retry_map_ != map) {
            survivors_.clear();
            retry_held_ = false;
            retry_map_ = 0;
            imported_retry_ = false;
        }
        if (retry_held_) {
            if (std::ranges::any_of(survivors_, [](const auto& row) { return row.enemy.mesh == MadokajackMesh; }))
                reserve_flights(world);
            retry_held_ = false;
            retry_report_at_ = now + 5000;
            next_retry_spawn_ = imported_retry_ ? now : now + 1000;
        }
        for (auto it = survivors_.begin(); it != survivors_.end();) {
            auto& saved = *it;
            const auto source = std::ranges::find(sources_, saved.enemy.id, &Source::id);
            auto* original = source == sources_.end() ? nullptr : static_cast<AActor*>(source->live.Get());
            saved.original_present = usable(original) && original->GetWorld() == world;
            if (saved.original_present) {
                const auto hp = native_float(original, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth");
                if (hp && *hp <= 0) {
                    // Detach can zero a live resident. Only a tracked zero or a completed
                    // death may retire the previous generation's living record.
                    auto* site = source->last_spawner.Get();
                    if (enemy_flag(original, L"bEndOfDeath") == true ||
                        (usable(site) && spawner_tracks_enemy(site, original))) {
                        it = survivors_.erase(it);
                        continue;
                    }
                    source->live = FWeakObjectPtr{};
                    saved.original_present = false;
                }
            }
            ++it;
        }
    }

    // TrySpawnNext writes queued HP before BeginPlay can reset it. The spawner
    // appends the resident only after FinishSpawning and controller setup.
    static bool restore_retry_actor(AActor* actor, AActor* spawner, UWorld* world, const EnemyRetryRecord& saved,
                                    const FWeakObjectPtr& weak, PlayerHealth& health, bool move) {
        auto* controller = object_field(actor, L"EnemyController");
        const auto ready = [&] {
            return weak.Get() == actor && usable(actor) && actor->GetWorld() == world &&
                usable(controller) && object_field(actor, L"Controller") == controller &&
                object_field(actor, L"EnemyController") == controller && enemy_target_context(actor, controller) &&
                animation_field<std::int32_t>({actor->GetClassPrivate(), actor}, L"bAbilitiesInitialized", L"IntProperty") == 1 &&
                authoritative_spawn_source(actor, world) == spawner && spawner_tracks_enemy(spawner, actor) &&
                enemy_has_no_qte(actor) && !enemy_leaving_play(actor) && PeerHealthHud::living(actor) &&
                checked_native_bool(actor, L"/Script/Engine.Actor:IsActorBeingDestroyed") == false;
        };
        if (!ready()) return false;
        const auto before = actor_pose(actor);
        if (move && (loot_distance_squared(before, saved.actor_pose) > 1.0f ||
            std::abs(std::remainder(before.yaw - saved.actor_pose.yaw, 360.0f)) > 0.1f)) {
            if (!set_pose(actor, saved.actor_pose) || !ready()) return false;
        }
        // Movement can dispatch overlaps. Never revive a victim or undo fresh damage.
        const auto hp = native_float(actor, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth");
        if (!hp || *hp <= 0.f) return false;
        const float target = std::min({saved.enemy.health.current, health.maximum, *hp});
        if (std::abs(*hp - target) > 0.01f) {
            auto* call = function(L"/Script/MadeInAbyss.MIACharacterBase:SetHealth", 1, sizeof(float));
            auto* value = call ? scalar(call, L"NewHealth", L"FloatProperty", sizeof(float), call->GetParmsSize()) : nullptr;
            if (!value || !actor->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return false;
            float frame{};
            *value->ContainerPtrToValuePtr<float>(&frame) = target;
            actor->ProcessEvent(call, &frame);
            if (!ready() || std::abs(native_float(actor, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth").value_or(-1) - target) > 0.01f)
                return false;
        }
        health.current = target;
        return true;
    }

    /// MIASpawnReinforce rolls a rare Man-toyer in place of an ordinary one.
    /// Keep the actual pawn and its stock class. Reserve exact matches before using a reroll.
    std::optional<std::size_t> man_toyer_reroll(AActor* actor, AActor* spawner, UWorld* world,
            std::wstring_view placement, std::wstring_view type, std::string_view mesh, const Pose& position) const {
        constexpr std::wstring_view normal = L"/Game/MadeInAbyss/Enemies/1180Fuchiitachi/AI/BP_1180Fuchiitachi.BP_1180Fuchiitachi_C";
        constexpr std::wstring_view rare = L"/Game/MadeInAbyss/Enemies/1250Fuchiitachi/AI/BP_1250Fuchiitachi.BP_1250Fuchiitachi_C";
        constexpr std::string_view body = "/Game/MadeInAbyss/Enemies/1180Fuchiitachi/Meshes/SK_1180_Body.SK_1180_Body";
        constexpr std::string_view alternate = "/Game/MadeInAbyss/Enemies/1250Fuchiitachi/Meshes/SK_1250_body.SK_1250_Body";
        if ((type != normal && type != rare) || !same_stock_name(mesh, type == normal ? body : alternate)) return {};
        const auto requested = type == normal ? rare : normal;
        const auto prior_mesh = type == normal ? alternate : body;
        const auto match = nearest_retry_enemy(survivors_, placement, requested, position, prior_mesh);
        if (!match || !ordinary_spawner(spawner, world) || !spawner_tracks_enemy(spawner, actor) ||
            !actor->GetActorEnableCollision() || !ordinary_enemy_damage_target(actor) || !enemy_has_no_qte(actor)) return {};
        auto* owner = spawner->GetClassPrivate();
        if (owner->GetSuperClass() != find(L"/Script/MadeInAbyss.MIASpawnReinforce")) return {};
        auto* choice = scalar(spawner, L"RareEnemy", L"ClassProperty", sizeof(UClass*), owner->GetPropertiesSize());
        auto* selected = choice ? *choice->ContainerPtrToValuePtr<UClass*>(spawner) : nullptr;
        // The live reinforcement table can include the registered rare class after its ordinary slot.
        const auto* slots = stock_array_view(spawner, L"SpawnEnemies", L"ClassProperty", sizeof(UClass*));
        if (!slots || slots->Num() < 1 || slots->Num() > 2) return {};
        auto* const* entries = static_cast<UClass* const*>(slots->GetData());
        if (!usable(entries[0]) || entries[0]->GetPathName() != normal ||
            (slots->Num() == 2 && entries[1] != selected)) return {};
        const auto* members = stock_spawned_enemies(spawner);
        if (!usable(selected) || selected->GetPathName() != rare || !members ||
            animation_field<std::int32_t>({owner, spawner}, L"StartInhabitNum", L"IntProperty") != members->Num()) return {};
        auto remaining = std::ranges::count_if(survivors_, [&](const auto& row) {
            return !row.original_present && row.placement == placement && row.enemy_class == requested &&
                   row.enemy.mesh == prior_mesh && row.enemy.health.current > 0;
        });
        auto* const* actors = static_cast<AActor* const*>(members->GetData());
        for (int i = 0; i < members->Num(); ++i) {
            auto* resident = actors[i];
            if (!usable(resident)) return {};
            if (!live_enemy_id(resident) && resident->GetClassPrivate()->GetPathName() == requested) --remaining;
        }
        return remaining > 0 ? match : std::nullopt;
    }

    /// Binds at most one saved identity. A surviving native actor retains its current AI, pose and HP.
    bool rebind_retry(AActor* player, AActor* actor, AActor* spawner, UWorld* world, const Pose& position,
                      std::string_view mesh, PlayerHealth& health, bool& rebound, GameBridge::Log log) {
        if (survivors_.empty()) return true;
        const auto known = live_enemy_id(actor);
        if (known) {
            const auto existing = std::ranges::find_if(survivors_, [known](const auto& row) { return row.enemy.id == known; });
            if (existing != survivors_.end()) {
                survivors_.erase(existing);
                rebound = true;
            }
            return true;
        }
        if (!spawner) return true;
        const auto type = actor->GetClassPrivate()->GetPathName();
        const auto placement = rope_raids.placement(spawner);
        const auto [rider, slot] = rope_raids.slot(spawner);
        auto index = nearest_retry_enemy(survivors_, placement, type, position,
            imported_retry_ ? mesh : std::string_view{}, imported_retry_ ? capture_moth_variant(actor, mesh) : MothVariant{},
            rider, slot);
        if (!index && imported_retry_) index = man_toyer_reroll(actor, spawner, world, placement, type, mesh, position);
        bool move = !rider; // The managed raid site already checked the saved pose or selected a clear replacement.
        const enemy_labels::RadialSite* transferred_site{};
        if (!index && imported_retry_) {
            const auto sibling = resident_lottery_retry(survivors_, placement, type, mesh);
            const AnimRow config{spawner->GetClassPrivate(), spawner};
            if (sibling && actor->GetActorEnableCollision() && ordinary_enemy_damage_target(actor) &&
                enemy_has_no_qte(actor) && spawner_tracks_enemy(spawner, actor) &&
                authored_enemy_id(actor)==sibling->rule->species &&
                enemy_flag(spawner,L"bInvokeEvent")==true && enemy_flag(spawner,L"bCheckStopRandomSpawn")==sibling->rule->check_stop &&
                animation_field<std::int32_t>(config,L"RandomGroup",L"IntProperty")==sibling->rule->group &&
                animation_field<std::int32_t>(config,L"RandomIndex",L"IntProperty")==sibling->index) {
                unsigned living{};
                const bool scanned = for_each_enemy(player, world, [&](AActor* other) {
                    if (other->GetClassPrivate()!=actor->GetClassPrivate()) return;
                    auto* owner=object_field(other,L"OwnerSpawner");
                    if (owner && resident_group(owner->GetPathName())==sibling->rule &&
                        native_float(other,L"/Script/MadeInAbyss.MIACharacterBase:GetHealth").value_or(1.f)>0) ++living;
                });
                if (scanned && living == 1) {
                    const auto& original=survivors_[sibling->survivor];
                    const auto key=guest_spawn_native::placement_key(original.placement);
                    const auto site=std::ranges::find(enemy_labels::RandomSites,key,&enemy_labels::RadialSite::key);
                    if (site!=std::end(enemy_labels::RandomSites) && site->id==sibling->rule->species &&
                        site->contains(original.actor_pose) && original.enemy.health.maximum==health.maximum) {
                        transferred_site=site;
                        index=sibling->survivor;
                    }
                }
            }
        }
        if (!index && mesh == StockCorpseWeeperMesh && forest_corpse_weeper_spawner(spawner, world) &&
            forest_lottery_retry(survivors_, placement, type, 1)) {
            std::size_t living{}; // An eligible original at either source always takes priority over a reroll.
            const bool enumerated = for_each_enemy(player, world, [&](AActor* other) {
                if (living > 1 || other->GetClassPrivate() != actor->GetClassPrivate()) return;
                if (!forest_corpse_weeper_spawner(ordinary_enemy_spawner(other, world), world)) return;
                const auto hp = native_float(other, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth");
                if (!hp || *hp > 0.0f) ++living; // An unreadable native row cannot establish uniqueness.
            });
            if (enumerated) index = forest_lottery_retry(survivors_, placement, type, living);
            if (index) {
                const auto& saved = survivors_[*index];
                const StockSpawnTerritory territory;
                move = territory.contains(spawner, saved.actor_pose);
                if (!move && imported_retry_) {
                    auto* prior = find(saved.placement.c_str()); // Resolve only a loaded, exact stock lottery placement.
                    move = usable(prior) && forest_corpse_weeper_spawner(prior, world) &&
                           territory.contains(static_cast<AActor*>(prior), saved.actor_pose);
                }
            }
        }
        if (!index) return true;
        const auto& saved = survivors_[*index];
        const auto status = resident_status(actor, spawner);
        if (!status) return false;
        if (!retry_status_matches(saved, status, type)) {
            // BeginPlay already cached a different row. Keep the native resident
            // as a fresh encounter instead of assigning the old ID, pose or HP.
            if (log) log("Enemy restore skipped a different stock monster row.");
            survivors_.erase(survivors_.begin() + static_cast<std::ptrdiff_t>(*index));
            return true;
        }
        const auto weak = enemy_identity(actor);
        auto* controller=object_field(actor,L"EnemyController");
        std::array<float,3> old_center{};
        if (transferred_site && (!controller || object_field(actor,L"Controller")!=controller ||
            !components(controller,L"/Script/MadeInAbyss.MIAEnemyAIController:GetTerritoryLocation",old_center)))
            return false;
        if (!restore_retry_actor(actor, spawner, world, saved, weak, health, move)) return false;
        if (transferred_site) {
            // A different roll can put the replacement across a chasm.
            // Use the original authored territory, never a peer-supplied AI goal.
            constexpr auto setter=L"/Script/MadeInAbyss.MIAEnemyAIController:SetTerritoryLocation";
            std::array<float,3> live{};
            if (object_field(actor,L"Controller")!=controller ||
                !menu_ui::set(controller,setter,L"Location",L"StructProperty",transferred_site->origin) ||
                !components(controller,L"/Script/MadeInAbyss.MIAEnemyAIController:GetTerritoryLocation",live) ||
                live!=transferred_site->origin) {
                if (weak.Get()==actor && object_field(actor,L"Controller")==controller) {
                    menu_ui::set(controller,setter,L"Location",L"StructProperty",old_center);
                    set_pose(actor,position);
                }
                return false;
            }
        }
        sources_.push_back({EffectIdentity(actor), weak, saved.enemy.id, {}});
        if (transferred_site) {
            auto& source=sources_.back();
            source.transferred_site=transferred_site;
            source.spawn_anchor=saved.enemy.spawn_anchor;
            source.last_spawner=spawner;
            source.last_placement=saved.placement;
            source.last_class=saved.enemy_class;
            if (log) log("Restored the surviving encounter across different stock spawn choices.");
        }
        survivors_.erase(survivors_.begin() + static_cast<std::ptrdiff_t>(*index));
        rebound = true;
        return true;
    }

    /// Report slow stock placements once while continuing to wait for their native actors.
    void report_pending_retry(ULONGLONG now, GameBridge::Log log) {
        if (!imported_retry_ || !retry_report_at_ || now < retry_report_at_) return;
        retry_report_at_ = 0;
        if (!log) return;
        for (const auto& row : survivors_) {
            if (!row.enemy.spawn_anchor) continue;
            log(("Map handoff is retaining enemy " + std::to_string(row.enemy.id) + " while waiting for " +
                 row.enemy.spawn_anchor->placement + ".").c_str());
        }
    }

    /// Follow the locally winning site or replace one previously live bird suppressed by DeepEvent10.
    bool resume_forest(UWorld* world, UObject* source, const EnemyRetryRecord& saved, const wchar_t* other) {
        if (!forest_lottery_retry(survivors_, other, saved.enemy_class, 1)) return false;
        auto* sibling = find(other);
        const auto state = [&](UObject* placement) {
            if (!usable(placement)) return ForestSite::absent;
            if (!forest_corpse_weeper_spawner(placement, world) ||
                !retry_status_matches(saved, spawn_status(placement), saved.enemy_class)) return ForestSite::occupied;
            const auto* residents = stock_spawned_enemies(placement);
            if (!residents || residents->Num()) return ForestSite::occupied;
            return requested_guest_spawn_status(static_cast<AActor*>(placement), true) == RequestedSpawnStatus::queued ?
                ForestSite::queued : ForestSite::waiting;
        };
        auto* script = !usable(source) && !usable(sibling) ? resolve_script_level(world) : nullptr;
        const bool stopped = script && enemy_flag(script, L"bStopRandomSpawn") == true &&
                             enemy_flag(script, L"bIsPlayEvent") == false;
        switch (forest_restore(state(source), state(sibling), stopped)) {
        case ForestRestore::source: return activate_guest_spawn(static_cast<AActor*>(source), false, saved.enemy_class);
        case ForestRestore::sibling: return activate_guest_spawn(static_cast<AActor*>(sibling), false, saved.enemy_class);
        case ForestRestore::temporary: return forest_handoff.resume(world, script, saved);
        default: return false;
        }
    }


    /// Consume at most one stock queue per census. Back off when no placement can supply a resident.
    void retry_stock_spawn(UWorld* world, ULONGLONG now, const Pose& origin, const std::vector<RemotePlayer>& peers) {
        if (survivors_.empty() || now < next_retry_spawn_) return;
        next_retry_spawn_ = now + 1000;
        for (std::size_t n = 0; n < survivors_.size(); ++n) {
            const auto& saved = survivors_[retry_cursor_++ % survivors_.size()];
            if (saved.enemy.spawn_anchor && saved.enemy.spawn_anchor->raid_rider) continue; // Owned by its rider's slot.
            if (saved.original_present) continue;
            auto* source = find(saved.placement.c_str());
            if (imported_retry_) {
                if (const auto* sibling = forest_lottery_peer(saved.placement, saved.enemy_class)) {
                    if (!resume_forest(world, source, saved, sibling)) continue;
                    next_retry_spawn_ = now;
                    break;
                }
            }
            if (!usable(source) || source->GetPathName() != saved.placement) continue;
            if (!ordinary_spawner(source, world) ||
                !retry_status_matches(saved, spawn_status(source), saved.enemy_class)) continue;
            auto* spawner = static_cast<AActor*>(source);
            if (native_butterfly_population(spawner)) continue; // Rebind when its stock table admits a real resident.
            const bool resume = imported_retry_ || !spawns_only(source, saved.enemy_class);
            if (resume) {
                if (!guest_spawn_native::natural_spawn_ready(spawner)) continue;
                // Outside its native territory the game immediately retires the new pawn.
                const StockSpawnTerritory territory;
                if (!territory.contains(spawner, origin) && !std::ranges::any_of(peers, [&](const auto& peer) {
                    return peer.map == retry_map_ && territory.contains(spawner, peer.pose);
                })) continue;
            } else if (!has_queued_guest_spawn(spawner)) continue;
            const auto* residents = stock_spawned_enemies(source);
            if (!residents) continue;
            const auto* actors = static_cast<AActor* const*>(residents->GetData());
            bool unclaimed{};
            for (int i = 0; i < residents->Num(); ++i) {
                if (usable(actors[i]) && !live_enemy_id(actors[i]) &&
                    actors[i]->GetClassPrivate()->GetPathName() == saved.enemy_class) { unclaimed = true; break; }
            }
            if (unclaimed) continue;
            // A handoff can resume a different roll only through this same placement's own stock table.
            if (activate_guest_spawn(spawner, false, resume ? std::wstring_view(saved.enemy_class) : std::wstring_view{}) &&
                resume) next_retry_spawn_ = now;
            break;
        }
    }
