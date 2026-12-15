/// Resolves guest spawn reports and nearby stock encounters in the host's actual world.
class GuestSpawnAuthority {
public:
    /// Rebuilds the stock territory set and runs at most one queued spawn per scan.
    bool update(AActor* player, UWorld* world, MapId map, const std::vector<RemotePlayer>& peers, ULONGLONG now,
                const std::vector<GuestSpawnRequest>& requests, GameBridge::Log log = nullptr) {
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
                report(log, Report::received, "Host received an authenticated stock spawn request.");
            }
        }
        if (now < next_scan_) return false;
        next_scan_ = now + 200;
        allowed_.clear();
        for (auto& hold : held_) hold.occupied = false;
        const bool gameplay = guest_combat_world(player, world);
        FWeakObjectPtr preferred; // A queued placement explicitly encountered by a same-map guest.
        std::uint64_t placement{};
        bool known_silkfang{};
        bool matched_placement{};
        const StockSpawnTerritory territory;
        for_each_stock_actor(player, world, L"/Script/MadeInAbyss.MIASpawnBase", [&](AActor* spawner) {
            const bool ordinary = ordinary_spawner(spawner, world);
            const bool silkfang = !ordinary && !pending_.empty() &&
                shared_silkfang_spawner(spawner, world) && !silkfang_qte_in_progress(spawner);
            if ((!ordinary && !silkfang) || (ordinary && native_butterfly_population(spawner))) return;
            if (!preferred.Get() && !pending_.empty()) {
                const auto key = guest_spawn_placement_key(spawner);
                bool matches_request{};
                const auto requested = key && std::any_of(pending_.begin(), pending_.end(), [&](const Pending& row) {
                    if (row.request.placement != key) return false;
                    matches_request = true;
                    const auto* guest = current_peer(row.request);
                    return guest && territory.contains(spawner, row.request.claimant) &&
                        territory.contains(spawner, guest->pose);
                });
                matched_placement |= matches_request;
                if (requested) {
                    switch (requested_guest_spawn_status(spawner, silkfang)) {
                    case RequestedSpawnStatus::resident:
                        report(log, Report::resident, "Host stock spawn request already has a resident.");
                        std::erase_if(pending_, [key](const Pending& row) { return row.request.placement == key; });
                        break;
                    case RequestedSpawnStatus::waiting:
                        report(log, Report::waiting, "Host Silkfang request is waiting for stock encounter readiness.");
                        break;
                    case RequestedSpawnStatus::unavailable:
                        report(log, Report::no_record, "Host matching spawner has no validated pending stock record.");
                        break;
                    case RequestedSpawnStatus::queued:
                        preferred = enemy_identity(spawner);
                        if (preferred.Get() == spawner) {
                            placement = key;
                            known_silkfang = silkfang;
                            return;
                        }
                        break;
                    }
                } else if (matches_request) {
                    report(log, Report::territory, "Host stock spawn request is outside the native territory.");
                }
            }
            if (!ordinary) return; // Scripted Silkfang never uses the passive proximity fallback.
            bool occupied = false;
            Visitors visitors;
            for (const auto& guest : peers) {
                if (!guest.peer || guest.map != map || !territory.contains(spawner, guest.pose)) continue;
                occupied = true;
                if (gameplay && guest.appearance && guest.combat_alive) visitors.add(guest);
            }
            if (gameplay && (visitors.count || (!held_.empty() && !spawner->IsActorTickEnabled())) &&
                retain_resident(spawner, visitors, peers, player, territory)) return;
            if (!occupied) return;
            const auto identity = enemy_identity(spawner); // Engine-owned weak reference to the exact placement.
            if (identity.Get() == spawner) allowed_.push_back(identity);
        }, placement_world);
        // Release before servicing any new native queue on a formerly occupied site.
        std::erase_if(held_, [](const Hold& hold) {
            if (hold.occupied) return false;
            release(hold);
            return true;
        });
        if (auto* spawner = static_cast<AActor*>(preferred.Get()); usable(spawner)) {
            const bool spawned = activate_guest_spawn(spawner, known_silkfang);
            if (spawned) std::erase_if(pending_, [placement](const Pending& row) {
                return row.request.placement == placement;
            });
            else report(log, Report::declined, "Host native executor declined the requested stock placement.");
            return spawned;
        }
        if (!pending_.empty() && !matched_placement) {
            report(log, Report::no_source, "Host could not resolve the stock spawn request to an authorized placement.");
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
        for (const auto& hold : held_) release(hold);
        held_.clear();
        allowed_.clear();
        pending_.clear();
        world_ = nullptr;
        map_ = 0;
        cursor_ = 0;
        next_scan_ = 0;
        reported_ = 0;
    }

