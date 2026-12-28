/// Calls the stock UE4 save serializer under names the game's numbered slot browser never scans.
class NativeServerSave {
public:
    bool active() const noexcept { return active_.load(); }
    // A local F8 or stock exit may write before the host receives the guest's save.
    void protect_guest(bool protect) { guest_protected_.store(protect); }
    bool guest_protected() const { return guest_protected_.load(); }
    bool loading() const { return launch_.has_value(); }
    /// A stock autosave can arrive after the session closes but before the defeated pawn leaves.
    void block_defeat(UWorld* world) { defeated_ = world ? EffectIdentity(world) : EffectIdentity{}; }
    bool defeated(UWorld* world) const { return world && defeated_.matches(world); }
    UObject* instance() const { return instance_.Get(); }
    ServerRoutes routes() const { return routes_; }

    /// Orth departures clear all lots. Restore them before AngelScript chooses sublevels at BeginPlay.
    void prepare_routes(UWorld* world, GameBridge::Log log) const {
        if (!active() || campaign_ != Campaign::deep || !routes_.valid() || title(world)) return;
        auto* game = game_instance(world);
        if (!game || game != instance() || player_campaign(world) != campaign_) return;
        auto* values = event_values(game);
        if (!values) {
            if (log) log("The stock map layout values are unavailable.");
            return;
        }
        routes_.apply(values);
        if (log) {
            char text[96]{};
            std::snprintf(text, sizeof(text), "Server map layouts: Map30=%d Map42=%d Map43=%d",
                          routes_.lots[0], routes_.lots[1], routes_.lots[2]);
            log(text);
        }
    }
    /// Only the game thread uses this to keep Continue out of an active server load.
    bool leaving_title() const { return launch_ && launch_->from_title; }

    /// Match the specific world instance so even a retry of the same map gets a fresh schedule.
    ServerSaveSchedule& schedule(UWorld* world) {
        if (!visit_.matches(world)) {
            visit_ = EffectIdentity(world);
            schedule_ = {}; // Only a settled, observed visit may arm a new entrance.
        }
        return schedule_;
    }

    /// Stamp this visit on the game thread. Capture only once the save pump sees a stable pawn.
    bool observe_entry(UWorld* world, MapId map, std::uint32_t level, Campaign campaign, bool retry) {
        if (!active() || loading() || !map || !supported_level(level) || campaign != campaign_ ||
            (recovery_world_.matches(world) && recovery_map_ == map) || game_instance(world) != instance()) return false;
        const bool loaded_save = resuming_ && !retry;
        const bool resume = retry || resuming_;
        recovery_.enter(resume);
        schedule(world).enter(game_time_ms(), resume);
        recovery_world_ = EffectIdentity(world);
        recovery_map_ = map;
        recovery_level_ = level;
        recovery_retry_ = 0;
        resuming_ = false;
        balloon_player_ = {};
        save_screen_ = {};
        return loaded_save;
    }

    bool current_visit(UWorld* world, MapId map, std::wstring_view expected = {}) const {
        return active() && !loading() && map && recovery_world_.matches(world) && recovery_map_ == map &&
               (expected.empty() || expected == slot_);
    }

    /// Capture the new entrance as soon as its pawn is stable, independently of movement.
    bool entry_due(UWorld* world, MapId map, ULONGLONG now) const {
        return recovery_.pending() == 0 && now >= recovery_retry_ && map == recovery_map_ &&
               recovery_world_.matches(world);
    }

    std::optional<Pose> saved_landing(MapId map, std::uint32_t level, Campaign campaign) const {
        if (!active() || loading() || campaign != campaign_) return {};
        return recovery_store().landing(map, level, campaign);
    }

    /// A death never consumes another player's save or the latest reconnect position.
    std::optional<PlayerCheckpoint> recovery_point(MapId map, std::uint32_t level, Campaign campaign) const {
        if (!active() || loading() || campaign != campaign_) return {};
        return recovery_store().latest(map, level, campaign);
    }

    /// Relabel the four original plates only inside the local balloon screen. The stock
    /// Auto Save label is a non-variable TextBlock in its own widget tree.
    static bool label_balloon_rows(UObject* panel) {
        auto* first = object_field(panel, L"WBP_SaveSlot_Auto");
        auto* tree = object_field(first, L"WidgetTree");
        auto* text = menu_ui::class_at(L"/Script/UMG.TextBlock");
        if (!tree || !text) return false;
        std::array<UObject*, 4> labels{};
        labels[0] = UObjectGlobals::StaticFindObject(text, tree, L"TextBlock_964", false);
        if (!usable(labels[0]) || labels[0]->GetOuterPrivate() != tree) return false;
        const wchar_t* plates[] = {L"WBP_SaveSlot_00", L"WBP_SaveSlot_01", L"WBP_SaveSlot_02"};
        for (std::size_t i = 1; i < labels.size(); ++i) {
            auto* row = object_field(panel, plates[i - 1]);
            labels[i] = object_field(row, L"TextBlock_SlotNo");
            if (!labels[i] || !labels[i]->IsA(text)) return false;
        }
        for (std::size_t i = 0; i < labels.size(); ++i)
            if (!menu_ui::set_text(labels[i], L"/Script/UMG.TextBlock:SetText", L"InText", std::to_wstring(i + 1))) return false;
        return true;
    }

    // The ordinary save menu and Mail Balloon share WBP_SaveLayout. Both are local
    // to a possessed pawn, but only a real balloon can ask the rest of the party to save.
    AActor* save_owner(UObject* layout) const {
        if (!usable(layout) || !stock_menu_flag(layout, L"bSaveFlag") ||
            !current_visit(layout->GetWorld(), recovery_map_) || defeated(layout->GetWorld())) return nullptr;
        auto* controller = SettingsMultiplayerTab::owning_player(layout);
        if (!usable(controller) || !locally_controlled(controller) || controller->GetWorld() != layout->GetWorld()) return nullptr;
        auto* pawn = static_cast<AActor*>(object_field(controller, L"Pawn"));
        if (!usable(pawn) || pawn->GetWorld() != layout->GetWorld() || object_field(pawn, L"Controller") != controller ||
            (recovery_.choosing() && !balloon_player_.matches(pawn))) return nullptr;
        return pawn;
    }

