/// Resolves guest spawn reports and nearby stock encounters in the host's actual world.
class GuestSpawnAuthority {
public:
    /// Rebuilds the stock territory set and runs at most one queued spawn per scan.
    bool update(AActor* player, UWorld* world, MapId map, const std::vector<RemotePlayer>& peers, ULONGLONG now,
                const std::vector<GuestSpawnRequest>& requests, EnemyGuestTargets& targets,
                GameBridge::Log log = nullptr, bool allow_spawn = true) {
        if (!usable(world) || !map || peers.empty()) {
            clear();
            return false;
        }
        if (world_ != world || map_ != map) {
            clear();
            world_ = world;
            map_ = map;
        }
        const auto present = [map](const RemotePlayer& peer) {
            return peer.peer && peer.map == map && peer.appearance && peer.combat_alive && finite(peer.pose);
        };
        const auto current_peer = [&](const GuestSpawnRequest& request) -> const RemotePlayer* {
            if (request.map != map || !request.peer || !request.appearance || !request.placement) return nullptr;
            const auto peer = std::find_if(peers.begin(), peers.end(), [&](const RemotePlayer& player) {
                return present(player) && player.peer == request.peer && player.appearance == request.appearance;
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
        next_scan_ = now + ScanIntervalMs;
        allowed_.clear();
        for (auto& hold : held_) hold.occupied = false;
        if (!guest_combat_world(player, world)) { clear(); return false; }
        const auto local = actor_pose(player);
        if (!finite(local)) { clear(); return false; }
        FWeakObjectPtr preferred; // A queued placement explicitly encountered by a same-map guest.
        std::uint64_t placement{};
        bool known_silkfang{};
        bool matched_placement{};
        const StockSpawnTerritory territory;
        for_each_stock_actor(player, world, L"/Script/MadeInAbyss.MIASpawnBase", [&](AActor* spawner) {
            const bool ordinary = ordinary_spawner(spawner, world);
            const bool silkfang = allow_spawn && !ordinary && !pending_.empty() &&
                shared_silkfang_spawner(spawner, world) && !silkfang_qte_in_progress(spawner);
            // Some finite placements can only be observed after the stock game
            // selects a resident. They must never enter the activation queue.
            if (!ordinary && !silkfang) {
                const auto* residents = stock_spawned_enemies(spawner);
                if (residents && residents->Num() && enemy_flag(spawner,L"bInvokeEvent") == false &&
                    !territory.occupant(spawner,local)) {
                    retain_resident(spawner, visitors_at(spawner, peers, territory), peers);
                }
                return;
            }
            // A local occupant already drives stock spawning and retirement.
            if (territory.contains(spawner, local)) return;
            if (allow_spawn && !preferred.Get() && !pending_.empty()) {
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
                    switch (requested_guest_spawn_status(spawner, silkfang || native_butterfly_population(spawner))) {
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
            const auto visitors = visitors_at(spawner, peers, territory);
            bool pending{};
            if ((visitors.count || !held_.empty()) && retain_resident(spawner, visitors, peers, &pending) && !pending) return;
            if (!allow_spawn || !visitors.count || (native_butterfly_population(spawner) &&
                !guest_spawn_native::natural_spawn_ready(spawner))) return;
            const auto identity = enemy_identity(spawner); // Engine-owned weak reference to the exact placement.
            if (identity.Get() == spawner) allowed_.push_back(identity);
        }, placement_world);
        // Release before servicing any new native queue on a formerly occupied site.
        std::erase_if(held_, [this,&peers](const Hold& hold) {
            if (hold.occupied) return false;
            release(hold, peers);
            return true;
        });
        if (!allow_spawn) return false;
        if (auto* spawner = static_cast<AActor*>(preferred.Get()); usable(spawner)) {
            if (!targets.ready_for_table(spawner,map,peers)) return false;
            const bool spawned = activate(spawner, known_silkfang, peers);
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
            if (usable(spawner) && has_queued_guest_spawn(spawner) && targets.ready_for_table(spawner,map,peers))
                return activate(spawner, false, peers);
        }
        return false;
    }

    /// Activate and retain together so a distant spawn never ticks between
    /// successful admission and its first occupancy check.
    bool activate(AActor* source, bool silkfang, const std::vector<RemotePlayer>& peers) {
        if (!map_ || !usable(world_) || !usable(source) || placement_world(source) != world_) return false;
        const auto identity = enemy_identity(source);
        const auto visitors = visitors_at(source, peers, StockSpawnTerritory{});
        if (!visitors.count || identity.Get() != source || !activate_guest_spawn(source, silkfang)) return false;
        if (!silkfang && identity.Get() == source &&
            (!ordinary_spawner(source, world_) || !retain_resident(source, visitors, peers))) {
            // A new spawn can invalidate a held roster after the release sweep.
            std::erase_if(held_, [this, source, &peers](const Hold& hold) {
                if (hold.spawner.Get() != source) return false;
                release(hold, peers);
                return true;
            });
        }
        return true;
    }

    // A stock wake can reevaluate activity even with the retirement tick held.
    // OnActivityEnd starts a one-second fade on the enemy itself. Defer only
    // that live, distance-driven fade, never a kill or scripted destruction.
    template<class ReadPeers>
    bool defer_end(UObject* object, UFunction* event, AActor* host, UWorld* world, MapId map,
                   ReadPeers&& read_peers) noexcept {
        static const FName end(L"OnActivityEnd", FNAME_Add);
        if (!event || event->GetNamePrivate() != end || releasing_ || world_ != world || !map || map != map_) return false;
        try {
            if (!usable(object) || !usable(host) || !guest_combat_world(host, world) ||
                event->GetPathName() != ActivityEnd || event->GetNumParms() ||
                !object->IsA(static_cast<UClass*>(event->GetOuterPrivate()))) return false;
            auto* enemy = static_cast<AActor*>(object);
            auto* site = authoritative_spawn_source(enemy, world);
            if (!site || !spawner_tracks_enemy(site, enemy) || !living_resident(enemy)) return false;
            const StockSpawnTerritory territory;
            if (!territory.ready() || territory.occupant(site,actor_pose(host))) return false;
            // A travel or teleport can reach the network roster several frames
            // before the new combat pawn is possessed. Use the admission evidence.
            const auto peers = read_peers();
            auto visitors = visitors_at(site, peers, territory);
            // A fight can begin outside the home cylinder. Only this already tracked,
            // living resident qualifies. This never authorizes a queued spawn.
            const auto at = actor_pose(enemy);
            for (const auto& peer : peers) {
                if (peer.peer && peer.appearance && peer.map == map && peer.combat_alive && !visitors.has(peer) &&
                    finite(peer.pose) && finite(at) && loot_distance_squared(peer.pose, at) <= 600.f * 600.f)
                    visitors.add(peer);
            }
            // Apply the same activity margin as the scan when a previously admitted
            // visitor follows a living enemy across the territory edge.
            if (!retain_resident(site, visitors, peers)) return false;
            for (auto& hold : held_) {
                if (hold.spawner.Get() != site) continue;
                for (auto& member : hold.residents) {
                    if (member.actor.Get() != enemy) continue;
                    hold.host = enemy_identity(host);
                    member.deferred = hold.host.Get() == host;
                    return member.deferred;
                }
            }
        } catch (...) { /* Leave the original event in control. */ }
        return false;
    }

    /// Releases the current scope without modifying the stock spawners' queued records.
    void clear() {
        for (const auto& hold : held_) release(hold, {});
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
    static constexpr ULONGLONG ScanIntervalMs = 200;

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

    Visitors visitors_at(AActor* site, const std::vector<RemotePlayer>& peers, const StockSpawnTerritory& territory) const {
        Visitors visits;
        for (const auto& peer : peers)
            if (peer.peer && peer.map == map_ && peer.appearance && peer.combat_alive && territory.occupant(site,peer.pose))
                visits.add(peer);
        return visits;
    }

    /// Hold only finite, occupied placements. Enemy AI and the world's
    /// spawn timers run independently of the spawner's retirement tick.
    static constexpr auto ActivityEnd = L"/Game/MadeInAbyss/Core/Characters/Enemy/BP_EnemyCoreLogic.BP_EnemyCoreLogic_C:OnActivityEnd";
    struct Member { FWeakObjectPtr actor; bool deferred{}; };
    struct Hold {
        FWeakObjectPtr spawner;
        std::vector<Member> residents;
        Visitors visitors;
        float activity_squared{};
        bool occupied{};
        FWeakObjectPtr host{};
    };
    std::vector<Hold> held_;
    bool releasing_{};

    static bool living_resident(AActor* actor) {
        return PeerHealthHud::living(actor) && enemy_flag(actor,L"bEndOfDeath") == false &&
               checked_native_bool(actor,L"/Script/Engine.Actor:IsActorBeingDestroyed") == false && enemy_has_no_qte(actor) &&
               native_float(actor, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth").value_or(0.f) > 0.f;
    }

    void release(const Hold& hold, const std::vector<RemotePlayer>& peers) {
        auto* spawner = static_cast<AActor*>(hold.spawner.Get());
        if (!usable(spawner)) return;
        if (!spawner->IsActorTickEnabled()) spawner->SetActorTickEnabled(true);
        auto* host = static_cast<AActor*>(hold.host.Get());
        if (!usable(host) || host->GetWorld() != world_ || placement_world(spawner) != world_ ||
            !PeerHealthHud::living(host) || loot_distance_squared(actor_pose(host), actor_pose(spawner)) < hold.activity_squared ||
            StockSpawnTerritory{}.occupant(spawner,actor_pose(host))) return;
        // One sibling can die or leave the roster while another remains occupied.
        if (visitors_at(spawner, peers, StockSpawnTerritory{}).count) return;
        // The original inactive transition already happened. When nobody remains,
        // return the deferred event to the same living actor to requeue it normally.
        struct Reset { bool& flag; ~Reset() { flag = false; } } reset{releasing_};
        releasing_ = true;
        for (const auto& member : hold.residents) {
            auto* enemy = static_cast<AActor*>(member.actor.Get());
            if (!member.deferred || !usable(enemy) || authoritative_spawn_source(enemy, world_) != spawner ||
                !spawner_tracks_enemy(spawner, enemy) || !living_resident(enemy)) continue;
            auto* event = enemy->GetFunctionByNameInChain(L"OnActivityEnd");
            if (event && event->GetPathName() == ActivityEnd && !event->GetNumParms()) enemy->ProcessEvent(event, nullptr);
        }
    }

    // BeginPlay uses slot zero, even if only later variants are currently alive.
    static float activity_squared(AActor* spawner, UClass* first_class) {
        const auto radius = animation_field<float>({spawner->GetClassPrivate(), spawner}, L"TerritoryRadius", L"FloatProperty");
        auto* defaults = first_class->GetClassDefaultObject().Get();
        auto* mesh = object_field(defaults, L"Mesh");
        if (!radius || !(*radius > 0) || !mesh) return 0;
        const auto significance = animation_field<float>({defaults->GetClassPrivate(), defaults}, L"SignificanceDistance", L"FloatProperty");
        const auto draw = animation_field<float>({mesh->GetClassPrivate(), mesh}, L"LDMaxDrawDistance", L"FloatProperty");
        const float limit = *radius + std::max(significance.value_or(0.f), draw.value_or(0.f));
        return std::isfinite(limit * limit) && limit > 0 ? limit * limit : 0.f;
    }

    bool retain_resident(AActor* spawner, Visitors visitors, const std::vector<RemotePlayer>& peers,
                         bool* has_pending = nullptr) {
        const auto existing = std::ranges::find_if(held_, [spawner](const Hold& h) { return h.spawner.Get() == spawner; });
        if (!visitors.count && existing == held_.end()) return false;
        auto* simple = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIASpawnSimple"));
        if (!usable(simple) || enemy_flag(spawner, L"bEventBattle") != false ||
            enemy_flag(spawner, L"bInvokeEvent") != false) return false;
        // Table schedules use LoopPoint and the native queue, not StartInhabitNum.
        // Only the audited ambient tables qualify. Leave event and raid schedules alone.
        const bool table = ambient_table_spawner(spawner, spawner->GetClassPrivate()->GetSuperClass(),
                                                 spawner->GetClassPrivate()->GetPathName());
        if (spawner->IsA(simple)) {
            if (enemy_flag(spawner, L"bInfiniteSpawn") != false ||
                enemy_flag(spawner, L"bCheckStopRandomSpawn") != false) return false;
        } else if (!table && (spawner->GetClassPrivate()->GetSuperClass() != find(L"/Script/MadeInAbyss.MIASpawnReinforce") ||
                   !ordinary_spawner(spawner, world_))) return false; // Excludes scripted refill conditions and quotas.
        auto* row = static_cast<UScriptStruct*>(find(L"/Script/MadeInAbyss.SpawnEnemyInfo"));
        if (!usable(row) || placement_world(spawner) != world_) return false;
        const auto* queue = stock_array_view(spawner, L"SpawnStack", L"StructProperty", row->GetStructureSize());
        const auto* spawned = stock_spawned_enemies(spawner);
        if (!queue || !spawned) return false;
        const int total = spawned->Num();
        if (total <= 0 || total > static_cast<int>(MaxSharedEnemies)) return false;
        if (!table) {
            const auto limit = animation_field<std::int32_t>({spawner->GetClassPrivate(), spawner}, L"StartInhabitNum", L"IntProperty");
            if (!limit || total + queue->Num() > *limit) return false;
        }
        const bool pending = queue->Num() != 0;
        std::array<AActor*, MaxSharedEnemies> members{};
        int count = 0;
        for (int i = 0; i < total; ++i) {
            auto* enemy = static_cast<AActor* const*>(spawned->GetData())[i];
            // Death and scripted transitions belong to one sibling, not the whole group.
            if (!usable(enemy) || enemy->GetWorld() != world_ || !living_resident(enemy) ||
                enemy_flag(enemy, L"bSpawnSequence") != false || enemy_flag(enemy, L"bIsDisabled") != false) continue;
            const auto hidden = enemy_flag(enemy, L"bHidden");
            if (!hidden) continue;
            if (*hidden) {
                // BP_EnemyCoreLogic.OnSpawned(false) hides the resident across Delay(0).
                // Hold its occupied source through that first tick without exposing it to combat.
                const auto age = native_float(enemy, L"/Script/Engine.Actor:GetGameTimeSinceCreation");
                if (!visitors.count || !age || *age < 0.f || *age >= ScanIntervalMs / 1000.f ||
                    object_field(enemy, L"OwnerSpawner") != spawner || !ordinary_spawner(spawner, world_)) continue;
            }
            if (authoritative_spawn_source(enemy, world_) != spawner ||
                std::find(members.begin(), members.begin()+count, enemy) != members.begin()+count) return false;
            members[count++] = enemy;
        }
        if (!count) return false;
        // Native schedules can mix variants. Check each living actor against
        // the spawner's own class slots, not against the first actor to arrive.
        const auto classes = spawn_classes(spawner);
        if (classes.empty() || !usable(classes.front())) return false;
        for (int i = 0; i < count; ++i)
            if (std::ranges::find(classes, members[i]->GetClassPrivate()) == classes.end()) return false;
        auto* first_class = classes.front();
        const bool same = existing != held_.end() && std::equal(members.begin(), members.begin()+count,
            existing->residents.begin(), existing->residents.end(), [](AActor* member, const Member& id) {
                return member == id.actor.Get();
            });
        const bool retained = same || (existing != held_.end() && std::ranges::any_of(existing->residents, [&](const Member& old) {
            return std::find(members.begin(), members.begin()+count, old.actor.Get()) != members.begin()+count;
        }));
        if (retained) {
            // Keep the same visitors while at least one original resident remains.
            const auto origin = actor_pose(spawner);
            for (const auto& guest : peers) {
                if (!guest.combat_alive || guest.map != map_ || !finite(guest.pose) ||
                    visitors.has(guest) || !existing->visitors.has(guest)) continue;
                // The activity gate is a 3D distance. The extra 300 cm sign band
                // is a separate perception rule, never permission to spawn.
                if (loot_distance_squared(guest.pose, origin) < existing->activity_squared ||
                    std::any_of(members.begin(), members.begin()+count, [&](AActor* enemy) {
                    return loot_distance_squared(guest.pose, actor_pose(enemy)) <= 600.f * 600.f;
                })) visitors.add(guest);
            }
        }
        if (!visitors.count) return false;
        if (same) {
            existing->occupied = true;
            existing->visitors = visitors;
        } else {
            if (existing == held_.end() &&
                (!spawner->IsActorTickEnabled() || held_.size() >= MaxSharedEnemies)) return false;
            Hold hold{enemy_identity(spawner), {}, visitors, activity_squared(spawner, first_class), true};
            if (hold.spawner.Get() != spawner) return false;
            hold.residents.reserve(count);
            for (int i = 0; i < count; ++i) {
                hold.residents.push_back({enemy_identity(members[i])});
                if (hold.residents.back().actor.Get() != members[i]) return false;
            }
            if (existing != held_.end() && existing->host.Get()) {
                hold.host = existing->host;
                for (auto& member : hold.residents)
                    member.deferred = std::ranges::any_of(existing->residents, [&](const Member& old) {
                        return old.deferred && old.actor.Get() == member.actor.Get();
                    });
            }
            if (existing == held_.end()) held_.push_back(std::move(hold));
            else *existing = std::move(hold);
        }
        if (spawner->IsActorTickEnabled()) spawner->SetActorTickEnabled(false);
        // A retained partial group can still service its original queue. Only
        // the caller's unexpanded visitor set can authorize another spawn.
        if (has_pending) *has_pending = pending;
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
