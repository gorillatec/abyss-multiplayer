// Included inside the test driver's Drive. A request selects a pre-approved case,
// never an actor type or transform received from the other process.
struct EncounterSubject {
    FWeakObjectPtr actor;
    std::uint32_t network{};
    bool activation_attempted{}, activated{}, observed{}, linked{};
};
struct EncounterState {
    struct Birth { FWeakObjectPtr handle; ULONGLONG clock; Pose pose; };
    std::vector<Birth> begun;
    std::array<EncounterSubject, 2> subjects;
    FWeakObjectPtr player;
    Pose entrance, approach;
    ULONGLONG arrived{}, next_check{};
    bool staged{}, ready{}, placed{}, requested{}, retreated{}, returned{}, held{}, advanced{};
    unsigned swing{};
    ULONGLONG release_at{};
    int companion_id{};
} encounter_;

void encounter_reset() { encounter_ = {}; }
bool encounter_ready() const { return encounter_.ready; }
bool encounter_client_side() const {
    return guest || (baseline && (spec.scenario == "client" || spec.scenario == "client_companion"));
}
const char* encounter_player_role() const { return encounter_client_side() ? "client" : "host"; }
const char* encounter_companion_role() const { return encounter_client_side() ? "client_companion" : "host_companion"; }
AActor* encounter_subject(std::size_t subject_index) const {
    if (subject_index >= encounter_.subjects.size()) return nullptr;
    auto* actor = static_cast<AActor*>(encounter_.subjects[subject_index].actor.Get());
    return usable(actor) ? actor : nullptr;
}

static std::string encounter_xyz(const Pose& p) {
    return "[" + std::to_string(p.x) + "," + std::to_string(p.y) + "," + std::to_string(p.z) + "]";
}

static float encounter_distance(const Pose& a, const Pose& b) {
    return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z);
}

bool encounter_pawn(AActor* pawn,UWorld* world) {
    return usable(world) && usable(pawn) && pawn == player() && pawn->GetWorld() == world &&
           PeerHealthHud::living(pawn) && safe_seed();
}

// Arrival can create stock residents before a poll or screenshot is possible.
// The actor's weak identity must survive into our exact placement check.
void encounter_begin(AActor* actor) {
    if (!approved || !usable(actor) || (phase!=Phase::travel && phase!=Phase::arrival && phase!=Phase::play)) return;
    auto* cls=actor->GetClassPrivate();
    if (!usable(cls)) return;
    for (std::size_t i=0;i<(spec.group=="mixed"?2u:1u);++i) {
        const auto& site=i?spec.secondary:spec.primary;
        if (site.class_path.empty() || !site.class_path.ends_with(cls->GetName()) ||
            cls->GetPathName()!=site.class_path || encounter_.begun.size()>=64) continue;
        auto* world=actor->GetWorld();
        if (!usable(world) || travel_level(world->GetPathName().substr(0,world->GetPathName().find(L'.')))!=spec.level) continue;
        FWeakObjectPtr id;id=actor;
        if (id.Get()!=actor) continue;
        const auto p=actor_pose(actor);
        if (!finite(p)) continue;
        const auto clock=GetTickCount64();
        encounter_.begun.push_back({id,clock,p});
        record("native_begin","\"mob\":"+jsonq(site.mob)+",\"actor_id\":"+jsonq(entity_id(actor))+
               ",\"index\":"+std::to_string(i)+",\"request_id\":"+std::to_string(spec.request)+
               ",\"origin\":"+jsonq(spec.origin)+",\"position\":"+encounter_xyz(p)+",\"yaw\":"+std::to_string(p.yaw)+
               ",\"loaded_placement\":"+(actor->HasAnyFlags(RF_WasLoaded)?"true":"false"),true);
        return;
    }
}

