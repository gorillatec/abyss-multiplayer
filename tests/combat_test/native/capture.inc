// Included in the combat driver. UE 4.25 has one pending SHOT per viewport.
// Request at most once per engine tick, after merging the tick's event reasons.
// The next render copies the game's backbuffer, including Slate, on the private
// desktop. No screen capture API, keyboard input or foreground window is needed.
bool capture(AActor* pawn, const fs::path& filename) {
    auto* pc = object_field(pawn, L"Controller");
    if (!pc || object_field(pc, L"Pawn") != pawn || !locally_controlled(pc)) return false;

    const auto frames = filename.parent_path();
    const auto encounter = frames.parent_path();
    const auto evidence = profile / L"evidence";
    const auto safe_name = [](const std::wstring& name) {
        return !name.empty() && name.front() != L'.' && name.back() != L'.' &&
               name.find_first_not_of(L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-.") == name.npos;
    };
    if (!filename.is_absolute() || filename.extension() != L".png" || frames.filename() != L"frames" ||
        encounter.parent_path() != evidence || !safe_name(encounter.filename().native()) ||
        !safe_name(filename.filename().native())) return false;
    const auto path = filename.generic_wstring(); // A slash selects an explicit path in FScreenshotRequest.
    if (path.size() >= MAX_PATH || path.find_first_of(L"\"|\r\n") != path.npos) return false;
    for (const auto* dir : std::array<const fs::path*, 4>{&profile, &evidence, &encounter, &frames}) {
        const DWORD attributes = GetFileAttributesW(dir->c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY) ||
            (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
    }
    if (GetFileAttributesW(filename.c_str()) != INVALID_FILE_ATTRIBUTES || GetLastError() != ERROR_FILE_NOT_FOUND)
        return false;

    auto* command = function(L"/Script/Engine.KismetSystemLibrary:ExecuteConsoleCommand", 3, 48, true);
    auto* library = find(L"/Script/Engine.Default__KismetSystemLibrary");
    if (!command || !usable(library) || command->GetOuterPrivate() != library->GetClassPrivate()) return false;
    const auto size = command->GetParmsSize();
    auto* context = scalar(command, L"WorldContextObject", L"ObjectProperty", sizeof(UObject*), size);
    auto* text = scalar(command, L"Command", L"StrProperty", sizeof(FString), size);
    auto* specific = scalar(command, L"SpecificPlayer", L"ObjectProperty", sizeof(UObject*), size);
    if (!context || !text || !specific) return false;

    // Use only this fixed command. Neither the target selector nor any received
    // network string is interpreted as a console command.
    const FString request((L"SHOT SHOWUI -nosuffix filename=\"" + path + L"\"").c_str());
    alignas(16) std::array<std::byte, 48> args{};
    *context->ContainerPtrToValuePtr<UObject*>(args.data()) = pawn;
    *specific->ContainerPtrToValuePtr<UObject*>(args.data()) = pc;
    text->InitializeValue_InContainer(args.data());
    text->CopyCompleteValue(text->ContainerPtrToValuePtr<void>(args.data()), &request);
    library->ProcessEvent(command, args.data());
    text->DestroyValue_InContainer(args.data());
    return true; // Dispatched only. Record success separately after the file arrives.
}

// Nonblocking completion check for the last frame before travel or shutdown.
// The post-run comparison validates the images in the collected evidence.
static bool capture_ready(const fs::path& filename) {
    const auto file = CreateFileW(filename.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                  FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    constexpr unsigned char signature[]{137,80,78,71,13,10,26,10};
    constexpr unsigned char trailer[]{0,0,0,0,73,69,78,68,174,66,96,130};
    unsigned char buffer[sizeof(trailer)]{};
    DWORD read{};
    LARGE_INTEGER offset{};
    offset.QuadPart = -static_cast<LONGLONG>(sizeof(trailer));
    const bool ready = ReadFile(file, buffer, sizeof(signature), &read, nullptr) && read == sizeof(signature) &&
        std::memcmp(buffer, signature, sizeof(signature)) == 0 &&
        SetFilePointerEx(file, offset, nullptr, FILE_END) &&
        ReadFile(file, buffer, sizeof(trailer), &read, nullptr) && read == sizeof(trailer) &&
        std::memcmp(buffer, trailer, sizeof(trailer)) == 0;
    CloseHandle(file);
    return ready;
}
