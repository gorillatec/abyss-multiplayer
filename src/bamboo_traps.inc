/// The shipped drill bamboo beds spawn their own animated collision actors.
/// Only the map simulator starts a cycle. Each player takes environmental
/// damage on their real character through the stock OnBambooShootHit path.
class BambooTraps {
    static constexpr auto Logic = L"/Game/MadeInAbyss/Maps/Gimmicks/020/Blueprints/"
        L"BP_GM_DrillBambooShoots2_Logic.BP_GM_DrillBambooShoots2_Logic_C";
    static constexpr auto Overlap = L"BndEvt__TriggerCollisionLogic_K2Node_ComponentBoundEvent_0_"
        L"ComponentBeginOverlapSignature__DelegateSignature";
    struct Bed {
        FWeakObjectPtr root;
        std::uint64_t key{};
        bool raised{}, local_hit{};
        ULONGLONG refresh{};
    };
    std::vector<Bed> beds_;
    UWorld* world_{};
    AActor* replay_{};
    MapId map_{};
    PeerId owner_{};
    std::uint32_t generation_{};
    ULONGLONG next_scan_{}, next_check_{};

    static bool placed(AActor* actor, UWorld* world) {
        if (!usable(actor) || !world || placement_world(actor) != world ||
            !actor->HasAnyFlags(RF_WasLoaded) || actor->HasAnyFlags(static_cast<EObjectFlags>(
                RF_ClassDefaultObject | RF_ArchetypeObject | RF_Transient))) return false;
        auto* type = actor->GetClassPrivate();
        if (!usable(type) || type->GetSuperClass() != find(Logic)) return false;
        const auto path = type->GetPathName();
        constexpr std::wstring_view base = L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_DrillBambooShoots2_";
        if (!path.starts_with(base)) return false;
        const auto size = std::wstring_view(path).substr(base.size(),path.find(L'.')-base.size());
        return size == L"Large" || size == L"Large_5th" || size == L"Middle" || size == L"Small";
    }
    static int state(AActor* root) {
        return animation_field<std::int32_t>({root->GetClassPrivate(),root},L"BambooShootState",L"IntProperty").value_or(-1);
    }

    // Use the actual trigger's convex collision at the guest's foot capsule.
    // A peer cannot request an activation by submitting a placement or a hit.
    static bool touches(UObject* trigger, const Pose& pawn, float radius, float half) {
        using Point = std::array<float,3>;
        auto* fn = function(L"/Script/Engine.PrimitiveComponent:GetClosestPointOnCollision",4,48);
        if (!fn || !trigger->IsA(static_cast<UClass*>(fn->GetOuterPrivate()))) return false;
        const auto bytes = fn->GetParmsSize();
        auto* position = scalar(fn,L"Point",L"StructProperty",sizeof(Point),bytes);
        auto* result = scalar(fn,L"ReturnValue",L"FloatProperty",sizeof(float),bytes);
        if (!position || !result) return false;
        alignas(16) std::array<std::byte,48> frame{};
        *position->ContainerPtrToValuePtr<Point>(frame.data()) = {pawn.x,pawn.y,pawn.z-half+radius};
        trigger->ProcessEvent(fn,frame.data());
        const auto distance = *result->ContainerPtrToValuePtr<float>(frame.data());
        return distance >= 0.f && distance <= radius + 2.f;
    }

    // The root's overlap graph reads only its state and safety timer. The
    // stock graph spawns all the children, plays audio and schedules reset.
    bool trigger(AActor* root, UObject* shape) {
        if (!shape || shape->GetOuterPrivate()!=root || !root->GetActorEnableCollision() ||
            enemy_flag(root,L"bHidden") != false || enemy_flag(root,L"bBusy") != false) return false;
        const auto mode=RemotePlayerCollision::get_enum(shape,L"/Script/Engine.PrimitiveComponent:GetCollisionEnabled");
        if (mode!=1 && mode!=3) return false;
        auto* fn = root->GetFunctionByNameInChain(Overlap);
        if (!usable(fn) || fn->GetOuterPrivate()!=find(Logic) || fn->GetNumParms()!=6 || fn->GetParmsSize()>256) return false;
        auto* component = scalar(fn,L"OverlappedComponent",L"ObjectProperty",sizeof(UObject*),fn->GetParmsSize());
        if (!component) return false;
        alignas(16) std::array<std::byte,256> args{};
        *component->ContainerPtrToValuePtr<UObject*>(args.data()) = shape;
        struct Guard { AActor*& root; ~Guard(){root=nullptr;} } reset{replay_};
        replay_ = root;
        root->ProcessEvent(fn,args.data());
        return true;
    }

public:
    void clear() { beds_.clear(); world_=nullptr; owner_=0; next_check_=next_scan_=0; }