// The stock loader constructs party members on map entry. Slots 0..2 correspond
// to EVENT_SUPPORTER_1..3 in ASEventFlags.as. Only the disposable profile is used.
bool encounter_prepare(AActor* pawn, UWorld* world) {
    if (!approved || !encounter_pawn(pawn,world)) return false;
    if (spec.scenario!="host" && spec.scenario!="client" && spec.scenario!="host_companion" &&
        spec.scenario!="client_companion" && spec.scenario!="mixed" && !spec.arena()) return false;
    using namespace checkpoint_native;
    auto* game = object_field(world,L"OwningGameInstance");
    if (!usable(game)) return false;
    auto* list = stock_array(object_record(game),L"HiredSupporter",IntType,4,MaxSavedCompanions);
    auto* event_values = stock_array_view(game,L"EventValues",L"IntProperty",4,4096);
    auto ids_to_load = ids(list);
    if (!event_values || event_values->Num() < 5 || ids_to_load.size() < 3) return false;
    const bool party = spec.scenario == "mixed" || spec.scenario == "arena_party" || spec.scenario == encounter_companion_role();
    encounter_.companion_id = party ? (encounter_client_side() ? 9 : 3) : 0;
    ids_to_load[1] = !guest && spec.primary.spawn == "party" ? spec.primary.supporter_id : 0;
    ids_to_load[2] = !guest && spec.group == "mixed" && spec.secondary.spawn == "party" ? spec.secondary.supporter_id : 0;
    // Named supporters have global stock references. Never load one identity twice.
    for (int candidate : encounter_client_side() ? std::array{9,11,5} : std::array{3,10,6}) {
        if (party && ids_to_load[1]!=candidate && ids_to_load[2]!=candidate) {
            encounter_.companion_id=candidate; break;
        }
    }
    ids_to_load[0]=encounter_.companion_id;
    for (unsigned i = 0; i < 3; ++i)
        if (ids_to_load[i] < 0 || ids_to_load[i] > 999 ||
            (ids_to_load[i] && !stock_companion_id(static_cast<std::uint16_t>(ids_to_load[i])))) return false;
    if (!set_companions(game,list,ids_to_load)) return false;
    event_values = stock_array_view(game,L"EventValues",L"IntProperty",4,4096);
    if (!event_values || event_values->Num() < 5) return false;
    std::copy_n(ids_to_load.begin(),3,static_cast<int32_t*>(event_values->GetData()) + 2);
    return true;
}

static AActor* encounter_site_actor(UWorld* world, const std::wstring& path) {
    if (path.empty()) return nullptr;
    auto* object = find(path.c_str());
    auto* cls = static_cast<UClass*>(find(L"/Script/Engine.Actor"));
    if (!usable(object) || !usable(cls) || !object->IsA(cls) || object->GetWorld() != world ||
        object->GetPathName() != path || !object->HasAnyFlags(RF_WasLoaded)) return nullptr;
    return static_cast<AActor*>(object);
}

// Use the engine's normal teleport and reject a displaced landing. Reset the
// player's ascent reference after setup so positioning cannot supply combat damage.
bool encounter_move(AActor* pawn,UWorld* world,AActor* target,Pose goal) {
    if (!encounter_pawn(pawn,world) || !usable(target) || target->GetWorld() != world || !finite(goal) ||
        std::abs(goal.yaw)>360.f || std::abs(goal.x)>500000.f || std::abs(goal.y)>500000.f ||
        std::abs(goal.z)>500000.f || !PeerHealthHud::living(target)) return false;
    const auto kill = stock_kill_z(world);
    if (!kill || goal.z <= *kill + 180.f) return false;
    goal.yaw=std::remainder(goal.yaw,360.f);
    if (!target->K2_TeleportTo({goal.x,goal.y,goal.z},{0.,goal.yaw,0.})) return false;
    const auto actual = actor_pose(target);
    if (!finite(actual) || encounter_distance(actual,goal)>70.f) return false;
    return target != pawn || menu_ui::set(pawn,L"/Script/MadeInAbyss.MIAPlayerBase:ASResetLocationInfo",L"Location",
                                           L"StructProperty",std::array<float,3>{actual.x,actual.y,actual.z});
}

bool encounter_start(AActor* pawn,UWorld* world) {
    if (!encounter_pawn(pawn,world) || !spec.primary.valid) return false;
    auto gate = encounter_client_side() ? spec.primary.remote_gate : spec.primary.gate;
    if (gate.empty()) gate = spec.primary.gate;
    if (gate.empty()) return false;
    const auto asset = world->GetPathName();
    if (!gate.starts_with(L"/Game/")) gate = asset + L":PersistentLevel." + gate;
    if (!gate.starts_with(asset + L":PersistentLevel.")) return false;
    auto* start = encounter_site_actor(world,gate);
    auto* type = static_cast<UClass*>(find(L"/Script/Engine.PlayerStart"));
    if (!start || !usable(type) || !start->IsA(type)) return false;
    auto& run = encounter_;
    run.entrance = actor_pose(start);
    if (!finite(run.entrance) || (encounter_distance(actor_pose(pawn),run.entrance)>145.f &&
        !encounter_move(pawn,world,pawn,run.entrance))) return false;
    run.player = enemy_identity(pawn);
    run.arrived = GetTickCount64();
    run.staged = run.player.Get() == pawn;
    record("encounter_staged","\"gate\":"+jsonq(item_name(gate))+",\"position\":"+encounter_xyz(actor_pose(pawn))+
           ",\"seed\":"+std::to_string(spec.seed)+",\"single_player_surrogate\":"+
           (baseline && encounter_client_side() ? "true":"false")+",\"single_player_one_human\":"+(baseline?"true":"false"));
    return run.staged;
}

