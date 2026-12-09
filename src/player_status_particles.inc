/// Observes the shipped poison ability's live emitter when it lives outside the usual body attachment tree.
void collect_player_status_particles(AActor* actor, UObject* body, const EffectCapture& previous,
                                     EffectCapture& captured) {
    if (!usable(body) || captured.count == captured.active.size()) return;
    auto* manager = checkpoint_abnormal_manager(actor);
    auto* conditions = function(L"/Script/MadeInAbyss.MIAAbnormalState:GetAbnormalStateBitMask", 1, 8);
    auto* mask_result = conditions ? scalar(conditions, L"ReturnValue", L"IntProperty", sizeof(std::int32_t),
                                           conditions->GetParmsSize()) : nullptr;
    if (!manager || !mask_result) return;
    alignas(8) std::array<std::byte, 8> state{};
    manager->ProcessEvent(conditions, state.data());
    const auto mask = *mask_result->ContainerPtrToValuePtr<std::int32_t>(state.data());
    if (mask <= 0 || mask > 63 || !(mask & 15)) return;

    auto* asc = object_field(actor, L"AbilitySystemComponent");
    auto* query = function(L"/Script/MadeInAbyss.MIAAbilitySystemComponent:FindCurrentAbility", 2, 16);
    auto* class_arg = query ? scalar(query, L"abilityClass", L"ClassProperty", sizeof(UClass*), query->GetParmsSize()) : nullptr;
    auto* result = query ? scalar(query, L"ReturnValue", L"ObjectProperty", sizeof(UObject*), query->GetParmsSize()) : nullptr;
    auto* avatar = function(L"/Script/GameplayAbilities.GameplayAbility:GetAvatarActorFromActorInfo", 1, 8);
    auto* owner = avatar ? scalar(avatar, L"ReturnValue", L"ObjectProperty", sizeof(UObject*), avatar->GetParmsSize()) : nullptr;
    auto* base = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAGA_Player_DetrimentalEffectBase"));
    auto* component_type = static_cast<UClass*>(find(L"/Script/Engine.ParticleSystemComponent"));
    auto* asset_type = static_cast<UClass*>(find(L"/Script/Engine.ParticleSystem"));
    if (!usable(asc) || !class_arg || !result || !owner || !usable(base) || !usable(component_type) ||
        !usable(asset_type) || !asc->IsA(static_cast<UClass*>(query->GetOuterPrivate()))) return;

    // EAbnormalState indexes exactly the stock ability classes for these four conditions.
    constexpr std::array StockAbilities{
        L"/Game/MadeInAbyss/Core/Abilities/GA_Player_DetrimentalEffect_BluePoison.GA_Player_DetrimentalEffect_BluePoison_C",
        L"/Game/MadeInAbyss/Core/Abilities/GA_Player_DetrimentalEffect_RedPoison.GA_Player_DetrimentalEffect_RedPoison_C",
        L"/Game/MadeInAbyss/Core/Abilities/GA_Player_DetrimentalEffect_TamaPoison.GA_Player_DetrimentalEffect_TamaPoison_C",
        L"/Game/MadeInAbyss/Core/Abilities/GA_Player_Paralyze.GA_Player_Paralyze_C",
    };
    for (std::size_t i = 0; i < StockAbilities.size(); ++i) {
        if (!(mask & (1u << i))) continue;
        auto* candidate = find(StockAbilities[i]);
        if (!usable(candidate) || !candidate->IsA<UClass>()) continue;
        auto* type = static_cast<UClass*>(candidate);
        if (!type->IsChildOf(base)) continue;
        alignas(16) std::array<std::byte, 16> frame{};
        *class_arg->ContainerPtrToValuePtr<UClass*>(frame.data()) = type;
        asc->ProcessEvent(query, frame.data());
        auto* ability = *result->ContainerPtrToValuePtr<UObject*>(frame.data());
        if (!usable(ability) || !ability->IsA(type) || !ability->IsA(static_cast<UClass*>(avatar->GetOuterPrivate())) ||
            ability->HasAnyFlags(RF_ClassDefaultObject)) continue;
        auto* active = scalar(ability, L"bIsActive", L"BoolProperty", 1, ability->GetClassPrivate()->GetPropertiesSize());
        if (!active || !static_cast<FBoolProperty*>(active)->GetPropertyValueInContainer(ability)) continue;
        state = {};
        ability->ProcessEvent(avatar, state.data());
        if (*owner->ContainerPtrToValuePtr<UObject*>(state.data()) != actor) continue;
        auto* particle = object_field(ability, L"SpawnedParticle");
        auto* template_ = object_field(ability, L"ParticleTemplate");
        if (!usable(particle) || !template_ || object_field(particle, L"Template") != template_) continue;
        FName socket{};
        if (object_field(particle, L"AttachParent") == body) {
            socket = animation_field<FName>({particle->GetClassPrivate(), particle}, L"AttachSocketName",
                                            L"NameProperty").value_or(FName{});
        }
        collect_particle(particle, body, socket, EffectAnchor::body, component_type, asset_type, previous, captured);
    }
}
