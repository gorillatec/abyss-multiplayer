/// Reads an enemy or spawner flag without assuming a native object offset.
std::optional<bool> enemy_flag(UObject* object, const wchar_t* name) {
    const auto size = object->GetClassPrivate()->GetPropertiesSize();
    auto* flag = scalar(object, name, L"BoolProperty", 1, size);
    if (!flag) {
        flag = scalar(object, name, L"BoolProperty", sizeof(std::uint32_t), size);
    }
    return flag ? std::optional<bool>(static_cast<FBoolProperty*>(flag)->GetPropertyValueInContainer(object)) :
                  std::nullopt;
}

/// Limits direct stock damage to ordinary Blueprints using the audited native enemy base.
bool ordinary_enemy_damage_target(AActor* enemy) {
    auto* type = enemy->GetClassPrivate();
    if (!type->GetPathName().starts_with(L"/Game/MadeInAbyss/Enemies/") ||
        !enemy_flag(enemy, L"bCanBeDamaged").value_or(false) ||
        enemy_flag(enemy, L"bSpawnSequence").value_or(true)) {
        return false;
    }
    /// Native subclasses can implement their own phase and damage rules.
    for (unsigned depth = 0; usable(type) && depth < 16; ++depth) {
        const auto path = type->GetPathName();
        if (path.starts_with(L"/Script/")) {
            if (path != L"/Script/MadeInAbyss.MIAEnemyBase") {
                return false;
            }
            auto* spawner = object_field(enemy, L"OwnerSpawner");
            return !spawner || (enemy_flag(spawner, L"bEventBattle") == false &&
                (enemy_flag(spawner, L"bInvokeEvent") == false || verified_event_resident(enemy, spawner)));
        }
        type = static_cast<UClass*>(type->GetSuperStruct());
    }
    return false;
}

/// Recognizes the stock Man-toyer damage receiver and Party-targeting behavior.
bool stock_man_toyer(UObject* enemy) {
    return usable(enemy) && enemy->GetClassPrivate()->GetPathName() ==
        L"/Game/MadeInAbyss/Enemies/1180Fuchiitachi/AI/BP_1180Fuchiitachi.BP_1180Fuchiitachi_C";
}

/// Validates a reflected HitResult argument before sharing it between stock calls.
FProperty* enemy_hit_result(UFunction* call, const wchar_t* name, UScriptStruct* type) {
    auto* property = scalar(call, name, L"StructProperty", type->GetStructureSize(), call->GetParmsSize());
    return property && static_cast<FStructProperty*>(property)->GetStruct().Get() == type ? property : nullptr;
}

/// Obtains an engine-owned weak identity without changing a stock actor's lifetime.
FWeakObjectPtr enemy_identity(AActor* actor) {
    FWeakObjectPtr identity;
    identity = actor;
    if (identity.Get() == actor) {
        return identity;
    }
    auto* make = function(L"/Script/Engine.GameplayStatics:MakeHitResult", 17, 512, true);
    auto* library = find(L"/Script/Engine.Default__GameplayStatics");
    auto* target = make ? scalar(make, L"HitActor", L"ObjectProperty", sizeof(UObject*), make->GetParmsSize()) : nullptr;
    if (target && usable(library) && make->GetOuterPrivate() == library->GetClassPrivate()) {
        alignas(16) std::array<std::byte, 512> frame{};
        *target->ContainerPtrToValuePtr<UObject*>(frame.data()) = actor;
        library->ProcessEvent(make, frame.data());
        identity = actor;
    }
    return identity;
}

/// The world-space point and surface direction used in a confirmed stock hit.
struct StockHitPoint {
    std::array<float, 3> point{}, normal{};
    FName bone{}; // Set only by the owner's local physics query.
    UObject* shape{}; // Borrowed only for the synchronous host damage call.
    UClass* damage_type{};
};

