    // MIAMappingFunctionLibrary uses fixed indices in the flag subsystem. Only
    // these three primitive fields belong to manual stamps. Story markings use
    // separate arrays, which must never be replaced by a multiplayer snapshot.
    std::shared_ptr<const StampBoard> stamp_board, stamp_seed; // mailbox
    std::vector<StampEdit> stamp_edits; // mailbox
    bool stamp_reset{true};
    StampBoard projected_stamps{}; // game thread
    std::shared_ptr<const StampBoard> projected_board;
    FWeakObjectPtr stamp_owner;
    ULONGLONG stamp_at{}, stamp_menu_until{};
    std::uint32_t stamp_refresh_level{}; // The HUD can finish loading after the first board.

    void sync_map_stamps(AActor* player, UObject* controller, UWorld* world, ULONGLONG now) {
        if (now < stamp_at || !native_server_save.active() || native_server_save.loading()) return;
        auto* game = object_field(world, L"OwningGameInstance");
        if (!game || game != native_server_save.instance() || object_field(game, L"CurrentSaveGame")) return;
        const bool menu = controller && stock_menu_flag(controller, L"bShowedMenu");
        stamp_at = now + (menu ? 80 : 250);
        if (menu && menu_ui::is_a(object_field(object_field(controller, L"MenuWidget"), L"CurrentMenuScreen"),
                L"/Game/MadeInAbyss/UI/Menu/Map/WBP_MenuScreen_Map.WBP_MenuScreen_Map_C"))
            stamp_menu_until = now + 500;
        const bool editing = now < stamp_menu_until;
        std::shared_ptr<const StampBoard> board;
        bool host;
        {
            const std::lock_guard lock(mailbox);
            if (std::exchange(stamp_reset, false)) {
                projected_board.reset();
                stamp_owner = FWeakObjectPtr{};
                stamp_refresh_level = 0;
            }
            if (spawn_role == SpawnRole::idle) return;
            host = spawn_role == SpawnRole::host;
            board = stamp_board;
            if (!board && (!host || stamp_seed)) return;
        }
        auto* flags = animation_object(game, L"/Script/MadeInAbyss.MIAGameInstance:GetFlagManager");
        if (!flags || flags->GetOuterPrivate() != game || object_field(controller, L"Pawn") != player) return;
        const auto info = menu_ui::struct_storage(flags->GetClassPrivate(), flags,
            flags->GetClassPrivate()->GetPropertiesSize(), L"MappingStampInfo", L"/Script/MadeInAbyss.MIAMappingStampInfo");
        if (!info.type) return;
        const auto rows = animation_rows({info.type, info.data}, L"StampInfos", L"/Script/MadeInAbyss.MIAMarkingStampInfo", 99);
        if (rows.count != static_cast<int>(projected_stamps.size())) return;
        const auto size = rows.type->GetStructureSize();
        auto* map_field = scalar(rows.type, L"MapId", L"IntProperty", 4, size);
        auto* point = scalar(rows.type, L"Location", L"StructProperty", sizeof(MapStamp::point), size);
        auto* type = scalar(rows.type, L"StampType", L"EnumProperty", 1, size);
        if (!type) type = scalar(rows.type, L"StampType", L"ByteProperty", 1, size);
        if (!map_field || !point || !type ||
            static_cast<FStructProperty*>(point)->GetStruct().Get() != find(L"/Script/CoreUObject.Vector")) return;
        StampBoard current{};
        const auto slot = [&](int i, MapStamp& stamp, bool write) {
            auto* data = rows.row(i).data;
            auto& value = *type->ContainerPtrToValuePtr<std::uint8_t>(data);
            auto& map_no = *map_field->ContainerPtrToValuePtr<std::int32_t>(data);
            auto* location = point->ContainerPtrToValuePtr<void>(data);
            if (write) {
                value = stamp.type;
                map_no = stamp.level;
                std::memcpy(location, stamp.point.data(), sizeof(stamp.point));
            } else if (value) {
                stamp.type = value;
                stamp.level = map_no;
                std::memcpy(stamp.point.data(), location, sizeof(stamp.point));
            }
        };
        for (int i = 0; i < rows.count; ++i) slot(i, current[i], false);
        if (!board) {
            const std::lock_guard lock(mailbox);
            if (spawn_role == SpawnRole::host && !stamp_reset) stamp_seed = std::make_shared<StampBoard>(current);
            return;
        }
        const bool same = projected_board && stamp_owner.Get() == flags;
        if (same && editing && current != projected_stamps) {
            // Only a delta made in the local map screen is an edit. A load,
            // Retry or reconnection must not publish a new board.
            const std::lock_guard lock(mailbox);
            if (stamp_reset || stamp_board != board) return;
            for (std::size_t i = 0; i < current.size(); ++i) {
                const auto& previous = projected_stamps[i];
                const auto& next = current[i];
                if (next == previous || (!!next.type == !!previous.type)) continue;
                if (stamp_edits.size() < 8)
                    stamp_edits.push_back({static_cast<std::uint8_t>(i), next.type ? next : previous, !next.type});
            }
            projected_stamps = current;
            return;
        }
        if (!same || projected_board != board || projected_stamps != current) {
            // Preserve the host's slot indices. AddStamp would choose the first hole.
            projected_stamps = *board;
            const auto map_no = static_cast<std::int32_t>(level);
            for (int i = 0; i < rows.count; ++i) {
                auto& next = projected_stamps[i];
                if (current[i] == next) continue;
                if (current[i].level == map_no || next.level == map_no) stamp_refresh_level = level;
                slot(i, next, true);
            }
            projected_board = board;
            stamp_owner = flags;
        }
        // One rebuild for the entire batch, outside the mailbox lock. Retry a
        // missing HUD on the existing stamp poll even when the board is unchanged.
        if (stamp_refresh_level && (stamp_refresh_level != level || PlayerMinimap::refresh_stamps(controller)))
            stamp_refresh_level = 0;
    }