AActor* encounter_party_member(AActor* pawn,UWorld* world,int slot_index,int id) {
    auto* slots = stock_party_slots(stock_party_mode(pawn,world));
    if (!slots || !id || slot_index<0 || slot_index+1>=slots->Num()) return nullptr;
    auto* list = static_cast<UObject* const*>(slots->GetData());
    auto* member = list && list[0]==pawn ? list[slot_index+1] : nullptr;
    auto* type = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAAISupporterBase"));
    if (!usable(member) || !usable(type) || !member->IsA(type) || member->GetWorld() != world) return nullptr;
    const AnimRow captured{member->GetClassPrivate(),member};
    if (animation_field<int>(captured,L"SupporterID",L"IntProperty")!=id ||
        animation_field<int>(captured,L"Index",L"IntProperty")!=slot_index) return nullptr;
    return static_cast<AActor*>(member);
}

bool encounter_summon(AActor* member,AActor* leader) {
    if (!member || !PeerHealthHud::living(member)) return false;
    if (enemy_flag(member,L"bHidden") == true) {
        auto* show = function(L"/Script/MadeInAbyss.MIAAISupporterBase:ShowAndTeleport",1,8);
        if (!show || !member->IsA(static_cast<UClass*>(show->GetOuterPrivate()))) return false;
        auto* dest = scalar(show,L"Target",L"ObjectProperty",sizeof(UObject*),show->GetParmsSize());
        if (!dest) return false;
        alignas(16) std::array<std::byte,8> args{};
        *dest->ContainerPtrToValuePtr<UObject*>(args.data()) = leader;
        member->ProcessEvent(show,args.data());
    }
    return usable(member) && !enemy_flag(member,L"bHidden").value_or(true) && member->GetActorEnableCollision();
}

// Resolve only a plan's exact world-local asset or a living member of that
// spawner. The actor is never synthesized from a network-provided class name.
AActor* encounter_native(AActor* pawn, UWorld* world, const Site& site, std::size_t i) {
    auto& selected = encounter_.subjects[i];
    auto* location = encounter_site_actor(world,site.placement);
    auto* match = static_cast<AActor*>(nullptr);
    float distance = 0.f;
    const auto consider = [&](AActor* actor) {
        if (!usable(actor) || actor->GetWorld() != world || actor->GetClassPrivate()->GetPathName()!=site.class_path ||
            enemy_flag(actor,L"bHidden")!=false || actor==encounter_subject(1-i)) return;
        const auto actual = actor_pose(actor);
        if (!finite(actual)) return;
        const float d = encounter_distance(actual,site.spawn_pose);
        if (!match || d<distance) { match=actor; distance=d; }
    };
    if (site.spawn=="player") consider(pawn);
    else if (site.spawn=="party") {
        auto* member=encounter_party_member(pawn,world,int(i)+1,site.supporter_id);
        if (member && encounter_summon(member,pawn)) consider(member);
    } else if (location) {
        auto* spawner=static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIASpawnBase"));
        if (usable(spawner) && location->IsA(spawner)) {
            auto* residents=stock_spawned_enemies(location);
            if (residents) {
                auto* entries=static_cast<AActor* const*>(residents->GetData());
                for (int n=0; n<residents->Num(); ++n) consider(entries[n]);
            }
            if (!match && !baseline && spec.origin=="host" && running() && !selected.activation_attempted && session.local_enemy_owner() &&
                site.spawn=="ordinary" && ordinary_spawner(location,world) &&
                requested_guest_spawn_status(location,false)==RequestedSpawnStatus::queued) {
                selected.activation_attempted=true;
                selected.activated=activate_guest_spawn(location);
                record("spawn_queue","\"mob\":"+jsonq(site.mob)+",\"placement\":"+jsonq(item_name(site.placement))+
                       ",\"accepted\":"+(selected.activated?"true":"false"));
            }
        } else if (site.spawn=="fish") {
            auto* fish=static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAFishSpawn"));
            if (usable(fish) && location->IsA(fish)) {
                auto* list=stock_array_view(location,L"SpawnedList",L"ObjectProperty",sizeof(UObject*));
                if (list) {
                    auto* entries=static_cast<AActor* const*>(list->GetData());
                    for (int n=0;n<list->Num();++n) consider(entries[n]);
                }
            }
        } else consider(location);
    }
    return match;
}

// The pre-travel handshake authorizes loading a map. A distinct production
// notice can request activation of an existing queue from inside its territory.
// No peer supplies a transform, class, spawn count or direct creation call.
void encounter_request(AActor* pawn,UWorld* world,const Site& site) {
    if (!guest || baseline || spec.origin!="client" || site.spawn!="ordinary") return;
    auto* location=encounter_site_actor(world,site.placement);
    const bool inside=location && ordinary_spawner(location,world) && StockSpawnTerritory{}.contains(location,actor_pose(pawn));
    const auto token=inside?guest_spawn_placement_key(location):0;
    const bool submitted=token && session.submit_spawn_request(token);
    record("stock_spawn_request","\"mob\":"+jsonq(site.mob)+",\"placement\":"+jsonq(item_name(site.placement))+
           ",\"placement_key\":"+to_string(token)+
           ",\"inside\":"+(inside?"true":"false")+",\"submitted\":"+(submitted?"true":"false"));
}