// Only stock combat effects are transferable. Travel, curse, QTE and scripted throws have their own owners.
constexpr std::wstring_view ImpactKinds[]{
    L"Normal", L"ArmInjury", L"FootInjury",
    L"BluePoison", L"BluePoisonAndArmInjury", L"BluePoisonAndFootInjury",
    L"RedPoison", L"RedPoisonAndArmInjury", L"RedPoisonAndFootInjury",
    L"TamaPoison", L"TamaPoisonAndArmInjury", L"TamaPoisonAndFootInjury",
    L"Numbness", L"NumbnessAndArmInjury", L"NumbnessAndFootInjury"};
static_assert(std::size(ImpactKinds) == EnemyImpact::KindCount);
constexpr std::wstring_view ImpactPrefix = L"/Script/MadeInAbyss.MIADamageType_";

EnemyImpact stock_enemy_impact(UFunction* event, void* frame) {
    EnemyImpact impact;
    const auto size = event->GetParmsSize();
    if (auto* field = scalar(event, L"DamageTypeClass", L"ClassProperty", sizeof(UClass*), size)) {
        auto* type = *field->ContainerPtrToValuePtr<UClass*>(frame);
        if (usable(type)) {
            const auto full = type->GetPathName();
            const std::wstring_view name{full};
            if (name.starts_with(ImpactPrefix)) {
                const auto found = std::ranges::find(ImpactKinds, name.substr(ImpactPrefix.size()));
                if (found != std::end(ImpactKinds)) impact.kind = static_cast<std::uint8_t>(found - ImpactKinds);
            }
        }
    }
    auto* field = scalar(event, L"HitFromDirection", L"StructProperty", 3 * sizeof(float), size);
    if (field && static_cast<FStructProperty*>(field)->GetStruct().Get() == find(L"/Script/CoreUObject.Vector")) {
        const auto* v = field->ContainerPtrToValuePtr<float>(frame);
        const float length = std::hypot(v[0], v[1], v[2]);
        if (std::isfinite(length) && length > 0.001f) {
            for (int i = 0; i < 3; ++i)
                impact.direction[i] = static_cast<std::int8_t>(std::lround((v[i] / length) * 127.f));
        }
    }
    return impact;
}

