/// Timed states are local to a stock sequence on an inert enemy. Never invoke the notify or its Blueprint.
class EnemyTimedEffects {
    struct Cue {
        CharacterEffect effect;
        float begin{}, end{};
        RemoteEffectSlot slot{};
        bool entered{};
    };
    std::vector<Cue> cues_; // No allocation for the common case of no timed effects.

    /// Only these story clips reference templates outside Effects/Enemy. Keep the cooked Evnet spelling.
    static bool permitted(std::string_view clip, std::string_view asset) {
        if (stock_enemy_cosmetic_path(asset, "/Game/MadeInAbyss/Effects/Enemy/")) return true;
        constexpr std::string_view root = "/Game/MadeInAbyss/Effects/Sequence/";
        if (!stock_enemy_cosmetic_path(asset, root)) return false;
        asset.remove_prefix(root.size());
        asset = asset.substr(0, asset.find('.'));
        if (asset == "Hellow/2_Help_The_Nut/PS_Bini_Smoke_Black")
            return clip == "1110Benikuchinawa/Animations/Evnet/1_002_10/A_1110_1_002_10_Sprint_C26" ||
                   clip == "1110Benikuchinawa/Animations/Evnet/1_002_10/A_1110_1_002_10_Sprint_C27";
        if (asset == "QTE/1070/PS_QTE_1070_Gravel_01")
            return clip == "1070Gokouge/Animations/Event/QTE/A_1070_QTE_Failure" ||
                   clip == "1070Gokouge/Animations/Event/QTE/A_1070_QTE_Input" ||
                   clip == "1070Gokouge/Animations/Event/QTE/A_1070_QTE_Success";
        if (asset == "QTE/1140/PS_QTE_1140_WaterSplash" || asset == "QTE/1140/PS_QTE_1140_Smoke")
            return clip == "1140Tamaugachi/Animations/Event/QTE/A_1140_QTE_Success";
        return asset == "QTE/1260/PS_QTE_1260_DashSmoke" &&
               clip == "1260Morokutokage/Animations/Event/QTE/A_1260_4_QTE_Start";
    }

    /// End the exact emitter we created, even when two offsets share the same template and socket.
    static void stop(Cue& cue) {
        if (!cue.entered) return;
        if (auto* component = owned_effect_component(cue.slot);
            component && destroy_visual_emitter(component, cue.slot.owner.Get())) {
            cue.slot = {};
        } else {
            stop_remote_effect(cue.slot);
        }
        cue.entered = false;
    }

public:
    void clear() {
        for (auto& cue : cues_) stop(cue);
        cues_.clear();
    }

    /// Intersect each state with the actual montage segment. Late observers can join mid-state.
    void read(UObject* clip, const ActionAnimation& action, float length, std::int32_t map) {
        constexpr std::string_view root = "/Game/MadeInAbyss/Enemies/";
        const auto local = item_name(clip->GetPathName());
        if (local != action.asset || local.compare(0, root.size(), root) != 0) return;
        const auto package = std::string_view(local).substr(root.size(), local.find('.') - root.size());
        const auto rows = animation_rows({clip->GetClassPrivate(), clip}, L"Notifies", L"/Script/Engine.AnimNotifyEvent", 128);
        for (std::int32_t i = 0; i < rows.count && cues_.size() < 2; ++i) {
            const auto row = rows.row(i);
            auto* state = animation_field<UObject*>(row, L"NotifyStateClass", L"ObjectProperty").value_or(nullptr);
            if (!usable(state) || animation_field<UObject*>(row, L"Notify", L"ObjectProperty") != nullptr ||
                animation_field<UObject*>(row, L"LinkedSequence", L"ObjectProperty") != clip) continue;
            const AnimRow data{state->GetClassPrivate(), state};
            const auto type = data.type->GetPathName();
            if (type == L"/Script/MadeInAbyss.MIAANS_TimedParticleEffect") {
                if (!enemy_notify_visible(data, map) ||
                    animation_field<float>(data, L"HideByDistance", L"FloatProperty") != 0.0f) continue;
            } else if (type != L"/Script/Engine.AnimNotifyState_TimedParticleEffect") continue;

            const auto at = action_notify_time(row, 0.0f, length);
            const auto duration = animation_field<float>(row, L"Duration", L"FloatProperty");
            const auto offset = animation_field<float>(row, L"EndTriggerTimeOffset", L"FloatProperty");
            const auto link = animation_field<float>(row, L"LinkValue", L"FloatProperty");
            if (!at || !duration || !offset || !link || !std::isfinite(*duration) || *duration <= 0.0f ||
                !std::isfinite(*offset)) continue;
            Cue cue;
            cue.begin = std::max(*at, action.clip_start);
            cue.end = std::min(*link + *duration + *offset, action_clip_end(action, length));
            if (cue.begin >= cue.end) continue;

            auto* particle = object_field(state, L"PSTemplate");
            const auto socket = animation_field<FName>(data, L"SocketName", L"NameProperty");
            if (!particle || !socket || *socket == FName{}) continue;
            auto& effect = cue.effect;
            effect.instance = action.instance;
            effect.asset = item_name(particle->GetPathName());
            effect.socket = item_name(socket->ToString());
            if (effect.socket.empty() || !permitted(package, effect.asset)) continue;
            effect.location = animation_field<decltype(effect.location)>(data, L"LocationOffset", L"StructProperty").value_or(effect.location);
            effect.rotation = animation_field<decltype(effect.rotation)>(data, L"RotationOffset", L"StructProperty").value_or(effect.rotation);
            if (!valid_remote_effect(effect, true)) continue;
            if (cues_.empty()) cues_.reserve(2);
            cues_.push_back(std::move(cue));
        }
    }

    void show(AActor* actor, float phase, bool wrapped) {
        for (auto& cue : cues_) {
            const bool active = phase >= cue.begin && phase < cue.end;
            if (!active || wrapped) stop(cue);
            if (active && !cue.entered) {
                cue.entered = true; // One attempt per interval, including missing sockets.
                spawn_remote_effect(cue.slot, actor, cue.effect);
            }
        }
    }
};
