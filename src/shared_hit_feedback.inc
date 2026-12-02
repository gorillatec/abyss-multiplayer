/// Retail melee impact cues referenced by the enemy damage sound fields. Zero means no verified cue.
constexpr std::array<std::string_view, 8> StockContactCues{
    "/Game/MadeInAbyss/Sounds/CueDamage/A_DamageMeatPickel_Cue.A_DamageMeatPickel_Cue",
    "/Game/MadeInAbyss/Sounds/CueDamage/A_DamageMeatMachete_Cue.A_DamageMeatMachete_Cue",
    "/Game/MadeInAbyss/Sounds/CueDamage/A_DamageCarapacePickel_Cue.A_DamageCarapacePickel_Cue",
    "/Game/MadeInAbyss/Sounds/CueDamage/A_DamageCarapaceMachete_Cue.A_DamageCarapaceMachete_Cue",
    "/Game/MadeInAbyss/Sounds/CueDamage/A_DamageSoftbodyPickel_Cue.A_DamageSoftbodyPickel_Cue",
    "/Game/MadeInAbyss/Sounds/CueDamage/A_DamageSoftbodyMachete_Cue.A_DamageSoftbodyMachete_Cue",
    "/Game/MadeInAbyss/Sounds/CueDamage/A_DamageMetalPickel_Cue.A_DamageMetalPickel_Cue",
    "/Game/MadeInAbyss/Sounds/CueDamage/A_DamageMetalMachete_Cue.A_DamageMetalMachete_Cue",
};
static_assert(StockContactCues.size() == MaxEnemyContactCue);

/// Selects the live native enemy's stock impact material for the authenticated weapon family.
std::uint8_t stock_contact_cue(AActor* enemy, bool machete) {
    auto* sound = object_field(enemy, machete ? L"DamageFromMachete" : L"DamageFromPickel");
    auto* type = static_cast<UClass*>(find(L"/Script/Engine.SoundCue"));
    if (!sound || !usable(type) || !sound->IsA(type)) return 0;
    const auto path = item_name(sound->GetPathName()); // Compare the full object path, including the package leaf.
    const auto cue = std::find(StockContactCues.begin(), StockContactCues.end(), path);
    return cue == StockContactCues.end() ? 0 : static_cast<std::uint8_t>(cue - StockContactCues.begin() + 1);
}

/// Plays an authenticated confirmed contact locally without calling its weapon or damage Blueprint.
bool play_stock_contact(AActor* actor, std::uint8_t cue) {
    if (!usable(actor) || !cue || cue > StockContactCues.size()) return false;
    ActionSound sound; // Uses the existing spatial stock SoundCue playback, at normal gain and pitch.
    sound.asset = StockContactCues[cue - 1];
    return play_action_sound(actor, sound);
}

/// The stock weapon hit Blueprint uses these enemy-authored ParticleSystem references.
constexpr std::array<std::string_view, MaxEnemyContactBlood> StockContactBlood{
    "/Game/MadeInAbyss/Effects/Common/Blood/PS_Hit_Blood.PS_Hit_Blood",
    "/Game/MadeInAbyss/Effects/Common/Blood/PS_Hit_Blood_Insect.PS_Hit_Blood_Insect",
};

/// Selects the verified stock blood particle configured on a native enemy.
std::uint8_t stock_enemy_blood(AActor* enemy) {
    auto* particle = object_field(enemy, L"BloodyEffectParticle");
    if (!particle || particle->GetClassPrivate()->GetPathName() != L"/Script/Engine.ParticleSystem") return 0;
    const auto path = item_name(particle->GetPathName());
    const auto variant = std::find(StockContactBlood.begin(), StockContactBlood.end(), path);
    return variant == StockContactBlood.end() ? 0 : static_cast<std::uint8_t>(variant - StockContactBlood.begin() + 1);
}

/// Stores the guest's contact point until the host confirms the same swing and enemy.
struct GuestMeleeContact {
    EnemyHit hit;
    std::array<float, 3> point{};
    std::array<float, 3> blood_rotation{};
    ULONGLONG expires{};
};

/// Converts the hit normal using the stock weapon Blueprint's +90-degree pitch rotation.
std::array<float, 3> stock_blood_rotation(const std::array<float, 3>& normal) {
    return {std::atan2(normal[0], std::hypot(normal[2], normal[1])) / DegreesToRadians,
            std::atan2(normal[1], -normal[2]) / DegreesToRadians, 0};
}