    void after_slot_list(UObject* layout, UFunction* event, GameBridge::Log log) {
        static const FName listed(L"OnListupCompleted", FNAME_Add);
        if (!event || event->GetNamePrivate() != listed || !usable(layout) ||
            layout->GetClassPrivate() != find(L"/Game/MadeInAbyss/UI/Save/WBP_SaveLayout.WBP_SaveLayout_C") ||
            !save_owner(layout)) return;
        auto* panel = object_field(layout, L"WBP_SaveSlotPanel");
        auto* cursor = object_field(layout, L"CurrentCursor");
        auto* init = function(L"/Script/MadeInAbyss.MenuCursor:InitMenuCursor", 4, 16);
        auto* enable = panel ? instance_event(panel, L"SetAutoDisable", 1, 8) : nullptr;
        auto* select = instance_event(layout, L"SetSlotIndex", 2, 8);
        auto* focus = instance_event(layout, L"SetSlotFocus", 1, 8);
        auto* array = game_property(layout, L"HeaderList", L"ArrayProperty", sizeof(FScriptArray));
        auto* item = array ? static_cast<FArrayProperty*>(array)->GetInner() : nullptr;
        auto* type = static_cast<UScriptStruct*>(find(L"/Script/MadeInAbyss.SaveHeader"));
        if (!cursor || !enable || !select || !focus || !init ||
            animation_field<int>({layout->GetClassPrivate(), layout}, L"MaxSlot", L"IntProperty") != 4 ||
            !cursor->IsA(static_cast<UClass*>(init->GetOuterPrivate())) ||
            !usable(type) || !item || item->GetClass().GetFName().ToString() != L"StructProperty" ||
            static_cast<FStructProperty*>(item)->GetStruct().Get() != type ||
            item->GetElementSize() != type->GetStructureSize()) return;
        auto* rows = array->ContainerPtrToValuePtr<FScriptArray>(layout);
        auto* state = scalar(type, L"State", L"ByteProperty", 1, type->GetStructureSize());
        auto* number = scalar(type, L"SlotNo", L"ByteProperty", 1, type->GetStructureSize());
        auto* hello = scalar(select, L"bHello", L"BoolProperty", 1, select->GetParmsSize());
        auto* index = scalar(select, L"InSlot", L"IntProperty", 4, select->GetParmsSize());
        auto* focus_index = scalar(focus, L"Index", L"IntProperty", 4, focus->GetParmsSize());
        if (!state || !number || !hello || !index || !focus_index || rows->Num() != 8 || rows->Max() < 8 || !rows->GetData() ||
            !scalar(enable, L"bFlag", L"BoolProperty", 1, enable->GetParmsSize())) return;
        // Start at the top on a new screen. A list refresh after Save keeps its current selection.
        const auto selected = save_screen_.matches(layout) ?
            std::clamp(menu_ui::cursor_value(cursor, L"/Script/MadeInAbyss.ListCursor:GetListIndex"), 0, 3) : 0;
        const auto history = recovery_store().history();
        // The widget owns this copy. Leave the game's single-player SlotInfos untouched.
        for (int i = 0; i < rows->Num(); ++i) {
            auto* header = static_cast<std::byte*>(rows->GetData()) + i * item->GetElementSize();
            item->DestroyValue(header);
            item->InitializeValue(header);
            const int row = i % 4;
            if ((i < 4) != (campaign_ == Campaign::hello) || !history.contains(row + 1)) continue;
            auto* save = read_slot(recovery_slot(row + 1));
            if (!save_matches(save, campaign_)) continue;
            const auto source = menu_ui::struct_storage(save, save, save->GetClassPrivate()->GetPropertiesSize(),
                                                       L"SaveHeader", L"/Script/MadeInAbyss.SaveHeader");
            if (source.type != type) continue;
            item->CopyCompleteValue(header, source.data);
            *state->ContainerPtrToValuePtr<std::uint8_t>(header) = 1;
            *number->ContainerPtrToValuePtr<std::uint8_t>(header) = static_cast<std::uint8_t>(row);
        }
        alignas(16) std::array<std::byte, 16> args{};
        for (const auto* key : {L"InListSize", L"InPageSize", L"InSelectBit", L"InListIndex"}) {
            auto* param = scalar(init, key, L"IntProperty", 4, init->GetParmsSize());
            if (!param) return;
            const std::wstring_view k(key);
            *param->ContainerPtrToValuePtr<int>(args.data()) = k == L"InSelectBit" ? 15 : k == L"InListIndex" ? selected : 4;
        }
        cursor->ProcessEvent(init, args.data());
        args.fill(std::byte{});
        panel->ProcessEvent(enable, args.data());
        static_cast<FBoolProperty*>(hello)->SetPropertyValueInContainer(args.data(), campaign_ == Campaign::hello);
        *index->ContainerPtrToValuePtr<int>(args.data()) = selected;
        layout->ProcessEvent(select, args.data());
        args.fill(std::byte{});
        *focus_index->ContainerPtrToValuePtr<int>(args.data()) = selected;
        layout->ProcessEvent(focus, args.data());
        const bool numbered = label_balloon_rows(panel);
        menu_ui::set_text(object_field(layout, L"TextBlock_HelpMessage"), L"/Script/UMG.TextBlock:SetText",
                          L"InText", numbered ? L"Choose a multiplayer save slot." :
                                                L"Choose a save. The top row is separate from map entry.");
        save_screen_ = EffectIdentity(layout);
        if (log) log("Opened four private multiplayer save slots.");
    }

    // This local ability owns the save plate even when the game pauses the pawn tick.
    bool balloon_hud_hidden(UObject* player) const {
        return recovery_.choosing() && usable(player) && balloon_player_.matches(player) &&
               usable(player->GetWorld()) && recovery_world_.matches(player->GetWorld());
    }

    /// The stock Mail Balloon ability consumes the item, then opens the save screen.
    /// Only a completed use by this process's local player can request the fallback write.
    void balloon_event(UObject* ability, UFunction* event, void* frame, AActor* player) {
        static const FName begin(L"K2_ActivateAbility", FNAME_Add), end(L"K2_OnEndAbility", FNAME_Add);
        const auto name = event->GetNamePrivate();
        if (name != begin && name != end) return;
        constexpr auto path = L"/Game/MadeInAbyss/Core/Abilities/GA_Player_UseBulletinShip.GA_Player_UseBulletinShip_C";
        static const FName balloon(L"GA_Player_UseBulletinShip_C", FNAME_Add);
        if (!usable(ability) || ability->GetClassPrivate()->GetNamePrivate() != balloon ||
            ability->GetClassPrivate() != find(path) || !usable(player) || loading()) return;
        auto* avatar = function(L"/Script/GameplayAbilities.GameplayAbility:GetAvatarActorFromActorInfo", 1, 8);
        auto* owner = avatar ? scalar(avatar, L"ReturnValue", L"ObjectProperty", sizeof(UObject*),
                                       avatar->GetParmsSize()) : nullptr;
        auto* world = player->GetWorld();
        if (!owner || !usable(world) || game_instance(world) != instance() ||
            !ability->IsA(static_cast<UClass*>(avatar->GetOuterPrivate()))) return;
        alignas(8) std::array<std::byte, 8> args{};
        ability->ProcessEvent(avatar, args.data());
        if (*owner->ContainerPtrToValuePtr<UObject*>(args.data()) != player) return;
        if (name == begin) {
            schedule(world).begin_balloon();
            if (recovery_world_.matches(world) && !defeated(world)) {
                balloon_player_ = EffectIdentity(player);
                save_screen_ = {};
                recovery_.begin_balloon();
            }
        } else if (frame && event->GetNumParms() == 1 && recovery_.choosing() &&
                   balloon_player_.matches(player) && recovery_world_.matches(world)) {
            auto* flag = scalar(event, L"bWasCancelled", L"BoolProperty", 1, event->GetParmsSize());
            recovery_.end_balloon();
            balloon_player_ = {};
            save_screen_ = {};
            if (flag) schedule(world).end_balloon(game_time_ms(),
                static_cast<FBoolProperty*>(flag)->GetPropertyValueInContainer(frame));
        }
    }

