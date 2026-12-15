
// Resolve the actual hit shape on the host. The wire sample is relative to the
// previously authenticated player, and does not specify a victim bone or damage.
UObject* contact_shape(AActor* enemy, AActor* pawn, const GuestEnemyHit& strike, UObject* item) {
    auto* mesh = object_field(enemy,L"Mesh");
    if (!mesh || mesh->GetOuterPrivate()!=enemy) return nullptr;
    if (!strike.hit.sample) return mesh;
    auto* weak = object_field(enemy,L"WeakPoint");
    auto* prim = static_cast<UClass*>(find(L"/Script/Engine.PrimitiveComponent"));
    if (!usable(prim) || !weak || weak->GetOuterPrivate()!=enemy || !weak->IsA(prim) || !mesh->IsA(prim)) return mesh;
    auto* tags = stock_array_view(weak,L"ComponentTags",L"NameProperty",sizeof(FName));
    if (!tags || !tags->Num()) return mesh;
    const auto* values = static_cast<const FName*>(tags->GetData());
    static const FName first(L"WeakPoint1",FNAME_Find);
    if (first==FName{} || std::find(values,values+tags->Num(),first)==values+tags->Num()) return mesh;
    const auto radius=native_float(object_field(item,L"BoundingSphereComponent"),L"/Script/Engine.SphereComponent:GetScaledSphereRadius");
    if (!radius || !(*radius>0 && *radius<=110.f)) return mesh;
    auto* query=function(L"/Script/Engine.PrimitiveComponent:K2_SphereTraceComponent",11,512);
    if (!query || query->GetOuterPrivate()!=prim) return mesh;
    const auto n=query->GetParmsSize();
    using V=std::array<float,3>;
    auto* start=scalar(query,L"TraceStart",L"StructProperty",sizeof(V),n);
    auto* end=scalar(query,L"TraceEnd",L"StructProperty",sizeof(V),n);
    auto* extent=scalar(query,L"SphereRadius",L"FloatProperty",4,n);
    auto* point=scalar(query,L"HitLocation",L"StructProperty",sizeof(V),n);
    auto* ok=scalar(query,L"ReturnValue",L"BoolProperty",1,n);
    if (!start||!end||!extent||!point||!ok) return mesh;
    const auto& p=strike.attacker;
    const auto& d=*strike.hit.sample;
    const V from{p.x,p.y,p.z}, to{p.x+d[0],p.y+d[1],p.z+d[2]};
    if (std::hypot(float(d[0]),float(d[1]),float(d[2]))>275.f ||
        d[0]*std::cos(p.yaw*DegreesToRadians)+d[1]*std::sin(p.yaw*DegreesToRadians)<0.f ||
        !stock_visibility(pawn,from,to,std::array{pawn,enemy})) return mesh;
    const auto hit_distance=[&](UObject* body) {
        alignas(16) std::array<std::byte,512> frame{};
        *start->ContainerPtrToValuePtr<V>(frame.data())=from;
        *end->ContainerPtrToValuePtr<V>(frame.data())=to;
        *extent->ContainerPtrToValuePtr<float>(frame.data())=*radius;
        body->ProcessEvent(query,frame.data());
        if (!static_cast<FBoolProperty*>(ok)->GetPropertyValueInContainer(frame.data())) return 1000.f;
        auto q=*point->ContainerPtrToValuePtr<V>(frame.data());
        return std::hypot(q[0]-p.x,q[1]-p.y,q[2]-p.z);
    };
    const auto at=hit_distance(weak);
    return at<=275.f && at<hit_distance(mesh) ? weak : mesh;
}

// Run the same battle calculation as a stock swing exactly once, only after
// contact and cooldown checks. Unmatched gear keeps the conservative fallback.
float resolved_melee_damage(AActor* enemy, AActor* pawn, const GuestEnemyHit& strike) {
    if (!pawn || !strike.item || !ordinary_enemy_damage_target(enemy) || !enemy_has_no_qte(enemy) ||
        pawn->GetWorld()!=enemy->GetWorld() || object_field(pawn,L"Controller") ||
        !pawn->HasAnyFlags(RF_Transient) || !status_manager(pawn) ||
        checkpoint_native::held_item_id(pawn)!=strike.item) return strike.damage;
    auto* item=object_field(holding_manager(pawn),L"CurrentHoldingItem");
    auto* type=static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAHoldingItem_MeleeWeaponBase"));
    if (!item || !usable(type) || !item->IsA(type) || object_field(item,L"Owner")!=pawn) return strike.damage;
    auto* fn=function(L"/Script/MadeInAbyss.MIABattleFunctionLibrary:CalcAttackResultFromMeleeWeapon",4,128,true);
    auto* lib=find(L"/Script/MadeInAbyss.Default__MIABattleFunctionLibrary");
    auto* output=static_cast<UScriptStruct*>(find(L"/Script/MadeInAbyss.AttackResult"));
    if (!usable(lib) || !fn || fn->GetOuterPrivate()!=lib->GetClassPrivate() || !usable(output)) return strike.damage;
    auto* result=enemy_hit_result(fn,L"AttackResult",output);
    auto* shape=contact_shape(enemy,pawn,strike,item);
    if (!result || !shape) return strike.damage;
    alignas(16) std::array<std::byte,128> args{};
    const auto put=[&](const wchar_t* name,UObject* obj){
        auto* p=scalar(fn,name,L"ObjectProperty",sizeof(UObject*),fn->GetParmsSize());
        if (!p) return false;
        *p->ContainerPtrToValuePtr<UObject*>(args.data())=obj;
        return true;
    };
    if (!put(L"Attacker",pawn)||!put(L"Target",enemy)||!put(L"Collision",shape)) return strike.damage;
    auto* amount=scalar(output,L"Damage",L"FloatProperty",4,output->GetStructureSize());
    auto* kind=scalar(output,L"WeaponKind",L"EnumProperty",1,output->GetStructureSize());
    if (!kind) kind=scalar(output,L"WeaponKind",L"ByteProperty",1,output->GetStructureSize());
    if (!kind||!amount) return strike.damage;
    auto* weak = scalar(output,L"bWeak",L"BoolProperty",1,output->GetStructureSize());
    if (!weak) return strike.damage;
    lib->ProcessEvent(fn,args.data());
    auto* fields=result->ContainerPtrToValuePtr<void>(args.data());
    if (shape==object_field(enemy,L"Mesh") && static_cast<FBoolProperty*>(weak)->GetPropertyValueInContainer(fields))
        return strike.damage;
    auto damage=*amount->ContainerPtrToValuePtr<float>(fields);
    auto family=*kind->ContainerPtrToValuePtr<std::uint8_t>(fields);
    return family==(strike.machete?6:1) && std::isfinite(damage) && damage>0.f && damage<=10000.f
        ? damage : strike.damage;
}