// Match the actual inert body the client draws. Receiving a roster entry alone
// cannot establish that it exists locally. Ambiguous matches stay unconfirmed.
AActor* encounter_visual(UWorld* world,const Site& site,std::size_t i) {
    if (site.spawn=="player") {
        const auto& avatars=bridge.impl_->proxies;
        const auto host=avatars.find(session.host_id());
        if (host==avatars.end()) return nullptr;
        auto* body=static_cast<AActor*>(host->second.actor.Get());
        return usable(body) && body->GetWorld()==world ? body : nullptr;
    }
    if (site.spawn=="party") {
        for (const auto& peer:session.visible_remotes()) {
            if (peer.peer!=session.host_id() || peer.map!=spec.map || i+1>=peer.companions.size()) continue;
            const auto& subject=peer.companions[i+1];
            if (!subject.instance || subject.stock_id!=site.supporter_id) continue;
            auto* body=bridge.impl_->companion_display.swoop_target(peer,i+1).first;
            if (usable(body) && body->GetWorld()==world) return body;
        }
        return nullptr;
    }
    const auto& view=session.visible_enemies();
    if (view.map!=spec.map) return nullptr;
    AActor* visual{};
    std::uint32_t id{};
    float nearest{};
    if (site.spawn=="fish") {
        auto* school=encounter_site_actor(world,site.placement);
        if (!school || site.mesh.empty()) return nullptr;
        const auto center=actor_pose(school);
        if (!finite(center)) return nullptr;
        for (const auto& row:view.enemies) {
            if (!row.id || !finite(row.pose) || row.mesh!=site.mesh || !stock_fish_mesh(row.mesh)) continue;
            const float distance=encounter_distance(center,row.pose);
            if (distance>1500.f || (visual && nearest<=distance)) continue;
            auto* body=bridge.impl_->enemy_mirror.visual_enemy(row.id,world);
            if (!usable(body) || body==encounter_subject(1-i)) continue;
            visual=body;id=row.id;nearest=distance;
        }
        if (visual) encounter_.subjects[i].network=id;
        return visual;
    }
    for (const auto& row:view.enemies) {
        if (!row.id || row.health.current<=0.f || !finite(row.pose)) continue;
        if (row.spawn_anchor) {
            if (row.spawn_anchor->placement!=item_name(site.placement) ||
                row.spawn_anchor->enemy_class!=item_name(site.class_path)) continue;
        } else if (site.mesh.empty() || row.mesh!=site.mesh || site.spawn_pose==Pose{} ||
                   encounter_distance(row.pose,site.spawn_pose)>650.f) continue;
        auto* body=bridge.impl_->enemy_mirror.visual_enemy(row.id,world);
        if (!usable(body) || body==encounter_subject(1-i)) continue;
        const auto distance=encounter_distance(row.pose,site.spawn_pose);
        if (!visual || distance<nearest) { visual=body;id=row.id;nearest=distance; }
    }
    if (visual) encounter_.subjects[i].network=id;
    return visual;
}

void encounter_observe(AActor* pawn,UWorld* world,std::size_t i) {
    auto& selected=encounter_.subjects[i];
    const auto& site=i?spec.secondary:spec.primary;
    if (!site.valid || selected.linked) return;
    AActor* actor=encounter_subject(i);
    if (!selected.observed) {
        actor=guest?encounter_visual(world,site,i):encounter_native(pawn,world,site,i);
        if (!actor) return;
        selected.actor=enemy_identity(actor);
        if (selected.actor.Get()!=actor) return;
    }
    if (!actor || actor->GetWorld()!=world) return;
    if (!guest && !baseline) selected.network=bridge.impl_->enemy_mirror.live_enemy_id(actor);
    if (selected.observed && !selected.network) return;
    const auto p=actor_pose(actor);
    if (!finite(p)) return;
    const auto callback=std::ranges::find_if(encounter_.begun,[actor](const auto& birth){ return birth.handle.Get()==actor; });
    const bool began=callback!=encounter_.begun.end();
    auto* visual=object_field(actor,guest?L"SkeletalMeshComponent":L"Mesh");
    std::string fields="\"actor_id\":"+jsonq(entity_id(actor))+",\"mob\":"+jsonq(site.mob)+
          ",\"index\":"+std::to_string(i)+",\"enemy_id\":"+std::to_string(selected.network)+
          ",\"type\":"+jsonq(item_name(actor->GetClassPrivate()->GetPathName()))+
          ",\"placement\":"+jsonq(item_name(site.placement))+",\"source\":"+jsonq(guest?"visual":selected.activated?"queued":began?"native_begin":"resident")+
          ",\"binding\":"+jsonq(guest&&site.spawn=="fish"?"closest_school_candidate":guest?"network":"native")+
          ",\"position\":"+encounter_xyz(p)+",\"yaw\":"+std::to_string(p.yaw);
    fields+=",\"mesh_position\":"+obs_vec(visual,L"/Script/Engine.SceneComponent:K2_GetComponentLocation");
    if (began) fields+=",\"begin_clock_ms\":"+std::to_string(callback->clock)+",\"begin_position\":"+encounter_xyz(callback->pose);
    if (!guest && !(site.spawn_pose==Pose{})) fields+=",\"reference\":"+encounter_xyz(site.spawn_pose);
    if (!selected.observed) record("spawn_observed",fields,true);
    if (selected.network) record("spawn_link",fields);
    selected.observed=true;
    selected.linked=baseline||selected.network!=0||site.spawn=="party"||site.spawn=="player";
}

