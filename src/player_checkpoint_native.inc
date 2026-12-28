namespace checkpoint_native {

constexpr auto ItemType = L"/Script/MadeInAbyss.MIAItem";
constexpr auto IntType = L"IntProperty";
constexpr std::int32_t ItemStride = 16; ///< Pinned retail FMIAItem size independently checked by the loot bridge.

/// A reflected object's fields or an embedded stock struct and its owning memory.
struct Record {
    UStruct* type{};
    void* data{};
    std::size_t size{};
};

/// All live native locations owned by the locally controlled player.
struct StockPlayer {
    UObject* instance{};
    UObject* status{};
    UObject* backpack_component{};
    std::array<Record, 4> bags; ///< Live backpack, storage, key items and the GameInstance backpack mirror.
    Record attribute;
    Record saved_attribute;
};

/// Reads a class schema only after checking the live object's identity.
Record object_record(UObject* object) {
    if (!usable(object)) return {};
    auto* type = object->GetClassPrivate();
    const auto size = type->GetPropertiesSize();
    return size > 0 ? Record{type, object, static_cast<std::size_t>(size)} : Record{};
}

/// Refuses to interpret an embedded field as a different retail structure.
Record struct_record(Record owner, const wchar_t* name, const wchar_t* path) {
    if (!owner.type) return {};
    auto* field = owner.type->GetPropertyByNameInChain(name);
    if (!field || field->GetClass().GetFName().ToString() != L"StructProperty") return {};
    auto* type = static_cast<FStructProperty*>(field)->GetStruct().Get();
    if (!usable(type) || type->GetPathName() != path || type->GetStructureSize() <= 0 ||
        scalar(owner.type, name, L"StructProperty", type->GetStructureSize(), owner.size) != field) return {};
    return {type, field->ContainerPtrToValuePtr<void>(owner.data), static_cast<std::size_t>(type->GetStructureSize())};
}

/// Returns storage for one exact reflected integer field.
std::int32_t* stock_int(Record record, const wchar_t* name) {
    auto* field = record.type ? scalar(record.type, name, IntType, sizeof(std::int32_t), record.size) : nullptr;
    return field ? field->ContainerPtrToValuePtr<std::int32_t>(record.data) : nullptr;
}

/// Verifies the inner field and guards counts before reading or replacing an Unreal array.
FScriptArray* stock_array(Record owner, const wchar_t* name, std::wstring_view kind, std::int32_t stride,
                          std::size_t limit, const wchar_t* inner_path = nullptr) {
    auto* field = owner.type ? scalar(owner.type, name, L"ArrayProperty", sizeof(FScriptArray), owner.size) : nullptr;
    auto* inner = field ? static_cast<FArrayProperty*>(field)->GetInner() : nullptr;
    if (!inner || inner->GetElementSize() != stride || inner->GetArrayDim() != 1 ||
        inner->GetClass().GetFName().ToString() != kind) return nullptr;
    if (inner_path) {
        auto* type = static_cast<FStructProperty*>(inner)->GetStruct().Get();
        if (!usable(type) || type->GetPathName() != inner_path || type->GetStructureSize() != stride) return nullptr;
    }
    auto* list = field->ContainerPtrToValuePtr<FScriptArray>(owner.data);
    const auto count = list->Num();
    return count >= 0 && static_cast<std::size_t>(count) <= limit && list->Max() >= count &&
        (!count || list->GetData()) ? list : nullptr;
}

/// Reads the live player and the stock GameInstance stores belonging to the same world.
StockPlayer stock_player(AActor* actor) {
    constexpr auto Backpack = L"/Script/MadeInAbyss.MIABackPack";
    constexpr auto Attribute = L"/Script/MadeInAbyss.MIACharacterAttribute";
    auto* instance = usable(actor) ? object_field(actor->GetWorld(), L"OwningGameInstance") : nullptr;
    auto* type = static_cast<UClass*>(find(GameInstanceClass));
    if (!instance || !usable(type) || !instance->IsA(type)) return {};
    auto* status = status_manager(actor);
    auto* backpack = object_field(actor, L"BackpackComponent");
    const auto game = object_record(instance);
    return {instance, status, backpack, {
        struct_record(object_record(backpack), L"BackPack", Backpack),
        struct_record(game, L"Itembox", L"/Script/MadeInAbyss.MIAItemBox"),
        struct_record(game, L"ImportantBag", L"/Script/MadeInAbyss.MIAImportantBag"),
        struct_record(game, L"BackPackContents", Backpack)},
        struct_record(object_record(status), L"Attribute", Attribute), struct_record(game, L"PlayerAttribute", Attribute)};
}

/// Reads the saved stock equipment IDs without storing renderer or component instances.
FScriptArray* apparel(Record attributes, bool equipment) {
    const auto field = equipment ? L"EquipItem" : L"EquipCostume";
    const auto type = equipment ? L"/Script/MadeInAbyss.MIAEquipItem" : L"/Script/MadeInAbyss.MIAEquipCostume";
    return stock_array(struct_record(attributes, field, type), equipment ? L"AttachItemIds" : L"EquipmentParts",
                       IntType, sizeof(std::int32_t), MaxSavedEquipment);
}

// FMIAAccessoryEquipInfo is a byte enum followed by two aligned integers.
// Check the reflected layout before copying these value-only rows.
struct AccessoryRow {
    std::uint8_t part, padding[3];
    std::int32_t id, index;
};

FScriptArray* accessory_list(Record attributes) {
    constexpr auto path = L"/Script/MadeInAbyss.MIAAccessoryEquipInfo";
    auto* type = static_cast<UScriptStruct*>(find(path));
    if (!usable(type)) return nullptr;
    auto* part = scalar(type, L"Part", L"EnumProperty", 1, sizeof(AccessoryRow));
    if (!part) part = scalar(type, L"Part", L"ByteProperty", 1, sizeof(AccessoryRow));
    auto* id = scalar(type, L"ID", IntType, 4, sizeof(AccessoryRow));
    auto* index = scalar(type, L"Index", IntType, 4, sizeof(AccessoryRow));
    if (!part || !id || !index || part->GetOffset_Internal() != 0 ||
        id->GetOffset_Internal() != 4 || index->GetOffset_Internal() != 8) return nullptr;
    const auto costume = struct_record(attributes, L"EquipCostume", L"/Script/MadeInAbyss.MIAEquipCostume");
    return stock_array(costume, L"Accessories", L"StructProperty", sizeof(AccessoryRow), MaxSavedEquipment, path);
}

bool valid_accessories(const PlayerStockCheckpoint& stock, const PlayerStockCheckpoint::Equipment& equipment) {
    if (!valid_equipment(stock)) return false;
    constexpr auto lookup = L"/Script/MadeInAbyss.MIADatabaseFunctionLibrary:GetMIAItemInfomation";
    constexpr auto row_type = L"/Script/MadeInAbyss.MIAItemInfomation";
    for (const auto& a : equipment.accessories) {
        if (!read_stock_row(lookup, row_type, a.id, [](AnimRow row) {
                return animation_field<std::uint8_t>(row, L"Kind", L"EnumProperty") == 20 ||
                       animation_field<std::uint8_t>(row, L"Kind2", L"EnumProperty") == 20; // IK_Accessory
            })) return false;
        const auto part = stock.costume[a.part];
        if (part <= 0 || !read_stock_row(lookup, row_type, part, [&](AnimRow row) {
                return animation_field<std::int32_t>(row, L"AccessorySlot", IntType).value_or(0) > a.index;
            })) return false;
    }
    return true;
}

/// Makes an independent compact copy of a stock ID array.
std::vector<std::int32_t> ids(FScriptArray* list) {
    if (!list || !list->Num()) return {};
    auto* first = static_cast<const std::int32_t*>(list->GetData());
    return {first, first + list->Num()};
}

/// Bags and the status manager's three sorted lists use the same stock item rows.
std::optional<std::vector<PlayerSavedItem>> copy_items(Record owner, const wchar_t* field = L"Items",
                                                      std::vector<std::uint8_t>* reservations = nullptr) {
    auto* array = stock_array(owner, field, L"StructProperty", ItemStride, MaxSavedItemsPerBag, ItemType);
    auto* type = static_cast<UScriptStruct*>(find(ItemType));
    if (!array || !usable(type)) return std::nullopt;
    const auto cell = [type](const wchar_t* name) { return scalar(type, name, IntType, 4, ItemStride); };
    auto* id = cell(L"ID");
    auto* count = cell(L"Num");
    auto* work = cell(L"Work");
    if (!id || !count || !work || id->GetOffset_Internal() != 0 || count->GetOffset_Internal() != 4 ||
        work->GetOffset_Internal() != 8) return std::nullopt;
    std::vector<PlayerSavedItem> result;
    result.reserve(array->Num());
    auto* data = static_cast<std::byte*>(array->GetData());
    for (std::int32_t i = 0; i < array->Num(); ++i) {
        auto* row = data + i * ItemStride;
        if (reservations) {
            // Steam 10136809 uses the unreflected fourth word for the equipment marker.
            std::int32_t marker{};
            std::memcpy(&marker, row + 12, sizeof(marker));
            if (!valid_reservation(marker)) return std::nullopt;
            reservations->push_back(static_cast<std::uint8_t>(marker));
        }
        result.push_back({*id->ContainerPtrToValuePtr<std::int32_t>(row),
                          *count->ContainerPtrToValuePtr<std::int32_t>(row),
                          *work->ContainerPtrToValuePtr<std::int32_t>(row)});
    }
    return result;
}

struct SettingList { const wchar_t* name; std::uint8_t kind; };
constexpr SettingList SettingLists[]{{L"BulletList", 5}, {L"ArrowList", 6}, {L"BaitList", 24}}; // EItemKind

/// Both methods use a one-byte itemKind and a signed row index. The setter broadcasts changes.
bool setting_index(UObject* status, std::uint8_t kind, std::int32_t& index, bool write) {
    auto* call = function(write ? L"/Script/MadeInAbyss.MIACharacterStatus:SetSettingIndex"
                                : L"/Script/MadeInAbyss.MIACharacterStatus:GetSettingIndex", 2, 8);
    if (!call || !usable(status) || !status->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return false;
    auto* selector = scalar(call, L"itemKind", L"EnumProperty", 1, call->GetParmsSize());
    alignas(16) std::array<std::byte, 8> frame{};
    auto* row = stock_int({call, frame.data(), call->GetParmsSize()}, write ? L"Index" : L"ReturnValue");
    if (!selector || !row) return false;
    *selector->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = kind;
    if (write) *row = index;
    status->ProcessEvent(call, frame.data());
    if (!write) index = *row;
    return true;
}

/// Unused weapons can retain a stale choice after the last stack moves out of the backpack.
std::optional<PlayerStockCheckpoint::Settings> selected_settings(
    UObject* status, const std::vector<PlayerSavedItem>* backpack = nullptr) {
    PlayerStockCheckpoint::Settings selected{};
    for (std::size_t i = 0; i < selected.size(); ++i) {
        const auto [name, kind] = SettingLists[i];
        std::int32_t index{};
        if (!setting_index(status, kind, index, false)) return std::nullopt;
        if (index == -1) continue;
        const auto rows = copy_items(object_record(status), name);
        if (!rows) return std::nullopt;
        if (index < 0 || static_cast<std::size_t>(index) >= rows->size()) {
            if (backpack) continue;
            return std::nullopt;
        }
        const auto& item = (*rows)[index];
        if (item.id > 0 && item.count > 0 && (!backpack || setting_row(*backpack, item.id))) selected[i] = item.id;
    }
    return selected;
}

/// Check the requested category against the same two database fields used by GetItemIdList.
bool valid_settings(const PlayerStockCheckpoint& saved) {
    if (!saved.setting_items) return true;
    for (std::size_t i = 0; i < saved.setting_items->size(); ++i) {
        const auto id = (*saved.setting_items)[i];
        if (!id) continue;
        if (!setting_row(saved.bags[0], id) ||
            !read_stock_row(L"/Script/MadeInAbyss.MIADatabaseFunctionLibrary:GetMIAItemInfomation",
                L"/Script/MadeInAbyss.MIAItemInfomation", id, [kind = SettingLists[i].kind](AnimRow row) {
                    return animation_field<std::uint8_t>(row, L"Kind", L"EnumProperty") == kind ||
                           animation_field<std::uint8_t>(row, L"Kind2", L"EnumProperty") == kind;
                })) return false;
    }
    return true;
}

/// The equipment row and its spawned item have independent native getters.
std::optional<std::int32_t> hand_id(UObject* actor, const wchar_t* getter) {
    auto* held = function(getter, 1, 8);
    auto* id = held ? scalar(held, L"ReturnValue", IntType, 4, held->GetParmsSize()) : nullptr;
    if (!id || !usable(actor) || !actor->IsA(static_cast<UClass*>(held->GetOuterPrivate()))) return std::nullopt;
    alignas(16) std::array<std::byte, 8> frame{};
    actor->ProcessEvent(held, frame.data());
    return std::max(*id->ContainerPtrToValuePtr<std::int32_t>(frame.data()), 0);
}

std::optional<std::int32_t> held_item_id(AActor* actor) {
    return hand_id(actor, L"/Script/MadeInAbyss.MIASeekerBase:GetCurrentHoldingItemId");
}

/// Read the ring weapon independently of a consumable temporarily held in the other slot.
std::int32_t selected_weapon(UObject* status) {
    auto* get = function(L"/Script/MadeInAbyss.MIACharacterStatus:GetSelectWeapon", 2, 64);
    if (!status || !get || !status->IsA(static_cast<UClass*>(get->GetOuterPrivate()))) return 0;
    alignas(16) std::array<std::byte, 64> frame{};
    const auto item = struct_record({get, frame.data(), get->GetParmsSize()}, L"Item", ItemType);
    auto* id = stock_int(item, L"ID");
    if (!id) return 0;
    status->ProcessEvent(get, frame.data());
    return std::max(*id, 0);
}

/// Prefer the object actually in hand when recording an equipped item.
std::int32_t selected_item(AActor* actor, UObject* status) {
    if (const auto item = held_item_id(actor); item && *item > 0) return *item;
    return selected_weapon(status);
}

/// Refuses custom or unknown IDs before catalog-backed gameplay code can consume them.
bool known_item(std::set<std::int32_t>& known, std::int32_t id) {
    if (known.contains(id)) return true;
    if (id <= 0 || !read_stock_row(L"/Script/MadeInAbyss.MIADatabaseFunctionLibrary:GetMIAItemInfomation",
        L"/Script/MadeInAbyss.MIAItemInfomation", id, [](AnimRow) { return true; })) return false;
    known.insert(id);
    return true;
}

/// Prepares native item rows from stock IDs before replacing a single byte of inventory.
bool prepare_items(FScriptArray& prepared, const std::vector<PlayerSavedItem>& items,
                   std::set<std::int32_t>& stock_ids, const std::vector<std::uint8_t>& reservations) {
    if (reservations.size() != items.size()) return false;
    if (items.empty()) return true;
    auto* library = find(L"/Script/MadeInAbyss.Default__MIADatabaseFunctionLibrary");
    auto* make = function(L"/Script/MadeInAbyss.MIADatabaseFunctionLibrary:MakeMIAItem", 4, 64, true);
    if (!usable(library) || !make || make->GetOuterPrivate() != library->GetClassPrivate()) return false;
    alignas(16) std::array<std::byte, 64> frame{};
    const Record args{make, frame.data(), make->GetParmsSize()};
    const auto result = struct_record(args, L"ReturnValue", ItemType);
    auto* result_field = scalar(make, L"ReturnValue", L"StructProperty", ItemStride, make->GetParmsSize());
    auto* input_id = stock_int(args, L"ID");
    auto* input_count = stock_int(args, L"Num");
    auto* input_work = stock_int(args, L"Work");
    auto* output_id = stock_int(result, L"ID");
    auto* output_count = stock_int(result, L"Num");
    auto* output_work = stock_int(result, L"Work");
    if (!result_field || !input_id || !input_count || !input_work || !output_id || !output_count || !output_work ||
        result.size != ItemStride || items.size() > MaxSavedItemsPerBag) return false;
    prepared.Add(static_cast<std::int32_t>(items.size()), ItemStride, alignof(std::int32_t));
    auto* output = static_cast<std::byte*>(prepared.GetData());
    for (std::size_t i = 0; i < items.size(); ++i) {
        const auto& item = items[i];
        const bool empty = item.id <= 0;
        if (item.id < -1 || item.count < 0 || item.count > 1'000'000 ||
            (empty ? item.count != 0 : !known_item(stock_ids, item.id))) return false;
        result_field->InitializeValue_InContainer(frame.data());
        if (!empty) {
            *input_id = item.id;
            *input_count = std::max(item.count, 1);
            *input_work = std::max(item.work, -1);
            library->ProcessEvent(make, frame.data());
            if (*output_id != item.id || *output_count != *input_count) {
                result_field->DestroyValue_InContainer(frame.data());
                return false;
            }
        }
        *output_id = item.id; // Both stock empty sentinels keep their slot.
        *output_count = item.count;
        *output_work = item.work; // Preserve stored Work after stock construction.
        std::memcpy(output, result.data, ItemStride);
        const std::int32_t marker = reservations[i];
        std::memcpy(output + 12, &marker, sizeof(marker));
        result_field->DestroyValue_InContainer(frame.data());
        output += ItemStride;
    }
    return true;
}

/// Updates only the stock purse using the game's signed money change function.
bool set_money(UObject* instance, std::int32_t* current, std::int32_t saved) {
    if (!current) return false;
    if (*current == saved) return true;
    const auto diff = static_cast<std::int64_t>(saved) - *current;
    auto* add = function(L"/Script/MadeInAbyss.MIAGameInstance:AddMoney", 2, 8);
    if (!add || !instance->IsA(static_cast<UClass*>(add->GetOuterPrivate())) ||
        diff < std::numeric_limits<std::int32_t>::min() || diff > std::numeric_limits<std::int32_t>::max()) return false;
    alignas(16) std::array<std::byte, 8> frame{};
    auto* delta = stock_int({add, frame.data(), add->GetParmsSize()}, L"Value");
    if (!delta) return false;
    *delta = static_cast<std::int32_t>(diff);
    instance->ProcessEvent(add, frame.data());
    return *current == saved;
}

/// Change the actor in hand without consuming an item or changing the ring selection.
bool change_hand(AActor* actor, std::int32_t item) {
    auto* manager = object_field(actor, L"HoldingItemManagerComponent");
    auto* change = function(L"/Script/MadeInAbyss.MIAHoldingItemManagerComponent:ChangeHoldingItem", 1, 8);
    if (!manager || manager->GetOuterPrivate() != actor || !change ||
        !manager->IsA(static_cast<UClass*>(change->GetOuterPrivate()))) return false;
    alignas(16) std::array<std::byte, 8> frame{};
    auto* id = stock_int({change, frame.data(), change->GetParmsSize()}, L"ItemId");
    if (!id) return false;
    *id = item;
    manager->ProcessEvent(change, frame.data());
    return usable(actor) && held_item_id(actor) == item;
}

/// Uses the stock selector to refresh the weapon or handheld object after inventory changes.
bool select_item(AActor* actor, UObject* status, std::int32_t item) {
    if (item <= 0) return held_item_id(actor) == 0 || change_hand(actor, 0);
    if (item == selected_item(actor, status)) return true;
    auto* select = function(L"/Script/MadeInAbyss.MIACharacterStatus:ChangeSelectItemById", 2, 16);
    if (!status || !select || !status->IsA(static_cast<UClass*>(select->GetOuterPrivate()))) return false;
    alignas(16) std::array<std::byte, 16> frame{};
    auto* id = stock_int({select, frame.data(), select->GetParmsSize()}, L"ItemId");
    auto* result = scalar(select, L"ReturnValue", L"BoolProperty", 1, select->GetParmsSize());
    if (!id || !result) return false;
    *id = item;
    status->ProcessEvent(select, frame.data());
    return static_cast<FBoolProperty*>(result)->GetPropertyValueInContainer(frame.data());
}

/// Restores the stock hired roster. The game's next level preload owns spawning its actors.
bool set_companions(UObject* instance, FScriptArray* roster, const std::vector<std::int32_t>& saved) {
    const auto existing = ids(roster);
    if (existing == saved) return true;
    if (!roster || saved.size() != existing.size()) return false;
    auto* set = function(L"/Script/MadeInAbyss.MIAGameInstance:SetSpecificIndexSupporter", 2, 8);
    if (!set || !instance->IsA(static_cast<UClass*>(set->GetOuterPrivate()))) return false;
    alignas(16) std::array<std::byte, 8> frame{};
    const Record args{set, frame.data(), set->GetParmsSize()};
    auto* index = stock_int(args, L"Index");
    auto* id = stock_int(args, L"SupporterID");
    if (!index || !id) return false;
    for (std::size_t i = 0; i < saved.size(); ++i) {
        if (saved[i] > 0 && !read_stock_row(L"/Script/MadeInAbyss.MIADatabaseFunctionLibrary:GetMIASupporterInfo",
            L"/Script/MadeInAbyss.MIASupporterInfo", saved[i], [](AnimRow) { return true; })) return false;
    }
    for (std::size_t i = 0; i < saved.size(); ++i) {
        if (saved[i] == existing[i]) continue;
        *index = static_cast<std::int32_t>(i);
        *id = saved[i];
        instance->ProcessEvent(set, frame.data());
    }
    return ids(roster) == saved;
}

} // namespace checkpoint_native

/// Captures the player-owned stock fields only. Calls on the game thread after possession settles.
std::shared_ptr<const PlayerStockCheckpoint> capture_player_stock(AActor* actor) {
    using namespace checkpoint_native;
    const auto state = stock_player(actor);
    auto* money = stock_int(object_record(state.instance), L"Money");
    auto* backpack_id = stock_int(state.bags[0], L"ID");
    auto* supporters = stock_array(object_record(state.instance), L"HiredSupporter", IntType, 4, MaxSavedCompanions);
    auto* equipped = apparel(state.attribute, true);
    auto* costume = apparel(state.attribute, false);
    auto* accessories = accessory_list(state.attribute);
    if (!money || !backpack_id || !supporters || !equipped || !costume || !accessories) return {};
    PlayerStockCheckpoint snapshot;
    auto& gear = snapshot.equipment.emplace();
    auto* rows = static_cast<const AccessoryRow*>(accessories->GetData());
    for (int i = 0; i < accessories->Num(); ++i)
        gear.accessories.push_back({rows[i].part, rows[i].id, rows[i].index});
    snapshot.money = *money;
    snapshot.backpack_id = *backpack_id;
    snapshot.selected_item = selected_item(actor, state.status);
    for (std::size_t i = 0; i < snapshot.bags.size(); ++i) {
        auto items = copy_items(state.bags[i], L"Items", &gear.reservations[i]);
        if (!items) return {};
        snapshot.bags[i] = std::move(*items);
    }
    snapshot.companions = ids(supporters);
    snapshot.equipped_items = ids(equipped);
    snapshot.costume = ids(costume);
    snapshot.setting_items = selected_settings(state.status, &snapshot.bags[0]);
    if (!snapshot.setting_items || status_manager(actor) != state.status) return {};
    return std::make_shared<const PlayerStockCheckpoint>(std::move(snapshot));
}

/// Replaces bounded player-owned stock inventory after validating shape and preparing all native rows.
bool restore_player_stock(AActor* actor, const PlayerStockCheckpoint& saved) {
    using namespace checkpoint_native;
    PlayerStockCheckpoint::Equipment legacy;
    if (!saved.equipment) legacy = legacy_equipment(saved, capture_player_stock(actor).get());
    const auto& gear = saved.equipment ? *saved.equipment : legacy;
    const auto state = stock_player(actor);
    auto* money = stock_int(object_record(state.instance), L"Money");
    auto* backpack_id = stock_int(state.bags[0], L"ID");
    auto* backpack_mirror = stock_int(state.bags[3], L"ID");
    auto* supporters = stock_array(object_record(state.instance), L"HiredSupporter", IntType, 4, MaxSavedCompanions);
    std::array<FScriptArray*, 4> bags{};
    std::array<FScriptArray, 4> incoming{};
    const std::array<FScriptArray*, 4> clothes{apparel(state.attribute, true), apparel(state.attribute, false),
        apparel(state.saved_attribute, true), apparel(state.saved_attribute, false)};
    if (!money || !backpack_id || !backpack_mirror || !supporters ||
        saved.money < 0 || saved.money > 9'999'999 || saved.backpack_id < -1 ||
        saved.selected_item < -1 ||
        static_cast<std::size_t>(supporters->Num()) != saved.companions.size() || !valid_settings(saved) ||
        !valid_accessories(saved, gear)) return false;
    const std::array<FScriptArray*, 2> accessories{accessory_list(state.attribute), accessory_list(state.saved_attribute)};
    std::array<FScriptArray, 2> incoming_accessories, previous_accessories;
    auto* update_bonuses = function(L"/Script/MadeInAbyss.MIACharacterStatus:UpdateAccessoryParamater", 0, 0);
    if (!update_bonuses || !usable(state.status) ||
        !state.status->IsA(static_cast<UClass*>(update_bonuses->GetOuterPrivate()))) return false;
    for (std::size_t i = 0; i < accessories.size(); ++i) {
        if (!accessories[i]) return false;
        if (gear.accessories.empty()) continue;
        incoming_accessories[i].Add(static_cast<int>(gear.accessories.size()), sizeof(AccessoryRow), alignof(AccessoryRow));
        auto* dest = static_cast<AccessoryRow*>(incoming_accessories[i].GetData());
        for (const auto& a : gear.accessories)
            *dest++ = AccessoryRow{static_cast<std::uint8_t>(a.part), {}, a.id, a.index};
    }
    std::set<std::int32_t> verified_ids;
    std::array<std::vector<std::int32_t>, 4> previous_parts;
    for (std::size_t i = 0; i < clothes.size(); ++i) {
        const auto& parts = i % 2 ? saved.costume : saved.equipped_items;
        if (!clothes[i] || static_cast<std::size_t>(clothes[i]->Num()) != parts.size()) return false;
        previous_parts[i] = ids(clothes[i]);
        for (std::size_t slot = 0; slot < parts.size(); ++slot) {
            if (parts[slot] > 0 && parts[slot] != previous_parts[i][slot] && !known_item(verified_ids, parts[slot])) {
                return false;
            }
        }
    }
    if (saved.backpack_id > 0 && saved.backpack_id != *backpack_id &&
        !read_stock_row(L"/Script/MadeInAbyss.MIADatabaseFunctionLibrary:GetMIAItemInfomation",
            L"/Script/MadeInAbyss.MIAItemInfomation", saved.backpack_id, [](AnimRow row) {
                auto kind = animation_field<std::uint8_t>(row, L"Kind", L"EnumProperty");
                if (!kind) kind = animation_field<std::uint8_t>(row, L"Kind", L"ByteProperty");
                return kind == 4; // SDK EItemKind::IK_RuckSack.
            })) return false;
    for (std::size_t i = 0; i < bags.size(); ++i) {
        bags[i] = stock_array(state.bags[i], L"Items", L"StructProperty", ItemStride, MaxSavedItemsPerBag, ItemType);
        if (!bags[i] || !prepare_items(incoming[i], saved.bags[i % 3], verified_ids, gear.reservations[i % 3])) return false;
    }
    const auto previous_selected = selected_item(actor, state.status);
    if (saved.selected_item > 0 && saved.selected_item != previous_selected &&
        !known_item(verified_ids, saved.selected_item)) return false;
    const auto saved_roster = ids(supporters);
    // Raw bag swaps bypass the stock weight and ammunition cache updates.
    auto* refresh = stock_backpack_method(actor, state.backpack_component,
        L"/Script/MadeInAbyss.MIABagInterface:UpdateBackpackWeight", 0, 0);
    auto* settings = function(L"/Script/MadeInAbyss.MIACharacterStatus:UpdateAllSettingItemList", 0, 0);
    if (!refresh || !settings || !usable(state.status) ||
        !state.status->IsA(static_cast<UClass*>(settings->GetOuterPrivate()))) return false;
    // Stock selection and party callbacks can replace the pawn or its components.
    // Never write through the old bag and apparel views on a different visit.
    auto* world = actor->GetWorld();
    const auto same_player = [&] {
        return usable(actor) && actor->GetWorld() == world && object_field(world, L"OwningGameInstance") == state.instance &&
               object_field(actor, L"BackpackComponent") == state.backpack_component && status_manager(actor) == state.status;
    };
    const auto previous_bag = copy_items(state.bags[0]);
    if (!previous_bag) return false;
    const auto previous_settings = selected_settings(state.status, &*previous_bag);
    if (!previous_settings || !same_player()) return false;
    // UpdateAllSettingItemList can only retain choices from the outgoing bag. Older saves
    // leave that decision to the game. New saves resolve each choice on the rebuilt list.
    const auto rebuild_settings = [&](const std::optional<PlayerStockCheckpoint::Settings>& choices) {
        state.status->ProcessEvent(settings, nullptr);
        if (!same_player()) return false;
        if (!choices) return true;
        for (std::size_t i = 0; i < choices->size(); ++i) {
            const auto [name, kind] = SettingLists[i];
            const auto rows = copy_items(object_record(state.status), name);
            if (!rows) return false;
            auto index = setting_row(*rows, (*choices)[i]);
            std::int32_t current{};
            if (!index || !setting_index(state.status, kind, current, false) || !same_player()) return false;
            if (current != *index && (!setting_index(state.status, kind, *index, true) || !same_player())) return false;
        }
        return selected_settings(state.status) == choices && same_player();
    };
    const auto previous_money = *money;
    if (!set_money(state.instance, money, saved.money) || !same_player() ||
        !set_companions(state.instance, supporters, saved.companions)) {
        if (!same_player()) return false;
        set_money(state.instance, money, previous_money);
        if (same_player()) set_companions(state.instance, supporters, saved_roster);
        return false;
    }
    if (!same_player()) return false;
    std::array<FScriptArray, 4> previous_items;
    const auto previous_backpack = *backpack_id;
    const auto previous_mirror = *backpack_mirror;
    for (std::size_t i = 0; i < bags.size(); ++i) {
        previous_items[i].MoveAssign(*bags[i], ItemStride, alignof(std::int32_t));
        bags[i]->MoveAssign(incoming[i], ItemStride, alignof(std::int32_t));
    }
    *backpack_id = saved.backpack_id;
    *backpack_mirror = saved.backpack_id;
    for (std::size_t i = 0; i < accessories.size(); ++i) {
        previous_accessories[i].MoveAssign(*accessories[i], sizeof(AccessoryRow), alignof(AccessoryRow));
        accessories[i]->MoveAssign(incoming_accessories[i], sizeof(AccessoryRow), alignof(AccessoryRow));
    }
    for (std::size_t i = 0; i < clothes.size(); ++i) {
        const auto& parts = i % 2 ? saved.costume : saved.equipped_items;
        if (!parts.empty()) std::ranges::copy(parts, static_cast<std::int32_t*>(clothes[i]->GetData()));
    }
    state.backpack_component->ProcessEvent(refresh, nullptr);
    if (!same_player()) return false;
    const bool selected = select_item(actor, state.status, saved.selected_item);
    if (!same_player()) return false;
    if (selected && rebuild_settings(saved.setting_items)) {
        // Refresh only after the last fallible operation. The stock callback can clamp current HP.
        state.status->ProcessEvent(update_bonuses, nullptr);
        return same_player();
    }
    if (!same_player()) return false;
    /// A rejected inventory selection leaves the existing player-owned data available.
    for (std::size_t i = 0; i < bags.size(); ++i) {
        bags[i]->MoveAssign(previous_items[i], ItemStride, alignof(std::int32_t));
    }
    *backpack_id = previous_backpack;
    *backpack_mirror = previous_mirror;
    for (std::size_t i = 0; i < accessories.size(); ++i)
        accessories[i]->MoveAssign(previous_accessories[i], sizeof(AccessoryRow), alignof(AccessoryRow));
    for (std::size_t i = 0; i < clothes.size(); ++i) {
        if (!previous_parts[i].empty()) {
            std::ranges::copy(previous_parts[i], static_cast<std::int32_t*>(clothes[i]->GetData()));
        }
    }
    state.backpack_component->ProcessEvent(refresh, nullptr);
    if (same_player()) set_money(state.instance, money, previous_money);
    if (same_player()) set_companions(state.instance, supporters, saved_roster);
    if (same_player()) select_item(actor, state.status, previous_selected);
    if (same_player()) rebuild_settings(previous_settings);
    return false;
}