/// Reads a stock damage event's impact. Overlap-only attacks use the struck actor's center.
std::optional<StockHitPoint> companion_hit_point(UFunction* event, void* frame, UScriptStruct* type, AActor* victim) {
    auto* hit = enemy_hit_result(event, L"HitInfo", type);
    const auto extent = static_cast<std::size_t>(type->GetStructureSize());
    auto* point = scalar(type, L"ImpactPoint", L"StructProperty", sizeof(StockHitPoint::point), extent);
    auto* normal = scalar(type, L"ImpactNormal", L"StructProperty", sizeof(StockHitPoint::normal), extent);
    if (!hit || !point || !normal) return std::nullopt;
    auto* result = hit->ContainerPtrToValuePtr<void>(frame);
    using Vector = std::array<float, 3>;
    const auto pose = actor_pose(victim);
    if (!finite(pose)) return std::nullopt;
    StockHitPoint sample{*point->ContainerPtrToValuePtr<Vector>(result), *normal->ContainerPtrToValuePtr<Vector>(result)};
    const auto dx = sample.point[0] - pose.x, dy = sample.point[1] - pose.y, dz = sample.point[2] - pose.z;
    const auto n = std::hypot(sample.normal[0], sample.normal[1], sample.normal[2]);
    if (!(dx * dx + dy * dy + dz * dz <= 600.0f * 600.0f && n > 0.5f && n < 1.5f)) {
        sample = {{pose.x, pose.y, pose.z}, {0, 0, 1}};
    }
    return sample;
}

/// Copies one stock hit without retaining the native event frame or running the attack.
std::optional<SharedHitEffect> capture_stock_weapon_hit(UObject* weapon, UFunction* call, void* frame,
                                                       AActor* target, MapId map, std::uint32_t enemy) {
    auto* hit_type = static_cast<UScriptStruct*>(find(L"/Script/Engine.HitResult"));
    auto* attack_type = static_cast<UScriptStruct*>(find(L"/Script/MadeInAbyss.AttackResult"));
    if (!usable(hit_type) || !usable(attack_type)) return std::nullopt;
    auto* hit = enemy_hit_result(call, L"inHitResult", hit_type);
    auto* attack = enemy_hit_result(call, L"inAttackResult", attack_type);
    const auto hit_size = static_cast<std::size_t>(hit_type->GetStructureSize());
    const auto attack_size = static_cast<std::size_t>(attack_type->GetStructureSize());
    auto* point = scalar(hit_type, L"ImpactPoint", L"StructProperty", sizeof(StockHitPoint::point), hit_size);
    auto* normal = scalar(hit_type, L"ImpactNormal", L"StructProperty", sizeof(StockHitPoint::normal), hit_size);
    auto* kind = scalar(attack_type, L"WeaponKind", L"EnumProperty", 1, attack_size);
    if (!kind) kind = scalar(attack_type, L"WeaponKind", L"ByteProperty", 1, attack_size);
    auto* critical = scalar(attack_type, L"bCritical", L"BoolProperty", 1, attack_size);
    if (!hit || !attack || !point || !normal || !kind || !critical) return std::nullopt;
    auto* stats = attack->ContainerPtrToValuePtr<void>(frame);
    const auto family = *kind->ContainerPtrToValuePtr<std::uint8_t>(stats);
    if (family != 1 && family != 6) return std::nullopt; // SDK EWeaponKind Pickel or Machete.

    auto* test = function(L"/Script/MadeInAbyss.MIAHoldingItem_MeleeWeaponBase:IsInvincible", 2, 16);
    if (!test || !weapon->IsA(static_cast<UClass*>(test->GetOuterPrivate()))) return std::nullopt;
    auto* input = scalar(test, L"Target", L"ObjectProperty", sizeof(UObject*), test->GetParmsSize());
    auto* output = scalar(test, L"ReturnValue", L"BoolProperty", 1, test->GetParmsSize());
    if (!input || !output) return std::nullopt;
    alignas(16) std::array<std::byte, 16> native{};
    *input->ContainerPtrToValuePtr<UObject*>(native.data()) = target;
    weapon->ProcessEvent(test, native.data());
    const bool blocked = static_cast<FBoolProperty*>(output)->GetPropertyValueInContainer(native.data());
    const bool critical_hit = static_cast<FBoolProperty*>(critical)->GetPropertyValueInContainer(stats);

    using Vector = std::array<float, 3>;
    auto* sample = hit->ContainerPtrToValuePtr<void>(frame);
    return SharedHitEffect{map, enemy, *point->ContainerPtrToValuePtr<Vector>(sample),
        stock_blood_rotation(*normal->ContainerPtrToValuePtr<Vector>(sample)),
        blocked ? std::uint8_t{} : stock_contact_cue(target, family == 6),
        blocked ? std::uint8_t{} : stock_enemy_blood(target),
        static_cast<std::uint8_t>(blocked ? 3 : critical_hit ? 2 : 1)};
}