    /// The first stock save comes after character setup, before the first descent briefing.
    bool in_opening(bool creation_only = false) const {
        auto* game = instance();
        auto* field = game_property(game, L"PlayEventNo", L"IntProperty", sizeof(std::int32_t));
        if (!field) return false;
        const auto event = *field->ContainerPtrToValuePtr<std::int32_t>(game);
        const bool hello = campaign_ == Campaign::hello;
        const int end = creation_only ? (hello ? 100120 : 200120) : (hello ? 100210 : 200210);
        return event >= opening_event(campaign_) && event < end;
    }

    /// The server slot alone selects an existing character or the campaign opening.
    std::optional<bool> launch(UWorld* world, ServerSaveCommand command, bool playable, GameBridge::Log log) {
        const auto fail = [log](const char* reason) {
            if (log) log(reason);
            return std::optional<bool>{false};
        };
        auto* game = game_instance(world);
        if (!game) return fail("Server save launch: stock game instance was not available.");
        if (launch_) return fail("Server save launch: another native world is still loading.");
        if (!valid_server_save_slot(command.slot)) return fail("Server save launch: invalid dedicated slot identity.");
        if (command.campaign != Campaign::deep && command.campaign != Campaign::hello)
            return fail("Server save launch: the lobby advertised an unknown campaign.");
        const bool title_world = title(world);
        if (!title_world && !playable && !active())
            return fail("Server save launch: wait for the title screen or a playable world.");
        const bool restoring_world=command.world_revision!=0;
        const auto source=restoring_world ? checkpoint_world_slot(command.slot,command.world_revision) : command.slot;
        if (restoring_world && (!active() || title_world || !playable || command.slot!=slot_ ||
            !command.hosting || !command.world_player || source.empty() || command.create_only ||
            command.world_player->campaign!=campaign_ || command.campaign!=campaign_))
            return fail("Checkpoint load refused outside the original host campaign.");
        if (!restoring_world && active() && command.slot == slot_ && !title_world &&
            (command.hosting || command.routes == routes_)) {
            if (command.create_only) return fail("Server save launch: this server is already open.");
            if (campaign_ != command.campaign || player_campaign(world) != campaign_)
                return fail("Server save launch: the loaded campaign differs from the lobby campaign.");
            return true;
        }
        const auto exists = slot_exists(source);
        if (!exists) return fail("Server save launch: native save-slot lookup was unavailable.");
        if (restoring_world && !*exists) return fail("The selected checkpoint world is missing. Kept the current session.");
        if (*exists && command.create_only) return fail("Server save launch: the new server already has a native save.");
        auto* loaded = *exists ? read_slot(source) : nullptr;
        if (*exists && !loaded) return fail("Server save launch: the dedicated slot could not be read as a stock save.");
        if (loaded && !save_matches(loaded, command.campaign))
            return fail("Server save launch: the dedicated save header differs from the lobby campaign.");

        auto* mode = game_bool(game, L"bIsHelloMode");
        auto* have_save = game_bool(game, L"bIsSaveData");
        auto* index = game_property(game, L"TitleIndex", L"IntProperty", sizeof(std::int32_t));
        if (!mode || !have_save || !index)
            return fail("Server save launch: stock mode or title save properties were unavailable.");
        const bool old_hello = mode->GetPropertyValueInContainer(game);
        const bool hello = command.campaign == Campaign::hello;

        const auto header = loaded ? save_location(loaded) : std::optional<SaveLocation>{};
        if (loaded && !header) return fail("Server save launch: the dedicated save had no valid map or event header.");
        auto* current = game_property(game, L"CurrentSaveGame", L"ObjectProperty", sizeof(UObject*));
        auto* map = game_property(game, L"PlayMapNo", L"IntProperty", sizeof(std::int32_t));
        if (!map || !current)
            return fail("Server save launch: stock loaded-save fields were unavailable.");

        const bool fresh = !loaded;
        if (*current->ContainerPtrToValuePtr<UObject*>(game))
            return fail("Server save launch: another native save is still in progress.");
        auto* previous = fresh ? game_property(game, L"PrevMapNo", L"IntProperty", sizeof(int)) : nullptr;
        auto* point = fresh ? game_property(game, L"PrevMapPoint", L"IntProperty", sizeof(int)) : nullptr;
        auto* story = fresh ? game_property(game, L"PlayEventNo", L"IntProperty", sizeof(std::int32_t)) : nullptr;
        auto* initialize = fresh ? instance_event(game, L"InitializeNewGame", 2, 8) : nullptr;
        auto* keep = initialize ? scalar(initialize, L"bKeepPlayTime", L"BoolProperty", 1,
                                         initialize->GetParmsSize()) : nullptr;
        auto* success = initialize ? scalar(initialize, L"ReturnValue", L"BoolProperty", 1,
                                            initialize->GetParmsSize()) : nullptr;
        if (fresh && (!keep || !success || !previous || !point || !story))
            return fail("Server save launch: stock InitializeNewGame was unavailable or had unexpected parameters.");
        // The retail title starts both campaigns at Belchero. Orth is only a saved destination.
        const std::int32_t target = fresh ? 80 : (header->map ? header->map : 60);
        if (!supported_level(target)) return fail("Server save launch: unsupported destination.");
        if (restoring_world && command.world_player->level!=static_cast<std::uint32_t>(target))
            return fail("The saved world and the host checkpoint are on different maps.");
        auto* travel = instance_event(game, L"ChangeLevel", 1, 8);
        auto* destination = travel ? scalar(travel, L"MapNo", L"IntProperty", sizeof(std::int32_t),
                                            travel->GetParmsSize()) : nullptr;
        if (!destination)
            return fail("Server save launch: stock ChangeLevel was unavailable or had unexpected parameters.");
        if (!install_guards(log)) return false;

        const auto was_active = active();
        const auto old_slot = slot_;
        const auto old_campaign = campaign_;
        const auto old_instance = instance_;
        const auto old_thread = owner_thread_;
        const auto previous_lots = ServerRoutes::capture(event_values(game));
        if (!was_active) {
            system_progress_ = system_progress(game);
            old_lots_ = previous_lots;
            old_title_index_ = *index->ContainerPtrToValuePtr<std::int32_t>(game);
            old_have_save_ = have_save->GetPropertyValueInContainer(game);
            old_hello_mode_ = old_hello;
        }
        instance_ = game;
        owner_thread_ = GetCurrentThreadId();
        visit_ = {};
        slot_ = command.slot;
        campaign_ = command.campaign;
        active_.store(true);

        auto roll_back = [&] {
            launch_.reset();
            slot_ = old_slot;
            campaign_ = old_campaign;
            instance_ = old_instance;
            owner_thread_ = old_thread;
            if (usable(game)) mode->SetPropertyValueInContainer(game, old_hello);
            ServerRoutes::restore(previous_lots, event_values(game));
            active_.store(was_active);
        };
        // Arm the guard before the title's initializer can issue any nested save calls.
        launch_ = PendingLaunch{command.request, FWeakObjectPtr{world}, game_time_ms() + 30000,
                                static_cast<std::uint32_t>(target), fresh, title_world,
                                command.world_revision,command.world_player};
        mode->SetPropertyValueInContainer(game, hello);
        alignas(16) std::array<std::byte, 8> frame{};
        if (fresh) {
            // This retail override calls its native parent, applies campaign defaults, then
            // returns literal false. WBP_TitleLayout ignores that value and continues.
            constexpr auto retail = L"/Game/MadeInAbyss/Core/GameModes/BP_MIAGameInstance.BP_MIAGameInstance_C";
            const bool stock_override = !initialize->HasAnyFunctionFlags(FUNC_Native) &&
                initialize->GetOuterPrivate() == game->GetClassPrivate() && game->GetClassPrivate() == find(retail);
            static_cast<FBoolProperty*>(keep)->SetPropertyValueInContainer(frame.data(), false);
            game->ProcessEvent(initialize, frame.data());
            if (!stock_override && !static_cast<FBoolProperty*>(success)->GetPropertyValueInContainer(frame.data())) {
                roll_back();
                return fail("Server save launch: InitializeNewGame declined to start a blank save.");
            }
            if (game_instance(world) != game || player_campaign(world) != command.campaign ||
                *current->ContainerPtrToValuePtr<UObject*>(game)) {
                roll_back();
                return fail("Server save launch: a blank save in the requested campaign could not be verified.");
            }
            *previous->ContainerPtrToValuePtr<int>(game) = 0;
            *point->ContainerPtrToValuePtr<int>(game) = 0;
            *story->ContainerPtrToValuePtr<std::int32_t>(game) = opening_event(command.campaign);
            if (log) log("Starting the stock campaign opening at Belchero for a new multiplayer character.");
        } else {
            // Restore the game instance before travel. The level script restores the pawn afterwards.
            if (!apply_profile(game, loaded) || game_instance(world) != game ||
                player_campaign(world) != command.campaign || object_field(game, L"CurrentSaveGame") != loaded ||
                (header->map && *map->ContainerPtrToValuePtr<std::int32_t>(game) != target)) {
                if (usable(game) && object_field(game, L"CurrentSaveGame") == loaded) {
                    if (auto* cleanup = function(L"/Script/MadeInAbyss.MIAGameInstance:CleanupSaveData", 0, 0))
                        game->ProcessEvent(cleanup, nullptr);
                }
                roll_back();
                return fail("Server save launch: the native loader could not restore the dedicated character.");
            }
            have_save->SetPropertyValueInContainer(game, true);
            if (log) log("Opening this player's saved multiplayer world.");
        }
        // ApplyLevelSaveData has restored this player's previous lots. Only the host may adopt them.
        auto* values = hello ? nullptr : event_values(game);
        routes_ = hello ? ServerRoutes{} : command.routes;
        if (!hello && command.hosting) routes_ = ServerRoutes::host(command.hosting, fresh ? nullptr : values);
        routes_.apply(values);
        *map->ContainerPtrToValuePtr<std::int32_t>(game) = target;
        frame.fill(std::byte{});
        *destination->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = target;
        intro_until_ = 0;
        creator_ = {};
        if (fresh && !hello) creator_.prepare(std::move(command.character_name));
        game->ProcessEvent(travel, frame.data());
        return std::nullopt;
    }

