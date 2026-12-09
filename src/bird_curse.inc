/// Reads one reflected native bool without running a Blueprint override on an unrelated actor.
std::optional<bool> bird_curse_flag(UObject* object, const wchar_t* path) {
    if (!usable(object)) return {};
    auto* call = function(path, 1, 8);
    auto* result = call && object->IsA(static_cast<UClass*>(call->GetOuterPrivate())) ?
        static_cast<FBoolProperty*>(scalar(call, L"ReturnValue", L"BoolProperty", 1, call->GetParmsSize())) : nullptr;
    if (!result) return {};
    alignas(8) std::array<std::byte, 8> frame{};
    object->ProcessEvent(call, frame.data());
    return result->GetPropertyValueInContainer(frame.data());
}
