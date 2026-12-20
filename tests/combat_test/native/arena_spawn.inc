// Copied-profile probe only. All inputs except the two roster IDs are covered
// by the local plan digest. A guest never asks the game to create an enemy.
struct ArenaState {
    GuestEnemyView background, waiting;
    FWeakObjectPtr remote_spawner;
    ULONGLONG ids{}, next_scan{}, next_report{}, spawned_at{}, next_setup{};
    bool clear{}, staged{}, placed{}, started{};
} arena_;

unsigned arena_count() const { return spec.group=="mixed" ? 2u : 1u; }
unsigned arena_focus() const { return guest && arena_count()==2 ? 1u : 0u; }
const Site& arena_site(unsigned i) const { return i ? spec.secondary : spec.primary; }

void arena_release() {
    if (thread!=GetCurrentThreadId() || !guest_spawn_native::arena_level) return;
    arena_.waiting.clear();
    arena_.background.clear();
    auto* site=static_cast<AActor*>(arena_.remote_spawner.Get());
    if (usable(site) && !site->IsActorTickEnabled()) site->SetActorTickEnabled(true);
    guest_spawn_native::arena_permit=nullptr;
    guest_spawn_native::arena_level=0;
}
void arena_reset() { arena_release(); arena_={}; }

bool arena_arm() {
    using namespace guest_spawn_native;
    if (baseline || !approved || spec.origin!="host" || (spec.scenario!="arena" && spec.scenario!="arena_party") ||
        (spec.group!="solo" && spec.group!="mixed") || thread!=GetCurrentThreadId() || arena_level ||
        !safe_seed() || !guest_spawn_executor_ready()) return false;
    for (unsigned i=0;i<arena_count();++i) {
        const auto& s=arena_site(i);
        if (!s.valid || s.spawn!="ordinary" || !stock_enemy_mesh(s.mesh) ||
            !s.class_path.starts_with(L"/Game/MadeInAbyss/Enemies/") ||
            cooked_spawn_level(s.placement)!=static_cast<unsigned>(spec.level) ||
            s.approach==Pose{} || s.spawn_pose==Pose{} || !finite(s.approach) || !finite(s.spawn_pose)) return false;
    }
    if (arena_count()==2 && (spec.primary.placement==spec.secondary.placement ||
        gap(spec.primary.approach,spec.secondary.approach)<1000.f)) return false;
    arena_blocked=0;
    arena_level=static_cast<unsigned>(spec.level);
    record("arena_armed","\"count\":"+to_string(arena_count())+",\"level\":"+to_string(spec.level));
    return true;
}

// Clear active combatants without deleting actors, changing health, or editing
// stock arrays. A scripted actor we cannot account for invalidates the run.
bool arena_census(AActor* pawn,UWorld* world,ULONGLONG now,bool force=false) {
    if (!force && now<arena_.next_scan) return arena_.clear;
    arena_.next_scan=now+100;
    unsigned native{},selected{},held{},unrelated{};
    std::string extra;
    const bool scanned=for_each_enemy(pawn,world,[&](AActor* actor){
        ++native;
        if (!guest && (actor==encounter_subject(0) || actor==encounter_subject(1))) {
            ++selected; return;
        }
        if ((guest && bridge.impl_->guest_enemy_view.parked_target(actor,world)) ||
            (enemy_flag(actor,L"bHidden")==true && enemy_flag(actor,L"bIsDisabled")==true &&
             !actor->GetActorEnableCollision()) || arena_.background.arena_hold(actor,world,false)) {
            ++held; return;
        }
        if (!unrelated++) extra=entity_id(actor);
    });
    if (!scanned) { reject("arena enemy census unavailable"); return false; }
    if (force || now>=arena_.next_report || unrelated) {
        arena_.next_report=now+250;
        record("arena_census","\"native\":"+to_string(native)+",\"selected\":"+to_string(selected)+
            ",\"held\":"+to_string(held)+",\"unrelated\":"+to_string(unrelated)+
            ",\"blocked\":"+to_string(guest_spawn_native::arena_blocked)+",\"extra\":"+jsonq(extra));
    }
    if (unrelated && (arena_.staged || now>=encounter_.arrived+5500)) reject("uncontrolled native enemy in arena");
    arena_.clear=!unrelated;
    return arena_.clear;
}

AActor* arena_source(UWorld* world,unsigned i) {
    const auto& s=arena_site(i);
    auto* site=encounter_site_actor(world,s.placement);
    return site && ordinary_spawner(site,world) && !native_butterfly_population(site) &&
        spawns_only(site,s.class_path) ? site : nullptr;
}

