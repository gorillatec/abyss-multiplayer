/// One noninteractive stock message per knockdown. The owning viewport holds the widget,
/// while this object retains only a weak reference and the last notices in this map.
class RescueNotice {
    struct Key {
        PeerId peer{}; // Zero denotes the local player.
        std::uint32_t appearance{}, token{};
        bool operator==(const Key&) const = default;
    };
    std::array<Key, MaxPlayers> seen_{};
    std::size_t next_{};
    MapId map_{};
    Key active_{};
    FWeakObjectPtr plate_{};
    ULONGLONG fade_at_{}, remove_at_{}, retry_at_{};

    /// The child plate supplies its own artwork and InOut animation. Its parent dialog
    /// normally manages focus and confirmation, neither of which belongs to this alert.
    static void animate(UObject* plate, const wchar_t* name) {
        auto* call = plate->GetFunctionByNameInChain(name);
        if (!usable(call) || call->GetNumParms() != 1 || call->GetParmsSize() != sizeof(float) ||
            !scalar(call, L"DelayTime", L"FloatProperty", sizeof(float), sizeof(float))) return;
        float delay{};
        plate->ProcessEvent(call, &delay);
    }

    void detach() {
        if (auto* plate = plate_.Get()) menu_ui::no_args(plate, L"/Script/UMG.Widget:RemoveFromParent");
        plate_ = FWeakObjectPtr{};
        active_ = {};
        fade_at_ = remove_at_ = 0;
    }

    /// Keep Steam labels on one line and avoid splitting surrogate pairs in a long name.
    static std::wstring message(PeerId peer, const std::vector<PeerHealth>& names) {
        if (!peer) return L"You're down!  10 seconds to be revived";
        const auto row = std::ranges::find(names, peer, &PeerHealth::peer);
        std::wstring name;
        if (row != names.end() && row->display_name) {
            for (const auto ch : *row->display_name) {
                if (name.size() >= 18) break;
                if (ch >= L' ' && ch != 0x7f && ch != 0x2028 && ch != 0x2029) name += ch;
            }
            if (!name.empty() && name.back() >= 0xd800 && name.back() <= 0xdbff) name.pop_back();
        }
        if (name.empty()) name = L"Teammate";
        return name + L" is down!  [E] Revive nearby";
    }

    bool show(UObject* controller, const std::wstring& text) {
        constexpr auto type = L"/Game/MadeInAbyss/UI/Common/WBP_LineMessage1L.WBP_LineMessage1L_C";
        auto* plate = menu_ui::create_shell(controller, type);
        if (!plate) return false;
        auto* set = plate->GetFunctionByNameInChain(L"SetMessage");
        if (!usable(set) || set->GetOuterPrivate() != plate->GetClassPrivate() || set->GetNumParms() != 1 ||
            !menu_ui::send_text(plate, set, L"InMessage", text.c_str())) return false;
        // Restrict the plate's full-screen canvas to the upper portion of the local viewport.
        if (!menu_ui::set(plate, L"/Script/UMG.UserWidget:SetAnchorsInViewport", L"Anchors", L"StructProperty",
                          std::array<float, 4>{0.f, 0.f, 1.f, .39f}) ||
            !menu_ui::set(plate, L"/Script/UMG.Widget:SetVisibility", L"InVisibility", L"EnumProperty",
                          std::uint8_t{3}) || // HitTestInvisible, including children.
            !menu_ui::set(plate, L"/Script/UMG.UserWidget:AddToViewport", L"ZOrder", L"IntProperty", 5)) return false;
        plate_ = plate;
        if (plate_.Get() != plate) {
            menu_ui::no_args(plate, L"/Script/UMG.Widget:RemoveFromParent");
            return false;
        }
        animate(plate, L"AnimeIn");
        return true;
    }

public:
    void clear() {
        detach();
        map_ = retry_at_ = next_ = 0;
        seen_ = {};
    }

    /// Local distress takes priority. Simultaneous teammates take turns only while still down.
    void update(UObject* controller, MapId map, std::uint32_t local, const std::vector<RemotePlayer>& peers,
                const std::vector<PeerHealth>& names, ULONGLONG now, bool hidden) {
        if (map_ != map) { clear(); map_ = map; }
        if (!map || hidden || !controller) {
            if (active_.token) detach();
            return;
        }
        Key pending{0, 0, local};
        bool current = local && pending == active_;
        if (!local) for (const auto& peer : peers) {
            if (!peer.downed || !peer.combat_alive || !peer.peer || !peer.appearance || peer.map != map) continue;
            const Key key{peer.peer, peer.appearance, peer.downed};
            if (key == active_) current = true;
            else if (!pending.token && std::ranges::find(seen_, key) == seen_.end()) pending = key;
        }
        if (active_.token) {
            auto* plate = plate_.Get();
            if (!current || !usable(plate) || now >= remove_at_) detach();
            else {
                if (fade_at_ && now >= fade_at_) { fade_at_ = 0; animate(plate, L"AnimeOut"); }
                return;
            }
        }
        if (!pending.token || now < retry_at_ || std::ranges::find(seen_, pending) != seen_.end()) return;
        retry_at_ = now + 500;
        if (!show(controller, message(pending.peer, names))) return;
        seen_[next_++ % seen_.size()] = active_ = pending;
        fade_at_ = now + (pending.peer ? 2200 : 3000);
        remove_at_ = fade_at_ + 300;
        retry_at_ = 0;
    }
};
