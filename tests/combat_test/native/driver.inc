// Use the mod's Session protocol, including direct, reliable and transient traffic.
// The lobby host publishes its map first. A delegation is a failed observation.
void network(const LocalPlayer& here,ULONGLONG now) {
    if(baseline || (guest&&!hosted))return;
    auto contacts=bridge.take_local_enemy_hits();
    session.update(here,now);
    if(spec.arena() && (session.pvp_enabled() || session.pvp_rule() || bridge.impl_->pvp_rule.load()))
        return reject("PvP enabled during co-op test");
    if(session.enemy_owner_generation() || (guest&&session.local_enemy_owner()) ||
       (!guest&&session.remote_enemy_owner()) || (guest&&session.remote_enemy_owner()&&session.remote_enemy_owner()!=Host)){
        record("host_authority_violation",{},true);
        return reject("map authority changed");
    }
    if(!guest&&!hosted&&session.local_enemy_owner()){
        hosted=true;send(Step::hosted);
    }
    bridge.exchange_party(session);
    bridge.publish_pvp(session.pvp_enabled()?session.pvp_rule():0,guest?Guest:Host,!guest,session.take_pvp_strikes());
    for(const auto& e:bridge.exchange_throws(session.take_throws()))session.publish_throw(e);
    if(auto enemies=bridge.local_enemies(session.enemy_owner_generation()))session.update_enemies(*enemies,now);
    if(auto shot=bridge.exchange_bird_shots(here.map,session.enemy_owner_generation(),session.take_bird_shots())){
        if(shot->attack)session.report_bird_shot(shot->enemy,shot->carry,shot->attack);
        else session.abort_bird_carry(shot->enemy,shot->carry);
    }
    // A resident can exist before an explicit request. Distinguish native notices and accepted placements.
    if (guest) {
        for (const auto& n:bridge.impl_->local_spawn_notices)
            record("native_spawn_notice","\"map\":"+to_string(n.map)+",\"placement_key\":"+to_string(n.placement));
    }
    const auto queued=bridge.impl_->pending_spawn_requests.size();
    bridge.exchange_encounters(session,here.map);
    for (auto i=queued;i<bridge.impl_->pending_spawn_requests.size();++i) {
        const auto& n=bridge.impl_->pending_spawn_requests[i];
        record("spawn_received","\"map\":"+to_string(n.map)+",\"placement_key\":"+to_string(n.placement));
    }
    for(auto hit:contacts)record("guest_attack_request","\"net_id\":"+to_string(hit.enemy)+
        ",\"accepted\":"+std::string(session.submit_enemy_hit(hit)?"true":"false"));
    bridge.exchange_combat(session);
    bridge.exchange_loot(session);
    pump();
    if(spec.arena() && session.pvp_enabled())return reject("PvP enabled by incoming rule");
    const GameBridge::EnemyAuthority authority{here.map,session.remote_enemy_owner(),
                                              session.enemy_owner_generation(),session.local_enemy_owner()};
    if(authority.generation || (guest&&authority.capture) || (!guest&&authority.remote)){
        record("host_authority_violation",{},true);
        return reject("assignment changed on receive");
    }
    bridge.publish_enemies(true,authority,session.host_id(),session.enemy_authority_map(),
                           session.visible_enemies(),session.enemy_restore_seed());
    bridge.publish_bird_bodies(session.carry_dead_enabled(),session.bird_bodies());
    bridge.publish_loot(session.visible_loot());
    bridge.publish_remotes(session.visible_remotes(),session.peer_health(),session.take_projectile_events(),
                           session.take_shared_hit_effects(),session.take_silkfang_traps());
    if(now>=nextNet){
        nextNet=now+500;
        record("network","\"sent\":"+to_string(link.sent())+",\"received\":"+to_string(link.received())+
            ",\"pvp_enabled\":"+obs_b(session.pvp_enabled())+
            ",\"pvp_rule\":"+to_string(session.pvp_rule())+
            ",\"reliable_bytes\":"+to_string(link.reliable_bytes())+
            ",\"transient_bytes\":"+to_string(link.transient_bytes())+
            ",\"host_authority\":"+((guest?authority.remote==Host:authority.capture)?"true":"false")+
            ",\"peers\":"+to_string(session.visible_remotes().size()));
    }
}
void tick(){
    if(done||!active){
        if(thread==GetCurrentThreadId() && spec.scenario=="arena_party" &&
           (watch_.armed || watch_.moved.Get() || guest_spawn_native::arena_watch)) watch_release();
        return;
    }
    const auto now=GetTickCount64();
    if(!thread)thread=GetCurrentThreadId();
    if(thread!=GetCurrentThreadId())return fail("engine thread changed");
    if(now>deadline)return fail("phase timeout "+to_string(static_cast<unsigned>(phase)));
    if(!baseline&&!joined){
        if(!link.ready()){if(link.failed())fail(link.error());return;}
        joined=true;
        session.reset(guest?SessionRole::guest:SessionRole::host,guest?Guest:Host);
        if(!guest)session.set_pvp_enabled(false);
        session.on_peer_joined(guest?Host:Guest);
    }
    if(phase>=Phase::authorize && phase<Phase::complete)pump();
    if(now<due)return;
    if(phase==Phase::title){
        if(!bridge.title_menu_ready())return;
        if(!safe_seed()||combat_ipc::sha256_file(copy)!=seedHash)return fail("changed seed");
        if(!bridge.request_server_save({ServerSaveOperation::launch,slot,{},Campaign::deep,false,1}))return fail("seed launch");
        next(Phase::load,300,120000);return;
    }
    if(phase==Phase::load){
        while (auto result=bridge.take_server_save_result()) {
            // An automatic map checkpoint from the preceding case uses the same mailbox.
            if (result->operation==ServerSaveOperation::persist && !result->request) continue;
            if (result->operation!=ServerSaveOperation::launch || result->request!=1+index)
                return fail("unexpected save reply during seed load");
            if (!result->success) return fail("seed load failed");
            begin_case();
            break;
        }
        return;
    }
    if(!reason.empty()&&phase<Phase::drain){
        watch_release();
        if(spec.arena() && !baseline){
            bridge.publish_enemies(false,{},0,0,{},{});
            bridge.publish_remotes({},{},{},{},{});
            bridge.publish_pvp(0,0,false,{});
        }
        send(Step::cancel);
        next(Phase::drain,250,20000);
        return;
    }
    if(phase==Phase::drain){
        if(spec.video && !video_ready() && now<due+1800)return;
        if(!images.empty()&&!capture_ready(images.back())&&now<due+1800)return;
        if (observed_party && !baseline) {
            auto* subject=player();
            if (subject && subject==localPawn.Get() && usable(subject->GetWorld()))
                observe_party_return(subject,subject->GetWorld());
        }
        end_case();send(Step::finish);
        next(Phase::advance,0,30000);return;
    }
    if(phase==Phase::advance){
        if(spec.arena())arena_release();
        if(!baseline&&!peerDone)return;
        if(!baseline&&!released){
            if(guest)return;
            send(Step::advance);released=true;
        }
        if(!baseline&&!guest&&!acknowledged)return;
        if(guest&&!acknowledged){send(Step::ack);acknowledged=true;}
        if(!baseline&&link.pending())return;
        if(++index>=plan.size()){
            done=true;phase=Phase::complete;report("DONE: combat evidence collected");return;
        }
        if(!baseline){
            bridge.publish_enemies(false,{},0,0,{},{});bridge.publish_remotes({},{},{},{},{});
            session.reset(guest?SessionRole::guest:SessionRole::host,guest?Guest:Host);
            if(!guest)session.set_pvp_enabled(false);
            session.on_peer_joined(guest?Host:Guest);
        }
        if (plan[index].arena()) {
            retiredPawn=localPawn;
            bridge.impl_->observed_damage.clear();
            bridge.take_local_enemy_hits();
            if (!prepare_copy() || !bridge.request_server_save(
                {ServerSaveOperation::launch,slot,{},Campaign::deep,false,1+index}))
                return fail("arena fixture reload unavailable");
            next(Phase::load,300,120000);
            return;
        }
        begin_case();return;
    }
    const auto here=bridge.local_player();
    auto* a=player();
    if(!here||!a||!usable(a->GetWorld())||here->campaign!=Campaign::deep||native_server_save.loading()){
        if(phase==Phase::play)reject("lost controlled world during encounter");
        return;
    }
    auto* world=a->GetWorld();
    if(phase==Phase::authorize){
        if(!baseline&&!peerPrepared)return;
        if(guest&&!asked&&spec.origin=="client"){
            record("spawn_request",request_meta());asked=true;send(Step::request);
        }
        if(!guest&&!approved&&(baseline||spec.origin=="host"||asked)){
            if(!safe_seed()||!spec.primary.valid)return fail("invalid host plan");
            approved=true;
            record(baseline?"baseline_setup":"spawn_authorized",request_meta());send(Step::approved);
        }
        if(!approved)return;
        if(!encounter_prepare(a,world))return reject("native party preparation refused");
        next(Phase::travel,450,25000);return;
    }
    if(phase==Phase::travel){
        if(!approved||!safe_seed())return fail("unauthorized travel");
        previousPawn=enemy_identity(a);
        if(!baseline)bridge.set_spawn_role(guest?SessionRole::guest:SessionRole::host);
        if(spec.arena()&&!arena_arm())return reject("arena spawn gate unavailable");
        if(!change_level(world,spec.level))return reject("native map travel refused");
        next(Phase::arrival,700,120000);return;
    }
    if(phase==Phase::arrival){
        if(here->map!=spec.map||here->level!=spec.level||previousPawn.Get()==a)return;
        if(spec.arena() && index && retiredPawn.Get()==a)return reject("previous arena pawn survived reload");
        if(!safe_seed()||hp(a)<=0.f||!encounter_start(a,world))return reject("spawn gate or local player unavailable");
        localPawn=enemy_identity(a);
        observing=true;next(Phase::play,0,45000+spec.duration_ms);
        record("arrival","\"level\":"+to_string(spec.level),true);
        return;
    }
    if(phase!=Phase::play)return;
    if(a!=localPawn.Get()||here->map!=spec.map)return reject("controlled pawn or map changed");
    using Clock=std::chrono::steady_clock;
    const auto begun=Clock::now();
    for (const auto& receipt:bridge.impl_->observed_damage) {
        const auto& event=receipt.event;
        if (spec.scenario=="arena_party" && receipt.applied && receipt.after<receipt.before)
            reject("guest player took damage during companion test");
        const auto& v=event.impact.direction;
        record("damage_applied","\"serial\":"+to_string(event.serial)+",\"net_id\":"+to_string(event.enemy)+
               ",\"at_ms\":"+to_string(relative_to_start(receipt.at))+",\"kind\":"+to_string(event.impact.kind)+
               ",\"direction\":"+obs_xyz(v[0],v[1],v[2])+",\"amount\":"+obs_n(event.amount)+
               ",\"before\":"+obs_n(receipt.before)+",\"after\":"+obs_n(receipt.after)+
               ",\"applied\":"+(receipt.applied?"true":"false"));
    }
    bridge.impl_->observed_damage.clear();
    network(*here,now);
    const auto published=Clock::now();
    if(!reason.empty())return;
    if(spec.arena()){
        arena_tick(a,world,now);
        if(reason.empty() && running() && arena_.started && spec.scenario!="arena_party")arena_actions(a,now);
    }
    else if(running()&&elapsed()>=spec.duration_ms)terminal_checks(a,world);
    else encounter_tick(a,world,now);
    if(!ready&&encounter_ready()&&(baseline||(hosted&&session.visible_remotes().size()==1&&
        (guest?session.remote_enemy_owner()==Host:session.local_enemy_owner())))){
        ready=true;send(Step::ready);
    }
    if(ready&&(peerReady||baseline)&&!guest&&!startAt){
        startAt=now+500;send(Step::start,startAt);
    }
    if(running()&&!announced){announced=true;record("start","\"scheduled_ms\":"+to_string(startAt),true);}
    const bool stop=running()&&elapsed()>=spec.duration_ms+(spec.arena()?0:8300);
    const auto before_watch=Clock::now();
    observe_tick(a,world,now);
    const auto before_fx=Clock::now();
    effects_tick(a,world,GetTickCount64());
    const auto before_sample=Clock::now();
    if(!spec.compact)sample(a,world,now,stop);
    if(spec.video && !stop)video_tick(a);
    const auto finished=Clock::now();
    const auto us=[](auto d){return to_string(std::chrono::duration_cast<std::chrono::microseconds>(d).count());};
    if(!spec.compact)record("observation_cost","\"tick_ms\":"+to_string(now)+",\"network_us\":"+us(published-begun)+
           ",\"watch_us\":"+us(before_fx-before_watch)+",\"fx_us\":"+us(before_sample-before_fx)+
           ",\"sample_us\":"+us(finished-before_sample));
    if (spec.scenario!="arena_party") protect_player(a,now);
    if(stop){
        watch_finish();
        observing=false;
        record("end","\"hp\":"+to_string(hp(a)));
        if ((observed_party || spec.arena()) && !baseline) {
            bridge.publish_enemies(false,{},0,0,{},{});
            bridge.publish_remotes({},{},{},{},{});
            bridge.publish_pvp(0,0,false,{});
        }
        next(Phase::drain,300,25000);
    } else if(!ready&&now+spec.duration_ms+15000>deadline)reject("no synchronized participant");
}
