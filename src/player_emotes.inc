/// The stock item ring has eight destinations. Only the local player owns this menu.
class PlayerEmotes {
    using Color = std::array<float, 4>;
    using Point = std::array<float, 2>;
    static constexpr auto& gestures = PlayerGestures;
    static constexpr float Center = 486.f, Radius = 235.f, Step = .7853981634f;
    static constexpr Color Paper{1, .96f, .82f, 1}, Ink{.045f, .025f, .01f, 1};
    static constexpr auto Slice = "/Game/AbyssMultiplayer/Emotes/T_EmoteSlice.T_EmoteSlice";
    static constexpr auto Focus = "/Game/AbyssMultiplayer/Emotes/T_EmoteFocus.T_EmoteFocus";
    struct Item { UObject *normal{}, *focus{}, *name{}, *number{}; };
    std::array<Item, std::size(gestures)> items_{};
    FWeakObjectPtr shell_, player_, controller_, graph_;
    FWeakObjectPtr view_, hidden_item_;
    EffectIdentity track_;
    std::optional<Point> pointer_;
    ULONGLONG opened_{};
    int current_{-1};
    unsigned keys_{};
    bool owned_{}, was_down_{}, previous_cursor_{};

    // Add-on packages may be mounted without an entry in the game's original asset registry.
    static UObject* load(std::string_view path) {
        const bool texture = path == Slice || path == Focus;
        if (!texture && !is_emote(path)) return nullptr;
        if (auto* resident = texture ? load_typed_asset(path, L"/Script/Engine.Texture2D", L"Texture2D") :
                                       load_typed_asset(path, L"/Script/Engine.AnimSequence", L"AnimSequence"))
            return resident;
        auto* call = function(L"/Script/Engine.KismetSystemLibrary:LoadAsset_Blocking", 2, 96, true);
        auto* lib = find(L"/Script/Engine.Default__KismetSystemLibrary");
        if (!call || !usable(lib) || call->GetOuterPrivate() != lib->GetClassPrivate()) return nullptr;
        auto* input = call->GetPropertyByNameInChain(L"Asset");
        auto* output = scalar(call, L"ReturnValue", L"ObjectProperty", sizeof(UObject*), call->GetParmsSize());
        if (!input || !output || input->GetElementSize() <= 0 ||
            scalar(call, L"Asset", L"SoftObjectProperty", input->GetElementSize(), call->GetParmsSize()) != input ||
            !FProperty::VTableLayoutMap.contains(L"InitializeValueInternal") ||
            !FProperty::VTableLayoutMap.contains(L"ImportText_Internal") ||
            !FProperty::VTableLayoutMap.contains(L"DestroyValueInternal")) return nullptr;
        const auto literal = (texture ? L"Texture2D'" : L"AnimSequence'") + std::wstring(path.begin(), path.end()) + L"'";
        alignas(16) std::array<std::byte, 96> frame{};
        auto* data = input->ContainerPtrToValuePtr<void>(frame.data());
        input->InitializeValue(data);
        const auto* end = input->ImportText(literal.c_str(), data, 0, lib, nullptr);
        if (end == literal.c_str() + literal.size()) lib->ProcessEvent(call, frame.data());
        input->DestroyValue(data);
        auto* resource = *output->ContainerPtrToValuePtr<UObject*>(frame.data());
        return menu_ui::is_a(resource, texture ? L"/Script/Engine.Texture2D" : L"/Script/Engine.AnimSequence")
            ? resource : nullptr;
    }

    static bool still(AActor* player) {
        std::array<float, 3> speed{};
        return usable(player) &&
            native_bool(object_field(player, L"CharacterMovement"), L"/Script/Engine.NavMovementComponent:IsMovingOnGround") &&
            components(player, L"/Script/Engine.Actor:GetVelocity", speed) &&
            speed[0]*speed[0] + speed[1]*speed[1] + speed[2]*speed[2] < 25.f;
    }