/// Creates a stock world-space Cascade emitter with engine-managed cleanup.
UObject* spawn_stock_particle(AActor* context, std::string_view path, const std::array<float, 3>& point,
                              const std::array<float, 3>& rotation) {
    auto* library = find(L"/Script/Engine.Default__GameplayStatics");
    auto* spawn = function(L"/Script/Engine.GameplayStatics:SpawnEmitterAtLocation", 9, 96, true);
    auto* asset = load_typed_asset(path, L"/Script/Engine.ParticleSystem", L"ParticleSystem");
    if (!asset || !spawn || !usable(library) || spawn->GetOuterPrivate() != library->GetClassPrivate()) return nullptr;
    const auto size = spawn->GetParmsSize();
    auto* world = scalar(spawn, L"WorldContextObject", L"ObjectProperty", sizeof(UObject*), size);
    auto* emitter = scalar(spawn, L"EmitterTemplate", L"ObjectProperty", sizeof(UObject*), size);
    auto* location = scalar(spawn, L"Location", L"StructProperty", sizeof(point), size);
    auto* rotator = scalar(spawn, L"Rotation", L"StructProperty", sizeof(rotation), size);
    auto* scale = scalar(spawn, L"Scale", L"StructProperty", sizeof(point), size);
    auto* cleanup = scalar(spawn, L"bAutoDestroy", L"BoolProperty", 1, size);
    auto* activate = scalar(spawn, L"bAutoActivateSystem", L"BoolProperty", 1, size);
    auto* result = scalar(spawn, L"ReturnValue", L"ObjectProperty", sizeof(UObject*), size);
    if (!world || !emitter || !location || !rotator || !scale || !cleanup || !activate || !result ||
        (!scalar(spawn, L"PoolingMethod", L"EnumProperty", 1, size) &&
         !scalar(spawn, L"PoolingMethod", L"ByteProperty", 1, size))) return nullptr;
    alignas(16) std::array<std::byte, 96> frame{}; // An all-zero pooling policy is stock None.
    *world->ContainerPtrToValuePtr<UObject*>(frame.data()) = context;
    *emitter->ContainerPtrToValuePtr<UObject*>(frame.data()) = asset;
    *location->ContainerPtrToValuePtr<std::array<float, 3>>(frame.data()) = point;
    *rotator->ContainerPtrToValuePtr<std::array<float, 3>>(frame.data()) = rotation;
    *scale->ContainerPtrToValuePtr<std::array<float, 3>>(frame.data()) = {1, 1, 1};
    static_cast<FBoolProperty*>(cleanup)->SetPropertyValueInContainer(frame.data(), true);
    static_cast<FBoolProperty*>(activate)->SetPropertyValueInContainer(frame.data(), true);
    library->ProcessEvent(spawn, frame.data());
    auto* particle = *result->ContainerPtrToValuePtr<UObject*>(frame.data());
    return usable(particle) ? particle : nullptr;
}

/// Plays the stock contact flash and the enemy's configured blood once at the witnessed hit.
bool play_stock_impact(AActor* player, const SharedHitEffect& contact) {
    constexpr std::array<std::string_view, 3> Sparks{
        "/Game/MadeInAbyss/Effects/Item/Stick/PS_Stick01Hit01.PS_Stick01Hit01",
        "/Game/MadeInAbyss/Effects/Item/Stick/PS_CriticalHit.PS_CriticalHit",
        "/Game/MadeInAbyss/Effects/Item/Stick/PS_Stick01_Invalid.PS_Stick01_Invalid",
    };
    const auto variant = contact.spark;
    const bool spark = variant && variant <= Sparks.size() &&
        spawn_stock_particle(player, Sparks[variant - 1], contact.point, {});
    const auto blood = contact.blood;
    const bool spray = blood && blood <= StockContactBlood.size() &&
        spawn_stock_particle(player, StockContactBlood[blood - 1], contact.point, contact.rotation);
    return spark || spray;
}
