/// Sweep only host components. A failed query or a miss cannot establish body damage.
UObject* contact_shape(AActor* enemy, AActor* pawn, const GuestEnemyHit& strike, UObject* item, StockHitPoint& contact, GameBridge::Log log) {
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
    auto* prim = static_cast<UClass*>(find(L"/Script/Engine.PrimitiveComponent"));
    auto* hit = static_cast<UScriptStruct*>(find(L"/Script/Engine.HitResult"));
    auto* sphere = stock_attack_sphere(item);
    if (!sphere || sphere->GetOuterPrivate() != item) return reject("Host melee has no owned attack sphere.");
    const auto radius = stock_attack_radius(sphere);
    auto* query = function(L"/Script/Engine.PrimitiveComponent:K2_SphereTraceComponent", 11, 512);
    auto* collision = function(L"/Script/Engine.PrimitiveComponent:GetCollisionEnabled", 1, 8);
    if (!radius) return reject("Host melee attack sphere has no positive scaled radius.");
    if (log) log(sphere == object_field(item, L"BoundingSphereComponent") ?
        "Host melee checked the general stock bound." : "Host melee checked the authored attack sphere.");
    if (!usable(prim) || !usable(hit) || !query || query->GetOuterPrivate() != prim || !collision ||
        collision->GetOuterPrivate() != prim) return reject("Host melee component trace functions unavailable.");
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
    auto* mode = scalar(collision, L"ReturnValue", L"ByteProperty", 1, collision->GetParmsSize());
    if (!mode) mode = scalar(collision, L"ReturnValue", L"EnumProperty", 1, collision->GetParmsSize());
    if (!start || !end || !extent || !bone || !result || !ok) return reject("Host melee sphere trace fields unavailable.");
    if (!time || !point || !normal || !mode) return reject("Host melee result fields or collision return unavailable.");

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
        body->ProcessEvent(collision, frame.data());
        const auto enabled = *mode->ContainerPtrToValuePtr<std::uint8_t>(frame.data());
        if (enabled != 1 && enabled != 3) return; // QueryOnly or QueryAndPhysics.
        ++queried;
        if (strike.hit.prior) {
            frame.fill(std::byte{});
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
    auto* weak = object_field(enemy, L"WeakPoint");
    auto* tags = weak && weak->GetOuterPrivate() == enemy && weak->IsA(prim) ?
        stock_array_view(weak, L"ComponentTags", L"NameProperty", sizeof(FName)) : nullptr;
    if (tags && tags->Num()) {
        const auto* values = static_cast<const FName*>(tags->GetData());
        static const FName key(L"WeakPoint1", FNAME_Find);
        if (key != FName{} && std::find(values, values + tags->Num(), key) != values + tags->Num()) trace(weak);
    }
    if (first <= 1.f) return contact.shape;
    if (!queried) return reject("Host melee found no query-enabled owned collision component.");
    return reject(returned ? "Host melee rejected a trace with invalid impact data." : "Host melee missed every eligible component.");
}

/// The native calculation runs once after verified possession, equipment, cooldown and contact.
float resolved_melee_damage(AActor* enemy, AActor* pawn, const GuestEnemyHit& strike, StockHitPoint& contact,
                            GameBridge::Log log = nullptr) {
    const auto reject = [log](const char* why) { if (log) log(why); return 0.f; };
    if (!pawn) return stock_man_toyer(enemy) ? strike.damage : 0.f;
    if (!ordinary_enemy_damage_target(enemy)) return combat_ozen(enemy, enemy->GetWorld()) ? strike.damage : 0.f;
    if (!enemy_has_no_qte(enemy)) return reject("Host melee target has a QTE or no sequence field.");
    if (pawn->GetWorld() != enemy->GetWorld() || object_field(pawn, L"Controller") ||
        !pawn->HasAnyFlags(RF_Transient) || !status_manager(pawn)) return reject("Host melee proxy is ineligible.");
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
    auto* shape = contact_shape(enemy, pawn, strike, item, contact, log);
    if (!shape) return 0.f;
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
    auto* classify = function(L"/Script/MadeInAbyss.MIABattleFunctionLibrary:GetDamageTypeClassFromAttackResult", 2, 128, true);
    auto* base = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIADamageTypeBase"));
    if (!classify || classify->GetOuterPrivate() != lib->GetClassPrivate() || !usable(base)) return reject("Host melee damage class lookup unavailable.");
    auto* input = enemy_hit_result(classify, L"AttackResult", output);
    auto* type_out = scalar(classify, L"ReturnValue", L"ClassProperty", sizeof(UClass*), classify->GetParmsSize());
    if (!input || !type_out) return reject("Host melee damage class parameters unavailable.");
    if (log) log(shape == object_field(enemy, L"Mesh") ? "Host melee confirmed a native body contact." :
                                                      "Host melee confirmed a tagged native weak component contact.");
    lib->ProcessEvent(fn, args.data());
    auto* fields = result->ContainerPtrToValuePtr<void>(args.data());
    const float damage = *amount->ContainerPtrToValuePtr<float>(fields);
    const auto family = *kind->ContainerPtrToValuePtr<std::uint8_t>(fields);
    if (family != (strike.machete ? 6 : 1) || !(damage > 0.f && damage <= 10000.f) ||
        (shape == object_field(enemy, L"Mesh") && static_cast<FBoolProperty*>(weak)->GetPropertyValueInContainer(fields))) return reject("Host melee rejected inconsistent stock attack result.");

    alignas(16) std::array<std::byte, 128> frame{};
    input->CopyCompleteValue(input->ContainerPtrToValuePtr<void>(frame.data()), fields);
    lib->ProcessEvent(classify, frame.data());
    auto* damage_type = *type_out->ContainerPtrToValuePtr<UClass*>(frame.data());
    if (!usable(damage_type) || !damage_type->IsChildOf(base)) return reject("Host melee received no stock damage class.");
    contact.damage_type = damage_type;
    return damage;
}
