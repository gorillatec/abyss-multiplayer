    MapId retry_map_{}; ///< The retry checkpoint belongs to one map and its current ownership assignment.
    std::vector<EnemyRetryRecord> survivors_; ///< Unmatched animals, bounded by the published roster.
    bool retry_held_{}; ///< Set at owner death until a replacement pawn starts its first census.
    bool imported_retry_{}; ///< An authenticated handoff has no original native pawns on this computer.
    EnemyView pending_retry_; ///< Unbound survivors selected at the last census, ready for display between ticks.
    ULONGLONG retry_report_at_{}, next_retry_spawn_{}; ///< The diagnostic timer never expires an animal.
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
            paused.animation.reset();
            paused.pose.velocity = {};
            survivors_.push_back({std::move(paused), position,
                std::wstring(anchor->placement.begin(), anchor->placement.end()),
                std::wstring(anchor->enemy_class.begin(), anchor->enemy_class.end())});
            next_id_ = std::max(next_id_, row.id);
        }
    }

    /// Keep the same visual until the stock pawn is available, even across a second owner change.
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
                placement = forest_handoff.placement(spawner);
                row.health.current = std::min(*hp, row.health.maximum);
            } else if (now - source->last_living_at > 1000) continue; // Cleanup can precede the local death callback.
            if (placement.empty() || source->last_class.empty() || !finite(position)) continue;
            row.pose.velocity = {};
            row.carry = {};
            row.carry_visit = 0;
            row.animation.reset(); // An interrupted attack must not restart on retry.
            survivors_.push_back({std::move(row), position, std::move(placement), source->last_class});
        }
    }

private:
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
            retry_held_ = false;
            retry_report_at_ = now + 5000;
            next_retry_spawn_ = imported_retry_ ? now : now + 1000;
        }
        for (auto it = survivors_.begin(); it != survivors_.end();) {
            auto& saved = *it;
            const auto source = std::ranges::find(sources_, saved.enemy.id, &Source::id);
            auto* original = source == sources_.end() ? nullptr : static_cast<AActor*>(source->live.Get());
            saved.original_present = usable(original) && original->GetWorld() == world;
            const auto hp = saved.original_present ? native_float(original, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth") : std::nullopt;
            if (hp && *hp <= 0) it = survivors_.erase(it); // The original died while the owner was absent.
            else ++it;
        }
    }

    /// Restore the native pawn origin and current HP once a replacement's stock components are ready.
    static bool restore_retry_actor(AActor* actor, const EnemyRetryRecord& saved, float hp, float maximum, bool move) {
        const float target = std::min(saved.enemy.health.current, maximum);
        auto* call = function(L"/Script/MadeInAbyss.MIACharacterBase:SetHealth", 1, sizeof(float));
        auto* value = call ? scalar(call, L"NewHealth", L"FloatProperty", sizeof(float), call->GetParmsSize()) : nullptr;
        if (!value || !actor->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return false;
        const auto before = actor_pose(actor);
        if (move && (loot_distance_squared(before, saved.actor_pose) > 1.0f ||
             std::abs(std::remainder(before.yaw - saved.actor_pose.yaw, 360.0f)) > 0.1f) && !set_pose(actor, saved.actor_pose)) return false;
        if (std::abs(hp - target) <= 0.01f) return true;
        float frame{};
        *value->ContainerPtrToValuePtr<float>(&frame) = target;
        actor->ProcessEvent(call, &frame);
        return std::abs(native_float(actor, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth").value_or(-1) - target) <= 0.01f;
    }

    /// Binds at most one saved identity. A surviving native actor retains its current AI, pose and HP.
    bool rebind_retry(AActor* player, AActor* actor, AActor* spawner, UWorld* world, const Pose& position,
                      std::string_view mesh, PlayerHealth& health, bool& rebound) {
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
        const auto type = actor->GetClassPrivate()->GetPathName();
        if (std::ranges::none_of(survivors_, [&](const auto& row) { return !row.original_present && row.enemy_class == type; })) return true;
        if (!spawner) return true;
        const auto placement = forest_handoff.placement(spawner);
        auto index = nearest_retry_enemy(survivors_, placement, type, position,
            imported_retry_ ? mesh : std::string_view{}, imported_retry_ ? capture_moth_variant(actor, mesh) : MothVariant{});
        bool move = true;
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
        const auto weak = enemy_identity(actor);
        if (weak.Get() != actor || !restore_retry_actor(actor, saved, health.current, health.maximum, move)) return false;
        sources_.push_back({EffectIdentity(actor), weak, saved.enemy.id, {}});
        health.current = std::min(saved.enemy.health.current, health.maximum);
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
            if (!forest_corpse_weeper_spawner(placement, world)) return ForestSite::occupied;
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
            if (!ordinary_spawner(source, world)) continue;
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
