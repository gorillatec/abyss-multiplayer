/// Select by exact native class and mesh, independent of temporary dynamic materials on a live actor.
std::uint16_t stock_material_id(AActor* enemy, std::string_view mesh) {
    if (!usable(enemy)) return 0;
    std::wstring type;
    for (const auto& skin : enemy_materials::Skins) {
        if (skin.mesh != mesh) continue;
        if (type.empty()) type = enemy->GetClassPrivate()->GetPathName();
        if (skin.actor == type) return skin.id;
    }
    return 0;
}

/// Apply only a local cooked recipe to a freshly bound replica. Zero leaves mesh defaults intact.
bool apply_enemy_materials(UObject* body, std::string_view mesh, std::uint16_t id) {
    if (!id) return true;
    const auto* skin = enemy_materials::lookup(mesh, id);
    if (!skin || !usable(body)) return false;
    auto* set = function(L"/Script/Engine.PrimitiveComponent:SetMaterial", 2, 16);
    if (!set || !body->IsA(static_cast<UClass*>(set->GetOuterPrivate()))) return false;
    auto* index = scalar(set, L"ElementIndex", L"IntProperty", sizeof(std::int32_t), set->GetParmsSize());
    auto* value = scalar(set, L"Material", L"ObjectProperty", sizeof(UObject*), set->GetParmsSize());
    if (!index || !value) return false;

    // Load every required slot before changing the first one.
    std::array<UObject*, 4> materials{};
    std::size_t count{};
    for (; count < skin->slots.size() && skin->slots[count]; ++count) {
        materials[count] = load_typed_asset(skin->path(count), L"/Script/Engine.MaterialInstanceConstant",
                                            L"MaterialInstanceConstant");
        if (!materials[count]) return false;
    }
    for (std::size_t slot = 0; slot < count; ++slot) {
        alignas(16) std::array<std::byte, 16> frame{};
        *index->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = static_cast<std::int32_t>(slot);
        *value->ContainerPtrToValuePtr<UObject*>(frame.data()) = materials[slot];
        body->ProcessEvent(set, frame.data());
    }
    return true;
}