/// Applies an admitted hit through the game's stock point-damage path.
bool apply_stock_point_damage(AActor* victim, AActor* causer, UObject* controller, Pose source, float amount,
                              StockHitPoint* contact = nullptr) {
    auto* collider = object_field(victim, L"CapsuleComponent");
    auto* capsule_class = static_cast<UClass*>(find(L"/Script/Engine.CapsuleComponent"));
    if (!usable(victim) || !finite(source) || !std::isfinite(amount) || amount <= 0.0f ||
        !usable(capsule_class) || !collider || !collider->IsA(capsule_class) ||
        object_field(victim, L"RootComponent") != collider) {
        return false;
    }
    constexpr auto health_path = L"/Script/MadeInAbyss.MIACharacterBase:GetHealth";
    const auto before = native_float(victim, health_path);
    auto* is_dead = function(L"/Script/MadeInAbyss.MIACharacterBase:GetIsDead", 1, 8);
    auto* dead = is_dead ? scalar(is_dead, L"ReturnValue", L"BoolProperty", 1, is_dead->GetParmsSize()) : nullptr;
    if (!before || *before <= 0.0f || !dead) {
        return false;
    }
    alignas(16) std::array<std::byte, 8> state{};
    victim->ProcessEvent(is_dead, state.data());
    if (static_cast<FBoolProperty*>(dead)->GetPropertyValueInContainer(state.data())) {
        return false;
    }

    /// Build the native weak hit references through Unreal rather than storing raw addresses.
    auto* library = find(L"/Script/Engine.Default__GameplayStatics");
    auto* make = function(L"/Script/Engine.GameplayStatics:MakeHitResult", 17, 512, true);
    auto* apply = function(L"/Script/Engine.GameplayStatics:ApplyPointDamage", 8, 512, true);
    auto* hit_type = static_cast<UScriptStruct*>(find(L"/Script/Engine.HitResult"));
    auto* damage_type = contact && contact->damage_type ? contact->damage_type :
        static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIADamageType_Normal"));
    if (!usable(library) || !make || !apply || !usable(hit_type) || !usable(damage_type) ||
        hit_type->GetStructureSize() <= 0 || make->GetOuterPrivate() != library->GetClassPrivate() ||
        apply->GetOuterPrivate() != library->GetClassPrivate()) {
        return false;
    }
    auto* made = enemy_hit_result(make, L"ReturnValue", hit_type);
    auto* hit_info = enemy_hit_result(apply, L"HitInfo", hit_type);
    if (!made || !hit_info) {
        return false;
    }

    /// Build the native hit direction from the source and the real target capsule.
    std::array<float, 3> point{};
    const bool skeletal_hit = contact && contact->bone != FName{};
    if (skeletal_hit || (contact && contact->shape)) {
        collider = contact->shape ? contact->shape : object_field(victim, L"Mesh");
        if (!usable(collider) || collider->GetOuterPrivate() != victim) return false;
        point = contact->point;
    } else if (!components(collider, L"/Script/Engine.SceneComponent:K2_GetComponentLocation", point)) {
        return false;
    }
    const std::array<float, 3> origin{source.x, source.y, source.z};
    const std::array<float, 3> delta{point[0] - origin[0], point[1] - origin[1], point[2] - origin[2]};
    const float distance = std::hypot(delta[0], delta[1], delta[2]);
    if (!std::isfinite(distance) || distance < 0.01f) {
        return false;
    }
    const std::array<float, 3> direction{delta[0] / distance, delta[1] / distance, delta[2] / distance};
    const auto normal = contact && contact->shape ? contact->normal :
        std::array<float, 3>{-direction[0], -direction[1], -direction[2]};

    alignas(16) std::array<std::byte, 512> make_frame{};
    alignas(16) std::array<std::byte, 512> apply_frame{};
    /// All inputs must match the reflected engine ABI before the damage call can run.
    const auto put = [](UFunction* call, void* frame, const wchar_t* name, const wchar_t* kind, const auto& value) {
        auto* field = scalar(call, name, kind, sizeof(value), call->GetParmsSize());
        if (!field) {
            return false;
        }
        std::memcpy(field->ContainerPtrToValuePtr<void>(frame), &value, sizeof(value));
        return true;
    };
    const auto make_value = [&](const wchar_t* name, const wchar_t* kind, const auto& value) {
        return put(make, make_frame.data(), name, kind, value);
    };
    auto* blocking = scalar(make, L"bBlockingHit", L"BoolProperty", 1, make->GetParmsSize());
    if (!blocking || (skeletal_hit && !make_value(L"HitBoneName", L"NameProperty", contact->bone)) ||
        !make_value(L"HitActor", L"ObjectProperty", victim) ||
        !make_value(L"HitComponent", L"ObjectProperty", collider) ||
        !make_value(L"Time", L"FloatProperty", 1.0f) || !make_value(L"Distance", L"FloatProperty", distance) ||
        !make_value(L"Location", L"StructProperty", point) || !make_value(L"ImpactPoint", L"StructProperty", point) ||
        !make_value(L"Normal", L"StructProperty", normal) || !make_value(L"ImpactNormal", L"StructProperty", normal) ||
        !make_value(L"TraceStart", L"StructProperty", origin) || !make_value(L"TraceEnd", L"StructProperty", point) ||
        !make_value(L"HitItem", L"IntProperty", std::int32_t{-1}) ||
        !make_value(L"FaceIndex", L"IntProperty", std::int32_t{-1})) {
        return false;
    }
    static_cast<FBoolProperty*>(blocking)->SetPropertyValueInContainer(make_frame.data(), true);
    const auto apply_value = [&](const wchar_t* name, const wchar_t* kind, const auto& value) {
        return put(apply, apply_frame.data(), name, kind, value);
    };
    if (!apply_value(L"DamagedActor", L"ObjectProperty", victim) ||
        !apply_value(L"BaseDamage", L"FloatProperty", amount) ||
        !apply_value(L"HitFromDirection", L"StructProperty", direction) ||
        !apply_value(L"EventInstigator", L"ObjectProperty", controller) ||
        !apply_value(L"DamageCauser", L"ObjectProperty", causer) ||
        !apply_value(L"DamageTypeClass", L"ClassProperty", damage_type)) {
        return false;
    }
    library->ProcessEvent(make, make_frame.data());
    std::memcpy(hit_info->ContainerPtrToValuePtr<void>(apply_frame.data()),
                made->ContainerPtrToValuePtr<void>(make_frame.data()), made->GetElementSize());

    /// MakeHitResult has just allocated the engine serial for the target's weak reference.
    FWeakObjectPtr target;
    target = victim;
    if (target.Get() != victim) {
        return false;
    }
    library->ProcessEvent(apply, apply_frame.data());
    auto* current = target.Get();
    const auto after = native_float(current, health_path);
    if (!after || !(*after < *before)) return false;
    if (contact) *contact = {point, normal};
    return true;
}

