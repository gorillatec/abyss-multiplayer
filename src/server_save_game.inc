/// Calls the stock UE4 save serializer under names the game's numbered slot browser never scans.
class NativeServerSave {
public:
    bool active() const noexcept { return active_.load(); }
    UObject* instance() const { return instance_.Get(); }
    /// Only the game thread uses this to keep Continue out of an active server load.
    bool leaving_title() const { return launch_ && launch_->from_title; }

    /// A host checkpoint must not skip character creation or the first quest briefing.
    bool in_opening() const {
        auto* game = instance();
        auto* field = game_property(game, L"PlayEventNo", L"IntProperty", sizeof(std::int32_t));
        if (!field) return false;
        const auto event = *field->ContainerPtrToValuePtr<std::int32_t>(game);
        const int first_descent = campaign_ == Campaign::hello ? 100210 : 200210;
        return event >= opening_event(campaign_) && event < first_descent;
    }

    /// Captures the current world or loads the server's own native snapshot.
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
        if (active() && command.slot == slot_ && !title_world) {
            if (campaign_ != command.campaign || player_campaign(world) != campaign_)
                return fail("Server save launch: the loaded campaign differs from the lobby campaign.");
            return true;
        }
        const auto exists = slot_exists(command.slot);
        if (!exists) return fail("Server save launch: native save-slot lookup was unavailable.");
        if (*exists && command.fork_current) return fail("Server save launch: the new copy already has a native save.");
        auto* loaded = *exists ? read_slot(command.slot) : nullptr;
        if (*exists && !loaded) return fail("Server save launch: the dedicated slot could not be read as a stock save.");
        if (loaded && !save_matches(loaded, command.campaign))
            return fail("Server save launch: the dedicated save header differs from the lobby campaign.");

        const bool copy_current = !loaded && playable && !title_world;
        if (command.fork_current && !copy_current)
            return fail("Server save launch: no playable local pawn was available to copy.");
        if (!loaded && !copy_current && !title_world)
            return fail("Server save launch: wait for playable gameplay or join from title to start a blank save.");
        auto* mode = game_bool(game, L"bIsHelloMode");
        auto* have_save = game_bool(game, L"bIsSaveData");
        auto* index = game_property(game, L"TitleIndex", L"IntProperty", sizeof(std::int32_t));
        if (!mode || !have_save || !index)
            return fail("Server save launch: stock mode or title save properties were unavailable.");
        const bool old_hello = mode->GetPropertyValueInContainer(game);
        const bool hello = command.campaign == Campaign::hello;
        if (copy_current && old_hello != hello)
            return fail("Server save launch: the current campaign differs from the lobby. Join from title to start a separate save.");

        const auto header = loaded ? save_location(loaded) : std::optional<SaveLocation>{};
        if (loaded && !header) return fail("Server save launch: the dedicated save had no valid map or event header.");
        auto* current = !copy_current ? game_property(game, L"CurrentSaveGame", L"ObjectProperty", sizeof(UObject*)) : nullptr;
        auto* map = !copy_current ? game_property(game, L"PlayMapNo", L"IntProperty", sizeof(std::int32_t)) : nullptr;
        if (!copy_current && (!map || !current))
            return fail("Server save launch: stock loaded-save fields were unavailable.");

        const bool fresh = !loaded && !copy_current;
        if (current && *current->ContainerPtrToValuePtr<UObject*>(game))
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
        const std::int32_t target = fresh ? 80 : (header && header->map ? header->map : 60);
        if (!copy_current && !supported_level(target)) return fail("Server save launch: unsupported destination.");
        auto* travel = !copy_current ? instance_event(game, L"ChangeLevel", 1, 8) : nullptr;
        auto* destination = travel ? scalar(travel, L"MapNo", L"IntProperty", sizeof(std::int32_t),
                                            travel->GetParmsSize()) : nullptr;
        if (!copy_current && !destination)
            return fail("Server save launch: stock ChangeLevel was unavailable or had unexpected parameters.");
        if (!install_guards(log)) return false;

