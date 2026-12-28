/// Reads one reflected native bool without running a Blueprint override on an unrelated actor.
std::optional<bool> bird_curse_flag(UObject* object, const wchar_t* path) {
    return checked_native_bool(object, path);
}