/// Uses native companion attribution when available. Man-toyers also accept stock damage without a causer.
bool apply_enemy_hit(AActor* enemy, AActor* companion, const GuestEnemyHit& hit, StockHitPoint& contact) {
    if (!usable(enemy) || (!ordinary_enemy_damage_target(enemy) &&
        !(companion && combat_ozen(enemy, enemy->GetWorld()) && enemy_flag(enemy, L"bCanBeDamaged").value_or(false))))
        return false;
    if (!companion) {
        // Retail MIAEnemyBase::CalcDamage applies normal damage to 1180 with a null causer.
        return stock_man_toyer(enemy) && apply_stock_point_damage(enemy, nullptr, nullptr, hit.attacker, hit.damage, &contact);
    }
    constexpr auto CompanionClass =
        L"/Game/MadeInAbyss/Maps/Sequence/Common/BP_Player_Seq.BP_Player_Seq_C";
    auto* world = usable(companion) ? companion->GetWorld() : nullptr;
    return usable(world) && enemy != companion && enemy->GetWorld() == world &&
           companion->GetClassPrivate()->GetPathName() == CompanionClass &&
           !enemy_flag(companion, L"bPlayableCharacter").value_or(true) &&
           !object_field(companion, L"Controller") &&
           apply_stock_point_damage(enemy, companion, nullptr, contact.shape ? hit.attacker : actor_pose(companion),
                                    hit.damage, &contact);
}

