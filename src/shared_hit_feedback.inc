/// SDK MIAEnemyBase impact fields in wire selector order. Zero is no cue.
constexpr std::array<const wchar_t*, MaxEnemyContactCue> EnemyImpactFields{
    L"DamageFromPickel", L"DamageFromMachete", L"DamageFromGun", L"DamageFromBow", L"DamageFromReg"};
constexpr std::string_view StockHumanHitBlood = "/Game/MadeInAbyss/Effects/Common/Blood/PS_Hit_Blood.PS_Hit_Blood";

/// A native melee contact schedules a reset through the weapon's owner. Detaching
/// the weapon doesn't cancel it. The longest stock supporter delay is one second
/// (also the timer fallback), and player delays are at most 0.3 seconds.
class MeleeHitStops {
    struct Contact {
        FWeakObjectPtr owner;
        float until{}, crossed{};
    };
    std::vector<Contact> contacts_;
    static constexpr auto Clock = L"/Script/Engine.Actor:GetGameTimeSinceCreation";
public:
    void observe(AActor* owner) {
        const auto age = native_float(owner, Clock);
        if (!age) return;
        // A later hit extends the wait for every earlier timer on this owner.
        std::erase_if(contacts_, [owner](const Contact& hit) { return !hit.owner.Get() || hit.owner.Get() == owner; });
        contacts_.push_back({enemy_identity(owner), *age + 1.f});
    }

    bool pending(UWorld* world, AActor* retiring = nullptr) {
        bool waiting = false;
        for (auto& hit : contacts_) {
            auto* owner = hit.owner.Get();
            if (!usable(owner) || (retiring && owner != retiring) || owner->GetWorld() != world) continue;
            const auto age = native_float(owner, Clock);
            if (age && *age > hit.until) {
                // Pawn retirement can run before the world's timer tick. Require
                // another advancing game frame, even after a pause or hitch.
                if (hit.crossed && *age > hit.crossed) { hit.owner = FWeakObjectPtr{}; continue; }
                hit.crossed = *age;
            }
            waiting = true;
        }
        return waiting;
    }
};
thread_local MeleeHitStops melee_hit_stops;

/// Reads a typed, canonical stock sound or particle from the live enemy.
std::string enemy_cosmetic_asset(AActor* enemy, const wchar_t* field, const wchar_t* type_path, std::string_view root) {
    auto* asset = object_field(enemy, field);
    auto* type = static_cast<UClass*>(find(type_path));
    if (!asset || !usable(type) || !asset->IsA(type)) return {};
    auto path = item_name(asset->GetPathName());
    return stock_enemy_cosmetic_path(path, root) ? std::move(path) : std::string{};
}

/// Looks up one authored SDK impact sound field by selector.
std::string stock_contact_asset(AActor* enemy, std::uint8_t cue) {
    return cue && cue <= EnemyImpactFields.size() ? enemy_cosmetic_asset(enemy, EnemyImpactFields[cue - 1],
        L"/Script/Engine.SoundCue", EnemySoundRoot) : std::string{};
}

/// Reads the configured blood particle before a lethal hit can retire the actor.
std::string stock_enemy_blood_asset(AActor* enemy) {
    return enemy_cosmetic_asset(enemy, L"BloodyEffectParticle", L"/Script/Engine.ParticleSystem", EnemyParticleRoot);
}

/// Selects the live native enemy's stock impact material for the authenticated weapon family.
std::uint8_t stock_contact_cue(AActor* enemy, bool machete) {
    const auto cue = static_cast<std::uint8_t>(machete ? 2 : 1);
    return stock_contact_asset(enemy, cue).empty() ? 0 : cue;
}

/// Plays an authenticated confirmed contact locally without calling its weapon or damage Blueprint.
bool play_stock_contact(AActor* actor, std::string_view cue) {
    if (!usable(actor) || !stock_enemy_cosmetic_path(cue, EnemySoundRoot)) return false;
    ActionSound sound; // Uses the existing spatial stock SoundCue playback, at normal gain and pitch.
    sound.asset = cue;
    return play_action_sound(actor, sound);
}

/// Selects the verified stock blood particle configured on a native enemy.
std::uint8_t stock_enemy_blood(AActor* enemy) {
    return !stock_enemy_blood_asset(enemy).empty();
}

