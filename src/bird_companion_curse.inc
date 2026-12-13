/// Authored values from the local game's current Abyss layer.
struct BirdCurseLayer {
    int layer{};
    float gauge_max{}, accumulation{}, hp{}, health_floor{};
};

/// Resolves the stock layer and reads the real status data used by the local avatar.
std::optional<BirdCurseLayer> bird_curse_layer(AActor* local_player) {
    if (!usable(local_player) || !usable(local_player->GetWorld())) return {};
    auto* game = object_field(local_player->GetWorld(), L"OwningGameInstance");
    auto* stage = function(L"/Script/MadeInAbyss.MIAGameInstance:GetStageFloorNo", 1, 8);
    auto* floor = stage ? scalar(stage, L"ReturnValue", L"IntProperty", sizeof(std::int32_t), stage->GetParmsSize()) : nullptr;
    if (!game || !floor || !game->IsA(static_cast<UClass*>(stage->GetOuterPrivate()))) return {};
    alignas(8) std::array<std::byte, 8> frame{};
    game->ProcessEvent(stage, frame.data());
    const auto layer = *floor->ContainerPtrToValuePtr<std::int32_t>(frame.data());
    if (layer < 1 || layer > 5) return {};

    auto* library = find(L"/Script/MadeInAbyss.Default__MIACharacterBlueprintLibrary");
    auto* query = function(L"/Script/MadeInAbyss.MIACharacterBlueprintLibrary:GetAbyssCurseLevel", 1, 8, true);
    auto* result = query ? scalar(query, L"ReturnValue", L"IntProperty", sizeof(std::int32_t), query->GetParmsSize()) : nullptr;
    if (!usable(library) || !result || query->GetOuterPrivate() != library->GetClassPrivate()) return {};
    frame = {};
    library->ProcessEvent(query, frame.data());
    const auto index = *result->ContainerPtrToValuePtr<std::int32_t>(frame.data());
    if (index != layer - 1) return {}; // The contextless stock library clamps to five layers.

    auto* settings = object_field(status_manager(local_player), L"StatusInfo");
    auto* type = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIACharaStatusSetting"));
    if (!settings || !usable(type) || !settings->IsA(type)) return {};
    const auto rows = animation_rows({settings->GetClassPrivate(), settings}, L"RisingLoadSettings",
                                     L"/Script/MadeInAbyss.MIARisingLoadSetting", 5);
    if (index >= rows.count) return {};
    const auto row = rows.row(index);
    const auto maximum = animation_field<float>(row, L"RisingLoadGaugeMax", L"FloatProperty");
    const auto accumulation = animation_field<float>(row, L"RisingLoadValue", L"FloatProperty");
    const auto hp = animation_field<float>(row, L"LifeSubtraction", L"FloatProperty");
    const auto health_floor = animation_field<float>(row, L"LifeReductionLimiter", L"FloatProperty");
    if (!maximum || !accumulation || !hp || !health_floor || !(*maximum > 0 && *maximum <= 1000) ||
        !(*accumulation > 0 && *accumulation <= 1000) || !(*hp >= 0 && *hp <= 10000) ||
        !(*health_floor >= 0 && *health_floor <= 1)) return {};
    return BirdCurseLayer{layer, *maximum, *accumulation, *hp, *health_floor};
}

/// Sends the local stock supporter through Unreal's native damage callback once.
static void apply_bird_companion_curse_damage(AActor* companion, float amount) {
    auto* damage_type = find(L"/Script/MadeInAbyss.MIADamageType_AbyssCurse");
    auto* library = find(L"/Script/Engine.Default__GameplayStatics");
    auto* apply = function(L"/Script/Engine.GameplayStatics:ApplyDamage", 6, 64, true);
    if (!usable(damage_type) || !usable(library) || !apply || apply->GetOuterPrivate() != library->GetClassPrivate()) return;
    const auto size = apply->GetParmsSize();
    auto* victim = scalar(apply, L"DamagedActor", L"ObjectProperty", sizeof(UObject*), size);
    auto* damage = scalar(apply, L"BaseDamage", L"FloatProperty", sizeof(float), size);
    auto* kind = scalar(apply, L"DamageTypeClass", L"ClassProperty", sizeof(UObject*), size);
    auto* causer = scalar(apply, L"DamageCauser", L"ObjectProperty", sizeof(UObject*), size);
    if (!victim || !damage || !kind || !causer) return;
    alignas(16) std::array<std::byte, 64> frame{};
    *victim->ContainerPtrToValuePtr<UObject*>(frame.data()) = companion;
    *damage->ContainerPtrToValuePtr<float>(frame.data()) = amount;
    *kind->ContainerPtrToValuePtr<UObject*>(frame.data()) = damage_type;
    // Supporter CalcDamage requires a real character source, even for the Curse. Attribute it to the affected pawn.
    *causer->ContainerPtrToValuePtr<UObject*>(frame.data()) = companion;
    library->ProcessEvent(apply, frame.data());
}

/// Reg's supporter ID can be unset on the stock AI pawn. Its character ID is stable.
bool carried_reg(AActor* supporter) {
    return animation_field<std::int32_t>({supporter->GetClassPrivate(), supporter}, L"CharaID", L"IntProperty") == 20;
}

/// Keep the timed effect on the grip that started it. Layer damage is independent of the visual.
void apply_bird_companion_curse(AActor* companion, AActor* local_player, const BirdCurseLayer& info,
                                RemoteEffectSlot& symptom) {
    auto* supporter = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAAISupporterBase"));
    if (!usable(companion) || !usable(local_player) || !usable(supporter) || !companion->IsA(supporter) ||
        companion->GetWorld() != local_player->GetWorld()) return;

    // Reg's airborne curse clip has a sound cue but no human vomiting emitter.
    if (auto* mesh = object_field(companion, L"Mesh"); mesh && !carried_reg(companion)) {
        CharacterEffect effect;
        effect.asset = info.layer == 5 ? StockCurseVomitDeep : StockCurseVomit;
        effect.socket = "base-Neck"; // Stock airborne Curse animation notify placement.
        effect.location = {8.0f, -9.0f, 0.0f};
        spawn_remote_effect(symptom, companion, effect, false, true, mesh);
    }

    // Supporters lack the avatar's ailment gauges. Only the deeper layers supply stock HP loss.
    if (info.layer < 4 || info.hp <= 0) return;
    const auto hp = native_float(companion, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth");
    const auto max_hp = native_float(companion, L"/Script/MadeInAbyss.MIACharacterBase:GetMaxHealth");
    if (!hp || !max_hp || *hp <= 0 || *max_hp <= 0) return;
    const float amount = std::min(info.hp, *hp - info.health_floor * *max_hp);
    if (amount > 0) apply_bird_companion_curse_damage(companion, amount);
}
