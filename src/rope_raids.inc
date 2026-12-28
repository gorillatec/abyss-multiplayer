/// Only the active map simulator creates residents. The local player's raid remains
/// native. Guest slots use the same authored class, timing, height and population cap.
void RopeRaids::update(AActor* player, UWorld* world, const LocalPlayer& local, PeerId self, float elapsed,
                       const std::vector<RemotePlayer>& peers, EnemyGuestTargets& targets,
                       std::vector<EnemyRetryRecord>& survivors, bool roster_full, ULONGLONG now, GameBridge::Log log) {
    const auto previous = std::exchange(last_clock_,local.raid_clock);
    const bool enabled = previous >= 0.f && local.raid_clock > previous;
    const bool restoring = std::ranges::any_of(survivors, [](const auto& saved) {
        return saved.enemy.spawn_anchor && saved.enemy.mesh == StockMothMesh;
    });
    if (!self || local.campaign != Campaign::deep || !local.map) return;
    if (slots_.empty() && !restoring && !std::ranges::any_of(peers, [](const auto& p) {
            return p.combat_alive && p.raid_traversal;
        })) return;
    constexpr auto Air = L"/Game/MadeInAbyss/Core/AI/Spawner/BP_SpawnRaid_ChouW.BP_SpawnRaid_ChouW_C";
    constexpr auto Both = L"/Game/MadeInAbyss/Core/AI/Spawner/BP_SpawnRaid_ChouGW.BP_SpawnRaid_ChouGW_C";
    auto* source = static_cast<AActor*>(source_.Get());
    if (!usable(source) || placement_world(source) != world) {
        if (now < next_lookup_) return;
        next_lookup_ = now + 1000;
        source = nullptr;
        for_each_stock_actor(player, world, L"/Script/MadeInAbyss.MIASpawnRaidEnemy", [&](AActor* raid) {
            const auto path = raid->GetClassPrivate()->GetPathName();
            if ((path == Air || path == Both) && ordinary_spawner(raid,world)) source = raid;
        }, placement_world);
        if (!source) {
            if (!slots_.empty()) clear();
            return;
        }
        source_ = enemy_identity(source);
    }
    const auto* schedule = stock_array_view(source,L"SpawnStartTimes",L"FloatProperty",sizeof(float),3);
    const auto* classes = stock_array_view(source,L"SpawnEnemies",L"ClassProperty",sizeof(UClass*),1);
    if (!schedule || !schedule->Num() || !classes || classes->Num()!=1) return;
    auto* type = *static_cast<UClass* const*>(classes->GetData());
    const auto* times = static_cast<const float*>(schedule->GetData());
    const AnimRow row{source->GetClassPrivate(),source};
    const auto height = animation_field<float>(row,L"FlyHeight",L"FloatProperty");
    const auto radius = animation_field<float>(row,L"TerritoryRadius",L"FloatProperty");
    const auto low = animation_field<float>(row,L"AppearDelayMin",L"FloatProperty");
    const auto high = animation_field<float>(row,L"AppearDelayMax",L"FloatProperty");
    if (!usable(type) || !height || !radius || !low || !high ||
        !(*radius>0 && *low>=0 && *low<=*high && *high<=60)) return;
    const float delay = (*low + *high) * .5f;
    const auto placement = source->GetPathName();
    const auto enemy_class = type->GetPathName();
    const auto status = spawn_status(source);
    for (auto& [id, slot] : slots_) slot.present = false;
    bool activated = false;
    const auto visit = [&](PeerId peer, const Pose& at, bool climbing, float seconds) {
        if (!peer || !finite(at) || !std::isfinite(seconds) || seconds<0.f) return;
        // MapStayTime stops during level events and disabled raids. Queue delays and
        // retries must not spend real time while the rider's raid clock is frozen.
        const auto rider_ms = static_cast<ULONGLONG>(seconds*1000.0);
        const auto guest = targets.active_target(peer);
        auto* pawn = peer==self ? player : guest ? guest->pawn : nullptr;
        for (int i=0; i<schedule->Num(); ++i) {
            const Slot id{peer,static_cast<std::uint8_t>(i+1)};
            auto saved = std::ranges::find_if(survivors,[&](const auto& s) {
                const auto& a = s.enemy.spawn_anchor;
                return a && a->status_id==status && a->raid_rider==peer && a->raid_slot==id.second && s.placement==placement &&
                       s.enemy_class==enemy_class && !s.original_present && s.enemy.health.current>0;
            });
            const bool due = climbing && times[i]>0 && seconds>=times[i];
            auto it = slots_.find(id);
            // A native wave has no rider stamp. Offer it to stock rebinding first.
            // An unmatched, nearby survivor can then occupy one earned slot, with
            // its existing network identity and HP, instead of opening another wave.
            if (enabled && due && saved==survivors.end() && it==slots_.end()) {
                saved=std::ranges::find_if(survivors,[&](const auto& s) {
                    const auto& a=s.enemy.spawn_anchor;
                    return a && a->status_id==status && !a->raid_rider && s.imported && !s.original_present &&
                           s.enemy.health.current>0 && s.placement==placement && s.enemy_class==enemy_class &&
                           loot_distance_squared(at,s.actor_pose)<=(*radius)*(*radius);
                });
                if (saved!=survivors.end()) {
                    auto a=std::make_shared<EnemySpawnAnchor>(*saved->enemy.spawn_anchor);
                    a->raid_rider=peer;
                    a->raid_slot=id.second;
                    saved->enemy.spawn_anchor=std::move(a);
                }
            }
            const bool resume = saved!=survivors.end();
            if (it==slots_.end()) {
                if (!resume && (!due || peer==self || !enabled)) continue;
                it=slots_.try_emplace(id).first;
                const bool queued_together=i && seconds-times[i]>delay;
                it->second.due=resume ? rider_ms : rider_ms+static_cast<ULONGLONG>(delay*1000.f)*(queued_together ? i+1 : 1);
                it->second.raid=source_;
            }
            auto& entry=it->second;
            if (auto* resident=entry.spawn.resident()) {
                entry.committed=true;
                entry.present=loot_distance_squared(actor_pose(resident),at) <= (*radius+350.f)*(*radius+350.f);
                continue;
            }
            // After stock death/removal, retire this site. A still-eligible
            // climber can refill that deficit only through a fresh spawn delay.
            if (entry.committed || (!resume && !due)) continue;
            entry.present=true;
            if (!enabled || activated || rider_ms<entry.due || (roster_full && !resume)) continue;
            // Only 1200/1201 check the first player's territory on their
            // leave branch. The Strength-sucker checks its own position.
            if (!resume && peer!=self && !enemy_class.ends_with(L"BP_1202Chou_C") &&
                !targets.ready_for_table(source,local.map,peers,peer)) continue;
            if (entry.spawn.site() && rider_ms>entry.started+5000) {
                if (log && !entry.reported) log("Rope raid is waiting for its native spawn queue.");
                entry.reported = true;
                entry.spawn.clear();
                entry.due=rider_ms+3000;
                continue;
            }
            if (!entry.spawn.site()) {
                // No camera coordinates are accepted from peers. Use their facing to
                // sample the stock rear arc and reject blocked lines and capsules.
                std::array<float,3> start{at.x,at.y,at.z};
                if (pawn && components(pawn,L"/Script/MadeInAbyss.MIACharacterBase:GetUnderLocation",start))
                    start[2]+=*height;
                const std::array<AActor*,1> ignore{pawn};
                const bool small = !enemy_class.ends_with(L"BP_1202Chou_C");
                const float distance = small ? 540.f : 900.f;
                const float offset = static_cast<float>(((now/200)*47+i*41)%121)-60.f;
                const float yaw = std::remainder(at.yaw+offset,360.f);
                Pose point{start[0]-std::cos(yaw*DegreesToRadians)*distance,
                           start[1]-std::sin(yaw*DegreesToRadians)*distance,start[2],yaw};
                if (resume && !std::exchange(entry.tried_saved_pose,true) &&
                    loot_distance_squared(at,saved->actor_pose)<=(*radius)*(*radius)) point=saved->actor_pose;
                if (!stock_visibility(player,start,{point.x,point.y,point.z},ignore) ||
                    !entry.spawn.start(world,source,type,point)) {
                    entry.due=rider_ms+500;
                    continue;
                }
                entry.started=rider_ms;
            }
            if (!entry.spawn.pending() || !has_queued_guest_spawn(entry.spawn.site())) continue;
            activated=activate_guest_spawn(entry.spawn.site());
            if (entry.spawn.resident()) {
                activated=true;
                entry.committed=true;
                if (log) log(resume ? "Rebound a surviving rope raid slot." : "Stock rope raid resident joined its rider.");
            }
        }
    };
    for (const auto& p:peers)
        if (p.combat_alive && p.map==local.map) visit(p.peer,p.pose,p.raid_traversal,p.raid_seconds);
    // A promoted rider may already have a living slot. Keep that population
    // until it retires, without inviting a duplicate from the local raid tick.
    visit(self,local.pose,local.raid_traversal,elapsed);
    bool local_slots=false;
    for (auto it=slots_.begin(); it!=slots_.end();) {
        if (it->second.present) {
            local_slots |= it->first.first==self;
            ++it;
        } else {
            it->second.spawn.clear();
            it=slots_.erase(it);
        }
    }
    if (!local_slots) release_tick();
    else if (source->IsActorTickEnabled()) {
        paused_=source_;
        source->SetActorTickEnabled(false);
    }
}