    /// Saves complete native state into the active server profile on the game thread.
    bool persist(UWorld* world, GameBridge::Log log = nullptr, std::wstring_view expected = {},
                 AActor* entrance = nullptr, SaveReason reason = SaveReason::none,
                 std::uint64_t revision = 0) {
        if (guest_protected() || defeated(world)) return false;
        if (!expected.empty() && slot_ != expected) {
            if (log) log("Server save cancelled because the active multiplayer slot changed.");
            return false;
        }
        const auto archive=checkpoint_world_slot(slot_,revision);
        if (revision && (archive.empty() || slot_exists(archive)!=false || entrance)) return false;
        if (active() && !launch_ && in_opening(true)) {
            if (log) log("No snapshot taken before the first campaign save point.");
            return !revision;
        }
        auto* game = instance_.Get();
        auto* make = function(L"/Script/MadeInAbyss.MIAGameInstance:MakeSaveData", 1, 8);
        auto* level_save = make ? scalar(make, L"LevelSave", L"BoolProperty", 1, make->GetParmsSize()) : nullptr;
        auto* cleanup = function(L"/Script/MadeInAbyss.MIAGameInstance:CleanupSaveData", 0, 0);
        if (!active() || !usable(world) || title(world) || launch_ || !game || game != game_instance(world) ||
            GetCurrentThreadId() != owner_thread_ || player_campaign(world) != campaign_) {
            if (log) log("Server save copy: the active native world changed before it could be captured.");
            return false;
        }
        if (!level_save || !cleanup) {
            if (log) log("Server save copy: stock MakeSaveData or CleanupSaveData was unavailable.");
            return false;
        }
        if (object_field(game, L"CurrentSaveGame")) {
            if (log) log("Server save copy: a stock save is still finishing. Retry from the same map.");
            return false;
        }
        std::optional<PlayerCheckpoint> point;
        if (entrance) {
            recovery_retry_ = game_time_ms() + 1000;
            if (!usable(entrance) || entrance->GetWorld() != world || !recovery_world_.matches(world)) return false;
            point = capture_recovery(entrance, recovery_map_, recovery_level_, campaign_);
            if (!point) return false;
        }
        alignas(16) std::array<std::byte, 8> frame{};
        static_cast<FBoolProperty*>(level_save)->SetPropertyValueInContainer(frame.data(), false);
        game->ProcessEvent(make, frame.data());
        auto* save = object_field(game, L"CurrentSaveGame");
        const bool valid = save_matches(save, campaign_); // write_slot also verifies the location header.
        // Both the native map header and the live fields must be from this visit. Commit
        // the active marker last so a failed arrival cannot select the previous map's save.
        bool saved = valid && (point ? write_recovery(save, 0, *point, reason, entrance) : write_slot(save, slot_));
        // An overwrite publishes the new world reference only after this
        // independently readable archive and the player records both exist.
        if (saved && revision) {
            saved=write_slot(save,archive);
            auto* check=saved ? read_slot(archive) : nullptr;
            const auto location=save_matches(check,campaign_) ? save_location(check) : std::nullopt;
            saved=location && static_cast<std::uint32_t>(location->map ? location->map : 60)==recovery_level_;
        }
        game->ProcessEvent(cleanup, nullptr);
        if (saved) {
            schedule(world).written();
            if (point && reason == SaveReason::arrival && log) log("Saved the local multiplayer entrance checkpoint.");
        }
        if (!saved && log) log(valid ? "Server save copy: invalid destination or failed native slot write."
                                    : "Server save copy: the stock snapshot was unavailable or had the wrong campaign.");
        return saved;
    }

    /// Duplicates the user's local native snapshot without replacing any existing slot.
    bool duplicate(UWorld* world, const ServerSaveCommand& command, GameBridge::Log log) {
        if (command.slot == command.destination || !valid_server_save_slot(command.slot) ||
            !valid_server_save_slot(command.destination)) return false;
        const auto target = slot_exists(command.destination);
        if (!target || *target) return false;
        // Duplication copies the last committed snapshot. It never moves the active player's checkpoint.
        (void)world;
        if (!slot_exists(command.slot).value_or(false)) {
            if (log) log("Cannot duplicate this server because its native save is missing.");
            return false;
        }
        auto* save = read_slot(command.slot);
        return save_matches(save, command.campaign) && write_slot(save, command.destination);
    }

    /// Scope defaults and name handling to the live campaign widget owned by this process.
    void character_screen(UObject* widget, bool opening) {
        if (!active() || GetCurrentThreadId() != owner_thread_) return;
        if (!opening) {
            creator_.close(widget);
            return;
        }
        auto* game = instance();
        if (game && game_instance(widget->GetWorld()) == game && campaign_ == Campaign::deep &&
            menu_ui::is_a(widget, L"/Game/MadeInAbyss/UI/Making/WBP_MakingLayout.WBP_MakingLayout_C"))
            creator_.open(widget, game);
    }