void encounter_orient(AActor* pawn,const Pose& p) {
    auto* pc=object_field(pawn,L"Controller");
    const auto here=actor_pose(pawn);
    if (!usable(pc) || !locally_controlled(pc) || !finite(here) || !finite(p)) return;
    const auto yaw=std::atan2(p.y-here.y,p.x-here.x)/DegreesToRadians;
    const auto pitch=std::atan2(p.z-here.z,std::hypot(p.x-here.x,p.y-here.y))/DegreesToRadians;
    menu_ui::set(pc,L"/Script/Engine.Controller:SetControlRotation",L"NewRotation",L"StructProperty",
                 std::array<float,3>{std::clamp(pitch-6.f,-55.f,50.f),yaw,0.f});
}

bool encounter_target(AActor* pawn,UWorld* world,AActor* target,const Pose& goal,const char* stage_name,bool visitor=false) {
    if (!target || !encounter_move(pawn,world,target,goal)) return false;
    const auto actual=actor_pose(target);
    const bool companion=target!=pawn;
    record("target_placed","\"actor_id\":"+jsonq(entity_id(target))+
           ",\"target_type\":"+jsonq(visitor?"client_companion":companion?encounter_companion_role():encounter_player_role())+
           ",\"physical_role\":"+jsonq(companion?(guest?"client_companion":"host_companion"):(guest?"client":"host"))+
           ",\"stage\":"+jsonq(stage_name)+",\"position\":"+encounter_xyz(actual)+
           ",\"requested\":"+encounter_xyz(goal)+",\"yaw\":"+std::to_string(actual.yaw));
    return true;
}

// Exercise the actual stock melee action. Damage, stamina, cooldown and hit
// resolution are all left to the game.
void encounter_input(AActor* pawn,bool press) {
    auto* action=pawn->GetFunctionByNameInChain(press?L"OnPressedR2":L"OnReleasedR2");
    if (!usable(action) || action->GetNumParms()!=1 || action->GetParmsSize()>8) return;
    auto* field=scalar(action,L"ReturnValue",L"BoolProperty",1,action->GetParmsSize());
    if (!field) return;
    alignas(8) std::array<std::byte,8> args{};
    pawn->ProcessEvent(action,args.data());
    encounter_.held=press;
    const unsigned focus=spec.arena()?arena_focus():0;
    record("attack_input","\"pressed\":"+std::string(press?"true":"false")+
           ",\"focus_index\":"+to_string(focus)+",\"target_id\":"+jsonq(entity_id(encounter_subject(focus)))+
           ",\"handled\":"+(static_cast<FBoolProperty*>(field)->GetPropertyValueInContainer(args.data())?"true":"false"));
}

