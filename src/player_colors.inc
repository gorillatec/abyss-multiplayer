/// The same stock Seeker mesh can have different colors on every player in the room.
namespace player_colors {

constexpr std::string_view SeekerMeshes = "/Game/MadeInAbyss/Characters/Seeker/Meshes/";

/// Use the live player attribute, not the generic character component's construction defaults.
std::optional<SeekerColors> capture(AActor* player) {
    using namespace checkpoint_native;
    const auto status = object_record(status_manager(player));
    const auto attribute = struct_record(status, L"Attribute", L"/Script/MadeInAbyss.MIACharacterAttribute");
    const auto look = struct_record(attribute, L"Appearance", L"/Script/MadeInAbyss.MIACharacterAppearance");
    const auto choice = [&](const wchar_t* field) -> std::uint8_t {
        const auto* value = stock_int(look, field);
        return value && *value > 0 && *value <= 10 ? static_cast<std::uint8_t>(*value) : 0;
    };
    const SeekerColors colors{choice(L"SkinColor"), choice(L"HairColor"), choice(L"LeftEyeColor"),
                              choice(L"RightEyeColor"), choice(L"Inner")};
    return colors.valid() ? std::optional{colors} : std::nullopt;
}

/// Read the two stock table dimensions, checking the runtime array bounds at each step.
AnimRow palette(UObject* table, const wchar_t* family, int model, int color, bool texture) {
    if (!usable(table)) return {};
    const auto rows = animation_rows({table->GetClassPrivate(), table}, family,
        texture ? L"/Script/MadeInAbyss.MIAPartsMaterialSourceData" : L"/Script/MadeInAbyss.MIAPartsColorSourceData", 25);
    if (model <= 0 || model >= rows.count) return {};
    const auto choices = animation_rows(rows.row(model), texture ? L"Materials" : L"Colors",
        texture ? L"/Script/MadeInAbyss.MIAPartsMaterialIndividualSourceData" :
                  L"/Script/MadeInAbyss.MIAPartsColorIndividualSourceData", 11);
    return color > 0 && color < choices.count ? choices.row(color) : AnimRow{};
}

/// Eye and ear slot indices differ between faces. Resolve the authored slot by name.
UObject* material(UObject* component, const wchar_t* slot) {
    auto* query = function(L"/Script/Engine.MeshComponent:GetMaterialIndex", 2, 16);
    if (!query || !component->IsA(static_cast<UClass*>(query->GetOuterPrivate()))) return nullptr;
    const auto size = query->GetParmsSize();
    auto* name = scalar(query, L"MaterialSlotName", L"NameProperty", sizeof(FName), size);
    auto* result = scalar(query, L"ReturnValue", L"IntProperty", sizeof(int), size);
    if (!name || !result) return nullptr;
    alignas(16) std::array<std::byte, 16> frame{};
    *name->ContainerPtrToValuePtr<FName>(frame.data()) = FName(slot, FNAME_Add);
    component->ProcessEvent(query, frame.data());
    const int index = *result->ContainerPtrToValuePtr<int>(frame.data());
    return index >= 0 && index < 32 ? ReplicaMaterial::instance(component, index) : nullptr;
}

/// Only local, cooked table entries supply texture paths. Empty entries inherit the mesh defaults.
void paint(UObject* instance, AnimRow tint, AnimRow textures) {
    using Color = std::array<float, 4>;
    static const auto vector = ReplicaMaterial::parameter(L"/Script/Engine.MaterialInstanceDynamic:SetVectorParameterValue",
                                                           L"StructProperty", sizeof(Color));
    static const auto texture = ReplicaMaterial::parameter(L"/Script/Engine.MaterialInstanceDynamic:SetTextureParameterValue",
                                                            L"ObjectProperty", sizeof(UObject*));
    if (!instance || !tint.type || !vector.call || !texture.call) return;
    for (const auto* field : {L"BaseColor", L"ShadowColor", L"RimLightColor"}) {
        const auto value = animation_field<Color>(tint, field, L"StructProperty");
        // The UCel material spells this parameter differently from the SDK property.
        const auto* key = std::wstring_view{field} == L"ShadowColor" ? L"ShaodwColorShadow" : field;
        // A transparent table entry (notably eye rim light) leaves the parent's parameter untouched.
        if (value && (*value)[3] > 0.f) ReplicaMaterial::set(instance, vector, FName(key, FNAME_Add), *value);
    }
    if (!textures.type) return;
    for (const auto* field : {L"BaseTexture", L"IntensityTexture", L"NormalTexture", L"BloodTexture"}) {
        auto* property = scalar(textures.type, field, L"SoftObjectProperty", FSoftObjectPtr::StaticSize(),
                                textures.type->GetStructureSize());
        if (!property) continue;
        const auto& ref = property->ContainerPtrToValuePtr<FSoftObjectPtr>(textures.data)->ToSoftObjectPath();
        if (!ref.IsAsset()) continue;
        const auto path = item_name(ref.GetAssetPathName().ToString());
        if (!path.starts_with("/Game/MadeInAbyss/Characters/Seeker/")) continue;
        if (auto* asset = load_typed_asset(path, L"/Script/Engine.Texture2D", L"Texture2D"))
            ReplicaMaterial::set(instance, texture, FName(field, FNAME_Add), asset);
    }
}

/// Bind once when the mod-owned meshes are assembled. No palette work is needed on movement ticks.
void apply(const Proxy& proxy, UObject* body) {
    if (!proxy.assets || !proxy.assets->colors || !proxy.assets->colors->valid() ||
        !proxy.assets->meshes[0].starts_with(SeekerMeshes)) return;
    const auto& colors = *proxy.assets->colors;
    auto* textures = find(L"/Game/MadeInAbyss/Core/Characters/PartsMaterialData_GenericCharacter.PartsMaterialData_GenericCharacter");
    auto* tints = object_field(textures, L"PartsColorDataSet");
    if (!tints) return;
    for (const auto part : {MeshSlot::body, MeshSlot::face, MeshSlot::hair}) {
        const auto index = static_cast<std::size_t>(part);
        auto* mesh = part == MeshSlot::body ? body : object_field(proxy.parts[index].Get(), L"SkeletalMeshComponent");
        auto* asset = object_field(mesh, L"SkeletalMesh");
        if (!asset || !proxy.assets->meshes[index].starts_with(SeekerMeshes) ||
            mesh_path(asset) != proxy.assets->meshes[index]) continue;
        const auto name = asset->GetName();
        const auto prefix = part == MeshSlot::body ? L"SK_Body" : part == MeshSlot::face ? L"SK_Face" : L"SK_Hair";
        if (!name.starts_with(prefix) || name.size() < 9 || name[7] < L'0' || name[7] > L'9' ||
            name[8] < L'0' || name[8] > L'9') continue;
        const int model = (name[7] - L'0') * 10 + (name[8] - L'0');
        const auto bind = [&](const wchar_t* slot, int id, const wchar_t* family, const wchar_t* images = nullptr) {
            const auto tint = palette(tints, family, model, id, false);
            if (tint.type) paint(material(mesh, slot), tint, palette(textures, images ? images : family, model, id, true));
        };
        if (part == MeshSlot::hair) {
            bind(L"Hair", colors.hair, L"HairDatas");
        } else if (part == MeshSlot::face) {
            bind(L"Face", colors.skin, name.ends_with(L"_M") ? L"MaleFaceDatas" : L"FemaleFaceDatas");
            bind(L"Eye_L", colors.left_eye, L"EyeDatas");
            bind(L"Eye_R", colors.right_eye, L"EyeDatas");
            // The stock ear uses the F face texture even on the M face variants.
            bind(L"Ear", colors.skin, L"FemaleEarDatas", L"FemaleFaceDatas");
        } else if (name.ends_with(L"_F")) {
            bind(L"Skin_F", colors.skin, L"FemaleSkinDatas", L"FemaleSkinForRoomwearDatas");
        } else if (name.ends_with(L"_M")) {
            bind(L"Skin_M", colors.skin, L"MaleSkinDatas", L"MaleSkinForRoomwearDatas");
        } else {
            bind(L"Skin", colors.skin, L"MaleSkinDatas");
            for (const auto* slot : {L"Inner_Body", L"Inner_Arm", L"Inner_Leg"})
                bind(slot, colors.inner, L"InnerDatas");
        }
    }
}

} // namespace player_colors