/// Read damage only from the stock JumpPress contact, never from proximity to a moving replica.
float croaker_landing_damage(AActor* enemy, UFunction* event, void* frame) {
    const AnimRow row{enemy->GetClassPrivate(), enemy};
    const auto species = animation_field<std::int32_t>(row, L"EnemyId", L"IntProperty").value_or(0);
    if (species < 1190 || species > 1192 ||
        animation_field<std::int32_t>(row, L"AttackID", L"IntProperty") != 6) return 0;
    auto* anim = animation_object(object_field(enemy, L"Mesh"), L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance");
    auto* clip = animation_object(anim, L"/Script/Engine.AnimInstance:GetCurrentActiveMontage");
    if (!clip || clip->GetPathName() !=
        L"/Game/MadeInAbyss/Enemies/1190Frog/Montages/AM_1190_JumpPress.AM_1190_JumpPress") return 0;
    const auto size = event->GetParmsSize();
    auto* damage = scalar(event, L"BaseDamage", L"FloatProperty", sizeof(float), size);
    auto* kind = scalar(event, L"DamageTypeClass", L"ClassProperty", sizeof(UClass*), size);
    auto* direction = scalar(event, L"HitFromDirection", L"StructProperty", sizeof(float) * 3, size);
    if (!damage || !kind || !direction) return 0;
    auto* normal_type = find(L"/Script/MadeInAbyss.MIADamageType_Normal");
    const auto* vector = direction->ContainerPtrToValuePtr<float>(frame);
    if (!normal_type || *kind->ContainerPtrToValuePtr<UClass*>(frame) != normal_type ||
        !(std::abs(vector[0]) < 0.01f && std::abs(vector[1]) < 0.01f && std::abs(vector[2] + 1.f) < 0.01f)) return 0;
    const float value = *damage->ContainerPtrToValuePtr<float>(frame);
    return value > 0 && value <= 1000.f ? value : 0;
}

/// The stock generic damage path handles a valid hit even if its visual source retired before arrival.
bool apply_shared_enemy_damage(AActor* player, AActor* mirror, float amount, const EnemyImpact& impact) {
    auto* controller = object_field(player, L"Controller");
    if (!usable(player) || !controller || object_field(controller, L"Pawn") != player ||
        !std::isfinite(amount) || amount <= 0.0f || amount > 1000.0f) {
        return false;
    }
    if (!impact.valid()) return false;
    StockHitPoint contact;
    if (impact.kind) {
        const auto path = std::wstring(ImpactPrefix).append(ImpactKinds[impact.kind]);
        auto* type = static_cast<UClass*>(find(path.c_str()));
        auto* base = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIADamageTypeBase"));
        if (usable(type) && usable(base) && type->IsChildOf(base)) contact.damage_type = type;
    }
    if (usable(mirror) && mirror->GetWorld() == player->GetWorld()) {
        auto source = actor_pose(mirror);
        const auto current = actor_pose(player);
        if (impact.direction != decltype(impact.direction){}) {
            // The attacker may have turned or moved since the hit. Preserve the host's incoming direction.
            source.x = current.x - impact.direction[0];
            source.y = current.y - impact.direction[1];
            source.z = current.z - impact.direction[2];
        }
        if (finite(source) && std::hypot(source.x - current.x, source.y - current.y, source.z - current.z) >= 1.0f) {
            return apply_stock_point_damage(player, mirror, nullptr, source, amount, &contact);
        }
    }
    auto* apply = function(L"/Script/Engine.GameplayStatics:ApplyDamage", 6, 48, true);
    auto* library = find(L"/Script/Engine.Default__GameplayStatics");
    auto* type = contact.damage_type ? contact.damage_type :
        static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIADamageType_Normal"));
    if (!apply || !usable(library) || apply->GetOuterPrivate() != library->GetClassPrivate() || !usable(type)) {
        return false;
    }
    const auto size = apply->GetParmsSize();
    auto* target = scalar(apply, L"DamagedActor", L"ObjectProperty", sizeof(UObject*), size);
    auto* damage = scalar(apply, L"BaseDamage", L"FloatProperty", sizeof(float), size);
    auto* damage_type = scalar(apply, L"DamageTypeClass", L"ClassProperty", sizeof(UClass*), size);
    constexpr auto health = L"/Script/MadeInAbyss.MIACharacterBase:GetHealth";
    const auto before = native_float(player, health);
    if (!target || !damage || !damage_type || !before || *before <= 0.0f) {
        return false;
    }
    alignas(16) std::array<std::byte, 48> frame{};
    *target->ContainerPtrToValuePtr<UObject*>(frame.data()) = player;
    *damage->ContainerPtrToValuePtr<float>(frame.data()) = amount;
    *damage_type->ContainerPtrToValuePtr<UClass*>(frame.data()) = type;
    const auto identity = enemy_identity(player);
    library->ProcessEvent(apply, frame.data());
    const auto after = native_float(identity.Get(), health);
    return after && *after < *before;
}