// Use native navigation only when the historic observation was too far from
// a stock spawn to be an encounter. Candidate order is stable across both origins.
std::optional<Pose> encounter_approach(AActor* pawn,UWorld* world,const Site* alternate=nullptr,const Pose* live=nullptr) {
    const auto& s=alternate ? *alternate : spec.primary;
    const bool wildlife=s.spawn=="ordinary"||s.spawn=="resident"||s.spawn=="encounter";
    if (!live && !(s.approach==Pose{}) && (!wildlife || s.spawn_pose==Pose{} ||
         encounter_distance(s.approach,s.spawn_pose)<=550.f)) return s.approach;
    auto* source=encounter_site_actor(world,s.placement);
    if (!source || !encounter_pawn(pawn,world) || !wildlife) return {};
    auto* placement_type=static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIASpawnBase"));
    if (!usable(placement_type) || !source->IsA(placement_type)) return {};
    const auto center=actor_pose(source);
    const auto body=live?*live:s.spawn_pose==Pose{}?center:s.spawn_pose;
    const auto half=native_float(object_field(pawn,L"CapsuleComponent"),L"/Script/Engine.CapsuleComponent:GetScaledCapsuleHalfHeight");
    const auto kill=stock_kill_z(world);
    if (!kill || !half || !(*half>25.f && *half<160.f) || !finite(center) || !finite(body)) return {};
    auto* system=find(L"/Script/NavigationSystem.Default__NavigationSystemV1");
    auto* project=function(L"/Script/NavigationSystem.NavigationSystemV1:K2_ProjectPointToNavigation",7,96,true);
    if (!usable(system)||!project||project->GetOuterPrivate()!=system->GetClassPrivate()) return {};
    const auto n=project->GetParmsSize();
    using V=std::array<float,3>;
    auto* context=scalar(project,L"WorldContextObject",L"ObjectProperty",sizeof(UObject*),n);
    auto* point=scalar(project,L"Point",L"StructProperty",sizeof(V),n);
    auto* out=scalar(project,L"ProjectedLocation",L"StructProperty",sizeof(V),n);
    auto* extent=scalar(project,L"QueryExtent",L"StructProperty",sizeof(V),n);
    auto* ok=scalar(project,L"ReturnValue",L"BoolProperty",1,n);
    if (!context||!point||!out||!extent||!ok) return {};
    StockSpawnTerritory territory;
    const auto radius=stock_body_melee_limit(s.mesh)?405.f:185.f;
    const auto arc=float(1 + spec.seed%11)*DegreesToRadians;
    for (float r : {radius, radius+100.f, radius+250.f}) for (int k=0;k<8;++k) {
        const float a=body.yaw*DegreesToRadians+arc+float(k)*45.f*DegreesToRadians;
        alignas(16) std::array<std::byte,96> frame{};
        *context->ContainerPtrToValuePtr<UObject*>(frame.data())=pawn;
        *point->ContainerPtrToValuePtr<V>(frame.data())={body.x+r*std::cos(a),body.y+r*std::sin(a),(live?body.z:center.z)+85.f};
        *extent->ContainerPtrToValuePtr<V>(frame.data())={150.f,150.f,520.f};
        system->ProcessEvent(project,frame.data());
        if (!static_cast<FBoolProperty*>(ok)->GetPropertyValueInContainer(frame.data())) continue;
        const auto hit=*out->ContainerPtrToValuePtr<V>(frame.data());
        Pose p{hit[0],hit[1],hit[2]+*half+5.f,std::atan2(body.y-hit[1],body.x-hit[0])/DegreesToRadians};
        if (!finite(p)||p.z<*kill+220.f||std::hypot(body.x-p.x,body.y-p.y)<135.f||
            encounter_distance(p,body)>1000.f||!territory.contains(source,p)) continue;
        if (!stock_visibility(pawn,{p.x,p.y,p.z-*half+20.f},{p.x,p.y,p.z+*half+12.f},std::array{pawn}) ||
            stock_visibility(pawn,{p.x,p.y,p.z},{p.x,p.y,p.z-*half-75.f},std::array{pawn})) continue;
        bool clear=true;
        const bool scanned=for_each_stock_actor(pawn,world,
            L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_MapChange.BP_GM_MapChange_C",[&](AActor* gate){
                const auto position=actor_pose(gate);
                if (!finite(position) || encounter_distance(position,p)<925.f) clear=false;
                if (const auto box=actor_box(gate);box && box_distance_squared(*box,{p.x,p.y,p.z})<540.f*540.f) clear=false;
            },placement_world);
        if (!scanned || !clear) continue;
        record("approach_projected","\"position\":"+encounter_xyz(p)+",\"yaw\":"+std::to_string(p.yaw)+
              ",\"reference\":"+encounter_xyz(body)+",\"candidate\":"+std::to_string(k));
        return p;
    }
    return {};
}

// Candidate offsets use the same map-fixed heading on both machines. The
// physical pawn remains in the world as an independently observable target.
enum class Landing { Stage, Player, Ally, GuestAlly, Withdraw };
Pose encounter_goal(Landing which) const {
    auto goal=encounter_.approach;
    const float yaw=goal.yaw*DegreesToRadians;
    float back=0.f,side=0.f;
    const bool second=encounter_client_side(), mixed=spec.scenario=="mixed";
    const bool ally_case=spec.scenario=="host_companion" || spec.scenario=="client_companion";
    const bool focus=mixed ? !second : spec.scenario==encounter_player_role() || spec.scenario==encounter_companion_role();
    if (which==Landing::Stage) {back=320.f;side=focus?-160.f:160.f;}
    else if (which==Landing::Withdraw) {back=245.f;side=-155.f;}
    else if (which==Landing::Ally || which==Landing::GuestAlly) {
        if (mixed) {back=150.f;side=(second||which==Landing::GuestAlly)?87.f:-87.f;}
    }
    else if (mixed) {back=second?60.f:0.f;side=second?160.f:-160.f;}
    else if (ally_case) {back=focus?262.f:300.f;side=focus?-158.f:158.f;}
    else if (!focus) {back=286.f;side=153.f;}
    goal.x-=back*std::cos(yaw)+side*std::sin(yaw);
    goal.y+=side*std::cos(yaw)-back*std::sin(yaw);
    const auto& origin=spec.primary.spawn_pose;
    if (!(origin==Pose{})) goal.yaw=std::atan2(origin.y-goal.y,origin.x-goal.x)/DegreesToRadians;
    return goal;
}

