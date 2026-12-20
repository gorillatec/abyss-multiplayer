// Action.as caps SetPlayerHp at GetMaxLife. Refill only the local disposable player
// after sampling incoming damage; never set invincibility or flatten attacks to 1.
ULONGLONG refillCheck{};
void protect_player(AActor* pawn,ULONGLONG now) {
    if(now<refillCheck||!observing||pawn!=localPawn.Get())return;
    refillCheck=now+65;
    const auto current=hp(pawn);
    const auto cap=native_float(pawn,L"/Script/MadeInAbyss.MIACharacterBase:GetMaxHealth");
    if(!cap||*cap<=0||*cap>100000.f||current<=0||!std::isfinite(*cap))
        return reject("player died or invalid health");
    if(current>=*cap-.5f)return;
    auto* call=function(L"/Script/MadeInAbyss.LibDebug:SetPlayerHp",2,16,true);
    auto* lib=find(L"/Script/MadeInAbyss.Default__LibDebug");
    auto* ctx=call?scalar(call,L"WorldContextObject",L"ObjectProperty",sizeof(UObject*),call->GetParmsSize()):nullptr;
    auto* amount=call?scalar(call,L"Value",L"IntProperty",4,call->GetParmsSize()):nullptr;
    if(!usable(lib)||!ctx||!amount||call->GetOuterPrivate()!=lib->GetClassPrivate()||!safe_seed())
        return reject("missing SDK HP control");
    alignas(16) std::array<std::byte,16> data{};
    *ctx->ContainerPtrToValuePtr<UObject*>(data.data())=pawn;
    *amount->ContainerPtrToValuePtr<int>(data.data())=static_cast<int>(*cap);
    lib->ProcessEvent(call,data.data());
    const auto after=hp(pawn);
    record("health_refill","\"before\":"+to_string(current)+",\"after\":"+to_string(after)+",\"max\":"+to_string(*cap));
    if(after<*cap-.5f)reject("HP refill not acknowledged");
}

// Separate post-combat segment. Never use the probe's lethal strike as an AI action.
bool stoodAttempt{},returned{},finishedHit{};
Pose priorPose{};
void terminal_checks(AActor* pawn,UWorld* world) {
    const auto dt=elapsed()-spec.duration_ms;
    const unsigned at=encounter_client_side()?1900:0;
    auto* mob=encounter_subject(0);
    const bool eligible=mob&&mob->GetWorld()==world&&spec.primary.kind=="enemy_fauna"&&
        (spec.primary.spawn=="ordinary"||spec.primary.spawn=="resident");
    if(!stoodAttempt && dt>=at){
        stoodAttempt=true;priorPose=actor_pose(pawn);
        bool moved=false;
        if(eligible&&gap(actor_pose(mob),priorPose)<800.f){
            const auto box=actor_box(mob);
            const auto half=native_float(object_field(pawn,L"CapsuleComponent"),capsule);
            if(box&&half&&*half>25.f&&*half<155.f){
                Pose p{box->center[0],box->center[1],box->center[2]+box->extent[2]+*half+24.f,priorPose.yaw};
                if(finite(p)&&p.z>priorPose.z&&p.z-priorPose.z<450.f&&encounter_floor(pawn,pawn,priorPose))
                    moved=encounter_move(pawn,world,pawn,p);
            }
        }
        record("platform_attempt","\"actor_id\":"+jsonq(entity_id(mob))+",\"attempted\":"+(moved?"true":"false")+
               ",\"position\":"+encounter_xyz(actor_pose(pawn)),true);
        returned=!moved;
    }
    if(stoodAttempt&&!returned&&dt>=at+1400){
        returned=encounter_move(pawn,world,pawn,priorPose);
        const bool original=returned;
        if (!returned && encounter_pawn(pawn,world)) {
            // A living actor may now occupy the old position. Recheck nearby ground without
            // moving that actor or disabling collision. Never alter the measured combat window.
            for (const float side : {105.f,-105.f,175.f,-175.f}) {
                auto other=priorPose;
                const float yaw=priorPose.yaw*DegreesToRadians;
                other.x-=std::sin(yaw)*side;
                other.y+=std::cos(yaw)*side;
                const auto ground=encounter_floor(pawn,pawn,other);
                if (ground && encounter_move(pawn,world,pawn,*ground)) {returned=true;break;}
            }
        }
        record("platform_return","\"original\":"+std::string(original?"true":"false")+
            ",\"success\":"+(returned?"true":"false")+",\"position\":"+encounter_xyz(actor_pose(pawn)),true);
        if(!returned)return reject("return from platform refused");
    }
    if(!finishedHit&&dt>=3950){
        finishedHit=true;
        if(!guest&&eligible&&safe_seed()&&ordinary_enemy_damage_target(mob)&&enemy_has_no_qte(mob)){
            const auto before=hp(mob);
            const bool applied=before>0.f&&before<=100000.f&&apply_stock_point_damage(mob,pawn,object_field(pawn,L"Controller"),
                                                           actor_pose(pawn),before+1.f);
            const float after=usable(mob)?hp(mob):-1.f;
            record("death_test","\"actor_id\":"+jsonq(entity_id(mob))+",\"applied\":"+(applied?"true":"false")+
                    ",\"hp_before\":"+to_string(before)+",\"hp_after\":"+to_string(after),true);
        } else record("death_observation","\"actor_id\":"+jsonq(entity_id(mob)),true);
    }
}
