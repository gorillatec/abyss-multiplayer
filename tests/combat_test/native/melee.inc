// Optional passive test observation. No ProcessEvent, replay, damage,
// RNG draw, object construction, or reflected property write occurs here.
void melee_witness(UObject* o,UFunction* f,void* args,bool after) {
    if (!args || !o || !f || !obs_world || obs_reading) return;
    static const FName hit(L"BP_OnHit",FNAME_Find), any(L"ReceiveAnyDamage",FNAME_Find),
        calc(L"CalcAttackResultFromMeleeWeapon",FNAME_Add);
    const auto method=f->GetNamePrivate();
    if (after ? method!=calc : (method!=hit && method!=any)) return;
    if (!usable(o) || !usable(f) || (!after && o->GetWorld()!=obs_world)) return;
    if (after && f->GetOuterPrivate()!=find(L"/Script/MadeInAbyss.MIABattleFunctionLibrary")) return;
    const auto parameter=[&](const wchar_t* name){
        auto* field=scalar(f,name,L"ObjectProperty",sizeof(UObject*),f->GetParmsSize());
        return field?*field->ContainerPtrToValuePtr<UObject*>(args):nullptr;
    };
    auto* actor=after?parameter(L"Target"):method==hit?parameter(L"inDamagedActor"):o;
    if (!obs_is(actor,L"/Script/MadeInAbyss.MIAEnemyBase") || actor->GetWorld()!=obs_world) return;
    int focus=obs_focus(static_cast<AActor*>(actor));
    if (focus<0) return;
    auto* result=static_cast<UScriptStruct*>(find(L"/Script/MadeInAbyss.AttackResult"));
    if (!usable(result)) return;
    auto* causer=method==any?parameter(L"DamageCauser"):o;
    UObject* owner=causer;
    UObject* collider=nullptr;
    void* outcome=nullptr;
    std::optional<float> received;
    if (after) {
        owner=parameter(L"Attacker");
        causer=owner?object_field(holding_manager(static_cast<AActor*>(owner)),L"CurrentHoldingItem"):nullptr;
        collider=parameter(L"Collision");
        auto* attack=enemy_hit_result(f,L"AttackResult",result);
        if (!attack) return;
        outcome=attack->ContainerPtrToValuePtr<void>(args);
    } else if (method==hit) {
        const auto* expected=find(L"/Game/MadeInAbyss/Core/Items/Holding/BP_HoldingItem_MeleeWeaponBase.BP_HoldingItem_MeleeWeaponBase_C:BP_OnHit");
        if (f!=expected || f->GetNumParms()!=4 || !obs_is(o,L"/Script/MadeInAbyss.MIAHoldingItem_MeleeWeaponBase")) return;
        owner=object_field(o,L"Owner");
        auto* attack=enemy_hit_result(f,L"inAttackResult",result);
        if (!attack) return;
        outcome=attack->ContainerPtrToValuePtr<void>(args);
        auto* type=static_cast<UScriptStruct*>(find(L"/Script/Engine.HitResult"));
        auto* info=usable(type)?enemy_hit_result(f,L"inHitResult",type):nullptr;
        auto* part=info?scalar(type,L"Component",L"WeakObjectProperty",sizeof(FWeakObjectPtr),type->GetStructureSize()):nullptr;
        if (part) collider=part->ContainerPtrToValuePtr<FWeakObjectPtr>(info->ContainerPtrToValuePtr<void>(args))->Get();
    } else {
        auto* field=scalar(f,L"Damage",L"FloatProperty",4,f->GetParmsSize());
        if (field) received=*field->ContainerPtrToValuePtr<float>(args);
        if (obs_is(causer,L"/Script/MadeInAbyss.MIADamageCauser")) {
            owner=object_field(causer,L"Causer");
            auto* property=scalar(causer,L"AttackResult",L"StructProperty",result->GetStructureSize(),causer->GetClassPrivate()->GetPropertiesSize());
            if (property && static_cast<FStructProperty*>(property)->GetStruct().Get()==result)
                outcome=property->ContainerPtrToValuePtr<void>(causer);
        }
    }
    std::string tags="[";
    if (usable(collider)) {
        if (auto* values=stock_array_view(collider,L"ComponentTags",L"NameProperty",sizeof(FName))) {
            auto* list=static_cast<const FName*>(values->GetData());
            for (int k=0;k<values->Num();++k) {
                if (k) tags+=",";
                tags+=jsonq(item_name(list[k].ToString()));
            }
        }
    }
    tags+="]";
    std::string details;
    if (outcome) {
        const auto n=result->GetStructureSize();
        auto* damage=scalar(result,L"Damage",L"FloatProperty",4,n);
        auto* kind=scalar(result,L"WeaponKind",L"EnumProperty",1,n);
        if (!kind)kind=scalar(result,L"WeaponKind",L"ByteProperty",1,n);
        if (damage) details+=",\"native_damage\":"+obs_n(*damage->ContainerPtrToValuePtr<float>(outcome));
        if (kind) details+=",\"weapon_kind\":"+std::to_string(*kind->ContainerPtrToValuePtr<std::uint8_t>(outcome));
        for (const auto* flag:{L"bWeak",L"bCritical",L"bNumbness",L"bBluePoison",L"bRedPoison",L"bTamaPoison"}) {
            auto* prop=scalar(result,flag,L"BoolProperty",1,n);
            if (prop) details+=","+jsonq(item_name(flag))+":"+obs_b(static_cast<FBoolProperty*>(prop)->GetPropertyValueInContainer(outcome));
        }
    }
    auto* grip=object_field(object_field(owner,L"HoldingItemManagerComponent"),L"CurrentHoldingItem");
    auto* attacker=obs_is(owner,L"/Script/MadeInAbyss.MIAHoldingItem_MeleeWeaponBase")?object_field(owner,L"Owner"):owner;
    record("melee_witness","\"focus_index\":"+std::to_string(focus)+",\"id\":"+jsonq(entity_id(actor))+
          ",\"attacker_id\":"+obs_q(entity_id(attacker))+
          ",\"method\":"+jsonq(key(f))+",\"causer\":"+obs_q(entity_id(causer))+",\"owner\":"+obs_q(entity_id(owner))+
          ",\"equipped\":"+obs_q(entity_id(grip))+",\"collider\":"+obs_q(entity_id(collider))+
          ",\"tags\":"+tags+",\"received\":"+obs_n(received)+details);
}