    /// Keep the editor's custom length and click handling local to the multiplayer world.
    bool name_commit(UObject* widget, UFunction* call, void* frame, bool after) {
        return active() && GetCurrentThreadId() == owner_thread_ && creator_.name_commit(widget, call, frame, after);
    }

    /// Service the edit when no multiplayer overlay owns focus.
    void finish_name_edit() { creator_.flush_edit(); }

    /// Native return to title is the only point where numbered single-player saves resume.
    std::optional<ServerSaveResult> update(UWorld* world, GameBridge::Log log) {
        if (!active()) return std::nullopt;
        const bool live_world = usable(world);
        const bool title_world = title(world);
        // The stock numbered calls are asynchronous. Dispatch UI delegates after the script
        // that initiated them has returned.
        if (live_world && !title_world) {
            for (const auto& completion : std::exchange(completions_, {})) {
                if (log && completion.success && std::wstring_view(completion.event) == L"OnSystemSaveCompleted")
                    log("Settings applied for this session only. Could not isolate campaign progress for a system save.");
                if (auto* game = instance_.Get()) complete(game, completion.event, completion.success);
            }
        }
        if (saved_player_) return ServerSaveResult{ServerSaveOperation::persist, 0, true, {},
                                                     std::exchange(saved_player_, std::nullopt)};
        if (launch_) {
            const auto elapsed = game_time_ms() >= launch_->deadline;
            const bool destination_world = live_world && world != launch_->source.Get() && !title_world &&
                                           game_instance(world) == instance_.Get();
            const auto path = destination_world ? world->GetPathName() : std::wstring{};
            const auto package = std::wstring_view(path).substr(0, path.find(L'.'));
            const bool matched = destination_world && package.starts_with(MapDirectory) &&
                travel_level(package) == launch_->target && player_campaign(world) == campaign_;
            // ApplyLoadData clears CurrentSaveGame after the pawn and world have consumed it.
            const bool arrived = matched && !object_field(instance_.Get(), L"CurrentSaveGame");
            if (!arrived && !elapsed) return std::nullopt;
            const auto request = launch_->request;
            const bool fresh = launch_->fresh;
            const auto revision=launch_->world_revision;
            const auto host_point=launch_->world_player;
            launch_.reset();
            if (arrived) {
                if (revision && host_point) {
                    // Never change the reconnect or Retry source until the
                    // new world has consumed the full native archive.
                    auto* restored=read_slot(checkpoint_world_slot(slot_,revision));
                    const auto location=save_matches(restored,campaign_) ? save_location(restored) : std::nullopt;
                    const bool committed=location &&
                        static_cast<std::uint32_t>(location->map ? location->map : 60)==host_point->level &&
                        write_slot(restored,slot_) && write_slot(restored,recovery_slot(0)) &&
                        recovery_store().save(0,*host_point);
                    if (!committed && log) log("World restored, but the active Retry copy could not be refreshed.");
                }
                // Map 80 starts its sequence after travel. Only fresh Deep profiles have a creator.
                recovery_world_ = {};
                recovery_ = {};
                resuming_ = !fresh;
                if (fresh && campaign_ == Campaign::deep) intro_until_ = game_time_ms() + 15000;
                // Character creation may take as long as the player needs. Let the game save after setup.
                if (log) log(fresh ? "Multiplayer opening loaded at Belchero." : "Multiplayer save destination reached.");
                ServerSaveResult result{ServerSaveOperation::launch, request, true, routes_};
                if (campaign_ == Campaign::deep && travel_level(package) == DeepOzen.level) {
                    // DeepEvent19.OnLevelLoaded starts 402411 even on a full save load.
                    const auto* flags = stock_array_view(instance_.Get(), L"EventValues", L"IntProperty", 4, 4096);
                    if (flags && flags->GetData()) result.scripted_arrival = starts_ozen_fight(
                        {static_cast<const std::int32_t*>(flags->GetData()), static_cast<std::size_t>(flags->Num())});
                }
                return result;
            }
            if (log) log(matched ? "Server save launch timed out waiting for the saved player to finish loading." :
                         destination_world ? "Server save launch timed out: the destination map or campaign did not match."
                                           : "Server save launch timed out: the native game did not reach the destination.");
            if (title_world) release();
            return ServerSaveResult{ServerSaveOperation::launch, request, false};
        }
        if (title_world) release();
        else if (intro_until_ && live_world) skip_deep_intro(world, log);
        return std::nullopt;
    }

private:
    /// Title.umap passes this ID to BPFL_Event.SetPlayEventNo before opening Map80.
    static constexpr std::int32_t opening_event(Campaign mode) {
        return mode == Campaign::hello ? 100100 : 200100;
    }

    struct PendingLaunch {
        std::uint64_t request{};
        FWeakObjectPtr source;
        ULONGLONG deadline{};
        std::uint32_t target{}; ///< Exact map expected from the dedicated profile or the Orth default.
        bool fresh{}; ///< The stock introduction initializes this character.
        bool from_title{}; ///< The stock title menu must not start another save in parallel.
        std::uint64_t world_revision{};
        std::shared_ptr<const PlayerCheckpoint> world_player;
    };

    struct SaveLocation {
        std::int32_t map{};
        std::int32_t event{};
    };

    struct StockCompletion {
        const wchar_t* event{};
        bool success{};
    };

    /// The native function thunk covers both normal ProcessEvent and script VM calls.
    enum class Guard { save, load, erase, system };
    struct GuardedFunction {
        UFunction* function;
        UnrealScriptFunction original;
    };

    /// Returns the live stock game instance from the controller's world context.
    static UObject* game_instance(UWorld* world) {
        auto* game = object_field(world, L"OwningGameInstance");
        auto* type = menu_ui::class_at(GameInstanceClass);
        return game && type && game->IsA(type) ? game : nullptr;
    }

    static bool title(UWorld* world) {
        return usable(world) && world->GetPathName().starts_with(L"/Game/MadeInAbyss/Maps/Title/");
    }

    static FProperty* game_property(UObject* object, const wchar_t* name, const wchar_t* kind, std::size_t size) {
        return usable(object) ? scalar(object, name, kind, size, object->GetClassPrivate()->GetPropertiesSize()) : nullptr;
    }

    static FBoolProperty* game_bool(UObject* game, const wchar_t* name) {
        return static_cast<FBoolProperty*>(game_property(game, name, L"BoolProperty", 1));
    }

    // System.sav includes the campaign unlocks and tutorial history as well as
    // the local options. Keep those fields as they were before entering co-op.
    struct SystemProgress {
        bool cleared{}, released{};
        std::vector<std::uint8_t> tutorials;
    };

    static std::optional<SystemProgress> system_progress(UObject* game) {
        auto* cleared = game_bool(game, L"bClearedHello");
        auto* released = game_bool(game, L"bReleasedDeep");
        auto* flags = stock_array_view(game, L"MergedTutorialFlags", L"ByteProperty", 1, 4096);
        if (!cleared || !released || !flags) return {};
        SystemProgress state{cleared->GetPropertyValueInContainer(game), released->GetPropertyValueInContainer(game)};
        const auto* bytes = static_cast<const std::uint8_t*>(flags->GetData());
        if (flags->Num()) state.tutorials.assign(bytes, bytes + flags->Num());
        return state;
    }