// Project an offset onto a walkable surface with the stock Pawn collision profile.
// Never alter a native spawner, move the selected monster or repair evidence.
std::optional<Pose> encounter_floor(AActor* pawn,AActor* subject,Pose candidate) {
    using V=std::array<float,3>;
    const auto height=native_float(object_field(subject,L"CapsuleComponent"),
                                    L"/Script/Engine.CapsuleComponent:GetScaledCapsuleHalfHeight");
    auto* lib=find(L"/Script/Engine.Default__KismetSystemLibrary");
    auto* type=static_cast<UScriptStruct*>(find(L"/Script/Engine.HitResult"));
    auto* trace=function(L"/Script/Engine.KismetSystemLibrary:LineTraceSingleByProfile",13,512,true);
    if (!usable(lib)||!usable(type)||!trace||trace->GetOuterPrivate()!=lib->GetClassPrivate()||
        !height||!(*height>25.f&&*height<155.f)||!finite(candidate)) return {};
    const auto n=trace->GetParmsSize();
    auto* ctx=scalar(trace,L"WorldContextObject",L"ObjectProperty",sizeof(UObject*),n);
    auto* from=scalar(trace,L"Start",L"StructProperty",sizeof(V),n);
    auto* to=scalar(trace,L"End",L"StructProperty",sizeof(V),n);
    auto* profile_field=scalar(trace,L"ProfileName",L"NameProperty",sizeof(FName),n);
    auto* ignore=scalar(trace,L"bIgnoreSelf",L"BoolProperty",1,n);
    auto* hit=enemy_hit_result(trace,L"OutHit",type);
    auto* success=scalar(trace,L"ReturnValue",L"BoolProperty",1,n);
    auto* point=scalar(type,L"ImpactPoint",L"StructProperty",sizeof(V),type->GetStructureSize());
    auto* normal=scalar(type,L"ImpactNormal",L"StructProperty",sizeof(V),type->GetStructureSize());
    static const FName profile_name(L"Pawn",FNAME_Find);
    if (!ctx||!from||!to||!profile_field||!ignore||!hit||!success||!point||!normal||profile_name==FName{}) return {};
    alignas(16) std::array<std::byte,512> args{};
    *ctx->ContainerPtrToValuePtr<UObject*>(args.data())=subject;
    *from->ContainerPtrToValuePtr<V>(args.data())={candidate.x,candidate.y,candidate.z+70.f};
    *to->ContainerPtrToValuePtr<V>(args.data())={candidate.x,candidate.y,candidate.z-265.f};
    *profile_field->ContainerPtrToValuePtr<FName>(args.data())=profile_name;
    static_cast<FBoolProperty*>(ignore)->SetPropertyValueInContainer(args.data(),true);
    lib->ProcessEvent(trace,args.data());
    if (!static_cast<FBoolProperty*>(success)->GetPropertyValueInContainer(args.data())) return {};
    auto* outcome=hit->ContainerPtrToValuePtr<void>(args.data());
    const auto floor=*point->ContainerPtrToValuePtr<V>(outcome);
    const auto slope=*normal->ContainerPtrToValuePtr<V>(outcome);
    if (!(slope[2]>=.77f && slope[2]<=1.01f && std::abs(floor[2]+*height-candidate.z)<=155.f)) return {};
    if (!stock_visibility(pawn,{candidate.x,candidate.y,floor[2]+18.f},
        {candidate.x,candidate.y,floor[2]+*height*2.f+10.f},std::array{pawn,subject})) return {};
    candidate.z=floor[2]+*height+4.f;
    return candidate;
}

bool encounter_land(AActor* pawn,UWorld* world,AActor* subject,Landing where,const char* stage_name) {
    if (!usable(subject)) return false;
    auto point=encounter_goal(where);
    for (float shift : {0.f,38.f,-38.f,65.f,-65.f}) {
        auto candidate=point;
        auto yaw=encounter_.approach.yaw*DegreesToRadians;
        candidate.x+=shift*std::cos(yaw);
        candidate.y+=shift*std::sin(yaw);
        if (auto goal=encounter_floor(pawn,subject,candidate)) {
            if (encounter_target(pawn,world,subject,*goal,stage_name,where==Landing::GuestAlly)) return true;
            record("landing_refused","\"stage\":"+jsonq(stage_name)+",\"goal\":"+encounter_xyz(*goal));
            // After withdrawal a creature can occupy the old landing. Stay within the
            // existing candidate set. The raw requested and actual positions remain in evidence.
            if (!encounter_pawn(pawn,world) || !usable(subject) || subject->GetWorld()!=world ||
                !PeerHealthHud::living(subject)) return false;
        }
    }
    return false;
}