// First prove both queues before touching either. Let the game's placement,
// collision, class table, controller initialization and health stay authoritative.
bool arena_spawn(UWorld* world,ULONGLONG now) {
    if (guest || !session.local_enemy_owner() || session.enemy_owner_generation() ||
        !peerStaged || !arena_.staged || arena_.spawned_at || !safe_seed()) return false;
    std::array<FWeakObjectPtr,2> sources{};
    for (unsigned i=0;i<arena_count();++i) {
        auto* site=arena_source(world,i);
        const auto state=site ? requested_guest_spawn_status(site,false) : RequestedSpawnStatus::unavailable;
        if (state!=RequestedSpawnStatus::queued) {
            if (now>=encounter_.arrived+8000) {
                record("arena_missing_queue","\"index\":"+to_string(i)+",\"placement\":"+
                    jsonq(item_name(arena_site(i).placement))+",\"state\":"+to_string(static_cast<unsigned>(state)));
                reject("missing, occupied or unsupported native arena queue");
            }
            return false;
        }
        sources[i]=enemy_identity(site);
    }
    arena_.spawned_at=now;
    for (unsigned i=0;i<arena_count();++i) {
        const auto& plan_site=arena_site(i);
        auto* site=arena_source(world,i);
        if (!site || sources[i].Get()!=site || requested_guest_spawn_status(site,false)!=RequestedSpawnStatus::queued) {
            reject("arena stock queue changed"); return false;
        }
        auto& selected=encounter_.subjects[i];
        selected.activation_attempted=true;
        {
            struct EndPermit { ~EndPermit() { guest_spawn_native::arena_permit=nullptr; } } permit;
            guest_spawn_native::arena_permit=site;
            selected.activated=activate_guest_spawn(site);
        }
        record("spawn_queue","\"index\":"+to_string(i)+",\"mob\":"+jsonq(plan_site.mob)+
            ",\"placement\":"+jsonq(item_name(plan_site.placement))+",\"accepted\":"+(selected.activated?"true":"false"));
        auto* list=selected.activated && sources[i].Get()==site ? stock_spawned_enemies(site) : nullptr;
        auto* actor=list && list->Num()==1 && list->GetData() ? *static_cast<AActor* const*>(list->GetData()) : nullptr;
        if (!usable(actor) || actor->GetWorld()!=world || actor->GetClassPrivate()->GetPathName()!=plan_site.class_path ||
            authoritative_spawn_source(actor,world)!=site || !enemy_has_no_qte(actor) || !finite(actor_pose(actor))) {
            reject("native arena spawn refused or wrong stock resident"); return false;
        }
        selected.actor=enemy_identity(actor);
        if (selected.actor.Get()!=actor) { reject("invalid arena resident identity"); return false; }
        // As in GuestSpawnAuthority::retain_resident, keep the distant stock
        // source from retiring the guest's resident because player zero is away.
        if (i && site->IsActorTickEnabled()) {
            arena_.remote_spawner=sources[i];
            site->SetActorTickEnabled(false);
        }
        arena_.waiting.arena_hold(actor,world,true);
    }
    return true;
}

// Session's visual roster can precede a placement anchor. Never infer which
// identical-looking animal is which from proximity or array order.
bool arena_bind(UWorld* world) {
    if (guest && !arena_.ids) return false;
    const auto& view=session.visible_enemies();
    ULONGLONG ids{};
    if (guest && view.map!=spec.map) return false;
    for (unsigned i=0;i<arena_count();++i) {
        auto& subject=encounter_.subjects[i];
        const auto& site=arena_site(i);
        auto* actor=encounter_subject(i);
        const auto id=guest ? static_cast<std::uint32_t>(arena_.ids>>(32*i)) :
            actor ? bridge.impl_->enemy_mirror.live_enemy_id(actor) : 0u;
        if (!guest) {
            if (!actor || actor->GetWorld()!=world || enemy_leaving_play(actor) || hp(actor)<=0.f ||
                authoritative_spawn_source(actor,world)!=arena_source(world,i)) {
                reject("arena native actor retired before start"); return false;
            }
            if (!arena_.waiting.arena_hold(actor,world,true)) return false;
        }
        if (!id) return false;
        if (guest) {
            const auto row=std::ranges::find(view.enemies,id,&EnemyVisual::id);
            if (row==view.enemies.end() || row->health.current<=0.f || row->mesh!=site.mesh ||
                !finite(row->pose)) return false;
            actor=bridge.impl_->enemy_mirror.visual_enemy(id,world);
            if (!usable(actor) || !finite(actor_pose(actor)) || gap(actor_pose(actor),row->pose)>100.f) return false;
        }
        auto* mesh=object_field(actor,guest?L"SkeletalMeshComponent":L"Mesh");
        auto* asset=object_field(mesh,L"SkeletalMesh");
        if (!usable(asset) || item_name(asset->GetPathName())!=site.mesh || !visible_part(mesh) ||
            enemy_flag(actor,L"bHidden")!=false) return false;
        if ((subject.linked && (actor!=encounter_subject(i) || subject.network!=id)) ||
            (i && (id==encounter_.subjects[0].network || actor==encounter_subject(0)))) {
            reject("arena network identity changed"); return false;
        }
        ids|=static_cast<ULONGLONG>(id)<<(32*i);
        if (subject.linked) continue;
        subject.actor=enemy_identity(actor);
        if (subject.actor.Get()!=actor) return false;
        subject.network=id;
        subject.observed=subject.linked=true;
        const auto p=actor_pose(actor);
        const auto fields="\"actor_id\":"+jsonq(entity_id(actor))+",\"mob\":"+jsonq(site.mob)+
            ",\"index\":"+to_string(i)+",\"enemy_id\":"+to_string(id)+",\"type\":"+
            jsonq(item_name(actor->GetClassPrivate()->GetPathName()))+",\"placement\":"+jsonq(item_name(site.placement))+
            ",\"source\":"+jsonq(guest?"visual":"queued")+",\"binding\":"+jsonq(guest?"network":"native")+
            ",\"position\":"+encounter_xyz(p)+",\"yaw\":"+to_string(p.yaw)+
            ",\"mesh_position\":"+obs_vec(mesh,L"/Script/Engine.SceneComponent:K2_GetComponentLocation");
        record("spawn_observed",fields,true);
        record("spawn_link",fields);
    }
    if (!guest && !arena_.ids) { arena_.ids=ids; send(Step::bound,ids); }
    return arena_.ids==ids;
}

