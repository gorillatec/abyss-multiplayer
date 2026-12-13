/// Replay only the stock cosmetic call on the viewer. Never execute an enemy notify Blueprint.
class SplitjawShake {
    static constexpr auto Stomp = L"/Game/MadeInAbyss/Core/Camera/Shake/BP_CameraShake_Benikuchinawa.BP_CameraShake_Benikuchinawa_C";
    static constexpr auto Default = L"/Game/MadeInAbyss/Core/Camera/Shake/BP_CameraShake.BP_CameraShake_C";
    struct Mark {
        float at, inner, outer, falloff;
        const wchar_t* preset;
    };
    std::vector<Mark> marks_;

    /// Match AN_CameraShake's mesh origin, radii and falloff. Unreal handles distance to the local camera.
    static void play(AActor* actor, const Mark& mark) {
        auto* library = find(L"/Script/Engine.Default__GameplayStatics");
        auto* call = function(L"/Script/Engine.GameplayStatics:PlayWorldCameraShake", 7, 48, true);
        auto* shake = find(mark.preset);
        std::array<float, 3> origin{};
        if (!call || !usable(library) || call->GetOuterPrivate() != library->GetClassPrivate() ||
            !usable(shake) || !shake->IsA<UClass>() ||
            !components(object_field(actor, L"SkeletalMeshComponent"),
                        L"/Script/Engine.SceneComponent:K2_GetComponentLocation", origin)) return;
        alignas(16) std::array<std::byte, 48> frame{};
        const auto put = [&](const wchar_t* name, const wchar_t* kind, const auto& value) {
            auto* field = scalar(call, name, kind, sizeof(value), call->GetParmsSize());
            if (!field) return false;
            std::memcpy(field->ContainerPtrToValuePtr<void>(frame.data()), &value, sizeof(value));
            return true;
        };
        if (put(L"WorldContextObject", L"ObjectProperty", actor) && put(L"Shake", L"ClassProperty", shake) &&
            put(L"Epicenter", L"StructProperty", origin) && put(L"InnerRadius", L"FloatProperty", mark.inner) &&
            put(L"OuterRadius", L"FloatProperty", mark.outer) && put(L"Falloff", L"FloatProperty", mark.falloff) &&
            scalar(call, L"bOrientShakeTowardsEpicenter", L"BoolProperty", 1, call->GetParmsSize()))
            library->ProcessEvent(call, frame.data()); // The retail orientation flag is false.
    }

public:
    void clear() { marks_.clear(); }

    /// The four ordinary clips use at most three markers. Leave all story and QTE clips alone.
    void read(UObject* clip, const ActionAnimation& action, float length) {
        clear();
        const auto name = clip->GetName();
        if (name != L"A_1110_Attack6" && name != L"A_1110_Attack7" &&
            name != L"A_1110_StampAttack" && name != L"A_1110_Roar") return;
        const auto end = action_clip_end(action, length);
        const auto rows = animation_rows({clip->GetClassPrivate(), clip}, L"Notifies", L"/Script/Engine.AnimNotifyEvent", 128);
        for (int i = 0; i < rows.count && marks_.size() < 3; ++i) {
            const auto row = rows.row(i);
            auto* notify = animation_field<UObject*>(row, L"Notify", L"ObjectProperty").value_or(nullptr);
            if (!usable(notify) || notify->GetOuterPrivate() != clip || notify->GetClassPrivate()->GetPathName() !=
                L"/Game/MadeInAbyss/Core/Notifies/Common/AN_CameraShake.AN_CameraShake_C") continue;
            const AnimRow data{notify->GetClassPrivate(), notify};
            auto* type = animation_field<UClass*>(data, L"CameraShake", L"ClassProperty").value_or(nullptr);
            const auto time = action_notify_time(row, action.clip_start, end);
            if (!time || !usable(type)) continue;
            const auto path = type->GetPathName();
            const auto inner = animation_field<float>(data, L"InnerRadius", L"FloatProperty");
            const auto outer = animation_field<float>(data, L"OuterRadius", L"FloatProperty");
            const auto falloff = animation_field<float>(data, L"Falloff", L"FloatProperty");
            if ((path != Stomp && path != Default) || inner != 0.f || falloff != 1.f ||
                outer != (path == Stomp ? 2000.f : 1000.f)) continue;
            marks_.push_back({*time, *inner, *outer, *falloff, path == Stomp ? Stomp : Default});
        }
    }

    /// Consume each marker once even on a backward phase correction. Skip stale cues on late joins.
    void show(AActor* actor, float phase) {
        for (auto& mark : marks_) {
            if (mark.at < 0.f || phase < mark.at) continue;
            const float age = phase - std::exchange(mark.at, -1.f);
            if (age <= 0.18f) play(actor, mark);
        }
    }
};