    // UE serializes the system slot on the game thread before dispatching the
    // asynchronous disk write. The game owns its one real completion callback.
    bool save_options(UObject* game, FFrame& stack, void* result, UnrealScriptFunction original) {
        auto* cleared = game_bool(game, L"bClearedHello");
        auto* released = game_bool(game, L"bReleasedDeep");
        auto* flags = stock_array_view(game, L"MergedTutorialFlags", L"ByteProperty", 1, 4096);
        if (!system_progress_ || !cleared || !released || !flags ||
            flags->Num() != static_cast<int>(system_progress_->tutorials.size())) return false;
        const auto exchange = [&] {
            auto& prior = *system_progress_;
            const bool hello = cleared->GetPropertyValueInContainer(game);
            const bool deep = released->GetPropertyValueInContainer(game);
            cleared->SetPropertyValueInContainer(game, std::exchange(prior.cleared, hello));
            released->SetPropertyValueInContainer(game, std::exchange(prior.released, deep));
            if (flags->Num()) std::swap_ranges(prior.tutorials.begin(), prior.tutorials.end(),
                                               static_cast<std::uint8_t*>(flags->GetData()));
        };
        exchange();
        struct Restore {
            const decltype(exchange)& swap_back;
            ~Restore() { swap_back(); }
        } restore{exchange};
        original(game, stack, result);
        return true;
    }

    /// GetEvVal and SetEvVal in ASEventUtils.as use the game instance's reflected int32 array.
    static std::int32_t* event_values(UObject* game) {
        auto* rows = stock_array_view(game, L"EventValues", L"IntProperty", sizeof(std::int32_t), 4096);
        return rows && rows->Num() >= static_cast<int>(ServerRoutes::First + 3)
            ? static_cast<std::int32_t*>(rows->GetData()) : nullptr;
    }

    static UFunction* instance_event(UObject* game, const wchar_t* name, unsigned count, std::size_t size) {
        auto* call = game->GetFunctionByNameInChain(name);
        return usable(call) && !call->HasAnyFunctionFlags(FUNC_Static) &&
               call->GetNumParms() == count && call->GetParmsSize() <= size ? call : nullptr;
    }

    /// Let the game's skip track finish event 200100 and open Character Making with the tutorial intact.
    void skip_deep_intro(UWorld* world, GameBridge::Log log) {
        auto* game = instance();
        auto* event = game_property(game, L"PlayEventNo", L"IntProperty", sizeof(std::int32_t));
        if (game_time_ms() >= intro_until_ || !event || game_instance(world) != game ||
            *event->ContainerPtrToValuePtr<std::int32_t>(game) != opening_event(Campaign::deep)) {
            intro_until_ = 0;
            return;
        }
        auto* controller = local_player_controller(world);
        auto* player = object_field(controller, L"SequencePlayer");
        auto* sequence = object_field(player, L"Sequence");
        constexpr auto opening = L"/Game/MadeInAbyss/Maps/Sequence/80/Event/MIA_2_001_00/"
                                 L"LS_MIA_2_001_00_Master.LS_MIA_2_001_00_Master";
        if (!sequence || sequence->GetPathName() != opening ||
            !native_bool(player, L"/Script/MovieScene.MovieSceneSequencePlayer:IsPlaying") ||
            !stock_menu_flag(controller, L"bIsCanSkip")) return;

        intro_until_ = 0; // Consume before dispatch, including when the user already initiated the skip.
        if (stock_menu_flag(controller, L"bSequenceSkipActive") || stock_menu_flag(controller, L"bIsSkipSequence")) return;
        if (auto* skip = instance_event(controller, L"SequenceSkipStart", 0, 0)) {
            controller->ProcessEvent(skip, nullptr);
            if (log) log("Skipped the Deep opening movie for a new multiplayer character.");
        }
    }

    /// Binds the dedicated slot name into a fresh native invocation stack.
    static bool slot_call(UFunction* call, void* frame, const std::wstring& slot) {
        const auto name_view = std::wstring_view(slot);
        constexpr std::wstring_view suffix = L"_Point_";
        const auto start = name_view.rfind(suffix);
        const bool personal = start != name_view.npos && start + suffix.size() + 1 == name_view.size() &&
            name_view.back() >= L'0' && name_view.back() <= L'4' && valid_server_save_slot(name_view.substr(0, start));
        if (!call || (!personal && !valid_server_save_slot(slot) && !valid_checkpoint_world(slot))) return false;
        auto* name = scalar(call, L"SlotName", L"StrProperty", sizeof(FString), call->GetParmsSize());
        auto* user = scalar(call, L"UserIndex", L"IntProperty", sizeof(std::int32_t), call->GetParmsSize());
        auto* library = find(L"/Script/Engine.Default__GameplayStatics");
        if (!name || !user || !usable(library) || call->GetOuterPrivate() != library->GetClassPrivate()) return false;
        const FString text{slot.c_str()};
        name->InitializeValue_InContainer(frame);
        name->CopyCompleteValue(name->ContainerPtrToValuePtr<void>(frame), &text);
        *user->ContainerPtrToValuePtr<std::int32_t>(frame) = 0;
        library->ProcessEvent(call, frame);
        name->DestroyValue_InContainer(frame);
        return true;
    }

    static std::optional<bool> slot_exists(const std::wstring& slot) {
        alignas(16) std::array<std::byte, 24> frame{};
        auto* call = function(L"/Script/Engine.GameplayStatics:DoesSaveGameExist", 3, frame.size(), true);
        auto* result = call ? scalar(call, L"ReturnValue", L"BoolProperty", 1, call->GetParmsSize()) : nullptr;
        if (!result || !slot_call(call, frame.data(), slot)) return std::nullopt;
        return static_cast<FBoolProperty*>(result)->GetPropertyValueInContainer(frame.data());
    }

    static UObject* read_slot(const std::wstring& slot) {
        alignas(16) std::array<std::byte, 32> frame{};
        auto* call = function(L"/Script/Engine.GameplayStatics:LoadGameFromSlot", 3, frame.size(), true);
        auto* result = call ? scalar(call, L"ReturnValue", L"ObjectProperty", sizeof(UObject*), call->GetParmsSize()) : nullptr;
        if (!result || !slot_call(call, frame.data(), slot)) return nullptr;
        auto* save = *result->ContainerPtrToValuePtr<UObject*>(frame.data());
        return menu_ui::is_a(save, L"/Script/MadeInAbyss.MIASaveGame") ? save : nullptr;
    }

    static bool write_slot(UObject* save, const std::wstring& slot) {
        // A transient travel header must never replace the last loadable server save.
        if (!save_location(save)) return false;
        alignas(16) std::array<std::byte, 32> frame{};
        auto* call = function(L"/Script/Engine.GameplayStatics:SaveGameToSlot", 4, frame.size(), true);
        auto* object = call ? scalar(call, L"SaveGameObject", L"ObjectProperty", sizeof(UObject*), call->GetParmsSize()) : nullptr;
        auto* result = call ? scalar(call, L"ReturnValue", L"BoolProperty", 1, call->GetParmsSize()) : nullptr;
        if (!usable(save) || !object || !result) return false;
        *object->ContainerPtrToValuePtr<UObject*>(frame.data()) = save;
        return slot_call(call, frame.data(), slot) &&
               static_cast<FBoolProperty*>(result)->GetPropertyValueInContainer(frame.data());
    }