private:
    struct Visitors {
        struct Visit { PeerId peer; std::uint32_t appearance; };
        std::array<Visit, MaxGuests> entries{};
        std::size_t count{};
        bool has(const RemotePlayer& player) const {
            return std::any_of(entries.begin(), entries.begin() + count, [&](const Visit& visit) {
                return visit.peer == player.peer && visit.appearance == player.appearance;
            });
        }
        void add(const RemotePlayer& player) {
            if (count < entries.size()) entries[count++] = {player.peer, player.appearance};
        }
    };

    /// Hold only the spawner tick. Combat, movement and damage stay on live actors.
    /// Only an existing Rock-walker encounter follows its guest beyond the home area.
    struct Hold {
        FWeakObjectPtr spawner;
        std::array<FWeakObjectPtr, 3> residents; // At most three in the stock Rock-walker family.
        int count{};
        Visitors visitors;
        bool occupied{};
    };
    std::vector<Hold> held_;

    static void release(const Hold& hold) {
        auto* spawner = static_cast<AActor*>(hold.spawner.Get());
        if (usable(spawner) && !spawner->IsActorTickEnabled()) spawner->SetActorTickEnabled(true);
    }

    bool retain_resident(AActor* spawner, Visitors& visitors, const std::vector<RemotePlayer>& peers,
                         AActor* player, const StockSpawnTerritory& territory) {
        const auto existing = std::ranges::find_if(held_, [spawner](const Hold& h) { return h.spawner.Get() == spawner; });
        if (!visitors.count && existing == held_.end()) return false;
        constexpr auto Simple = L"/Game/MadeInAbyss/Core/AI/Spawner/BP_SpawnSimple.BP_SpawnSimple_C";
        constexpr auto Walker = L"/Game/MadeInAbyss/Enemies/1240Kuwagata/AI/BP_1240Kuwagata2.BP_1240Kuwagata2_C";
        auto* type = spawner->GetClassPrivate();
        if (type != find(Simple) || enemy_flag(spawner, L"bInfiniteSpawn") != false ||
            enemy_flag(spawner, L"bCheckStopRandomSpawn") != false) return false;
        const auto count = animation_field<std::int32_t>({type, spawner}, L"StartInhabitNum", L"IntProperty").value_or(0);
        if (count < 1 || count > 3 || (existing != held_.end() && existing->count != count)) return false;
        const auto state = guest_spawn_native::state(spawner);
        if (state.world != world_ || !state.queue || state.queue->Num() || !state.spawned ||
            state.spawned->Num() != count) return false;
        std::array<AActor*, 3> members{};
        std::copy_n(static_cast<AActor**>(state.spawned->GetData()), count, members.begin());
        constexpr float ChaseRange = 600.f; // BT_1240Kuwagata2's outer FindMultiRange radius in cm.
        bool walker = false;
        for (int i = 0; i < count; ++i) {
            auto* enemy = members[i];
            if (!usable(enemy) || enemy->GetWorld() != world_ || object_field(enemy, L"OwnerSpawner") != spawner ||
                !enemy->GetActorEnableCollision() || enemy_flag(enemy, L"bHidden") != false ||
                enemy_flag(enemy, L"bIsDisabled") != false || !enemy_has_no_qte(enemy) ||
                !ordinary_enemy_damage_target(enemy) || !PeerHealthHud::living(enemy)) return false;
            if (std::find(members.begin(), members.begin() + i, enemy) != members.begin() + i ||
                enemy->GetClassPrivate() != members[0]->GetClassPrivate() ||
                (existing != held_.end() && existing->residents[i].Get() != enemy)) return false;
            if (i == 0) {
                const auto name = enemy->GetClassPrivate()->GetPathName();
                walker = name == Walker;
                if (((count > 1 || !visitors.count) && !walker) || !spawns_only(spawner, name)) return false;
            }
        }
        // Stock tick drives the owner's gauge while they are inside. Let the normal release
        // path resume it on entry. A guest still inside can retain the same resident on exit.
        if (enemy_flag(members[0], L"bEnableGauge") == true && territory.contains(spawner, actor_pose(player)))
            return false;
        if (existing != held_.end()) {
            // A second fighter can follow a resident out while the first remains inside.
            if (walker) for (const auto& guest : peers) {
                if (!guest.combat_alive || guest.map != map_ || !finite(guest.pose) ||
                    visitors.has(guest) || !existing->visitors.has(guest)) continue;
                if (std::any_of(members.begin(), members.begin() + count, [&](AActor* enemy) {
                    return loot_distance_squared(guest.pose, actor_pose(enemy)) <= ChaseRange * ChaseRange;
                })) visitors.add(guest);
            }
            if (!visitors.count) return false;
            existing->occupied = true;
            existing->visitors = visitors;
        } else {
            if (!spawner->IsActorTickEnabled() || held_.size() >= MaxSharedEnemies) return false;
            Hold hold{enemy_identity(spawner), {}, count, visitors, true};
            if (hold.spawner.Get() != spawner) return false;
            for (int i = 0; i < count; ++i) {
                hold.residents[i] = enemy_identity(members[i]);
                if (hold.residents[i].Get() != members[i]) return false;
            }
            held_.push_back(hold);
        }
        if (spawner->IsActorTickEnabled()) spawner->SetActorTickEnabled(false);
        return true;
    }

    /// Retains authenticated requests only through a short host scan window.
    struct Pending {
        GuestSpawnRequest request;
        ULONGLONG expires{};
    };

    /// Each reason logs at most once in a world, even when several sources are active.
    enum class Report : unsigned { received, no_source, territory, resident, no_record, waiting, declined };

    void report(GameBridge::Log log, Report stage, const char* line) {
        const auto flag = 1u << static_cast<unsigned>(stage);
        if (!log || (reported_ & flag)) return;
        reported_ |= flag;
        log(line);
    }

    std::vector<FWeakObjectPtr> allowed_; // Loaded ordinary placements occupied by a guest.
    std::vector<Pending> pending_; // Bounded by live peer/placement and one short expiration.
    UWorld* world_{}; // Current verified native world, compared by identity.
    MapId map_{}; // Matching network map for requests in this native world.
    std::size_t cursor_{}; // Round-robin start for the next stock queue.
    ULONGLONG next_scan_{}; // Limits checks and spawn attempts to five per second.
    unsigned reported_{}; // One bit per diagnostic outcome for the current world.
};