// Start at the observed approach. After the stock roll, use the actual body
// and floor, keeping the two players on opposite sides of a joined approach.
bool arena_land(AActor* pawn,UWorld* world,bool final) {
    const auto i=arena_focus();
    const auto& site=arena_site(i);
    auto* source=arena_source(world,i);
    auto* actor=encounter_subject(i);
    if (!source || (final && !actor)) return false;
    const auto body=final ? actor_pose(actor) : site.spawn_pose;
    const auto side=guest?1.f:-1.f;
    const auto offset=arena_count()==1 ? side*38.f : 0.f;
    const auto radius=stock_body_melee_limit(site.mesh)>0.f ? 405.f : 190.f;
    const auto yaw=site.approach.yaw;
    StockSpawnTerritory territory;
    for (float r : {0.f,radius,radius+70.f,radius+125.f}) for (float shift : {0.f,18.f,-15.f,52.f,95.f,135.f}) {
        if (!r && (final || shift!=0.f)) continue;
        const float angle=(yaw+offset+side*shift)*DegreesToRadians;
        auto goal=site.approach;
        if (r) { goal.x=body.x-r*std::cos(angle); goal.y=body.y-r*std::sin(angle); }
        else if (arena_count()==1) {
            goal.x+=side*100.f*std::sin(yaw*DegreesToRadians);
            goal.y-=side*100.f*std::cos(yaw*DegreesToRadians);
        }
        goal.yaw=std::atan2(body.y-goal.y,body.x-goal.x)/DegreesToRadians;
        const auto floor=encounter_floor(pawn,pawn,goal);
        if (!floor || gap(*floor,body)>600.f || !territory.contains(source,*floor)) continue;
        if (final && !stock_visibility(pawn,{floor->x,floor->y,floor->z+20.f},{body.x,body.y,body.z+40.f},
                                      std::array{pawn,actor})) continue;
        if (!encounter_target(pawn,world,pawn,*floor,final?"approach":"staging")) continue;
        const auto landed=actor_pose(pawn);
        if (!finite(landed) || !territory.contains(source,landed) || gap(landed,body)>600.f ||
            std::hypot(landed.x-body.x,landed.y-body.y)<118.f) continue;
        encounter_.approach=landed;
        encounter_orient(pawn,body);
        return true;
    }
    return false;
}

bool arena_ally(AActor* pawn,UWorld* world,const Pose& leader,bool visitor) {
    if (!encounter_.companion_id) return spec.scenario!="arena_party";
    const auto& support=bridge.impl_->live_support;
    AActor* ally{};
    if (visitor) {
        for (const auto& member:support.links) {
            if (member.key.phase==SupportPhase::state && member.key.peer==Guest && member.key.slot==0 &&
                member.key.map==spec.map) ally=static_cast<AActor*>(member.pawn.Get());
        }
        if (!ally) return true; // Until the binding completes the original belongs to the guest.
    } else {
        ally=encounter_party_member(pawn,world,0,encounter_.companion_id);
        if (!ally) return false;
        if (guest && support.suspended[0].Get()==ally) {
            record("placement_delegated","\"target_type\":\"client_companion\"");
            return true;
        }
        if (!encounter_summon(ally,pawn)) return false;
    }
    if (!usable(ally) || ally->GetWorld()!=world) return false;
    const auto yaw=leader.yaw*DegreesToRadians;
    for (float offset : {105.f,-105.f,150.f,-150.f}) {
        auto goal=leader;
        goal.x-=115.f*std::cos(yaw)+offset*std::sin(yaw);
        goal.y+=offset*std::cos(yaw)-115.f*std::sin(yaw);
        const auto point=encounter_floor(pawn,ally,goal);
        if (point && encounter_target(pawn,world,ally,*point,"arena_ally",visitor)) return true;
    }
    return false;
}

