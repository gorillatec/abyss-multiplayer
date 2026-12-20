/// Stock weak volumes have many component names, including a static mesh. Their tags
/// are stable. Resolve names per admitted strike because later maps can add FNames.
struct MeleeWeakPoints {
    UClass* primitive{static_cast<UClass*>(find(L"/Script/Engine.PrimitiveComponent"))};
    UFunction* collision{function(L"/Script/Engine.PrimitiveComponent:GetCollisionEnabled", 1, 8)};
    FProperty* mode{};
    FName physical{L"PhyCols", FNAME_Find};
    std::array<FName, 4> groups{FName(L"WeakPoint1", FNAME_Find), FName(L"WeakPoint2", FNAME_Find),
                                FName(L"WeakPoint3", FNAME_Find), FName(L"WeakPoint4", FNAME_Find)};

    MeleeWeakPoints() {
        if (!collision || collision->GetOuterPrivate() != primitive) return;
        mode = scalar(collision, L"ReturnValue", L"ByteProperty", 1, collision->GetParmsSize());
        if (!mode) mode = scalar(collision, L"ReturnValue", L"EnumProperty", 1, collision->GetParmsSize());
    }

    bool query_enabled(UObject* part) const {
        if (!mode) return false;
        alignas(8) std::array<std::byte, 8> frame{};
        part->ProcessEvent(collision, frame.data());
        const auto enabled = *mode->ContainerPtrToValuePtr<std::uint8_t>(frame.data());
        return enabled == 1 || enabled == 3; // QueryOnly or QueryAndPhysics.
    }

    /// Reacquire the selected component from the actor after combo callbacks.
    /// Only the discovery pass reads the tags of other components.
    bool visit(AActor* enemy, UObject* selected, const auto& accept) const {
        if (!usable(primitive) || physical == FName{} || !enemy->GetActorEnableCollision()) return false;
        const auto parts = enemy->K2_GetComponentsByClass(primitive);
        if (parts.Num() <= 0 || parts.Num() > 128) return false;
        auto* mesh = object_field(enemy, L"Mesh");
        auto* capsule = object_field(enemy, L"CapsuleComponent");
        for (auto* part : parts) {
            if ((selected && selected != part) || part == mesh || part == capsule || !usable(part) ||
                part->GetOuterPrivate() != enemy || !part->IsA(primitive)) continue;
            auto* tags = stock_array_view(part, L"ComponentTags", L"NameProperty", sizeof(FName));
            if (!tags || tags->Num() < 2) continue;
            const auto* begin = static_cast<const FName*>(tags->GetData());
            const auto* end = begin + tags->Num();
            if (std::find(begin, end, physical) == end) continue;
            FName tag{};
            for (const auto group : groups) {
                if (group == FName{} || std::find(begin, end, group) == end) continue;
                if (tag != FName{}) { tag = FName{}; break; } // Ambiguous group.
                tag = group;
            }
            if (tag != FName{} && accept(part, tag)) return true;
        }
        return false;
    }
};