        const auto was_active = active();
        const auto old_slot = slot_;
        const auto old_campaign = campaign_;
        const auto old_instance = instance_;
        const auto old_thread = owner_thread_;
        if (!was_active) {
            old_title_index_ = *index->ContainerPtrToValuePtr<std::int32_t>(game);
            old_have_save_ = have_save->GetPropertyValueInContainer(game);
            old_hello_mode_ = old_hello;
        }
        instance_ = game;
        owner_thread_ = GetCurrentThreadId();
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
            active_.store(was_active);
        };
        if (copy_current) {
            // A first-time guest already playing uses a dedicated copy of their existing pawn.
            if (!persist(world, log)) {
                roll_back();
                return false;
            }
            if (log) log("Server save launch: copied the compatible playable world into its dedicated slot.");
            return true;
        }

        // Arm the guard before the title's initializer can issue any nested save calls.
        launch_ = PendingLaunch{command.request, FWeakObjectPtr{world}, game_time_ms() + 30000,
                                static_cast<std::uint32_t>(target), fresh, title_world};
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
        *map->ContainerPtrToValuePtr<std::int32_t>(game) = target;
        frame.fill(std::byte{});
        *destination->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = target;
        game->ProcessEvent(travel, frame.data());
        return std::nullopt;
    }

    /// Saves complete native state into the active server profile on the game thread.
    bool persist(UWorld* world, GameBridge::Log log = nullptr, std::wstring_view expected = {}) const {
        if (!expected.empty() && slot_ != expected) {
            if (log) log("Server save cancelled because the active multiplayer slot changed.");
            return false;
        }
        auto* game = instance_.Get();
        auto* make = function(L"/Script/MadeInAbyss.MIAGameInstance:MakeSaveData", 1, 8);
        auto* level_save = make ? scalar(make, L"LevelSave", L"BoolProperty", 1, make->GetParmsSize()) : nullptr;
        auto* cleanup = function(L"/Script/MadeInAbyss.MIAGameInstance:CleanupSaveData", 0, 0);
        if (!active() || !usable(world) || title(world) || launch_ || !game || game != game_instance(world)) {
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
        alignas(16) std::array<std::byte, 8> frame{};
        static_cast<FBoolProperty*>(level_save)->SetPropertyValueInContainer(frame.data(), false);
        game->ProcessEvent(make, frame.data());
        auto* save = object_field(game, L"CurrentSaveGame");
        const bool valid = save_matches(save, campaign_);
        const bool saved = valid && write_slot(save, slot_);
        game->ProcessEvent(cleanup, nullptr);
        if (!saved && log) log(valid ? "Server save copy: the native serializer could not write the dedicated slot."
                                    : "Server save copy: the stock snapshot was unavailable or had the wrong campaign.");
        return saved;
    }

    /// Duplicates the user's local native snapshot without replacing any existing slot.
    bool duplicate(UWorld* world, const ServerSaveCommand& command, GameBridge::Log log) const {
        if (command.slot == command.destination || !valid_server_save_slot(command.slot) ||
            !valid_server_save_slot(command.destination)) return false;
        const auto target = slot_exists(command.destination);
        if (!target || *target) return false;
        // Capture the live pawn before reading this slot. A failed capture must never copy an older file.
        if (active() && command.slot == slot_ && !persist(world, log, command.slot)) return false;
        if (!slot_exists(command.slot).value_or(false)) {
            if (log) log("Cannot duplicate this server because its native save is missing.");
            return false;
        }
        auto* save = read_slot(command.slot);
        return save_matches(save, command.campaign) && write_slot(save, command.destination);
    }

    /// Native return to title is the only point where numbered single-player saves resume.
    std::optional<ServerSaveResult> update(UWorld* world, GameBridge::Log log) {
        if (!active()) return std::nullopt;
        const bool live_world = usable(world);
        const bool title_world = title(world);
        // The stock numbered calls are asynchronous. Dispatch UI delegates after the script
        // that initiated them has returned.
        if (live_world && !title_world) {
            for (const auto& completion : std::exchange(completions_, {})) {
                if (auto* game = instance_.Get()) complete(game, completion.event, completion.success);
            }
        }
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
            launch_.reset();
            if (arrived) {
                // Character creation may take as long as the player needs. Let the game save after setup.
                if (log) log(fresh ? "Multiplayer opening loaded at Belchero." : "Multiplayer save destination reached.");
                return ServerSaveResult{ServerSaveOperation::launch, request, true};
            }
            if (log) log(matched ? "Server save launch timed out waiting for the saved player to finish loading." :
                         destination_world ? "Server save launch timed out: the destination map or campaign did not match."
                                           : "Server save launch timed out: the native game did not reach the destination.");
            if (title_world) release();
            return ServerSaveResult{ServerSaveOperation::launch, request, false};
        }
        if (title_world) release();
        return std::nullopt;
    }

    /// Lobby leave does not turn a still-loaded multiplayer world into a single-player save.
    bool detach(UWorld* world) {
        if (active() && !launch_ && title(world)) release();
        return true;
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

    static UFunction* instance_event(UObject* game, const wchar_t* name, unsigned count, std::size_t size) {
        auto* call = game->GetFunctionByNameInChain(name);
        return usable(call) && !call->HasAnyFunctionFlags(FUNC_Static) &&
               call->GetNumParms() == count && call->GetParmsSize() <= size ? call : nullptr;
    }

    /// Binds the dedicated slot name into a fresh native invocation stack.
    static bool slot_call(UFunction* call, void* frame, const std::wstring& slot) {
        if (!call || !valid_server_save_slot(slot)) return false;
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
        if (scenario < 0 || scenario > 10000000) return std::nullopt;
        return SaveLocation{*map->ContainerPtrToValuePtr<std::uint8_t>(header.data), scenario};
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

    bool save_current(UObject* game) const {
        auto* save = object_field(game, L"CurrentSaveGame");
        return save_matches(save, campaign_) && write_slot(save, slot_);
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
        }
        active_.store(false);
        completions_.clear();
        slot_.clear();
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
        if (stack.Code()) {
            if constexpr (operation != Guard::system) {
                std::int32_t slot{};
                std::uint32_t hello{};
                stack.Step(stack.Object(), &slot);
                stack.Step(stack.Object(), &hello);
            }
            ++stack.Code(); // Same end-of-parameters advance as the native UE4 function thunk.
        }
        if constexpr (operation == Guard::system) {
            self->completions_.push_back({L"OnSystemSaveCompleted", false});
        } else if constexpr (operation == Guard::erase) {
            self->completions_.push_back({L"OnSaveCompleted", false});
        } else {
            bool success = false;
            if constexpr (operation == Guard::save) {
                success = self->save_current(receiver);
            } else {
                auto* save = read_slot(self->slot_);
                const auto location = save_matches(save, self->campaign_) ? save_location(save) : std::nullopt;
                if (location && (!location->map || supported_level(location->map)) && apply_profile(receiver, save))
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
    DWORD owner_thread_{};
    FWeakObjectPtr instance_;
    std::wstring slot_;
    Campaign campaign_{};
    std::optional<PendingLaunch> launch_;
    std::vector<StockCompletion> completions_;
    std::int32_t old_title_index_{};
    bool old_have_save_{};
    bool old_hello_mode_{};
};

/// One native campaign belongs to one local process, including after Steam disconnects.
NativeServerSave native_server_save;
