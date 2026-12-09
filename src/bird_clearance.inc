enum class BirdSweep { body, talon_sight };

/// Sweeps the bird's movement capsule for flight, or a 1 cm probe between touching combat shapes.
/// True is a clear route, false is a blocking hit, and an unavailable stock query yields no result.
std::optional<bool> bird_flight_clear(AActor* bird, const Pose& start, const Pose& end,
                                      const std::array<AActor*, 3>& targets = {}, BirdSweep sweep = BirdSweep::body,
                                      std::span<AActor* const> bystanders = {}) {
    if (!usable(bird) || !usable(bird->GetWorld()) || !finite(start) || !finite(end)) return {};
    auto* capsule = object_field(bird, L"CapsuleComponent");
    if (!capsule || capsule != object_field(bird, L"RootComponent") || capsule->GetOuterPrivate() != bird) return {};

    auto* scaled = function(L"/Script/Engine.CapsuleComponent:GetScaledCapsuleSize", 2, 8);
    if (!scaled || !capsule->IsA(static_cast<UClass*>(scaled->GetOuterPrivate()))) return {};
    auto* radius_out = scalar(scaled, L"OutRadius", L"FloatProperty", sizeof(float), scaled->GetParmsSize());
    auto* height_out = scalar(scaled, L"OutHalfHeight", L"FloatProperty", sizeof(float), scaled->GetParmsSize());
    if (!radius_out || !height_out) return {};
    alignas(8) std::array<std::byte, 8> dimensions{};
    capsule->ProcessEvent(scaled, dimensions.data());
    const float radius = *radius_out->ContainerPtrToValuePtr<float>(dimensions.data());
    const float height = *height_out->ContainerPtrToValuePtr<float>(dimensions.data());
    if (!std::isfinite(height) || !(radius > 0 && height >= radius)) return {};

    auto* get_profile = function(L"/Script/Engine.PrimitiveComponent:GetCollisionProfileName", 1, 16);
    auto* name = get_profile ? scalar(get_profile, L"ReturnValue", L"NameProperty", sizeof(FName), get_profile->GetParmsSize()) : nullptr;
    if (!name || !capsule->IsA(static_cast<UClass*>(get_profile->GetOuterPrivate()))) return {};
    alignas(16) std::array<std::byte, 16> profile_frame{};
    capsule->ProcessEvent(get_profile, profile_frame.data());
    const auto profile = *name->ContainerPtrToValuePtr<FName>(profile_frame.data());
    static const FName custom(L"Custom", FNAME_Find);
    const auto trace_complex = enemy_flag(capsule, L"bTraceComplexOnMove");
    if (!trace_complex || profile == FName{} || profile == custom) return {}; // A custom response set cannot be reproduced by name.

    auto* library = find(L"/Script/Engine.Default__KismetSystemLibrary");
    auto* query = function(L"/Script/Engine.KismetSystemLibrary:CapsuleTraceSingleByProfile", 15, 512, true);
    if (!usable(library) || !query || query->GetOuterPrivate() != library->GetClassPrivate()) return {};
    const auto size = query->GetParmsSize();
    using Point = std::array<float, 3>; // Retail UE4.25 FVector.
    auto* context = scalar(query, L"WorldContextObject", L"ObjectProperty", sizeof(UObject*), size);
    auto* from = scalar(query, L"Start", L"StructProperty", sizeof(Point), size);
    auto* to = scalar(query, L"End", L"StructProperty", sizeof(Point), size);
    auto* radius_arg = scalar(query, L"Radius", L"FloatProperty", sizeof(float), size);
    auto* height_arg = scalar(query, L"HalfHeight", L"FloatProperty", sizeof(float), size);
    auto* filter = scalar(query, L"ProfileName", L"NameProperty", sizeof(FName), size);
    auto* complex_arg = scalar(query, L"bTraceComplex", L"BoolProperty", 1, size);
    auto* ignore_self = scalar(query, L"bIgnoreSelf", L"BoolProperty", 1, size);
    auto* ignored = scalar(query, L"ActorsToIgnore", L"ArrayProperty", sizeof(FScriptArray), size);
    auto* inner = ignored ? static_cast<FArrayProperty*>(ignored)->GetInner() : nullptr;
    auto* blocking = scalar(query, L"ReturnValue", L"BoolProperty", 1, size);
    auto* hit_type = static_cast<UScriptStruct*>(find(L"/Script/Engine.HitResult"));
    auto* hit = usable(hit_type) ? scalar(query, L"OutHit", L"StructProperty", hit_type->GetStructureSize(), size) : nullptr;
    if (!context || !from || !to || !radius_arg || !height_arg || !filter || !complex_arg || !ignore_self || !blocking ||
        !hit || static_cast<FStructProperty*>(hit)->GetStruct().Get() != hit_type || !inner ||
        inner->GetArrayDim() != 1 || inner->GetElementSize() != sizeof(AActor*) ||
        inner->GetClass().GetFName().ToString() != L"ObjectProperty") return {};

    alignas(16) std::array<std::byte, 512> frame{}; // Debug drawing is disabled.
    *context->ContainerPtrToValuePtr<UObject*>(frame.data()) = bird;
    *from->ContainerPtrToValuePtr<Point>(frame.data()) = {start.x, start.y, start.z};
    *to->ContainerPtrToValuePtr<Point>(frame.data()) = {end.x, end.y, end.z};
    *radius_arg->ContainerPtrToValuePtr<float>(frame.data()) = sweep == BirdSweep::body ? radius : 1.0f;
    *height_arg->ContainerPtrToValuePtr<float>(frame.data()) = sweep == BirdSweep::body ? height : 1.0f;
    *filter->ContainerPtrToValuePtr<FName>(frame.data()) = profile;
    static_cast<FBoolProperty*>(complex_arg)->SetPropertyValueInContainer(frame.data(), *trace_complex);
    static_cast<FBoolProperty*>(ignore_self)->SetPropertyValueInContainer(frame.data(), true);

    // Lend the call a reusable native TArray allocation. Its entries have no lifetime beyond ProcessEvent.
    static thread_local FScriptArray scratch;
    auto* list = ::new (ignored->ContainerPtrToValuePtr<void*>(frame.data()))
        FScriptArray(std::move(scratch), sizeof(AActor*), alignof(AActor*));
    const auto recycle = [](FScriptArray* used) {
        used->Empty(used->Max(), sizeof(AActor*), alignof(AActor*));
        scratch.MoveAssign(*used, sizeof(AActor*), alignof(AActor*));
        std::destroy_at(used);
    };
    const std::unique_ptr<FScriptArray, decltype(recycle)> cleanup{list, recycle};
    const auto ignore = [&](AActor* target) {
        if (!usable(target) || target == bird || target->GetWorld() != bird->GetWorld()) return;
        const int index = list->Add(1, sizeof(AActor*), alignof(AActor*));
        static_cast<AActor**>(list->GetData())[index] = target;
    };
    for (auto* target : targets) ignore(target);
    for (auto* actor : bystanders) ignore(actor);
    library->ProcessEvent(query, frame.data());
    return !static_cast<FBoolProperty*>(blocking)->GetPropertyValueInContainer(frame.data());
}