/// Sweep only host components. A failed query or a miss cannot establish body damage.
UObject* contact_shape(AActor* enemy, AActor* pawn, const GuestEnemyHit& strike, UObject* item, StockHitPoint& contact,
                       const MeleeWeakPoints& weak_points, FName& hit_group, GameBridge::Log log) {
    const auto reject = [log](const char* why) -> UObject* { if (log) log(why); return nullptr; };
    using V = std::array<float, 3>;
    const auto& p = strike.attacker;
    if (!strike.hit.sample || !finite(p) || !valid_enemy_sweep(strike.hit))
        return reject("Host melee lacks a finite pose or bounded weapon samples.");
    const auto& d = *strike.hit.sample;
    const float reach = std::hypot(float(d[0]), float(d[1]), float(d[2]));
    const V from{p.x, p.y, p.z}, to{p.x + d[0], p.y + d[1], p.z + d[2]};
    if (!(reach > 0.f && reach <= 275.f)) return reject("Host melee sample exceeds reach.");
    if (!forward_melee_sample(p, d))
        return reject("Host melee weapon sample is behind the attacker.");
    if (!stock_visibility(pawn, from, to, std::array{pawn, enemy}))
        return reject("Host melee weapon sample is occluded.");

    V begin = to;
    if (strike.hit.prior) {
        const auto& a = *strike.hit.prior;
        begin = {p.x + a[0], p.y + a[1], p.z + a[2]};
        if (!stock_visibility(pawn, from, begin, std::array{pawn, enemy}) ||
            !stock_visibility(pawn, begin, to, std::array{pawn, enemy})) return reject("Host melee sweep was obstructed.");
    }
    auto* mesh = object_field(enemy, L"Mesh");
    auto* prim = weak_points.primitive;
    auto* hit = static_cast<UScriptStruct*>(find(L"/Script/Engine.HitResult"));
    auto* sphere = stock_attack_sphere(item);
    if (!sphere || sphere->GetOuterPrivate() != item) return reject("Host melee has no owned attack sphere.");
    const auto radius = stock_attack_radius(sphere);
    auto* query = function(L"/Script/Engine.PrimitiveComponent:K2_SphereTraceComponent", 11, 512);
    if (!radius) return reject("Host melee attack sphere has no positive scaled radius.");
    if (log) log(sphere == object_field(item, L"BoundingSphereComponent") ?
        "Host melee checked the general stock bound." : "Host melee checked the authored attack sphere.");
    if (!usable(prim) || !usable(hit) || !query || query->GetOuterPrivate() != prim || !weak_points.mode) return reject("Host melee component trace functions unavailable.");
    const auto n = query->GetParmsSize();
    auto* start = scalar(query, L"TraceStart", L"StructProperty", sizeof(V), n);
    auto* end = scalar(query, L"TraceEnd", L"StructProperty", sizeof(V), n);
    auto* extent = scalar(query, L"SphereRadius", L"FloatProperty", sizeof(float), n);
    auto* bone = scalar(query, L"BoneName", L"NameProperty", sizeof(FName), n);
    auto* result = enemy_hit_result(query, L"OutHit", hit);
    auto* ok = scalar(query, L"ReturnValue", L"BoolProperty", 1, n);
    auto* time = scalar(hit, L"Time", L"FloatProperty", sizeof(float), hit->GetStructureSize());
    auto* point = scalar(hit, L"ImpactPoint", L"StructProperty", sizeof(V), hit->GetStructureSize());
    auto* normal = scalar(hit, L"ImpactNormal", L"StructProperty", sizeof(V), hit->GetStructureSize());
    if (!start || !end || !extent || !bone || !result || !ok) return reject("Host melee sphere trace fields unavailable.");
    if (!time || !point || !normal) return reject("Host melee result fields or collision return unavailable.");

    // A single sample or a sweep starting inside a body needs positive native surface evidence.
    const auto overlap = [&](UObject* body) -> std::optional<StockHitPoint> {
        if (body == mesh) return nearest_stock_body(mesh, to, *radius);
        auto* closest = function(L"/Script/Engine.PrimitiveComponent:GetClosestPointOnCollision", 4, 48);
        if (!closest || closest->GetOuterPrivate() != prim) return {};
        const auto bytes = closest->GetParmsSize();
        auto* sample = scalar(closest, L"Point", L"StructProperty", sizeof(V), bytes);
        auto* surface = scalar(closest, L"OutPointOnBody", L"StructProperty", sizeof(V), bytes);
        auto* distance = scalar(closest, L"ReturnValue", L"FloatProperty", sizeof(float), bytes);
        if (!sample || !surface || !distance) return {};
        alignas(16) std::array<std::byte, 48> frame{};
        *sample->ContainerPtrToValuePtr<V>(frame.data()) = to;
        body->ProcessEvent(closest, frame.data());
        const float gap = *distance->ContainerPtrToValuePtr<float>(frame.data());
        if (!(gap >= 0.f && gap <= *radius)) return {};
        return StockHitPoint{*surface->ContainerPtrToValuePtr<V>(frame.data())};
    };
    float first = 2.f;
    unsigned queried{}, returned{};
    const auto trace = [&](UObject* body) {
        if (!body || body->GetOuterPrivate() != enemy || !body->IsA(prim)) return;
        alignas(16) std::array<std::byte, 512> frame{};
        if (!weak_points.query_enabled(body)) return;
        ++queried;
        if (strike.hit.prior) {
            *start->ContainerPtrToValuePtr<V>(frame.data()) = begin;
            *end->ContainerPtrToValuePtr<V>(frame.data()) = to;
            *extent->ContainerPtrToValuePtr<float>(frame.data()) = *radius;
            body->ProcessEvent(query, frame.data());
            if (static_cast<FBoolProperty*>(ok)->GetPropertyValueInContainer(frame.data())) {
                ++returned;
                auto* fields = result->ContainerPtrToValuePtr<void>(frame.data());
                const float t = *time->ContainerPtrToValuePtr<float>(fields);
                const auto q = *point->ContainerPtrToValuePtr<V>(fields);
                const auto v = *normal->ContainerPtrToValuePtr<V>(fields);
                const float length = std::hypot(v[0], v[1], v[2]);
                if (t >= 0.f && t <= 1.f && t < first && length > .5f && length < 1.5f &&
                    std::hypot(q[0]-p.x, q[1]-p.y, q[2]-p.z) <= 275.f + *radius) {
                    first = t;
                    contact = {q, v, *bone->ContainerPtrToValuePtr<FName>(frame.data()), body};
                    return;
                }
            }
        }
        if (first <= 1.f) return;
        const auto measured = overlap(body);
        if (!measured) return;
        auto q = measured->point;
        V v{to[0]-q[0], to[1]-q[1], to[2]-q[2]};
        float length = std::hypot(v[0], v[1], v[2]);
        if (!(length <= *radius)) return;
        if (length < .01f) {
            v = {from[0]-q[0], from[1]-q[1], from[2]-q[2]};
            length = std::hypot(v[0], v[1], v[2]);
            if (!(length > .01f)) return;
        }
        for (auto& axis : v) axis /= length;
        first = 1.f;
        contact = {q, v, measured->bone, body};
    };
    trace(mesh); // The ordinary body wins a tie.
    if (first > 0.f && (strike.hit.prior || first > 1.f)) {
        weak_points.visit(enemy, nullptr, [&](UObject* part, FName group) {
            trace(part);
            if (contact.shape == part) hit_group = group;
            return first <= 0.f || (!strike.hit.prior && first <= 1.f);
        });
    }
    if (first <= 1.f) return contact.shape;
    if (!queried) return reject("Host melee found no query-enabled owned collision component.");
    return reject(returned ? "Host melee rejected a trace with invalid impact data." : "Host melee missed every eligible component.");
}

