/// Local defaults for one new Deep character. The stock creator owns all edits and confirmation.
class CharacterCreation {
public:
    /// A missing name still requests randomized defaults, keeping the localized name as fallback.
    void prepare(std::wstring name) { suggestion_ = std::move(name); }

    /// Discard a pending edit when its screen closes or the world changes.
    void close(UObject* widget) {
        if (layout_.Get() == widget) *this = {};
    }

    /// Construct runs before the event widget calls SetMakingInfo and builds the stock cursors.
    void open(UObject* widget, UObject* game) {
        layout_ = widget;
        edit_.reset();
        if (!suggestion_) return;
        auto name = std::move(*suggestion_);
        suggestion_.reset();
        randomize(widget, game);
        if (!name.empty()) suggest_name(widget, std::move(name));
    }

    /// OnUserMovedFocus normally refocuses the editor inside Slate's focus-loss callback.
    /// Hold just the text until Slate unwinds. Enter, Escape and gamepad commits stay native.
    bool defer_click(UObject* widget, UFunction* call, void* frame) {
        if (!widget || !frame || widget != layout_.Get() || call->GetNumParms() != 2) return false;
        auto* reason = scalar(call, L"CommitMethod", L"ByteProperty", 1, call->GetParmsSize());
        auto* text = text_parameter(call, L"Text");
        if (!reason || !text) return false;
        if (*reason->ContainerPtrToValuePtr<std::uint8_t>(frame) != 2) {
            edit_.reset();
            return false;
        }
        edit_ = text->ContainerPtrToValuePtr<FText>(frame)->ToString();
        return true;
    }

    /// Finish only the field edit through the game's own validation on the next game tick.
    void flush_edit() {
        if (!edit_) return;
        auto edit = std::exchange(edit_, std::nullopt);
        auto* widget = layout_.Get();
        if (!menu_ui::button_state(widget, L"/Script/UMG.UserWidget:IsInViewport")) return;
        auto* call = widget->GetFunctionByNameInChain(L"FinishedNameEditable");
        if (!usable(call) || call->GetNumParms() != 2 || call->GetParmsSize() > 32) return;
        auto* text = text_parameter(call, L"Text");
        auto* reason = scalar(call, L"CommitMethod", L"ByteProperty", 1, call->GetParmsSize());
        if (!text || !reason) return;
        alignas(16) std::array<std::byte, 32> frame{};
        text->InitializeValue_InContainer(frame.data());
        *reason->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = 1; // ETextCommit::OnEnter
        if (menu_ui::write_text(text, frame.data(), edit->c_str())) widget->ProcessEvent(call, frame.data());
        text->DestroyValue_InContainer(frame.data());
    }

private:
    static constexpr auto Library = L"/Script/MadeInAbyss.Default__MIAStatusFunctionLibrary";

    /// Use the same name rules as FinishedNameEditable. Never cut a UTF-16 pair at the retail limit.
    static void suggest_name(UObject* widget, std::wstring name) {
        if (name.size() > 8) name.resize(8);
        if (name.back() >= 0xd800 && name.back() <= 0xdbff) name.pop_back();
        auto* lib = find(Library);
        auto* call = function(L"/Script/MadeInAbyss.MIAStatusFunctionLibrary:AdjustmentName", 3, 40, true);
        if (name.empty() || !usable(lib) || !call || call->GetOuterPrivate() != lib->GetClassPrivate()) return;
        const auto bytes = call->GetParmsSize();
        auto* input = scalar(call, L"inString", L"StrProperty", sizeof(FString), bytes);
        auto* output = scalar(call, L"OutString", L"StrProperty", sizeof(FString), bytes);
        auto* ok = static_cast<FBoolProperty*>(scalar(call, L"bCanSet", L"BoolProperty", 1, bytes));
        auto* label = scalar(widget, L"UserName", L"TextProperty", FText::StaticSize(),
                             widget->GetClassPrivate()->GetPropertiesSize());
        if (!input || !output || !ok || !label) return;
        alignas(16) std::array<std::byte, 40> frame{};
        const FString proposed{name.c_str()};
        input->InitializeValue_InContainer(frame.data());
        output->InitializeValue_InContainer(frame.data());
        input->CopyCompleteValue(input->ContainerPtrToValuePtr<void>(frame.data()), &proposed);
        lib->ProcessEvent(call, frame.data());
        const auto& value = *output->ContainerPtrToValuePtr<FString>(frame.data());
        if (ok->GetPropertyValueInContainer(frame.data()) && value.Len() > 0)
            menu_ui::write_text(label, widget, *value);
        output->DestroyValue_InContainer(frame.data());
        input->DestroyValue_InContainer(frame.data());
    }

    /// InitializeInfo reads this new, unsaved PlayerAttribute before drawing the preview and checkmarks.
    static void randomize(UObject* widget, UObject* game) {
        constexpr auto type = L"/Script/MadeInAbyss.MIACharacterAppearance";
        const auto player = menu_ui::struct_storage(game, game, game->GetClassPrivate()->GetPropertiesSize(),
                                                    L"PlayerAttribute", L"/Script/MadeInAbyss.MIACharacterAttribute");
        if (!player.type) return;
        const auto look = menu_ui::struct_storage(player.type, player.data, player.type->GetStructureSize(),
                                                  L"Appearance", type);
        auto* lib = find(Library);
        auto* set = function(L"/Script/MadeInAbyss.MIAStatusFunctionLibrary:SetAppearanceValue", 3, 40, true);
        if (!look.type || !usable(lib) || !set || set->GetOuterPrivate() != lib->GetClassPrivate()) return;
        alignas(16) std::array<std::byte, 40> frame{};
        const auto bytes = set->GetParmsSize();
        const auto work = menu_ui::struct_storage(set, frame.data(), bytes, L"Appearance", type);
        auto* item = scalar(set, L"Item", L"EnumProperty", 1, bytes);
        auto* value = scalar(set, L"Value", L"IntProperty", sizeof(int), bytes);
        auto* voice = scalar(widget, L"VoiceIndex", L"IntProperty", sizeof(int), widget->GetClassPrivate()->GetPropertiesSize());
        if (!work.type || !item || !value || !voice) return;
        std::minstd_rand random{std::random_device{}()};
        const auto pick = [&](int lo, int hi) { return std::uniform_int_distribution<int>(lo, hi)(random); };
        work.field->CopyCompleteValue(work.data, look.data);
        // EMakingItem order from the SDK. The retail FaceIcons and HairIcons use consecutive IDs from 1.
        const auto choices = std::array{0, pick(0, 1), pick(1, 32), 0, pick(1, 6), pick(1, 24),
                                        pick(1, 10), pick(1, 6), pick(0, 1), pick(1, 8), pick(1, 8)};
        for (auto kind : std::array<std::uint8_t, 8>{2, 4, 5, 6, 7, 8, 9, 10}) {
            *item->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = kind;
            *value->ContainerPtrToValuePtr<int>(frame.data()) = choices[kind];
            lib->ProcessEvent(set, frame.data());
        }
        look.field->CopyCompleteValue(look.data, work.data);
        *voice->ContainerPtrToValuePtr<int>(widget) = choices[1];
    }

    FWeakObjectPtr layout_; ///< Only this live multiplayer screen can defer a name commit.
    std::optional<std::wstring> suggestion_; ///< Consumed once, never on subsequent visits to the editor.
    std::optional<std::wstring> edit_; ///< A click-away commit waiting for Slate to finish changing focus.
};