    bool intercept(UObject* object,UFunction* event,void* frame,AActor* player,UWorld* world,
                   const EnemyGuestTargets& targets) {
        static const FName enter(Overlap,FNAME_Add), hit(L"OnBambooShootHit",FNAME_Add),
            child(L"BndEvt__HitCollision_K2Node_ComponentBoundEvent_0_ComponentBeginOverlapSignature__DelegateSignature",FNAME_Add);
        if (!event || world_!=world || !frame || !world) return false;
        const auto name = event->GetNamePrivate();
        if (name!=enter && name!=hit && name!=child) return false;
        constexpr auto Shoot=L"/Game/MadeInAbyss/Maps/Gimmicks/020/Blueprints/"
            L"BP_GM_DrillBambooShoot_Logic.BP_GM_DrillBambooShoot_Logic_C";
        auto* type=static_cast<UClass*>(find(name==child ? Shoot : Logic));
        if (!usable(object) || !usable(type) || event->GetOuterPrivate()!=type || !object->IsA(type) ||
            event->GetNumParms()!=(name==hit ? 1 : 6)) return false;
        auto* root=static_cast<AActor*>(name==child ? object_field(object,L"Root") : object);
        if (!placed(root,world)) return false;
        if (name==enter) return owner_!=0 && replay_!=root;
        // A child overlap calls its parent through Kismet. Check the engine
        // delegate too, since a direct Blueprint call need not use ProcessEvent.
        auto* field = scalar(event,name==child ? L"OtherActor" : L"DamagedActor",L"ObjectProperty",
                             sizeof(AActor*),event->GetParmsSize());
        if (!field) return false;
        auto* victim = *field->ContainerPtrToValuePtr<AActor*>(frame);
        if (!owner_) return targets.owns_pawn(victim);
        if (victim!=player) return true;
        for (auto& bed:beds_) if (bed.root.Get()==root) {
            if (!bed.raised || bed.local_hit) return true;
            if (name==hit) bed.local_hit=true; // The root also consumes state 1 on its first hit.
            return false;
        }
        return true;
    }

    void update(AActor* player,UWorld* world,MapId map,PeerId owner,std::uint32_t generation,
                const std::vector<RemotePlayer>& remotes,ULONGLONG now,const auto& send) {
        if (world_!=world || map_!=map || owner_!=owner || generation_!=generation) {
            clear();
            world_=world; map_=map; owner_=owner; generation_=generation;
        }
        if (now<next_check_ || replay_) return;
        next_check_=now+50;
        if (now>=next_scan_) {
            next_scan_=now+1000;
            std::erase_if(beds_,[&](const Bed& b) {return !placed(static_cast<AActor*>(b.root.Get()),world);});
            for_each_stock_actor(player,world,Logic,[&](AActor* root) {
                if (beds_.size()>=32 || !placed(root,world)) return;
                const auto path=root->GetPathName();
                if (!path.starts_with(MapDirectory) || path.find(L":PersistentLevel.")==std::wstring::npos) return;
                const auto key=guest_spawn_native::placement_key(path);
                if (std::ranges::find(beds_,key,&Bed::key)!=beds_.end()) return;
                auto weak=enemy_identity(root);
                const auto phase=state(root);
                if (weak.Get()==root) beds_.push_back({weak,key,phase==1 || phase==2,true});
            },placement_world);
        }
        if (owner || beds_.empty()) return;
        if (remotes.empty()) {
            for (auto& bed:beds_) {
                auto* root=static_cast<AActor*>(bed.root.Get());
                const auto phase=usable(root) ? state(root) : -1;
                bed.raised=phase==1 || phase==2;
            }
            return;
        }
        auto* capsule=object_field(player,L"CapsuleComponent");
        const auto radius=native_float(capsule,L"/Script/Engine.CapsuleComponent:GetScaledCapsuleRadius");
        const auto half=native_float(capsule,L"/Script/Engine.CapsuleComponent:GetScaledCapsuleHalfHeight");
        for (auto& bed:beds_) {
            auto* root=static_cast<AActor*>(bed.root.Get());
            if (!usable(root) || placement_world(root)!=world) continue;
            auto phase=state(root);
            const auto origin=actor_pose(root);
            if (!finite(origin)) continue;
            if (!phase && radius && half && *radius>0.f && *half>=*radius && *half<200.f) {
                auto* shape=object_field(root,L"TriggerCollisionLogic");
                for (const auto& peer:remotes) {
                    if (!peer.peer || !peer.appearance || !peer.combat_alive || peer.map!=map ||
                        !(loot_distance_squared(peer.pose,origin)<600.f*600.f)) continue;
                    if (shape && shape->GetOuterPrivate()==root && touches(shape,peer.pose,*radius,*half)) {
                        if (trigger(root,shape) && bed.root.Get()==root) phase=state(root);
                        break;
                    }
                }
            }
            if (phase<0 || phase>3 || bed.root.Get()!=root) continue;
            const bool up=phase==1 || phase==2;
            if (up==bed.raised) {
                if (!up || now<bed.refresh) continue;
                // Supply late arrivals only while real child actors remain.
                const auto* shots=stock_array_view(root,L"ShootActors",L"ObjectProperty",sizeof(UObject*),128);
                bed.refresh=now+1000;
                if (!shots || !shots->Num()) continue;
                auto* const* entries=static_cast<UObject* const*>(shots->GetData());
                if (std::none_of(entries,entries+shots->Num(),[](auto* a){return usable(a);})) continue;
            }
            SceneCue cue{SceneCueKind::bamboo,map,origin};
            cue.placement=bed.key;
            cue.stage=up ? (bed.raised ? 2 : 1) : 0;
            send(cue);
            bed.raised=up;
            bed.refresh=now+1000;
        }
    }

    bool receive(const SceneCue& cue,UWorld* world) {
        if (world_!=world || map_!=cue.map || owner_!=cue.peer || generation_!=cue.generation) return true;
        auto bed=std::ranges::find(beds_,cue.placement,&Bed::key);
        if (bed==beds_.end()) return false;
        auto* root=static_cast<AActor*>(bed->root.Get());
        if (!placed(root,world) || !(loot_distance_squared(actor_pose(root),cue.position)<=4.f)) return true;
        if (!cue.stage) { bed->raised=false; return true; }
        if (bed->raised) return true;
        if (state(root)!=0) return false;
        const auto previous=*bed;
        bed->raised=true;
        bed->local_hit=cue.stage!=1; // Never replay old damage when catching up.
        if (!trigger(root,object_field(root,L"TriggerCollisionLogic"))) {
            *bed=previous;
            return false;
        }
        return true;
    }
};