/// The retail calculator needs a current combo before it evaluates weak collisions.
/// Only the temporary guest pawn may start one. Stock start also disables foot IK.
bool with_guest_combo(AActor* pawn, const FWeakObjectPtr& identity, const auto& calculate) {
    auto* valid = function(L"/Script/MadeInAbyss.MIASeekerBase:IsValidCurrentCombo", 1, 8);
    auto* ready = valid ? static_cast<FBoolProperty*>(scalar(valid, L"ReturnValue", L"BoolProperty", 1, valid->GetParmsSize())) : nullptr;
    if (!ready || !pawn->IsA(static_cast<UClass*>(valid->GetOuterPrivate()))) return false;
    const auto active = [&] {
        alignas(8) std::array<std::byte, 8> frame{};
        pawn->ProcessEvent(valid, frame.data());
        return ready->GetPropertyValueInContainer(frame.data());
    };
    if (active()) return calculate();
    if (identity.Get() != pawn || !object_field(pawn, L"ComboInfoSet") || !object_field(pawn, L"MeleeAttackInfoSet")) return false;
    auto* start = function(L"/Script/MadeInAbyss.MIASeekerBase:OnComboStart", 1, 8);
    auto* end = function(L"/Script/MadeInAbyss.MIASeekerBase:OnComboEnd", 1, 8);
    if (!start || !end || start->GetOuterPrivate() != valid->GetOuterPrivate() || end->GetOuterPrivate() != valid->GetOuterPrivate()) return false;
    auto* attack = scalar(start, L"attackType", L"EnumProperty", 1, start->GetParmsSize());
    auto* foot = static_cast<FBoolProperty*>(scalar(end, L"bEnableFootIK", L"BoolProperty", 1, end->GetParmsSize()));
    if (!attack || !foot) return false;
    struct Finish {
        const FWeakObjectPtr& pawn;
        UFunction* end;
        alignas(8) std::array<std::byte, 8> frame{};
        ~Finish() {
            if (auto* live = pawn.Get(); usable(live)) live->ProcessEvent(end, frame.data());
        }
    } finish{identity, end};
    foot->SetPropertyValueInContainer(finish.frame.data(), true);
    alignas(8) std::array<std::byte, 8> frame{};
    *attack->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = 0; // EMIAComboAttackType::Normal
    pawn->ProcessEvent(start, frame.data());
    return identity.Get() == pawn && active() && calculate();
}

