/// EventBase.as plays track 36 for the first player inside a Crimson Splitjaw territory.
/// Evaluate the same stock volume on the map owner, including guests without a live combat proxy.
bool splitjaw_encounter(AActor* spawner, const Pose& player, MapId map, const std::vector<RemotePlayer>& peers) {
    if (!usable(spawner)) return false;
    const StockSpawnTerritory territory;
    return territory.contains(spawner, player) || std::ranges::any_of(peers, [&](const RemotePlayer& peer) {
        return peer.map == map && peer.combat_alive && territory.contains(spawner, peer.pose);
    });
}

/// Play the stock encounter theme locally without invoking the scenario's save or raid switches.
class SplitjawMusic {
    static constexpr int Battle = 36;
    int handle_{-1};
    ULONGLONG next_check_{};

    // EventValues[0] is the scenario's own BGM choice, even when it reuses an existing handle.
    static std::optional<int> scenario_track(UObject* game) {
        auto* field = scalar(game, L"EventValues", L"ArrayProperty", sizeof(FScriptArray),
                             game->GetClassPrivate()->GetPropertiesSize());
        auto* inner = field ? static_cast<FArrayProperty*>(field)->GetInner() : nullptr;
        if (!inner || inner->GetElementSize() != sizeof(int) || inner->GetClass().GetFName().ToString() != L"IntProperty")
            return {};
        auto* values = field->ContainerPtrToValuePtr<FScriptArray>(game);
        if (values->Num() < 2 || values->Num() > values->Max() || !values->GetData()) return {};
        return *static_cast<const int*>(values->GetData());
    }

    /// Validate both reflected calls before touching a playing track. The sound plugin applies user settings.
    static int replace(int current, int track, float volume) {
        auto* sound = find(L"/Script/MadeInAbyss.Default__LibSound");
        auto* stop = function(L"/Script/MadeInAbyss.LibSound:StopBgm", 2, 8, true);
        auto* play = function(L"/Script/MadeInAbyss.LibSound:PlayBgm", 4, 16, true);
        if (!usable(sound) || !play || !stop || play->GetOuterPrivate() != sound->GetClassPrivate() ||
            stop->GetOuterPrivate() != sound->GetClassPrivate()) return -1;
        auto* old = scalar(stop, L"Handle", L"IntProperty", 4, stop->GetParmsSize());
        auto* fade = scalar(stop, L"FadeSpeed", L"FloatProperty", 4, stop->GetParmsSize());
        auto* number = scalar(play, L"BgmNo", L"IntProperty", 4, play->GetParmsSize());
        auto* gain = scalar(play, L"Volume", L"FloatProperty", 4, play->GetParmsSize());
        auto* result = scalar(play, L"ReturnValue", L"IntProperty", 4, play->GetParmsSize());
        if (!old || !fade || !number || !gain || !result ||
            !scalar(play, L"FadeSpeed", L"FloatProperty", 4, play->GetParmsSize())) return -1;
        alignas(16) std::array<std::byte, 16> frame{};
        if (current != -1) {
            *old->ContainerPtrToValuePtr<int>(frame.data()) = current;
            *fade->ContainerPtrToValuePtr<float>(frame.data()) = 2.f;
            sound->ProcessEvent(stop, frame.data());
            frame.fill(std::byte{});
        }
        if (track < 0) return -1;
        *number->ContainerPtrToValuePtr<int>(frame.data()) = track;
        *gain->ContainerPtrToValuePtr<float>(frame.data()) = volume;
        *result->ContainerPtrToValuePtr<int>(frame.data()) = -1;
        sound->ProcessEvent(play, frame.data());
        return *result->ContainerPtrToValuePtr<int>(frame.data());
    }

public:
    // Title, travel and death sequences take control of their own soundtrack.
    void reset() { handle_ = -1; next_check_ = 0; }

    void update(UWorld* world, UObject* script, std::uint32_t level, const EnemyView& view,
                bool scripted, ULONGLONG now) {
        if (level != 8 && level != 20) return reset();
        if (now < next_check_) return;
        next_check_ = now + 100;
        const bool wanted = !scripted && std::ranges::any_of(view.enemies, [](const EnemyVisual& row) {
            return row.mesh == StockSplitjawMesh && row.health.current > 0 &&
                   row.presentation && row.presentation->splitjaw_battle;
        });
        if (!wanted && handle_ == -1) return;
        auto* game = object_field(world, L"OwningGameInstance");
        if (!game) return;
        const AnimRow fields{game->GetClassPrivate(), game};
        const auto track = animation_field<int>(fields, L"PlayBgmNo", L"IntProperty");
        const auto current = animation_field<int>(fields, L"PlayBgmHandle", L"IntProperty");
        const auto volume = animation_field<float>(fields, L"PlayBgmVolume", L"FloatProperty");
        const int area = level == 8 ? 15 : 17; // ASEventUtils.GetMapBgm for the two ordinary placements.
        if (!track || !current || !volume || !std::isfinite(*volume) || scenario_track(game) != area) return reset();
        if (handle_ != -1 && (*track != Battle || *current != handle_)) handle_ = -1;
        if (wanted && handle_ == -1 && *track == area) {
            handle_ = replace(*current, Battle, std::clamp(*volume, 0.f, 1.f));
            if (handle_ == -1) next_check_ = now + 1000;
        } else if (!wanted && handle_ != -1) {
            const auto curse = usable(script) ? animation_field<float>({script->GetClassPrivate(), script},
                L"CurseVolume", L"FloatProperty") : std::nullopt;
            const auto gain = curse && std::isfinite(*curse) ? *curse : *volume;
            replace(handle_, scripted ? -1 : area, std::clamp(gain, 0.f, 1.f));
            handle_ = -1;
        }
    }
};