    static bool idle(AActor* player) {
        if (!still(player)) return false;
        auto* busy = function(L"/Script/MadeInAbyss.MIAPlayerBase:ASIsBusy", 3, 8);
        if (!busy || !player->IsA(static_cast<UClass*>(busy->GetOuterPrivate()))) return false;
        auto* result = scalar(busy, L"ReturnValue", L"BoolProperty", 1, busy->GetParmsSize());
        alignas(8) std::array<std::byte, 8> frame{}; // Both arguments false selects stock IsBusy.
        if (!result) return false;
        player->ProcessEvent(busy, frame.data());
        return !static_cast<FBoolProperty*>(result)->GetPropertyValueInContainer(frame.data());
    }

    static UObject* idle_graph(AActor* player) {
        auto* pc = object_field(player, L"Controller");
        if (!locally_controlled(pc) || object_field(pc, L"Pawn") != player || !idle(player)) return nullptr;
        auto* graph = animation_object(object_field(player, L"Mesh"), L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance");
        if (!graph) return nullptr;
        auto* current = animation_object(graph, L"/Script/Engine.AnimInstance:GetCurrentActiveMontage");
        if (!current) return checked_native_bool(graph, L"/Script/Engine.AnimInstance:IsAnyMontagePlaying") == false
            ? graph : nullptr;
        // LayeredBlendInfo_Player selects a weapon-specific idle fidget. Let the ordinary slot
        // blend interrupt just that animation, never a swing, hit reaction or another ability.
        const auto path = current->GetPathName();
        return path.starts_with(L"/Game/MadeInAbyss/Characters/Seeker/Montages/") &&
               path.ends_with(L"_Idle_Leisure") ? graph : nullptr;
    }

    /// Use the local camera's primitive exclusion list. The item remains equipped,
    /// queryable and eligible for the ordinary network snapshot throughout the gesture.
    void hide_item(AActor* player) {
        UObject* mesh{};
        auto* pc = object_field(player, L"Controller");
        if (!pc || !capture_held_item(player, &mesh) || !menu_ui::is_a(mesh, L"/Script/Engine.PrimitiveComponent") ||
            mesh->GetWorld() != player->GetWorld()) return;
        FWeakObjectPtr item, view;
        item = mesh;
        view = pc;
        if (item.Get() != mesh || view.Get() != pc) return;
        auto* list = stock_array_view(pc, L"HiddenPrimitiveComponents", L"WeakObjectProperty", sizeof(item), 4096);
        if (!list || list->Num() >= 4096) return;
        auto* entries = static_cast<FWeakObjectPtr*>(list->GetData());
        for (int i = 0; i < list->Num(); ++i) {
            if (entries[i].Get() == mesh) return; // Another system already owns this exclusion.
        }
        const auto index = list->Add(1, sizeof(item), alignof(FWeakObjectPtr));
        std::construct_at(static_cast<FWeakObjectPtr*>(list->GetData()) + index, item);
        view_ = view;
        hidden_item_ = item;
    }

    void restore_item() {
        auto* pc = std::exchange(view_, FWeakObjectPtr{}).Get();
        const auto item = std::exchange(hidden_item_, FWeakObjectPtr{});
        if (!pc) return;
        auto* list = stock_array_view(pc, L"HiddenPrimitiveComponents", L"WeakObjectProperty", sizeof(item), 4096);
        if (!list) return;
        const auto* entries = static_cast<FWeakObjectPtr*>(list->GetData());
        for (int i = 0; i < list->Num(); ++i) {
            if (entries[i].ObjectIndex == item.ObjectIndex && entries[i].ObjectSerialNumber == item.ObjectSerialNumber) {
                list->Remove(i, 1, sizeof(item), alignof(FWeakObjectPtr));
                break;
            }
        }
    }

    /// Never stop a replacement action, including an attack or a damage reaction.
    void stop() {
        restore_item();
        const auto owned = std::exchange(track_, {});
        auto* graph = std::exchange(graph_, FWeakObjectPtr{}).Get();
        if (!owned.address || !usable(graph)) return;
        auto* active = animation_object(graph, L"/Script/Engine.AnimInstance:GetCurrentActiveMontage");
        if (!usable(active) || !owned.matches(active)) return;
        auto* call = function(L"/Script/Engine.AnimInstance:Montage_Stop", 2, 16);
        if (!call) return;
        auto* target = scalar(call, L"Montage", L"ObjectProperty", sizeof(UObject*), call->GetParmsSize());
        auto* fade = scalar(call, L"InBlendOutTime", L"FloatProperty", sizeof(float), call->GetParmsSize());
        if (!target || !fade) return;
        alignas(16) std::array<std::byte, 16> frame{};
        *target->ContainerPtrToValuePtr<UObject*>(frame.data()) = active;
        *fade->ContainerPtrToValuePtr<float>(frame.data()) = .12f;
        graph->ProcessEvent(call, frame.data());
    }

    static bool foreground() {
        DWORD pid{};
        GetWindowThreadProcessId(GetForegroundWindow(), &pid);
        return pid == GetCurrentProcessId();
    }

    static bool down(int key) { return (GetAsyncKeyState(key) & 0x8000) != 0; }
    // Same bit order as the virtual keys below. Only observe these keys while the wheel owns input.
    static constexpr unsigned Cancel = 3, Click = 4, Confirm = 8, Previous = 16 | 64, Next = 32 | 128;
    static constexpr unsigned FirstNumber = 256;
    static unsigned keys() {
        unsigned bits{};
        constexpr int codes[]{VK_ESCAPE, VK_RBUTTON, VK_LBUTTON, VK_RETURN, VK_LEFT, VK_RIGHT, VK_UP, VK_DOWN,
                              '1', '2', '3', '4', '5', '6', '7', '8'};
        for (std::size_t i = 0; i < std::size(codes); ++i) if (down(codes[i])) bits |= 1u << i;
        return bits;
    }

    /// GetMousePosition and GetViewportSize both use viewport pixels, independent of UMG DPI.
    static int direction(UObject* pc, Point point) {
        auto* size = function(L"/Script/Engine.PlayerController:GetViewportSize", 2, 8);
        if (!size) return -1;
        auto* width = scalar(size, L"SizeX", L"IntProperty", sizeof(int), size->GetParmsSize());
        auto* height = scalar(size, L"SizeY", L"IntProperty", sizeof(int), size->GetParmsSize());
        if (!width || !height) return -1;
        alignas(8) std::array<std::byte, 8> frame{};
        pc->ProcessEvent(size, frame.data());
        const auto w = static_cast<float>(*width->ContainerPtrToValuePtr<int>(frame.data()));
        const auto h = static_cast<float>(*height->ContainerPtrToValuePtr<int>(frame.data()));
        if (!(point[0] >= 0 && point[0] < w && point[1] >= 0 && point[1] < h)) return -1;
        const float x = point[0] - w * .5f, y = point[1] - h * .5f;
        // Match the octagonal center painted into each slice.
        const auto angle = std::atan2(x, -y);
        const float center = 131.f * .75f * std::min(w, h) / (2 * Center) /
            std::cos(std::remainder(angle, Step));
        return x*x + y*y <= center*center ? -1 : (static_cast<int>(std::round(angle / Step)) + 8) % 8;
    }

    bool build(UObject* shell) {
        auto* tree = object_field(shell, L"WidgetTree");
        auto* canvas = menu_ui::make_widget(tree, L"/Script/UMG.CanvasPanel");
        auto* scale = menu_ui::scale_to(tree, canvas, 2 * Center, 2 * Center);
        if (!menu_ui::input_flag(shell, L"bIsFocusable", true) || !menu_ui::set_root(shell, scale)) return false;
        auto place = [&](UObject* child, float x, float y, float w, float h) {
            return menu_ui::place(canvas, child, Center + x - w / 2, Center + y - h / 2, w, h);
        };
        auto* normal = load(Slice);
        auto* focus = load(Focus);
        auto* brush = function(L"/Script/UMG.Image:SetBrushFromTexture", 2, 16);
        auto* asset = brush ? scalar(brush, L"Texture", L"ObjectProperty", sizeof(UObject*), brush->GetParmsSize()) : nullptr;
        if (!normal || !focus || !asset) return false;
        // The same lower-center pivot as the cooked art keeps the visual and pointer sectors aligned.
        auto sector = [&](UObject* texture, float angle) -> UObject* {
            auto* wedge = menu_ui::make_widget(tree, L"/Script/UMG.Image");
            if (!wedge || !place(wedge, 0, -192, 288, 384)) return nullptr;
            alignas(16) std::array<std::byte, 16> frame{};
            *asset->ContainerPtrToValuePtr<UObject*>(frame.data()) = texture;
            wedge->ProcessEvent(brush, frame.data());
            if (!menu_ui::set(wedge, L"/Script/UMG.Widget:SetRenderTransformPivot", L"Pivot",
                              L"StructProperty", Point{.5f, 1.f}) ||
                !menu_ui::set(wedge, L"/Script/UMG.Widget:SetRenderTransformAngle", L"Angle",
                              L"FloatProperty", angle)) return nullptr;
            return wedge;
        };
        auto label = [&](const std::wstring& text, int size, float x, float y, Color color) -> UObject* {
            auto* widget = menu_ui::make_widget(tree, L"/Script/UMG.TextBlock");
            if (!menu_ui::set_font(widget, size) || !menu_ui::ink(widget, color) ||
                !menu_ui::set_text(widget, L"/Script/UMG.TextBlock:SetText", L"InText", text) ||
                !menu_ui::set(widget, L"/Script/UMG.TextLayoutWidget:SetJustification", L"InJustification",
                              L"ByteProperty", std::uint8_t{1}) ||
                !place(widget, x, y, 142, 2.f * static_cast<float>(size))) return nullptr;
            return widget;
        };
        for (std::size_t i = 0; i < items_.size(); ++i) {
            const float degrees = static_cast<float>(i) * 45.f;
            auto& item = items_[i];
            item.normal = sector(normal, degrees);
            item.focus = sector(focus, degrees);
            if (!item.normal || !item.focus || !menu_ui::show(item.focus, false)) return false;
        }
        auto* flower = menu_ui::make_widget(tree, L"/Script/UMG.Image");
        if (menu_ui::stock_brush(menu_ui::image_brush(flower),
            "/Game/MadeInAbyss/UI/HUD/Textures/SPR_HUD_Tokosie.SPR_HUD_Tokosie", {}, false))
            place(flower, 0, -29, 61, 35);
        label(L"Emotes", 21, 0, 22, Paper);
        for (std::size_t i = 0; i < items_.size(); ++i) {
            const float angle = static_cast<float>(i) * Step;
            const float x = Radius * std::sin(angle), y = -Radius * std::cos(angle);
            auto& item = items_[i];
            item.number = label(std::to_wstring(i + 1), 16, x, y - 26, {.96f, .75f, .37f, 1});
            item.name = label(gestures[i].label, 22, x, y + 13, Paper);
            if (!item.number || !item.name) return false;
        }
        return true;
    }

public:
    static std::string_view path(std::size_t i) { return i < std::size(gestures) ? gestures[i].asset : std::string_view{}; }
    static bool known(std::string_view path) { return is_emote(path); }

    /// Both local poses and remote presentation resolve only these eight packaged, cosmetic sequences.
    static UObject* clip(std::string_view path) {
        if (!known(path)) return nullptr;
        auto* sequence = load(path);
        const auto length = action_length(sequence);
        if (!length || *length > 12.f || stock_menu_flag(sequence, L"bEnableRootMotion")) return nullptr;
        auto* events = scalar(sequence, L"Notifies", L"ArrayProperty", sizeof(FScriptArray),
                              sequence->GetClassPrivate()->GetPropertiesSize());
        return events && !events->ContainerPtrToValuePtr<FScriptArray>(sequence)->Num() ? sequence : nullptr;
    }

    /// Play on ABP_SeekerAnimGraph's full-body DefaultSlot. Keep the existing player graph and controller.
    bool play(AActor* player, std::size_t index) {
        auto* graph = idle_graph(player);
        if (!graph) return false;
        auto* sequence = clip(path(index));
        if (!sequence || !object_field(sequence, L"Skeleton") ||
            object_field(sequence, L"Skeleton") != object_field(graph, L"CurrentSkeleton")) return false;
        auto* call = function(L"/Script/Engine.AnimInstance:PlaySlotAnimationAsDynamicMontage", 9, 48);
        if (!call) return false;
        const auto bytes = call->GetParmsSize();
        auto* asset = scalar(call, L"Asset", L"ObjectProperty", sizeof(UObject*), bytes);
        auto* slot = scalar(call, L"SlotNodeName", L"NameProperty", sizeof(FName), bytes);
        auto* in = scalar(call, L"BlendInTime", L"FloatProperty", sizeof(float), bytes);
        auto* out = scalar(call, L"BlendOutTime", L"FloatProperty", sizeof(float), bytes);
        auto* rate = scalar(call, L"InPlayRate", L"FloatProperty", sizeof(float), bytes);
        auto* loops = scalar(call, L"LoopCount", L"IntProperty", sizeof(int), bytes);
        auto* trigger = scalar(call, L"BlendOutTriggerTime", L"FloatProperty", sizeof(float), bytes);
        auto* result = scalar(call, L"ReturnValue", L"ObjectProperty", sizeof(UObject*), bytes);
        if (!asset || !slot || !in || !out || !rate || !loops || !trigger || !result) return false;
        alignas(16) std::array<std::byte, 48> frame{};
        *asset->ContainerPtrToValuePtr<UObject*>(frame.data()) = sequence;
        *slot->ContainerPtrToValuePtr<FName>(frame.data()) = FName(L"DefaultSlot", FNAME_Add);
        *in->ContainerPtrToValuePtr<float>(frame.data()) = .16f;
        *out->ContainerPtrToValuePtr<float>(frame.data()) = .19f;
        *rate->ContainerPtrToValuePtr<float>(frame.data()) = 1.f;
        *loops->ContainerPtrToValuePtr<int>(frame.data()) = 1;
        *trigger->ContainerPtrToValuePtr<float>(frame.data()) = -1.f;
        graph->ProcessEvent(call, frame.data());
        auto* track = *result->ContainerPtrToValuePtr<UObject*>(frame.data());
        if (!usable(track)) return false;
        restore_item();
        graph_ = graph;
        track_ = EffectIdentity(track);
        hide_item(player);
        return true;
    }

    bool open() const { return owned_; }

    /// The game's random idle ability can otherwise replace a gesture midway through its slot.
    /// End this activation through GAS, leaving the native idle timer and all other abilities alone.
    bool defer_fidget(UObject* ability, UFunction* event, AActor* player) const {
        if (!track_.address || !event) return false;
        static const FName activate(L"K2_ActivateAbility", FNAME_Add);
        if (event->GetNamePrivate() != activate || event->GetNumParms() || !usable(player) ||
            !menu_ui::is_a(ability, L"/Game/MadeInAbyss/Core/Abilities/GA_Player_Boring.GA_Player_Boring_C") ||
            !stock_menu_flag(ability, L"bIsActive") ||
            animation_object(ability, L"/Script/GameplayAbilities.GameplayAbility:GetAvatarActorFromActorInfo") != player)
            return false;
        auto* active = animation_object(graph_.Get(), L"/Script/Engine.AnimInstance:GetCurrentActiveMontage");
        auto* end = function(L"/Script/GameplayAbilities.GameplayAbility:K2_EndAbility", 0, 0);
        if (!active || !track_.matches(active) || !end) return false;
        ability->ProcessEvent(end, nullptr);
        return true;
    }
    bool needs_tick() const { return owned_ || track_.address || was_down_ || down('B'); }

    void clear(bool restore_input) {
        stop();
        auto* pc = controller_.Get();
        const auto held = std::exchange(owned_, false);
        menu_ui::no_args(shell_.Get(), L"/Script/UMG.Widget:RemoveFromParent");
        if (held && restore_input && locally_controlled(pc)) {
            menu_ui::set_input_mode(pc, nullptr, false);
            menu_ui::set_cursor_visible(pc, previous_cursor_);
        }
        shell_ = controller_ = player_ = FWeakObjectPtr{};
        current_ = -1;
        items_ = {};
    }

    bool show(AActor* player, UObject* pc, ULONGLONG now) {
        if (open() || !idle_graph(player) || object_field(pc, L"Pawn") != player) return false;
        const auto cursor = menu_ui::cursor_visible(pc);
        auto* shell = cursor ? menu_ui::create_shell(pc) : nullptr;
        if (!shell || !build(shell) ||
            !menu_ui::set(shell, L"/Script/UMG.UserWidget:AddToViewport", L"ZOrder", L"IntProperty", 68)) return false;
        if (!menu_ui::set_cursor_visible(pc, true) || !menu_ui::set_input_mode(pc, shell, true)) {
            menu_ui::set_cursor_visible(pc, *cursor);
            menu_ui::no_args(shell, L"/Script/UMG.Widget:RemoveFromParent");
            return false;
        }
        previous_cursor_ = *cursor;
        shell_ = shell;
        player_ = player;
        controller_ = pc;
        pointer_ = menu_ui::pointer_position(pc);
        opened_ = now;
        keys_ = keys();
        owned_ = true;
        return true;
    }

    void select(int next) {
        if (!open() || !shell_.Get() || next == current_ || next < -1 || next >= 8) return;
        auto paint = [&](int i, bool on) {
            if (i < 0) return;
            auto& item = items_[i];
            menu_ui::show(item.normal, !on);
            menu_ui::show(item.focus, on);
            menu_ui::ink(item.name, on ? Ink : Paper);
            menu_ui::ink(item.number, on ? Ink : Color{.96f, .75f, .37f, 1});
        };
        paint(current_, false);
        current_ = next;
        paint(current_, true);
        if (next >= 0) play_menu_sound(2);
    }

    void tick(AActor* player, UObject* pc, bool allowed, ULONGLONG now) {
        const bool held = down('B'), previous = std::exchange(was_down_, held);
        const bool pressed = held && !previous;
        if (track_.address) {
            auto* active = animation_object(graph_.Get(), L"/Script/Engine.AnimInstance:GetCurrentActiveMontage");
            if (!usable(active) || !track_.matches(active) || !allowed || !idle(player)) stop();
        }
        if (!open()) {
            if (pressed && allowed && foreground() && !down(VK_CONTROL) && !down(VK_MENU)) show(player, pc, now);
            return;
        }
        if (!allowed || controller_.Get() != pc || player_.Get() != player ||
            !menu_ui::button_state(shell_.Get(), L"/Script/UMG.UserWidget:IsInViewport") ||
            !foreground() || !idle(player)) {
            clear(usable(pc) && controller_.Get() == pc && !stock_menu_flag(pc, L"bShowedMenu") &&
                  !stock_menu_flag(pc, L"bOpenedSystemMenu") && !stock_menu_flag(pc, L"bIsEventPlay") &&
                  !stock_menu_flag(pc, L"bIsChgMapBusy"));
            return;
        }
        const auto current = keys(), pushed = current & ~std::exchange(keys_, current);
        if (pushed & Cancel) { clear(true); return; }
        auto point = menu_ui::pointer_position(pc);
        if ((pushed & Click) || (point && pointer_ && point != pointer_)) select(point ? direction(pc, *point) : -1);
        pointer_ = point;
        if (pushed & (Previous | Next)) {
            const int delta = pushed & Previous ? -1 : 1;
            select(current_ < 0 ? 0 : (current_ + delta + 8) % 8);
        }
        for (int i = 0; i < 8; ++i) if (pushed & (FirstNumber << i)) select(i);
        if ((pushed & (Click | Confirm)) || pushed >= FirstNumber || pressed || (previous && !held && now - opened_ >= 250)) {
            const int choice = current_;
            clear(true);
            if (choice >= 0 && play(player, static_cast<std::size_t>(choice))) play_menu_sound(0);
        }
    }
};