/// Keep the weapon, weapon kind and effects together through the synchronous stock hit.
AActor* guest_melee_causer(AActor* pawn, UObject* item, const StockHitPoint& contact, UObject* library,
                           UScriptStruct* result_type, void* attack_result, const auto& current) {
    auto* type = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIADamageCauser"));
    auto* damage = static_cast<UScriptStruct*>(find(L"/Script/MadeInAbyss.MIADamageType"));
    auto* normal = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIADamageType_Normal"));
    auto* merge = function(L"/Script/MadeInAbyss.MIABattleFunctionLibrary:GetDamageTypeFromAttackResult", 3, 128, true);
    if (!usable(type) || !usable(damage) || !usable(normal) || !merge || merge->GetOuterPrivate() != library->GetClassPrivate()) return nullptr;
    auto* input = enemy_hit_result(merge, L"AttackResult", result_type);
    auto* extra = scalar(merge, L"ExtraDamageTypeClass", L"ClassProperty", sizeof(UClass*), merge->GetParmsSize());
    auto* output = enemy_hit_result(merge, L"ReturnValue", damage);
    if (!input || !extra || !output) return nullptr;
    alignas(16) std::array<std::byte, 128> frame{};
    input->CopyCompleteValue(input->ContainerPtrToValuePtr<void>(frame.data()), attack_result);
    *extra->ContainerPtrToValuePtr<UClass*>(frame.data()) = normal;
    library->ProcessEvent(merge, frame.data());

    if (!current()) return nullptr;
    const auto& p = contact.point;
    return spawn_actor(pawn->GetWorld(), type, {p[0], p[1], p[2]}, true, nullptr, [&](AActor* actor) {
        if (!current()) return false;
        const auto record = checkpoint_native::object_record(actor);
        auto* causer = scalar(actor, L"Causer", L"ObjectProperty", sizeof(UObject*), record.size);
        auto* instigator = scalar(actor, L"Instigator", L"ObjectProperty", sizeof(UObject*), record.size);
        auto hit = checkpoint_native::struct_record(record, L"AttackResult", L"/Script/MadeInAbyss.AttackResult");
        auto kind = checkpoint_native::struct_record(record, L"DamageType", L"/Script/MadeInAbyss.MIADamageType");
        if (!causer || !instigator || hit.type != result_type || kind.type != damage) return false;
        *causer->ContainerPtrToValuePtr<UObject*>(actor) = item;
        *instigator->ContainerPtrToValuePtr<UObject*>(actor) = pawn;
        input->CopyCompleteValue(hit.data, attack_result);
        output->CopyCompleteValue(kind.data, output->ContainerPtrToValuePtr<void>(frame.data()));
        return true;
    });
}

