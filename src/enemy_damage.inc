// Reads an enemy or spawner flag without assuming a native object offset.
std::optional<bool> enemy_damage_flag(UObject* object, const wchar_t* name) {
    const auto size = object->GetClassPrivate()->GetPropertiesSize();
    auto* flag = scalar(object, name, L"BoolProperty", 1, size);
    if (!flag) {
        flag = scalar(object, name, L"BoolProperty", sizeof(std::uint32_t), size);
    }
    return flag ? std::optional<bool>(static_cast<FBoolProperty*>(flag)->GetPropertyValueInContainer(object)) :
                  std::nullopt;
}

// Limits direct stock damage to ordinary Blueprints using the audited native enemy base.
bool ordinary_enemy_damage_target(AActor* enemy) {
    auto* type = enemy->GetClassPrivate();
    if (!type->GetPathName().starts_with(L"/Game/MadeInAbyss/Enemies/") ||
        !enemy_damage_flag(enemy, L"bCanBeDamaged").value_or(false) ||
        enemy_damage_flag(enemy, L"bSpawnSequence").value_or(true)) {
        return false;
    }
    // Native subclasses can implement their own phase and damage rules.
    for (unsigned depth = 0; usable(type) && depth < 16; ++depth) {
        const auto path = type->GetPathName();
        if (path.starts_with(L"/Script/")) {
            if (path != L"/Script/MadeInAbyss.MIAEnemyBase") {
                return false;
            }
            auto* spawner = object_field(enemy, L"OwnerSpawner");
            return !spawner || (!enemy_damage_flag(spawner, L"bInvokeEvent").value_or(true) &&
                                !enemy_damage_flag(spawner, L"bEventBattle").value_or(true));
        }
        type = static_cast<UClass*>(type->GetSuperStruct());
    }
    return false;
}

// Validates a reflected HitResult argument before sharing it between stock calls.
FProperty* enemy_hit_result(UFunction* call, const wchar_t* name, UScriptStruct* type) {
    auto* property = scalar(call, name, L"StructProperty", type->GetStructureSize(), call->GetParmsSize());
    return property && static_cast<FStructProperty*>(property)->GetStruct() == type ? property : nullptr;
}

// Obtains an engine-owned weak identity without changing a stock actor's lifetime.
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

// Applies one admitted guest contact to a live enemy through the stock host damage event.
bool apply_enemy_hit(AActor* enemy, AActor* host_player, const GuestEnemyHit& hit) {
    auto* world = usable(host_player) ? host_player->GetWorld() : nullptr;
    auto* player_class = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAPlayerBase"));
    if (!world || !usable(enemy) || enemy == host_player || enemy->GetWorld() != world ||
        !usable(player_class) || !host_player->IsA(player_class) || !finite(hit.attacker) ||
        !std::isfinite(hit.damage) || hit.damage <= 0.0f || !ordinary_enemy_damage_target(enemy)) {
        return false;
    }
    auto* controller = object_field(host_player, L"Controller");
    auto* collider = object_field(enemy, L"CapsuleComponent");
    auto* capsule_class = static_cast<UClass*>(find(L"/Script/Engine.CapsuleComponent"));
    if (!controller || object_field(controller, L"Pawn") != host_player || !usable(capsule_class) ||
        !collider || !collider->IsA(capsule_class) || object_field(enemy, L"RootComponent") != collider) {
        return false;
    }
    constexpr auto health_path = L"/Script/MadeInAbyss.MIACharacterBase:GetHealth";
    const auto before = native_float(enemy, health_path);
    auto* is_dead = function(L"/Script/MadeInAbyss.MIACharacterBase:GetIsDead", 1, 8);
    auto* dead = is_dead ? scalar(is_dead, L"ReturnValue", L"BoolProperty", 1, is_dead->GetParmsSize()) : nullptr;
    if (!before || *before <= 0.0f || !dead) {
        return false;
    }
    alignas(16) std::array<std::byte, 8> state{};
    enemy->ProcessEvent(is_dead, state.data());
    if (static_cast<FBoolProperty*>(dead)->GetPropertyValueInContainer(state.data())) {
        return false;
    }

    // Build the native weak hit references through Unreal rather than storing raw addresses.
    auto* library = find(L"/Script/Engine.Default__GameplayStatics");
    auto* make = function(L"/Script/Engine.GameplayStatics:MakeHitResult", 17, 512, true);
    auto* apply = function(L"/Script/Engine.GameplayStatics:ApplyPointDamage", 8, 512, true);
    auto* hit_type = static_cast<UScriptStruct*>(find(L"/Script/Engine.HitResult"));
    auto* damage_type = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIADamageType_Normal"));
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

    // The host uses its own collider and the admitted guest position for the cosmetic hit direction.
    std::array<float, 3> point{};
    if (!components(collider, L"/Script/Engine.SceneComponent:K2_GetComponentLocation", point)) {
        return false;
    }
    const std::array<float, 3> origin{hit.attacker.x, hit.attacker.y, hit.attacker.z};
    const std::array<float, 3> delta{point[0] - origin[0], point[1] - origin[1], point[2] - origin[2]};
    const float distance = std::hypot(delta[0], delta[1], delta[2]);
    if (!std::isfinite(distance) || distance < 0.01f) {
        return false;
    }
    const std::array<float, 3> direction{delta[0] / distance, delta[1] / distance, delta[2] / distance};
    const std::array<float, 3> normal{-direction[0], -direction[1], -direction[2]};

    alignas(16) std::array<std::byte, 512> make_frame{};
    alignas(16) std::array<std::byte, 512> apply_frame{};
    // All inputs must match the reflected engine ABI before the damage call can run.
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
    if (!blocking || !make_value(L"HitActor", L"ObjectProperty", enemy) ||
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
    if (!apply_value(L"DamagedActor", L"ObjectProperty", enemy) ||
        !apply_value(L"BaseDamage", L"FloatProperty", hit.damage) ||
        !apply_value(L"HitFromDirection", L"StructProperty", direction) ||
        !apply_value(L"EventInstigator", L"ObjectProperty", controller) ||
        !apply_value(L"DamageCauser", L"ObjectProperty", host_player) ||
        !apply_value(L"DamageTypeClass", L"ClassProperty", damage_type)) {
        return false;
    }
    library->ProcessEvent(make, make_frame.data());
    std::memcpy(hit_info->ContainerPtrToValuePtr<void>(apply_frame.data()),
                made->ContainerPtrToValuePtr<void>(make_frame.data()), made->GetElementSize());

    // MakeHitResult has just allocated the engine serial for the target's weak reference.
    FWeakObjectPtr target;
    target = enemy;
    if (target.Get() != enemy) {
        return false;
    }
    library->ProcessEvent(apply, apply_frame.data());
    auto* current = target.Get();
    const auto after = native_float(current, health_path);
    return after && *after < *before;
}
