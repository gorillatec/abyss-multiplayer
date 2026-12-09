namespace enemy_player_death {

/// The unique game-over director keys its shipped enemy cinematics by this numbered stock table.
bool has_stock_cinematic(std::int32_t enemy_id) {
    if (enemy_id <= 0 || enemy_id > 9999) return false;
    constexpr auto Table = "/Game/MadeInAbyss/Core/Database/DT_EnemyGameoverInfo.DT_EnemyGameoverInfo";
    constexpr auto Row = L"/Game/MadeInAbyss/Maps/Sequence/Common/FEnemyGameoverSequence.FEnemyGameoverSequence";
    auto* object = load_typed_asset(Table, L"/Script/Engine.DataTable", L"DataTable");
    if (!object) return false;
    auto* table = static_cast<UDataTable*>(object);
    auto* row_type = table->GetRowStruct().Get();
    if (!usable(row_type) || row_type->GetPathName() != Row) return false;
    const auto name = L"EG_" + std::to_wstring(enemy_id) + L"_0";
    return table->FindRowUnchecked(FName(name.c_str(), FNAME_Find)) != nullptr;
}

/// The SDK exposes the cause getter, but its native backing field is not reflected.
/// Accept only the full retail getter on the already-verified executable, then read its field displacement.
std::optional<std::uint32_t> cause_offset(UFunction* getter) {
    constexpr std::array<std::uint8_t, 32> RetailGetter{
        0x48, 0x8b, 0x42, 0x20, 0x45, 0x33, 0xc9, 0x48, 0x85, 0xc0, 0x41, 0x0f, 0x95, 0xc1, 0x4c, 0x03,
        0xc8, 0x4c, 0x89, 0x4a, 0x20, 0x48, 0x8b, 0x81, 0xd0, 0x0b, 0x00, 0x00, 0x49, 0x89, 0x00, 0xc3
    };
    auto* image = guest_spawn_native::verified_executor().image;
    auto* entry = reinterpret_cast<const std::uint8_t*>(getter->GetFuncPtr());
    if (!image || !guest_spawn_native::is_image_code(image, entry, RetailGetter.size()) ||
        std::memcmp(entry, RetailGetter.data(), RetailGetter.size()) != 0) return {};
    std::uint32_t offset{};
    std::memcpy(&offset, entry + 24, sizeof(offset));
    return offset;
}

/// Checks only the caller's known native cause storage in the current, writable pawn allocation.
bool writable(void* slot, std::size_t size) {
    MEMORY_BASIC_INFORMATION memory{};
    if (VirtualQuery(slot, &memory, sizeof(memory)) != sizeof(memory) ||
        memory.State != MEM_COMMIT || memory.Type != MEM_PRIVATE || memory.Protect != PAGE_READWRITE) return false;
    const auto offset = reinterpret_cast<std::uintptr_t>(slot) - reinterpret_cast<std::uintptr_t>(memory.BaseAddress);
    return offset < memory.RegionSize && size <= memory.RegionSize - offset;
}

} // namespace enemy_player_death

/// Supplies the missing enemy cause only during an authenticated, genuinely lethal hit on the local seeker.
bool apply_enemy_death_cause(AActor* player, std::int32_t stock_enemy_id) {
    if (!usable(player)) return false;
    auto* controller = object_field(player, L"Controller");
    const auto health = native_float(player, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth");
    if (!controller || object_field(controller, L"Pawn") != player || !locally_controlled(controller) ||
        !health || !std::isfinite(*health) || *health > 0.0f ||
        !enemy_player_death::has_stock_cinematic(stock_enemy_id)) return false;

    using Cause = std::array<std::byte, 8>;
    auto* getter = function(L"/Script/MadeInAbyss.MIASeekerBase:BP_GetCauseOfDeath", 1, sizeof(Cause));
    auto* type = static_cast<UScriptStruct*>(find(L"/Script/MadeInAbyss.MIACauseOfDeath"));
    if (!getter || getter->GetParmsSize() != sizeof(Cause) || !usable(type) || type->GetStructureSize() != sizeof(Cause) ||
        !player->IsA(static_cast<UClass*>(getter->GetOuterPrivate()))) return false;

    auto* result = scalar(getter, L"ReturnValue", L"StructProperty", sizeof(Cause), sizeof(Cause));
    auto* id = scalar(type, L"ID", L"IntProperty", sizeof(std::int32_t), sizeof(Cause));
    auto* kind = scalar(type, L"DeathType", L"EnumProperty", sizeof(std::uint8_t), sizeof(Cause));
    if (!kind) kind = scalar(type, L"DeathType", L"ByteProperty", sizeof(std::uint8_t), sizeof(Cause));
    if (!result || static_cast<FStructProperty*>(result)->GetStruct().Get() != type || result->GetOffset_Internal() != 0 ||
        !id || id->GetOffset_Internal() != 4 || !kind || kind->GetOffset_Internal() != 0) return false;
    const auto offset = enemy_player_death::cause_offset(getter);
    const auto size = static_cast<std::size_t>(player->GetClassPrivate()->GetPropertiesSize());
    if (!offset || *offset > size || sizeof(Cause) > size - *offset) return false;
    auto* slot = reinterpret_cast<std::byte*>(player) + *offset;
    if (!enemy_player_death::writable(slot, sizeof(Cause))) return false;
    const auto pawn = enemy_identity(player);
    if (pawn.Get() != player) return false;

    alignas(8) Cause prior{};
    player->ProcessEvent(getter, prior.data());
    if (pawn.Get() != player) return false;
    constexpr std::uint8_t Unknown = 0, EnemyDamage = 1; // EDeathType in the shipping SDK.
    const auto cause = *kind->ContainerPtrToValuePtr<std::uint8_t>(prior.data());
    const auto known = *id->ContainerPtrToValuePtr<std::int32_t>(prior.data());
    if ((cause != Unknown && (cause != EnemyDamage || known != 0)) ||
        std::memcmp(slot, prior.data(), prior.size()) != 0) return false;

    alignas(8) auto next = prior;
    *kind->ContainerPtrToValuePtr<std::uint8_t>(next.data()) = EnemyDamage;
    *id->ContainerPtrToValuePtr<std::int32_t>(next.data()) = stock_enemy_id;
    std::memcpy(slot, next.data(), next.size());
    alignas(8) Cause verified{};
    player->ProcessEvent(getter, verified.data());
    if (verified == next) return true;
    if (pawn.Get() == player && std::memcmp(slot, next.data(), next.size()) == 0) {
        std::memcpy(slot, prior.data(), prior.size());
    }
    return false;
}