/// The ordinary guest path uses one stock calculation and one point-damage call.
bool apply_enemy_hit(AActor* enemy, AActor* pawn, const GuestEnemyHit& strike, StockHitPoint& contact, GameBridge::Log log) {
    const auto reject = [log](const char* why) { if (log) log(why); return false; };
    if (!usable(enemy)) return false;
    const bool ordinary = ordinary_enemy_damage_target(enemy);
    if (!pawn) return ordinary && stock_man_toyer(enemy) &&
        apply_stock_point_damage(enemy, nullptr, nullptr, strike.attacker, strike.damage, &contact);
    auto* world = enemy->GetWorld();
    if (!usable(world) || !usable(pawn) || enemy == pawn || pawn->GetWorld() != world ||
        pawn->GetClassPrivate()->GetPathName() != L"/Game/MadeInAbyss/Maps/Sequence/Common/BP_Player_Seq.BP_Player_Seq_C" ||
        enemy_flag(pawn, L"bPlayableCharacter") != false || object_field(pawn, L"Controller"))
        return reject("Host melee proxy is ineligible.");
    if (!ordinary) return combat_ozen(enemy, world) && enemy_flag(enemy, L"bCanBeDamaged") == true &&
        apply_stock_point_damage(enemy, pawn, nullptr, contact.shape ? strike.attacker : actor_pose(pawn), strike.damage, &contact);
    if (!enemy_has_no_qte(enemy)) return reject("Host melee target has a QTE or no sequence field.");
    if (!pawn->HasAnyFlags(RF_Transient) || !status_manager(pawn)) return reject("Host melee proxy is ineligible.");
    if (!strike.item || checkpoint_native::held_item_id(pawn) != strike.item)
        return reject("Host melee proxy does not hold the admitted item.");
    auto* item = object_field(holding_manager(pawn), L"CurrentHoldingItem");
    auto* type = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAHoldingItem_MeleeWeaponBase"));
    if (!item || !usable(type) || !item->IsA(type) || object_field(item, L"Owner") != pawn)
        return reject("Host melee item class or owner mismatch.");
    const auto blocked = stock_melee_blocked(item, enemy);
    if (!blocked) return reject("Host melee invincibility query unavailable.");
    if (*blocked) return reject("Host melee target is invincible.");
    auto* fn=function(L"/Script/MadeInAbyss.MIABattleFunctionLibrary:CalcAttackResultFromMeleeWeapon",4,128,true);
    auto* lib=find(L"/Script/MadeInAbyss.Default__MIABattleFunctionLibrary");
    auto* output=static_cast<UScriptStruct*>(find(L"/Script/MadeInAbyss.AttackResult"));
    if (!usable(lib) || !fn || fn->GetOuterPrivate()!=lib->GetClassPrivate() || !usable(output)) return reject("Host melee calculator unavailable.");
    auto* result=enemy_hit_result(fn,L"AttackResult",output);
    if (!result) return reject("Host melee calculator result field unavailable.");
    const MeleeWeakPoints weak_points;
    FName hit_group{};
    auto* shape = contact_shape(enemy, pawn, strike, item, contact, weak_points, hit_group, log);
    if (!shape) return false;
    alignas(16) std::array<std::byte,128> args{};
    const auto put=[&](const wchar_t* name,UObject* obj){
        auto* p=scalar(fn,name,L"ObjectProperty",sizeof(UObject*),fn->GetParmsSize());
        if (!p) return false;
        *p->ContainerPtrToValuePtr<UObject*>(args.data())=obj;
        return true;
    };
    if (!put(L"Attacker",pawn)||!put(L"Target",enemy)||!put(L"Collision",shape)) return reject("Host melee calculator input mismatch.");
    auto* amount=scalar(output,L"Damage",L"FloatProperty",4,output->GetStructureSize());
    auto* kind=scalar(output,L"WeaponKind",L"EnumProperty",1,output->GetStructureSize());
    if (!kind) kind=scalar(output,L"WeaponKind",L"ByteProperty",1,output->GetStructureSize());
    if (!kind||!amount) return reject("Host melee weapon kind or damage field unavailable.");
    auto* weak = scalar(output,L"bWeak",L"BoolProperty",1,output->GetStructureSize());
    if (!weak) return reject("Host melee weak flag unavailable.");
    const bool body = shape == object_field(enemy, L"Mesh");
    const auto owner = enemy_identity(pawn);
    const auto victim = enemy_identity(enemy);
    const auto weapon = enemy_identity(static_cast<AActor*>(item));
    const EffectIdentity part(shape);
    const auto current_shape = [&] {
        if (body) return object_field(enemy, L"Mesh") == shape && part.matches(shape);
        return weak_points.visit(enemy, shape, [&](UObject* live, FName group) {
            return group == hit_group && part.matches(live) && weak_points.query_enabled(live);
        });
    };
    // Both combo delegates can change the equipped item or retire the proxy.
    const auto current = [&] {
        return owner.Get() == pawn && victim.Get() == enemy && weapon.Get() == item &&
               pawn->GetWorld() == world && enemy->GetWorld() == world && item->GetWorld() == world &&
               status_manager(pawn) && !object_field(pawn, L"Controller") && enemy_flag(pawn, L"bPlayableCharacter") == false &&
               object_field(holding_manager(pawn), L"CurrentHoldingItem") == item && object_field(item, L"Owner") == pawn &&
               current_shape();
    };
    if (!current() || !with_guest_combo(pawn, owner, [&] {
            if (!current() || checkpoint_native::held_item_id(pawn) != strike.item) return false;
            lib->ProcessEvent(fn, args.data());
            return true;
        }) || !current()) return reject("Host melee lost its proxy, weapon, contact or stock combo.");
    auto* fields = result->ContainerPtrToValuePtr<void>(args.data());
    const float damage = *amount->ContainerPtrToValuePtr<float>(fields);
    const auto family = *kind->ContainerPtrToValuePtr<std::uint8_t>(fields);
    const bool weak_hit = static_cast<FBoolProperty*>(weak)->GetPropertyValueInContainer(fields);
    if (family != (strike.machete ? 6 : 1) || !(damage > 0.f && damage <= 10000.f) || (body && weak_hit))
        return reject("Host melee rejected inconsistent stock attack result.");
    if (log) log(body ? "Host melee confirmed a native body contact." :
                 weak_hit ? "Host melee confirmed a stock weak hit." : "Host melee touched a tagged component without a stock weak result.");
    auto* wrapper = guest_melee_causer(pawn, item, contact, lib, output, fields, current);
    if (!wrapper) return reject("Host melee could not prepare the stock damage causer.");
    const auto source = enemy_identity(wrapper);
    if (source.Get() != wrapper) {
        if (usable(wrapper)) wrapper->K2_DestroyActor();
        return reject("Host melee could not pin its temporary damage causer.");
    }
    struct Retire {
        const FWeakObjectPtr& source;
        ~Retire() {
            if (auto* live = source.Get(); usable(live)) static_cast<AActor*>(live)->K2_DestroyActor();
        }
    } retire{source};
    return current() && ordinary_enemy_damage_target(enemy) &&
        object_field(wrapper, L"Causer") == item && object_field(wrapper, L"Instigator") == pawn &&
        apply_stock_point_damage(enemy, wrapper, nullptr, strike.attacker, damage, &contact);
}