void arena_tick(AActor* pawn,UWorld* world,ULONGLONG now) {
    auto& a=arena_;
    if (!encounter_.staged || encounter_.player.Get()!=pawn || pawn->GetWorld()!=world ||
        guest_spawn_native::arena_level!=static_cast<unsigned>(spec.level) || !guest_spawn_executor_ready())
        return reject("arena gate, pawn or world lost");
    const bool start=running() && !a.started;
    if (!arena_census(pawn,world,now,start)) return;
    if (start) {
        if (!encounter_.ready || !peerReady) return reject("arena started before both bindings");
        if (!guest) {
            a.waiting.clear();
            for (unsigned i=0;i<arena_count();++i) {
                auto* actor=encounter_subject(i);
                if (!actor || !actor->GetActorEnableCollision() || hp(actor)<=0.f ||
                    bridge.impl_->enemy_mirror.live_enemy_id(actor)!=encounter_.subjects[i].network)
                    return reject("arena resident activation failed");
            }
        }
        a.started=true;
        record("arena_live","\"count\":"+to_string(arena_count()),true);
    }
    if (a.started || now<a.next_setup || now<encounter_.arrived+3400) return;
    a.next_setup=now+50;
    const auto& peers=session.visible_remotes();
    if (peers.size()!=1 || peers.front().map!=spec.map || peers.front().peer!=(guest?Host:Guest) ||
        !peers.front().combat_alive || !finite(peers.front().pose) || !hosted ||
        (guest ? session.remote_enemy_owner()!=Host : !session.local_enemy_owner())) return;
    const auto partner=peers.front().pose;
    if (!a.staged) {
        if (!arena_source(world,arena_focus())) {
            if (now>=encounter_.arrived+8000) reject("arena placement unavailable or unsupported");
            return;
        }
        if (!arena_land(pawn,world,false)) return reject("arena staging floor unavailable");
        a.staged=true;
        send(Step::staged);
        return;
    }
    if (!peerStaged) return;
    if (!guest && !a.spawned_at) {
        const auto remote=arena_count()-1;
        auto* source=arena_source(world,remote);
        if (!source || !StockSpawnTerritory{}.contains(source,partner)) {
            if (now>=encounter_.arrived+14000) reject("remote player outside stock territory");
            return;
        }
        if (!arena_spawn(world,now)) return;
    }
    if (!arena_bind(world)) {
        if (encounter_.ready || (!guest && a.spawned_at && now>=a.spawned_at+5500) ||
            (guest && a.ids && now>=encounter_.arrived+24000)) reject("arena hold or replica binding unavailable");
        return;
    }
    if (encounter_.ready) return;
    if (!a.placed) {
        if (!arena_land(pawn,world,true)) return reject("arena approach unavailable");
        if (!arena_ally(pawn,world,actor_pose(pawn),false)) return reject("arena companion placement refused");
        a.placed=encounter_.placed=true;
        return;
    }
    // The host sees the final guest position before publishing the start barrier.
    if (!guest && !peerReady) return;
    const auto position=actor_pose(pawn);
    const auto own_gap=gap(position,actor_pose(encounter_subject(arena_focus())));
    if (!finite(position) || own_gap>600.f) return reject("arena player left contact range");
    if (!guest) {
        const auto apart=std::hypot(partner.x-position.x,partner.y-position.y);
        const auto remote_gap=gap(partner,actor_pose(encounter_subject(arena_count()-1)));
        if (apart<(arena_count()==1?100.f:1000.f) || remote_gap>650.f) {
            if (now>=a.spawned_at+9000) reject("arena peer placement out of range");
            return;
        }
        if (!arena_ally(pawn,world,partner,true)) return reject("arena hosted companion placement refused");
    }
    if (!arena_census(pawn,world,now,true)) return;
    encounter_.ready=true;
    record("arena_ready","\"position\":"+encounter_xyz(position)+",\"gap_cm\":"+to_string(own_gap)+
           ",\"focus_index\":"+to_string(arena_focus())+",\"count\":"+to_string(arena_count()),true);
}