/// Selects one optional cue from the already checked host asset record.
std::string_view enemy_stock_impact(const EnemyPresentation* presentation, std::uint8_t cue) {
    return presentation && cue && cue <= presentation->impacts.size() ? presentation->impacts[cue - 1] : std::string_view{};
}

/// Stores the guest's contact point until the host confirms the same swing and enemy.
struct GuestMeleeContact {
    EnemyHit hit;
    std::array<float, 3> point{};
    std::array<float, 3> blood_rotation{};
    ULONGLONG expires{};
    FName tag{};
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

/// Both native and relayed swings consult the same live invincibility test.
std::optional<bool> stock_melee_blocked(UObject* weapon, AActor* target) {
    auto* test = function(L"/Script/MadeInAbyss.MIAHoldingItem_MeleeWeaponBase:IsInvincible", 2, 16);
    if (!test || !weapon->IsA(static_cast<UClass*>(test->GetOuterPrivate()))) return std::nullopt;
    auto* input = scalar(test, L"Target", L"ObjectProperty", sizeof(UObject*), test->GetParmsSize());
    auto* output = scalar(test, L"ReturnValue", L"BoolProperty", 1, test->GetParmsSize());
    if (!input || !output) return std::nullopt;
    alignas(16) std::array<std::byte, 16> native{};
    *input->ContainerPtrToValuePtr<UObject*>(native.data()) = target;
    weapon->ProcessEvent(test, native.data());
    return static_cast<FBoolProperty*>(output)->GetPropertyValueInContainer(native.data());
}

// Only the simulator's stock roll decides critical hits. A weak point alone is not a critical.
bool stock_critical_hit(UStruct* type, void* result) {
    if (!usable(type) || !result) return false;
    auto* critical = scalar(type, L"bCritical", L"BoolProperty", 1, type->GetStructureSize());
    return critical && static_cast<FBoolProperty*>(critical)->GetPropertyValueInContainer(result);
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
    if (!hit || !attack || !point || !normal || !kind) return std::nullopt;
    auto* stats = attack->ContainerPtrToValuePtr<void>(frame);
    const auto family = *kind->ContainerPtrToValuePtr<std::uint8_t>(stats);
    if (family != 1 && family != 6) return std::nullopt; // SDK EWeaponKind Pickel or Machete.

    const auto blocked_result = stock_melee_blocked(weapon, target);
    if (!blocked_result) return std::nullopt;
    const bool blocked = *blocked_result;
    const bool critical_hit = stock_critical_hit(attack_type, stats);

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
                              const std::array<float, 3>& rotation, bool* dispatched = nullptr,
                              std::array<float, 3> size_scale = {1, 1, 1}) {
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
    *scale->ContainerPtrToValuePtr<std::array<float, 3>>(frame.data()) = size_scale;
    static_cast<FBoolProperty*>(cleanup)->SetPropertyValueInContainer(frame.data(), true);
    static_cast<FBoolProperty*>(activate)->SetPropertyValueInContainer(frame.data(), true);
    if (dispatched) *dispatched = true;
    library->ProcessEvent(spawn, frame.data());
    auto* particle = *result->ContainerPtrToValuePtr<UObject*>(frame.data());
    return usable(particle) ? particle : nullptr;
}

/// Plays the stock contact flash and the enemy's configured blood once at the witnessed hit.
bool play_stock_impact(AActor* player, const SharedHitEffect& contact, std::string_view blood) {
    constexpr std::array<std::string_view, 3> Sparks{
        "/Game/MadeInAbyss/Effects/Item/Stick/PS_Stick01Hit01.PS_Stick01Hit01",
        "/Game/MadeInAbyss/Effects/Item/Stick/PS_CriticalHit.PS_CriticalHit",
        "/Game/MadeInAbyss/Effects/Item/Stick/PS_Stick01_Invalid.PS_Stick01_Invalid",
    };
    const auto variant = contact.spark;
    const bool spark = variant && variant <= Sparks.size() &&
        spawn_stock_particle(player, Sparks[variant - 1], contact.point, {});
    const bool spray = contact.blood && stock_enemy_cosmetic_path(blood, EnemyParticleRoot) &&
        spawn_stock_particle(player, blood, contact.point, contact.rotation);
    return spark || spray;
}