    /// Checks the saved campaign before native code can apply it to the current world.
    static bool save_matches(UObject* save, Campaign campaign) {
        if (!menu_ui::is_a(save, L"/Script/MadeInAbyss.MIASaveGame")) return false;
        const auto header = menu_ui::struct_storage(save, save, save->GetClassPrivate()->GetPropertiesSize(),
                                                    L"SaveHeader", L"/Script/MadeInAbyss.SaveHeader");
        auto* mode = header.type ? scalar(header.type, L"bIsHelloMode", L"BoolProperty", 1,
                                          header.type->GetStructureSize()) : nullptr;
        return mode && static_cast<FBoolProperty*>(mode)->GetPropertyValueInContainer(header.data) ==
                           (campaign == Campaign::hello);
    }

    /// Stock slot headers hold the map and scenario IDs used to start the destination level.
    static std::optional<SaveLocation> save_location(UObject* save) {
        const auto header = menu_ui::struct_storage(save, save, save->GetClassPrivate()->GetPropertiesSize(),
                                                    L"SaveHeader", L"/Script/MadeInAbyss.SaveHeader");
        if (!header.type) return std::nullopt;
        auto* map = scalar(header.type, L"PlayLocation", L"ByteProperty", sizeof(std::uint8_t),
                           header.type->GetStructureSize());
        auto* event = scalar(header.type, L"EventNo", L"IntProperty", sizeof(std::int32_t),
                             header.type->GetStructureSize());
        if (!map || !event) return std::nullopt;
        const auto scenario = *event->ContainerPtrToValuePtr<std::int32_t>(header.data);
        const auto level = *map->ContainerPtrToValuePtr<std::uint8_t>(header.data);
        if (!valid_server_save_location(level, scenario)) return std::nullopt;
        return SaveLocation{level, scenario};
    }

    /// The stock LoadGame completion applies the full game-instance data and fires OnLoadCompleted.
    static bool apply_profile(UObject* game, UObject* save) {
        auto* apply = function(L"/Script/MadeInAbyss.MIAGameInstance:ApplyLevelSaveData", 0, 0);
        auto* ready = game_bool(game, L"bSaveLoadCompleted");
        auto* field = game_property(game, L"CurrentSaveGame", L"ObjectProperty", sizeof(UObject*));
        if (!apply || !ready || !field || !usable(save)) return false;
        ready->SetPropertyValueInContainer(game, false);
        *field->ContainerPtrToValuePtr<UObject*>(game) = save;
        game->ProcessEvent(apply, nullptr);
        return ready->GetPropertyValueInContainer(game);
    }

    RecoveryStore recovery_store() const { return RecoveryStore::local(slot_); }

    /// Index zero is reserved for the automatic entrance. Balloon rows use indices one through four.
    std::wstring recovery_slot(int index) const { return slot_ + L"_Point_" + std::to_wstring(index); }

    bool write_recovery(UObject* save, int index, const PlayerCheckpoint& point, SaveReason reason, AActor* player) {
        const auto header = save_location(save);
        if (!header || static_cast<std::uint32_t>(header->map ? header->map : 60) != point.level ||
            !usable(player) || !point.live || !current_visit(player->GetWorld(),point.map)) return false;
        const auto store = recovery_store();
        // A party balloon may replace row zero while this player is on a wall.
        // Preserve only their safe position, never an older bag or condition set.
        if (!(point.live->flags & PlayerLiveCheckpoint::Climbing) && recovery_floor(player, point.pose)) {
            if (!store.remember_landing(point)) return false;
        } else if (const auto prior = store.landing(point.map, point.level, point.campaign);
                   !prior || !recovery_floor(player,*prior)) {
            const auto previous = store.history();
            const auto old = previous.find(index);
            if (old != previous.end() && old->second.map == point.map && old->second.level == point.level &&
                old->second.campaign == point.campaign && old->second.live &&
                !(old->second.live->flags & PlayerLiveCheckpoint::Climbing) && recovery_floor(player,old->second.pose) &&
                !store.remember_landing(old->second)) return false;
        }
        if (!write_slot(save, recovery_slot(index)) || !write_slot(save, slot_) || !store.save(index, point)) return false;
        recovery_.completed();
        saved_player_ = PlayerSave{reason, point, reason == SaveReason::party ? schedule_.serial() : 0};
        return true;
    }

    /// Use the selected native entrance or balloon snapshot on Retry. A shutdown save
    /// or a clean exit updates only the separate primary file used when reconnecting.
    /// The matching live record supplies exact coordinates, vitals and timed conditions.
    UObject* retry_save(UObject* game) const {
        if (defeated(game->GetWorld())) {
            int selected{};
            if (recovery_store().latest(recovery_map_, recovery_level_, campaign_, &selected)) {
                auto* saved = read_slot(recovery_slot(selected));
                const auto header = save_matches(saved, campaign_) ? save_location(saved) : std::nullopt;
                if (header && static_cast<std::uint32_t>(header->map ? header->map : 60) == recovery_level_)
                    return saved;
            }
        }
        return read_slot(slot_);
    }

    bool save_current(UObject* game, int row, bool hello, UObject* caller) {
        // A late callback from the outgoing pawn must never write to the next server's file.
        auto* world = game->GetWorld();
        if (guest_protected() || !usable(world) || defeated(world) || (launch_ && world == launch_->source.Get())) return false;
        auto* save = object_field(game, L"CurrentSaveGame");
        if (!save_matches(save, campaign_)) return false;
        if (usable(caller) &&
            caller->GetClassPrivate() == find(L"/Game/MadeInAbyss/UI/Save/WBP_SaveLayout.WBP_SaveLayout_C")) {
            auto* player = save_owner(caller);
            const bool balloon = recovery_.choosing();
            if (!player || !save_screen_.matches(caller) || player->GetWorld() != world ||
                hello != (campaign_ == Campaign::hello) || row < 0 || row >= 4 ||
                (balloon && !recovery_.choose(row))) return false;
            const auto point = capture_recovery(player, recovery_map_, recovery_level_, campaign_);
            const auto reason = balloon ? SaveReason::balloon : SaveReason::manual;
            if (!point || !write_recovery(save, row + 1, *point, reason, player)) return false;
            schedule(world).written();
        }
        // Acknowledge incidental stock autosaves without replacing a personal checkpoint.
        // Entry, teleport and balloon writes use the same settled-pawn path above.
        return true;
    }

    /// Answers the existing stock menu callbacks after redirecting a numbered save or load.
    static void complete(UObject* game, const wchar_t* event, bool success) {
        auto* field = game_property(game, event, L"MulticastInlineDelegateProperty", sizeof(FMulticastScriptDelegate));
        if (!field) return;
        std::uint8_t result = success ? 1 : 0;
        field->ContainerPtrToValuePtr<FMulticastScriptDelegate>(game)->ProcessMulticastDelegate<UObject>(&result);
    }