void encounter_tick(AActor* pawn,UWorld* world,ULONGLONG now) {
    auto& run=encounter_;
    if (!run.staged || !usable(world) || !usable(pawn) || run.player.Get()!=pawn || pawn->GetWorld()!=world)
        return reject("encounter player or map changed");
    const auto focus=spec.primary.spawn_pose==Pose{}?spec.primary.approach:spec.primary.spawn_pose;
    const bool wants_player=spec.scenario==encounter_player_role() || spec.scenario=="mixed";
    if (!running()) {
        if (run.ready || now<run.arrived+3400) return;
        const auto point=encounter_approach(pawn,world);
        if (!point) return reject("no safe encounter approach");
        run.approach=*point;
        if (!encounter_land(pawn,world,pawn,Landing::Stage,"staging")) return reject("staging floor unavailable");
        encounter_orient(pawn,focus);
        run.ready=true;
        return;
    }
    if (!baseline && ((guest && session.remote_enemy_owner()!=session.host_id()) ||
                      (!guest && !session.local_enemy_owner()))) return reject("host encounter authority lost");
    const auto dt=elapsed();
    if (!run.placed) {
        auto* ally=run.companion_id ? encounter_party_member(pawn,world,0,run.companion_id) : nullptr;
        if (run.companion_id && !ally) {
            if (dt>1200) reject("native companion not present");
            return;
        }
        if (!encounter_land(pawn,world,pawn,Landing::Player,wants_player?"approach":"stand_off"))
            return reject("native player placement refused");
        const auto& support=bridge.impl_->live_support;
        const bool bound=guest && ally && support.suspended[0].Get()==ally;
        if (bound) record("placement_delegated","\"target_type\":\"client_companion\"");
        if (ally && !bound && (!encounter_summon(ally,pawn) || !encounter_land(pawn,world,ally,Landing::Ally,"approach")))
            return reject("native companion placement refused");
        if (!guest && !baseline) for (const auto& member:support.links) {
            if (member.key.phase!=SupportPhase::state || member.key.peer!=Guest || member.key.slot!=0) continue;
            auto* loan=static_cast<AActor*>(member.pawn.Get());
            if (!encounter_land(pawn,world,loan,Landing::GuestAlly,"approach"))
                return reject("host companion placement refused");
        }
        run.placed=true;
        encounter_orient(pawn,focus);
    } else if (!run.requested && dt>=250) {
        run.requested=true;
        encounter_request(pawn,world,spec.primary);
        if (spec.group=="mixed") encounter_request(pawn,world,spec.secondary);
    }
    if (now>=run.next_check) {
        run.next_check=now+100;
        encounter_observe(pawn,world,0);
        if (spec.group=="mixed") encounter_observe(pawn,world,1);
    }
    if (run.held && now>=run.release_at) encounter_input(pawn,false);
    if (!PeerHealthHud::living(pawn) || dt>=20000) return;
    const unsigned percentage=unsigned(100*dt/std::min(20000u,spec.duration_ms));
    const bool passive=spec.primary.spawn=="fish" || spec.primary.spawn=="party" ||
                       spec.primary.spawn=="player" || spec.primary.spawn=="local";
    if (wants_player && !passive && encounter_subject(0) && !run.held && run.swing<3 &&
        percentage>=32+run.swing*13+(spec.scenario=="mixed" && encounter_client_side()?5:0) && percentage<69) {
        encounter_orient(pawn,actor_pose(encounter_subject(0)));
        encounter_input(pawn,true);
        run.release_at=now+120;
        ++run.swing;
    }
    const bool withdraw=wants_player && !passive && !(spec.scenario=="mixed" && encounter_client_side());
    if (withdraw && percentage>=72 && !run.retreated && !run.held) {
        run.retreated=true;
        if (!encounter_land(pawn,world,pawn,Landing::Withdraw,"withdraw")) return reject("withdrawal refused");
        encounter_orient(pawn,focus);
    }
    if (withdraw && percentage>=88 && run.retreated && !run.returned) {
        run.returned=true;
        if (!encounter_land(pawn,world,pawn,Landing::Player,"return")) return reject("return refused");
        encounter_orient(pawn,focus);
    }
    if (percentage>=90 && !run.advanced) {
        run.advanced=true;
        for (std::size_t i=0;i<(spec.group=="mixed"?2u:1u);++i)
            if (!run.subjects[i].observed)
                record("spawn_unconfirmed","\"mob\":"+jsonq(i?spec.secondary.mob:spec.primary.mob)+",\"index\":"+std::to_string(i));
    }
}
