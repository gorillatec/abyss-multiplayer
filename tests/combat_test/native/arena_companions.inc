// Included in the disposable Drive. Neither Party nor a target key is written.
// Only the host owns enemy AI. The guest can only withdraw its own human pawn.
struct CompanionWatch {
    struct Exposure {
        Pose enemy_start{}, ally_start{};
        ULONGLONG previous{}, since{}, last_seen{}, longest{};
        bool started{}, exposed{}, acquired{}, fled{}, lost{};
    };
    std::array<std::array<Exposure,2>,2> pair{};
    std::array<std::string,2> enemy_ids{};
    std::array<FWeakObjectPtr,2> humans{}, allies{};
    std::array<bool,2> added{}, targeted{}, defeated{};
    std::array<unsigned,2> samples{};
    std::array<float,2> reach{}, exposure_radius{};
    FWeakObjectPtr moved;
    Pose origin{};
    float initial_hp{};
    ULONGLONG deadline{}, next_check{};
    bool request{}, ack{}, armed{}, released{}, return_due{};
} watch_;

static constexpr auto SmokeTag=L"Event.Overlap.Gimmick.SmokeCandle";

// Check the reflected parameter on both operations before taking the lease.
static bool watch_tag(AActor* actor,bool add) {
    if (!usable(actor)) return false;
    const FName name(SmokeTag,FNAME_Find);
    if (name==FName{}) return false;
    auto* give=function(L"/Script/MadeInAbyss.MIACharacterBase:AddGameplayTag",1,sizeof(FName));
    auto* take=function(L"/Script/MadeInAbyss.MIACharacterBase:RemoveGameplayTag",1,sizeof(FName));
    for (auto* call:{give,take}) {
        if (!call || !actor->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return false;
        auto* p=scalar(call,L"Tag",L"StructProperty",sizeof(FName),call->GetParmsSize());
        auto* type=p ? static_cast<FStructProperty*>(p)->GetStruct().Get() : nullptr;
        if (!usable(type) || type->GetPathName()!=L"/Script/GameplayTags.GameplayTag" ||
            !scalar(type,L"TagName",L"NameProperty",sizeof(FName),sizeof(FName))) return false;
    }
    FName arg=name;
    actor->ProcessEvent(add?give:take,&arg);
    return true;
}

static std::optional<bool> watch_hidden(AActor* enemy,AActor* candidate) {
    auto* call=function(L"/Script/MadeInAbyss.MIAEnemyBase:IsSneaking",2,24);
    if (!call || !usable(candidate) || !usable(enemy) || !enemy->IsA(static_cast<UClass*>(call->GetOuterPrivate())))
        return {};
    auto* in=scalar(call,L"TargetActor",L"ObjectProperty",sizeof(AActor*),call->GetParmsSize());
    auto* out=scalar(call,L"ReturnValue",L"BoolProperty",1,call->GetParmsSize());
    if (!in || !out) return {};
    alignas(16) std::array<std::byte,24> args{};
    *in->ContainerPtrToValuePtr<AActor*>(args.data())=candidate;
    enemy->ProcessEvent(call,args.data());
    return static_cast<FBoolProperty*>(out)->GetPropertyValueInContainer(args.data());
}

bool watch_remove_tags() {
    bool clean=true;
    for (unsigned i=0;i<2;++i) if (watch_.added[i]) {
        auto* actor=static_cast<AActor*>(watch_.humans[i].Get());
        if (!usable(actor)) { watch_.added[i]=false; clean=false; continue; }
        const auto present=checkpoint_player_tag(actor,SmokeTag);
        if (!present || (*present && !watch_tag(actor,false))) { clean=false; continue; }
        watch_.added[i]=false; // Never remove a second stack added by another source.
        if (checkpoint_player_tag(actor,SmokeTag)!=false) clean=false;
    }
    return clean;
}

void watch_release() {
    if (thread!=GetCurrentThreadId() || spec.scenario!="arena_party") return;
    const bool leased=watch_.armed || guest_spawn_native::arena_watch || watch_.return_due || watch_.added[0] || watch_.added[1];
    guest_spawn_native::arena_watch=false;
    watch_.armed=false;
    if (!leased) return;
    const bool clean=watch_remove_tags();
    auto* actor=static_cast<AActor*>(watch_.moved.Get());
    const bool restored=!watch_.return_due || (usable(actor) && actor==localPawn.Get() && actor==player() &&
        usable(actor->GetWorld()) && encounter_move(actor,actor->GetWorld(),actor,watch_.origin));
    watch_.return_due=false;
    watch_.moved=FWeakObjectPtr{};
    record("companion_guard_release","\"tags_restored\":"+obs_b(clean)+",\"returned\":"+obs_b(restored));
    if (!clean || !restored) reject("spectator cleanup unconfirmed");
}

// Read the compact native result independently of the slot array. An offered
// loan, parked pawn or rendered double is never proof of a second live AI.
bool watch_party(AActor* pawn,UWorld* world) {
    auto* mode=stock_party_mode(pawn,world);
    const auto* slots=stock_party_slots(mode);
    if (!slots || *static_cast<AActor* const*>(slots->GetData())!=pawn) return false;
    const auto target=bridge.impl_->guest_targets.active_target(Guest);
    if (!target || target->map!=spec.map || !usable(target->pawn) || target->pawn->GetWorld()!=world) return false;
    auto* own=encounter_party_member(pawn,world,0,encounter_.companion_id);
    AActor* loan{};
    for (const auto& binding:bridge.impl_->live_support.links) {
        const auto& k=binding.key;
        if (!k.token || k.phase!=SupportPhase::state || k.peer!=Guest || k.map!=spec.map ||
            k.appearance!=target->appearance || k.slot || !k.instance || !k.id || binding.parked.count()) continue;
        auto* actor=static_cast<AActor*>(binding.pawn.Get());
        if (!usable(actor) || loan || !bridge.impl_->live_support.observed_loan(actor,pawn,world) ||
            animation_field<int>({actor->GetClassPrivate(),actor},L"SupporterID",L"IntProperty")!=k.id) return false;
        loan=actor;
    }
    if (!own || !loan || own==loan) return false;
    const std::array members{pawn,target->pawn,own,loan};
    for (unsigned i=0;i<2;++i) {
        auto* actor=members[i+2];
        auto* controller=object_field(actor,L"Controller");
        auto* brain=object_field(controller,L"BrainComponent");
        if (actor->GetWorld()!=world || object_field(controller,L"Pawn")!=actor || hp(actor)<=0.f ||
            enemy_flag(actor,L"bHidden")!=false || !actor->GetActorEnableCollision() ||
            bird_curse_flag(brain,L"/Script/AIModule.BrainComponent:IsRunning")!=true ||
            bird_curse_flag(brain,L"/Script/AIModule.BrainComponent:IsPaused")!=false) return false;
        if (watch_.armed && (watch_.humans[i].Get()!=members[i] || watch_.allies[i].Get()!=actor)) return false;
    }
    auto* call=function(L"/Script/MadeInAbyss.MIAGameModeBase:GetParty",3,48);
    if (!call || !mode->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return false;
    const auto size=call->GetParmsSize();
    auto* list=scalar(call,L"Actors",L"ArrayProperty",sizeof(FScriptArray),size);
    auto* inner=list?static_cast<FArrayProperty*>(list)->GetInner():nullptr;
    auto* count=scalar(call,L"ReturnValue",L"IntProperty",sizeof(int),size);
    if (!inner || inner->GetClass().GetFName().ToString()!=L"ObjectProperty" || inner->GetElementSize()!=sizeof(AActor*) ||
        !count || !scalar(call,L"bPlayerOnly",L"BoolProperty",1,size)) return false;
    alignas(16) std::array<std::byte,48> frame{};
    mode->ProcessEvent(call,frame.data());
    const auto release=[](FScriptArray* rows){rows->Empty(0,sizeof(AActor*),alignof(AActor*));};
    std::unique_ptr<FScriptArray,decltype(release)> rows(list->ContainerPtrToValuePtr<FScriptArray>(frame.data()),release);
    if (rows->Num()!=4 || rows->Max()<4 || *count->ContainerPtrToValuePtr<int>(frame.data())!=4) return false;
    const auto* items=static_cast<AActor* const*>(rows->GetData());
    if (!items || !std::is_permutation(members.begin(),members.end(),items)) return false;
    if (!watch_.armed) for (unsigned i=0;i<2;++i) {
        watch_.humans[i]=enemy_identity(members[i]);
        watch_.allies[i]=enemy_identity(members[i+2]);
        if (watch_.humans[i].Get()!=members[i] || watch_.allies[i].Get()!=members[i+2]) return false;
    }
    return true;
}

bool watch_outside(UWorld* world,const Pose& p) {
    if (!finite(p)) return false;
    StockSpawnTerritory territory;
    for (unsigned i=0;i<arena_count();++i) {
        if (watch_.defeated[i]) continue;
        auto* source=arena_source(world,i);
        auto* actor=encounter_subject(i);
        if (!source || !actor || !territory.contains(source,actor_pose(source)) || territory.contains(source,p)) return false;
        const auto mob=actor_pose(actor);
        // The host checks both real Party pawns. The guest's mesh is only a
        // preliminary positioning aid, never the authority on target range.
        const float limit=std::max(GuestThreatRadius,watch_.reach[i]+150.f);
        if (!finite(mob) || std::hypot(p.x-mob.x,p.y-mob.y)<=limit) return false;
    }
    return true;
}
bool watch_guest_outside(UWorld* world) {
    auto* proxy=static_cast<AActor*>(watch_.humans[1].Get());
    return usable(proxy) && proxy->GetWorld()==world && watch_outside(world,actor_pose(proxy));
}

bool watch_retreat(AActor* pawn,UWorld* world) {
    auto* focus=encounter_subject(arena_focus());
    if (!focus || !encounter_pawn(pawn,world)) return false;
    const auto at=actor_pose(focus);
    watch_.origin=actor_pose(pawn);
    const auto yaw=std::atan2(watch_.origin.y-at.y,watch_.origin.x-at.x);
    for (float r:{2250.f,2600.f,3100.f}) for (int k=0;k<12;++k) {
        const auto a=yaw+float(k)*30.f*DegreesToRadians;
        Pose goal{at.x+r*std::cos(a),at.y+r*std::sin(a),watch_.origin.z,
                  std::remainder(a/DegreesToRadians+180.f,360.f)};
        auto p=encounter_floor(pawn,pawn,goal);
        if (!p || !watch_outside(world,*p)) continue;
        bool clear=true;
        if (!for_each_stock_actor(pawn,world,L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_MapChange.BP_GM_MapChange_C",
            [&](AActor* gate){
                if (gap(*p,actor_pose(gate))<925.f) clear=false;
                if (const auto box=actor_box(gate);box && box_distance_squared(*box,{p->x,p->y,p->z})<540.f*540.f) clear=false;
            },placement_world) || !clear) continue;
        watch_.moved=enemy_identity(pawn);
        if (watch_.moved.Get()!=pawn) return false;
        watch_.return_due=true;
        if (!encounter_target(pawn,world,pawn,*p,"spectator")) return false;
        encounter_orient(pawn,at);
        return watch_outside(world,actor_pose(pawn));
    }
    return false;
}

std::string watch_identity(unsigned i) const {
    return "\"focus_index\":"+to_string(i)+",\"actor_id\":"+jsonq(watch_.enemy_ids[i])+
        ",\"enemy_id\":"+to_string(encounter_.subjects[i].network);
}

// A supporter can follow a spectator out of the encounter without losing its
// controller or Party seat. Check actual stock actors, including both allies in
// a shared fight. Visibility and distance establish exposure, never an attack.
bool watch_exposure(AActor* enemy,UWorld* world,unsigned i,unsigned j,ULONGLONG now,bool release) {
    auto& e=watch_.pair[i][j];
    auto* ally=static_cast<AActor*>(watch_.allies[j].Get());
    auto* source=authoritative_spawn_source(enemy,world);
    if (!usable(ally) || ally->GetWorld()!=world || !source || source!=arena_source(world,i)) return false;
    const auto body=actor_pose(enemy), companion=actor_pose(ally);
    if (!finite(body) || !finite(companion)) return false;
    const float distance=gap(body,companion), radius=watch_.exposure_radius[i];
    const bool inside=StockSpawnTerritory{}.contains(source,companion);
    const bool clear=stock_visibility(enemy,{body.x,body.y,body.z},{companion.x,companion.y,companion.z},
                                      std::array{enemy,ally});
    const bool exposed=inside && clear && distance<=radius;
    if (release) {
        e.enemy_start=body;
        e.ally_start=companion;
        e.started=exposed;
    }
    if (!release && !e.fled && (now-e.previous>350 || now-e.last_seen>350)) e.lost=true;
    if (exposed) {
        if (!e.exposed || now-e.previous>250) e.since=now;
        e.longest=std::max(e.longest,now-e.since);
        e.last_seen=now;
    }
    const float moved=gap(body,e.enemy_start), followed=gap(companion,e.ally_start);
    // Rescue an early separation only if the creature itself moved out of
    // range while its ally remained exposed at the original location.
    if (!exposed && e.started && !e.lost && inside && distance>radius &&
        gap(companion,e.enemy_start)<=radius && moved>=followed+120.f &&
        gap(body,e.ally_start)>=gap(e.enemy_start,e.ally_start)+120.f &&
        now-e.last_seen<=350 && now-e.previous<=250) e.fled=true;
    e.previous=now;
    e.exposed=exposed;
    record("companion_exposure",watch_identity(i)+",\"ally\":"+jsonq(j?"client_companion":"host_companion")+
        ",\"ally_id\":"+jsonq(entity_id(ally))+",\"release\":"+obs_b(release)+",\"exposed\":"+obs_b(exposed)+
        ",\"distance_cm\":"+obs_n(distance)+",\"reach_cm\":"+obs_n(radius)+",\"inside\":"+obs_b(inside)+
        ",\"unobstructed\":"+obs_b(clear)+",\"enemy_moved_cm\":"+obs_n(moved)+
        ",\"ally_moved_cm\":"+obs_n(followed)+",\"fled\":"+obs_b(e.fled));
    return !release || exposed;
}

bool watch_verify(AActor* pawn,UWorld* world,ULONGLONG now) {
    auto& w=watch_;
    const bool measuring=running() && elapsed()<spec.duration_ms;
    const bool release=measuring && !w.released;
    const bool sample=release || now>=w.next_check;
    if (!w.armed || !guest_spawn_native::arena_watch || (sample && !watch_party(pawn,world)) ||
        (w.request && (!watch_outside(world,actor_pose(pawn)) || !watch_guest_outside(world)))) {
        reject("live companion or spectator isolation lost"); return false;
    }
    if (sample) w.next_check=now+150;
    for (unsigned i=0;i<arena_count();++i) {
        if (w.defeated[i]) continue;
        auto* actor=encounter_subject(i);
        const auto health_now=hp(actor);
        if (actor && health_now==0.f && arena_.started) { w.defeated[i]=true; continue; }
        if (!actor || !(health_now>0.f)) { reject("enemy identity or health unavailable"); return false; }
        auto* controller=object_field(actor,L"Controller");
        const auto key=obs_key<UObject*>(controller,L"TargetActor");
        if (!key || object_field(controller,L"Pawn")!=actor) {
            reject("enemy target readback unavailable"); return false;
        }
        if (sample && measuring && bridge.impl_->enemy_mirror.live_enemy_id(actor)!=encounter_.subjects[i].network) {
            reject("enemy roster identity changed during companion test"); return false;
        }
        if (sample && measuring && !release) {
            auto* brain=object_field(controller,L"BrainComponent");
            if (bird_curse_flag(brain,L"/Script/AIModule.BrainComponent:IsRunning")!=true ||
                bird_curse_flag(brain,L"/Script/AIModule.BrainComponent:IsPaused")!=false ||
                !enemy_has_no_qte(actor)) {
                reject("enemy AI inactive or in a sequence"); return false;
            }
        }
        if (sample) for (auto& companion:w.allies) {
            if (watch_hidden(actor,static_cast<AActor*>(companion.Get()))!=false) {
                reject("a companion is concealed from native AI"); return false;
            }
        }
        const bool ally=*key && (*key==w.allies[0].Get() || *key==w.allies[1].Get());
        if (*key && !ally) {
            record("companion_target_violation","\"focus_index\":"+to_string(i)+",\"target_id\":"+jsonq(entity_id(*key)));
            reject("enemy selected a human or non-companion target"); return false;
        }
        if (ally && arena_count()==2 && *key!=w.allies[i].Get()) {
            reject("enemy selected the companion in the other encounter"); return false;
        }
        if (!w.request) for (auto& human:w.humans) {
            auto* body=static_cast<AActor*>(human.Get());
            if (!usable(body) || watch_hidden(actor,body)!=true || (sample && checkpoint_player_tag(body,SmokeTag)!=true)) {
                reject("enemy no longer ignores a spectator"); return false;
            }
        }
        if (sample || (ally && !w.targeted[i])) record("companion_target",watch_identity(i)+
            ",\"target_id\":"+jsonq(entity_id(*key))+",\"ally\":"+obs_b(ally)+",\"retreat\":"+obs_b(w.request));
        if (measuring) {
            for (unsigned j=0;j<2;++j) {
                if (arena_count()==2 && i!=j) continue;
                if (sample && !watch_exposure(actor,world,i,j,now,release)) {
                    reject("unverified companion position or exposure at release"); return false;
                }
                if (ally && *key==w.allies[j].Get()) w.pair[i][j].acquired=true;
            }
            ++w.samples[i];
            if (ally) w.targeted[i]=true;
        }
    }
    if (release) w.released=true;
    return true;
}

bool watch_prepare(AActor* pawn,UWorld* world,const Pose& partner,ULONGLONG now) {
    auto& w=watch_;
    if (!watch_party(pawn,world)) {
        if (now>=arena_.spawned_at+9500) reject("no active guest loan and two live supporter brains");
        return false;
    }
    if (!arena_ally(pawn,world,partner,true)) { reject("hosted companion placement refused"); return false; }
    for (unsigned i=0;i<arena_count();++i) {
        auto* mob=encounter_subject(i);
        auto* tree=mob?object_field(mob,L"BTAsset"):nullptr;
        if (!mob || !tree || !stock_party_target(mob) || stock_strength_sucker_target_candidate(mob) ||
            stock_splitjaw_target_candidate(mob) || stock_talon_bird_target_candidate(mob)) {
            reject("enemy lacks a supported party targeting service"); return false;
        }
        if (!reads_party_target(tree,&w.reach[i],&w.exposure_radius[i]) || w.exposure_radius[i]<=0.f) {
            reject("no verified native acquisition radius"); return false;
        }
        w.enemy_ids[i]=entity_id(mob);
    }
    w.armed=true;
    w.initial_hp=hp(pawn);
    record("companion_guard","\"verified\":true,\"host_player\":"+jsonq(entity_id(pawn))+
        ",\"host_ally\":"+jsonq(entity_id(w.allies[0].Get()))+
        ",\"guest_ally\":"+jsonq(entity_id(w.allies[1].Get()))+",\"guest_proxy\":"+jsonq(entity_id(w.humans[1].Get())));
    bool hidden=true;
    for (unsigned i=0;i<2;++i) {
        auto* body=static_cast<AActor*>(w.humans[i].Get());
        const auto prior=checkpoint_player_tag(body,SmokeTag);
        if (prior==false) w.added[i]=watch_tag(body,true);
        if (!prior || checkpoint_player_tag(body,SmokeTag)!=true) hidden=false;
        for (unsigned k=0;k<arena_count();++k)
            if (watch_hidden(encounter_subject(k),body)!=true) hidden=false;
    }
    if (hidden) {
        record("spectator_mode","\"mode\":\"smoke\",\"both_confirmed\":true");
        return watch_verify(pawn,world,now);
    }
    if (!watch_remove_tags()) { reject("smoke tag cleanup unconfirmed"); return false; }
    for (unsigned i=0;i<arena_count();++i) {
        record("spectator_range","\"focus_index\":"+to_string(i)+",\"reach_cm\":"+to_string(w.reach[i]));
    }
    if (!watch_retreat(pawn,world)) {
        reject("no verified smoke cover or safe spectator position"); return false;
    }
    w.request=true; w.deadline=now+3000;
    send(Step::withdraw);
    return false;
}

bool watch_tick(AActor* pawn,UWorld* world,ULONGLONG now) {
    auto& w=watch_;
    if (guest && w.request && !w.ack) {
        if (!watch_retreat(pawn,world)) { reject("guest spectator placement refused"); return false; }
        w.ack=true; send(Step::withdrawn);
    }
    if (!encounter_.ready) return true;
    if (guest && !w.armed) { w.initial_hp=hp(pawn); w.armed=true; }
    if (hp(pawn)<w.initial_hp || hp(pawn)<=0.f) { reject("human received damage in companion test"); return false; }
    return guest || watch_verify(pawn,world,now);
}

void watch_finish() {
    if (spec.scenario!="arena_party") return;
    watch_release();
    if (!guest) for (unsigned i=0;i<arena_count();++i) {
        if (!watch_.samples[i]) reject("no active target readback");
        ULONGLONG observed=spec.duration_ms;
        bool fled=false;
        for (unsigned j=0;j<2;++j) {
            if (arena_count()==2 && i!=j) continue;
            const auto& e=watch_.pair[i][j];
            if (!e.started || (!e.acquired && !e.fled && (e.lost || e.longest<750)))
                reject("insufficient companion exposure for a negative observation");
            observed=std::min(observed,e.longest);
            fled|=e.fled;
        }
        if (reason.empty()) record("companion_outcome",watch_identity(i)+
            ",\"exposure_verified\":true,\"exposure_ms\":"+to_string(observed)+",\"fled\":"+obs_b(fled)+
            ",\"samples\":"+to_string(watch_.samples[i])+",\"acquired\":"+obs_b(watch_.targeted[i])+
            ",\"outcome\":"+jsonq(watch_.targeted[i]?"companion_acquired":"no_target_observed"));
    }
}

// A temporary guest pawn can be refilled before the next observation.
void watch_damage(UObject* actor,UFunction* event,void* args) {
    if (!watch_.armed || !args || !usable(actor) ||
        (actor!=localPawn.Get() && actor!=watch_.humans[1].Get())) return;
    static const FName damaged(L"OnDamaged",FNAME_Add);
    if (event->GetNamePrivate()!=damaged || event->GetNumParms()!=5 ||
        actor->GetFunctionByNameInChain(L"OnDamaged")!=event) return;
    auto* amount=scalar(event,L"damageAmount",L"FloatProperty",sizeof(float),event->GetParmsSize());
    if (!amount || !std::isfinite(*amount->ContainerPtrToValuePtr<float>(args)) ||
        *amount->ContainerPtrToValuePtr<float>(args)>0.f) {
        record("spectator_damage","\"actor_id\":"+jsonq(entity_id(actor)));
        reject("positive or unreadable human damage during companion test");
    }
}