    /// Allows normal numbered operations again only after the native title has been entered.
    void release() {
        if (auto* game = instance_.Get()) {
            if (auto* have = game_bool(game, L"bIsSaveData")) have->SetPropertyValueInContainer(game, old_have_save_);
            if (auto* mode = game_bool(game, L"bIsHelloMode")) mode->SetPropertyValueInContainer(game, old_hello_mode_);
            if (auto* index = game_property(game, L"TitleIndex", L"IntProperty", sizeof(std::int32_t))) {
                *index->ContainerPtrToValuePtr<std::int32_t>(game) = old_title_index_;
            }
            if (auto* cleanup = function(L"/Script/MadeInAbyss.MIAGameInstance:CleanupSaveData", 0, 0)) {
                game->ProcessEvent(cleanup, nullptr);
            }
            ServerRoutes::restore(old_lots_, event_values(game));
        }
        active_.store(false);
        protect_guest(false);
        system_progress_.reset();
        old_lots_.reset();
        defeated_ = {};
        visit_ = {};
        recovery_ = {};
        saved_player_.reset();
        recovery_world_ = balloon_player_ = save_screen_ = {};
        resuming_ = false;
        intro_until_ = 0;
        creator_ = {};
        completions_.clear();
        slot_.clear();
        routes_ = {};
        campaign_ = Campaign::unknown;
        instance_ = FWeakObjectPtr{};
    }

    /// Redirects stock native writes, including the AngelScript AutoSave call from ASEventLevelActor.
    template<Guard operation>
    static void redirect(UObject* receiver, FFrame& stack, void* result) {
        auto* self = guarded_.load();
        const auto original = guarded_functions_[static_cast<std::size_t>(operation)].original;
        if (!self || !self->active() || self->owner_thread_ != GetCurrentThreadId() || receiver != self->instance()) {
            original(receiver, stack, result);
            return;
        }
        if (auto* world = receiver->GetWorld(); title(world) && !self->launch_) {
            self->release();
            original(receiver, stack, result);
            return;
        }
        bool options = false;
        if constexpr (operation == Guard::system) {
            auto* caller = stack.Object();
            if (caller == receiver && stack.PreviousFrame()) caller = stack.PreviousFrame()->Object();
            options = !self->loading() && usable(caller) && caller->GetClassPrivate() ==
                find(L"/Game/MadeInAbyss/UI/Option/WBP_OptionLayout.WBP_OptionLayout_C") &&
                locally_controlled(SettingsMultiplayerTab::owning_player(caller));
            if (options && self->save_options(receiver, stack, result, original)) return;
        }
        std::int32_t slot{-1};
        std::uint32_t hello{};
        if (stack.Code()) {
            if constexpr (operation != Guard::system) {
                stack.Step(stack.Object(), &slot);
                stack.Step(stack.Object(), &hello);
            }
            ++stack.Code(); // Same end-of-parameters advance as the native UE4 function thunk.
        }
        if constexpr (operation == Guard::system) {
            // If progress could not be isolated, accept the settings already
            // applied to the local game instance for this session only.
            self->completions_.push_back({L"OnSystemSaveCompleted", options});
        } else if constexpr (operation == Guard::erase) {
            self->completions_.push_back({L"OnSaveCompleted", false});
        } else {
            bool success = false;
            if constexpr (operation == Guard::save) {
                auto* caller = stack.Object();
                if (caller == receiver && stack.PreviousFrame()) caller = stack.PreviousFrame()->Object();
                success = self->save_current(receiver, slot, hello != 0, caller);
            } else {
                auto* save = self->retry_save(receiver);
                const auto location = save_matches(save, self->campaign_) ? save_location(save) : std::nullopt;
                if (location && apply_profile(receiver, save))
                    return; // Already completed by the engine exactly once.
            }
            if (auto* complete_flag = game_bool(receiver, L"bSaveLoadCompleted")) {
                complete_flag->SetPropertyValueInContainer(receiver, true);
            }
            self->completions_.push_back({operation == Guard::save ? L"OnSaveCompleted" : L"OnLoadCompleted", success});
        }
    }

    /// Installs all four typed guards before activating or mutating a dedicated campaign.
    bool install_guards(GameBridge::Log log) {
        if (guarded_.load() == this) return true;
        if (guarded_.load() || !GNatives_Internal) {
            if (log) log("Server save launch: the native save guards could not acquire the script dispatcher.");
            return false;
        }
        constexpr const wchar_t* paths[] = {
            L"/Script/MadeInAbyss.MIAGameInstance:SaveGame", L"/Script/MadeInAbyss.MIAGameInstance:LoadGame",
            L"/Script/MadeInAbyss.MIAGameInstance:DeleteGame", L"/Script/MadeInAbyss.MIAGameInstance:SaveSystemData"
        };
        constexpr UnrealScriptFunction redirects[] = {redirect<Guard::save>, redirect<Guard::load>,
                                                       redirect<Guard::erase>, redirect<Guard::system>};
        constexpr const char* errors[] = {
            "Server save launch: the stock SaveGame guard is unavailable.",
            "Server save launch: the stock LoadGame guard is unavailable.",
            "Server save launch: the stock DeleteGame guard is unavailable.",
            "Server save launch: the stock SaveSystemData guard is unavailable."
        };
        std::array<GuardedFunction, 4> all{};
        for (std::size_t i = 0; i < all.size(); ++i) {
            const bool system = i == static_cast<std::size_t>(Guard::system);
            auto* call = function(paths[i], system ? 0 : 2, system ? 0 : 8);
            const auto original = call ? call->GetFuncPtr() : nullptr;
            if (!original || (!system &&
                (!scalar(call, L"SlotNo", L"IntProperty", sizeof(std::int32_t), call->GetParmsSize()) ||
                 !scalar(call, L"bIsHello", L"BoolProperty", 1, call->GetParmsSize())))) {
                if (log) log(errors[i]);
                return false;
            }
            all[i] = {call, original};
        }
        guarded_functions_ = all;
        guarded_.store(this);
        for (std::size_t i = 0; i < all.size(); ++i) all[i].function->SetFuncPtr(redirects[i]);
        return true;
    }

    // The bridge pins its DLL, keeping the guarded thunks valid until the process ends.
    static inline std::atomic<NativeServerSave*> guarded_{};
    static inline std::array<GuardedFunction, 4> guarded_functions_{};
    std::atomic<bool> active_{};
    std::atomic<bool> guest_protected_{};
    DWORD owner_thread_{};
    FWeakObjectPtr instance_;
    EffectIdentity visit_, defeated_;
    ServerSaveSchedule schedule_;
    std::optional<PlayerSave> saved_player_;
    RecoveryVisit recovery_;
    EffectIdentity recovery_world_, balloon_player_, save_screen_;
    MapId recovery_map_{};
    std::uint32_t recovery_level_{};
    ULONGLONG recovery_retry_{};
    bool resuming_{};
    std::wstring slot_;
    ServerRoutes routes_{};
    ServerRoutes::Prior old_lots_{};
    Campaign campaign_{};
    std::optional<PendingLaunch> launch_;
    CharacterCreation creator_; ///< Only the current local character can supply editable defaults.
    ULONGLONG intro_until_{}; ///< Short wait for the stock opening movie, zero outside a fresh Deep arrival.
    std::vector<StockCompletion> completions_;
    std::optional<SystemProgress> system_progress_;
    std::int32_t old_title_index_{};
    bool old_have_save_{};
    bool old_hello_mode_{};
};

/// One native campaign belongs to one local process, including after Steam disconnects.
NativeServerSave native_server_save;
