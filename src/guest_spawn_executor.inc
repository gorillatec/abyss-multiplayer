#pragma comment(lib, "bcrypt.lib")

/// A suppressed stock creation can identify its exact authored placement only.
struct NativeGuestSpawnNotice {
    std::uint32_t level{};
    std::uint64_t spawner{};
};

namespace guest_spawn_native {

using Execute = bool (*)(AActor*, bool); // Win64 this pointer, restore flag, and bool result.
constexpr std::size_t ExecutorRva = 0xD8C3C0;
// MIABTD_PlayerIsInsideTerritory's condition and observer share this
// evaluator in 10136809. Both consume its result before any inversion.
constexpr std::size_t TerritoryRva = 0xC75E60;
constexpr std::size_t ExecutorBytes = 0x4EC; // One complete retail routine, through its final ret.
constexpr std::size_t ImageBytes = 0x4DD1000;
constexpr std::size_t FileBytes = 0x4AAEB18;
constexpr std::size_t SpawnerBytes = 0x310;
constexpr std::size_t ReadyOffset = 0x309;
constexpr std::size_t ActorPlayOffset = 0x5C; // UE4.25 AActor::ActorHasBegunPlay bitfield.
constexpr std::uint8_t ActorPlayMask = 0x60;
constexpr std::uint8_t ActorPlayStarted = 0x40; // Retail AActor::BeginPlay leaves this value.
constexpr std::int32_t QueueLimit = 256;
constexpr std::array<UCHAR, 32> ImageSha{
    0x52, 0x77, 0xed, 0xfd, 0xea, 0xf5, 0x79, 0xc1, 0x43, 0x55, 0x07, 0x4f, 0x6d, 0x5e, 0x2e, 0x54,
    0xca, 0x14, 0x81, 0x0d, 0xf1, 0xca, 0x32, 0x89, 0x9a, 0x7d, 0x7f, 0x3b, 0x4f, 0x7f, 0x1a, 0x80
};

thread_local AActor* running_spawner{}; // Only this explicit stock call may pass the host spawn condition.
thread_local bool allow_one_spawn{}; // Consumed before entering the trampoline to reject nested automatic calls.

/// Ensures an address still belongs to the loaded executable's readable code.
bool is_image_code(HMODULE image, const void* code, std::size_t bytes) {
    MEMORY_BASIC_INFORMATION page{};
    if (VirtualQuery(code, &page, sizeof(page)) != sizeof(page) || page.AllocationBase != image ||
        page.State != MEM_COMMIT || page.Type != MEM_IMAGE || (page.Protect & PAGE_GUARD) ||
        (page.Protect & 0xff) != PAGE_EXECUTE_READ) return false;
    const auto offset = reinterpret_cast<std::uintptr_t>(code) - reinterpret_cast<std::uintptr_t>(page.BaseAddress);
    return offset < page.RegionSize && bytes <= page.RegionSize - offset;
}

/// Owns the digest handles and keeps the hash object's backing storage alive.
struct ImageHash {
    BCRYPT_ALG_HANDLE algorithm{};
    BCRYPT_HASH_HANDLE hash{};
    std::vector<UCHAR> object;

    ~ImageHash() {
        if (hash) BCryptDestroyHash(hash);
        if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
    }

    /// Creates the SHA-256 provider and hash state used for executable verification.
    bool start() {
        if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) return false;
        DWORD size{}, read{};
        if (BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&size),
                              sizeof(size), &read, 0) < 0 || read != sizeof(size) || !size || size > 65536) return false;
        object.resize(size);
        return BCryptCreateHash(algorithm, &hash, object.data(), size, nullptr, 0, 0) >= 0;
    }
};

/// Keeps the file pinned to its opened identity throughout verification.
struct ImageFile {
    HANDLE handle{INVALID_HANDLE_VALUE};
    ~ImageFile() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
};

/// Confirms a supported binary even if it was launched from a copied game directory.
bool hash_image(HANDLE file) {
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart != static_cast<LONGLONG>(FileBytes)) return false;
    ImageHash digest;
    if (!digest.start()) return false;
    std::array<UCHAR, 65536> chunk{};
    std::size_t remaining = FileBytes;
    while (remaining) {
        const auto want = static_cast<DWORD>(std::min(remaining, chunk.size()));
        DWORD count{};
        if (!ReadFile(file, chunk.data(), want, &count, nullptr) || count != want ||
            BCryptHashData(digest.hash, chunk.data(), count, 0) < 0) return false;
        remaining -= count;
    }
    std::array<UCHAR, ImageSha.size()> result{};
    return BCryptFinishHash(digest.hash, result.data(), static_cast<ULONG>(result.size()), 0) >= 0 && result == ImageSha;
}

/// Binds the native entry to the verified file and unmodified loaded code.
struct Executor {
    HMODULE image{};
    const std::byte* entry{};
    std::array<std::byte, ExecutorBytes> original{};

    /// Confirms the loaded executor bytes still match the verified retail image.
    bool unchanged() const {
        return entry && is_image_code(image, entry, original.size()) &&
               std::memcmp(entry, original.data(), original.size()) == 0;
    }
};

/// Verifies the PE layout independently of ASLR and reads the exact executor bytes from disk.
Executor verify_executor(Executor& territory) {
    Executor result{};
    const auto image = GetModuleHandleW(nullptr);
    MEMORY_BASIC_INFORMATION headers{};
    if (!image || VirtualQuery(image, &headers, sizeof(headers)) != sizeof(headers) ||
        headers.Type != MEM_IMAGE || headers.State != MEM_COMMIT || headers.AllocationBase != image ||
        (headers.Protect & PAGE_GUARD) || headers.RegionSize < sizeof(IMAGE_DOS_HEADER) ||
        ((headers.Protect & 0xff) != PAGE_READONLY && (headers.Protect & 0xff) != PAGE_READWRITE)) return {};
    const auto* base = reinterpret_cast<const std::byte*>(image);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < sizeof(IMAGE_DOS_HEADER) ||
        headers.RegionSize < sizeof(IMAGE_NT_HEADERS64) ||
        static_cast<std::size_t>(dos->e_lfanew) > headers.RegionSize - sizeof(IMAGE_NT_HEADERS64)) return {};
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        nt->FileHeader.SizeOfOptionalHeader != sizeof(IMAGE_OPTIONAL_HEADER64) ||
        nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
        nt->OptionalHeader.SizeOfImage != ImageBytes || !nt->FileHeader.NumberOfSections ||
        nt->FileHeader.NumberOfSections > 16) return {};
    const auto* section = IMAGE_FIRST_SECTION(nt);
    const auto section_offset = reinterpret_cast<const std::byte*>(section) - base;
    if (static_cast<std::size_t>(section_offset) + sizeof(*section) * nt->FileHeader.NumberOfSections >
        headers.RegionSize) return {};
    std::size_t file_offset{}, territory_offset{};
    for (unsigned index = 0; index < nt->FileHeader.NumberOfSections; ++index, ++section) {
        if (std::memcmp(section->Name, ".text\0\0\0", IMAGE_SIZEOF_SHORT_NAME) != 0 ||
            !(section->Characteristics & IMAGE_SCN_MEM_EXECUTE) ||
            ExecutorRva < section->VirtualAddress || TerritoryRva < section->VirtualAddress) continue;
        const auto relative = ExecutorRva - section->VirtualAddress;
        if (relative + ExecutorBytes <= section->Misc.VirtualSize && relative + ExecutorBytes <= section->SizeOfRawData) {
            file_offset = section->PointerToRawData + relative;
        }
        const auto decision = TerritoryRva - section->VirtualAddress;
        if (decision + ExecutorBytes <= std::min(section->Misc.VirtualSize, section->SizeOfRawData))
            territory_offset = section->PointerToRawData + decision;
        break;
    }
    if (!file_offset || file_offset + ExecutorBytes > FileBytes) return {};
    std::array<wchar_t, 32768> filename{};
    const auto length = GetModuleFileNameW(image, filename.data(), static_cast<DWORD>(filename.size()));
    if (!length || length >= filename.size()) return {};
    ImageFile file{CreateFileW(filename.data(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                               FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr)};
    if (file.handle == INVALID_HANDLE_VALUE || !hash_image(file.handle)) return {};
    LARGE_INTEGER position{};
    position.QuadPart = static_cast<LONGLONG>(file_offset);
    DWORD count{};
    if (!SetFilePointerEx(file.handle, position, nullptr, FILE_BEGIN) ||
        !ReadFile(file.handle, result.original.data(), static_cast<DWORD>(result.original.size()), &count, nullptr) ||
        count != result.original.size()) return {};
    // Read both known call sites from the same verified handle. A first
    // visit to a distant encounter should never rehash the game on a tick.
    position.QuadPart = static_cast<LONGLONG>(territory_offset);
    if (territory_offset && territory_offset + ExecutorBytes <= FileBytes &&
        SetFilePointerEx(file.handle, position, nullptr, FILE_BEGIN) &&
        ReadFile(file.handle, territory.original.data(), static_cast<DWORD>(territory.original.size()), &count, nullptr) &&
        count == territory.original.size()) {
        territory.image = image;
        territory.entry = base + TerritoryRva;
    }
    result.image = image;
    result.entry = base + ExecutorRva;
    return result.unchanged() ? result : Executor{};
}

const Executor& verified_executor(bool territory = false) {
    /// Run the Win32-only verification once, even if the local provider is unavailable.
    static Executor condition{};
    static const Executor executor = [] {
        try { return verify_executor(condition); } catch (...) { return Executor{}; }
    }();
    return territory && executor.entry ? condition : executor;
}

/// Exact complete position-independent instructions before this retail routine's first RIP-relative load.
constexpr std::array<std::uint8_t, 18> EntryPrefix{
    0x40, 0x55, 0x53, 0x57, 0x41, 0x55, 0x48, 0x8D, 0x6C, 0x24, 0xC8,
    0x48, 0x81, 0xEC, 0x38, 0x01, 0x00, 0x00
};
constexpr std::size_t AbsoluteJumpBytes = 14;
constexpr std::array<std::uint8_t,15> TerritoryPrefix{
    0x48,0x89,0x74,0x24,0x20,0x41,0x54,0x41,0x56,0x41,0x57,0x48,0x83,0xEC,0x60
};
using TerritoryTest = bool (*)(UObject*, UObject*, std::uint8_t*);
std::atomic<TerritoryTest> territory_original{};
std::atomic<bool (*)(UObject*, UObject*)> has_visitor{};
constexpr unsigned HostRole = 1;
constexpr unsigned GuestRole = 2;
std::atomic<std::uint64_t> gate_policy{}; // Thread id and role in one network-pump publication.
std::atomic<Execute> gate_original{}; // Trampoline lifetime extends until process exit.
std::atomic<bool> gate_installed{};
std::mutex gate_install_mutex; // Coordinates original-byte and owned-patch checks with installation.
std::atomic<std::uint64_t> notice_generation{}; // Invalidates game-thread notices on role changes.

/// A suppressed queue stays in stock memory. Latch it for the current territory visit.
struct NoticeSlot {
    NativeGuestSpawnNotice notice{};
    FWeakObjectPtr source{}; // The exact authored placement until local territory confirms the encounter.
    ULONGLONG next_probe{};
    ULONGLONG next_territory{};
    bool needs_ready{};
    bool latched{};
};

thread_local std::array<NoticeSlot, 128> notices{};
thread_local std::size_t notice_count{};
thread_local std::size_t notice_cursor{};
thread_local ULONGLONG next_notice_scan{};
thread_local UWorld* notice_world{};
thread_local std::uint64_t observed_notice_generation{};

void clear_notices() {
    notice_count = 0;
    notice_cursor = 0;
    next_notice_scan = 0;
    notice_world = nullptr;
}

void refresh_notice_generation() {
    const auto generation = notice_generation.load();
    if (generation == observed_notice_generation) return;
    clear_notices();
    observed_notice_generation = generation;
}

/// Applies the spawn gate only to the verified stock executor call.
bool intercept_spawn(AActor* spawner, bool restore) noexcept;
bool natural_spawn_ready(AActor* spawner);

bool occupied_territory(UObject* node, UObject* behavior, std::uint8_t* memory) noexcept {
    const auto original = territory_original.load();
    if (!original) return false;
    const bool inside = original(node, behavior, memory);
    if (inside || !memory || *memory ||
        gate_policy.load() != ((static_cast<std::uint64_t>(GetCurrentThreadId()) << 2) | HostRole)) return inside;
    try {
        if (const auto eligible = has_visitor.load(); eligible && eligible(node, behavior)) {
            *memory = 1; // The observer compares this byte to its last search.
            return true;
        }
    } catch (...) { /* Keep the stock result during actor or world teardown. */ }
    return inside;
}

/// An indirect RIP-relative jump preserves the original argument and scratch registers.
void absolute_jump(std::uint8_t* destination, std::uintptr_t address) {
    static_assert(sizeof(address) == 8);
    constexpr std::array<std::uint8_t, 6> opcode{0xFF, 0x25, 0, 0, 0, 0};
    std::memcpy(destination, opcode.data(), opcode.size());
    std::memcpy(destination + opcode.size(), &address, sizeof(address));
}

/// Matches only this mod's installed patch, plus the complete original body after it.
bool owned_gate(const Executor& executor) {
    if (!gate_original.load() || !executor.entry ||
        !is_image_code(executor.image, executor.entry, executor.original.size())) return false;
    std::array<std::uint8_t, EntryPrefix.size()> patch{};
    patch.fill(0x90);
    absolute_jump(patch.data(), reinterpret_cast<std::uintptr_t>(&intercept_spawn));
    return std::memcmp(executor.entry, patch.data(), patch.size()) == 0 &&
           std::memcmp(executor.entry + patch.size(), executor.original.data() + patch.size(),
                       executor.original.size() - patch.size()) == 0;
}

/// Both prologues fit this allocation. Publish the exact Win64 unwind record for each.
struct Trampoline {
    std::array<std::uint8_t, EntryPrefix.size() + AbsoluteJumpBytes> code{};
    std::array<std::uint8_t, 16> unwind{
        0x01, 0x12, 0x06, 0x00, 0x12, 0x01, 0x27, 0x00,
        0x06, 0xD0, 0x04, 0x70, 0x03, 0x30, 0x02, 0x50
    };
    RUNTIME_FUNCTION function{};
};

/// Publishes executable trampoline memory only after it can also be unwound by Win64.
Trampoline* create_trampoline(const Executor& executor, bool territory) {
    auto* page = VirtualAlloc(nullptr, sizeof(Trampoline), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!page) return nullptr;
    const auto base = reinterpret_cast<std::uintptr_t>(page);
    auto* thunk = ::new (page) Trampoline{};
    const auto count = territory ? TerritoryPrefix.size() : EntryPrefix.size();
    if (territory) thunk->unwind = {0x01,0x0F,0x06,0x00,0x0F,0x64,0x13,0x00,
                                    0x0F,0xB2,0x0B,0xF0,0x09,0xE0,0x07,0xC0};
    std::memcpy(thunk->code.data(), executor.original.data(), count);
    auto* tail = thunk->code.data() + count;
    const auto resume = reinterpret_cast<std::uintptr_t>(executor.entry + count);
    /// Both continuations discard RAX. A register jump avoids a false
    /// x64 unwind epilog at this point, where the copied prologue still owns the stack.
    tail[0] = 0x48;
    tail[1] = 0xB8;
    std::memcpy(tail + 2, &resume, sizeof(resume));
    tail[10] = 0xFF;
    tail[11] = 0xE0;
    tail[12] = tail[13] = 0x90;
    thunk->function.BeginAddress = 0;
    thunk->function.EndAddress = static_cast<DWORD>(count + AbsoluteJumpBytes);
    thunk->function.UnwindData = static_cast<DWORD>(offsetof(Trampoline, unwind));
    DWORD old{};
    if (!VirtualProtect(thunk, sizeof(*thunk), PAGE_EXECUTE_READ, &old) ||
        !FlushInstructionCache(GetCurrentProcess(), thunk, thunk->code.size()) ||
        !RtlAddFunctionTable(&thunk->function, 1, base)) {
        VirtualFree(thunk, 0, MEM_RELEASE);
        return nullptr;
    }
    return thunk;
}

/// Installs once from the verified game thread, when it cannot be inside the native spawn body.
bool install_gate(bool territory = false) {
    const auto& executor = verified_executor(territory);
    constexpr std::array<std::uint8_t, 3> ReloadRax{0x48, 0x8B, 0x05};
    constexpr std::array<std::uint8_t, 4> ClearCondition{0x41,0xC6,0x00,0x00};
    if (!executor.unchanged()) return false;
    const auto count = territory ? TerritoryPrefix.size() : EntryPrefix.size();
    if (territory) {
        if (std::memcmp(executor.original.data(), TerritoryPrefix.data(), count) ||
            std::memcmp(executor.original.data() + count, ClearCondition.data(), ClearCondition.size())) return false;
    } else if (std::memcmp(executor.original.data(), EntryPrefix.data(), count) ||
               std::memcmp(executor.original.data() + count, ReloadRax.data(), ReloadRax.size())) return false;
    auto* thunk = create_trampoline(executor, territory);
    if (!thunk) return false;
    auto* entry = const_cast<std::byte*>(executor.entry);
    DWORD old{};
    if (!VirtualProtect(entry, count, PAGE_READWRITE, &old)) {
        RtlDeleteFunctionTable(&thunk->function);
        VirtualFree(thunk, 0, MEM_RELEASE);
        return false;
    }
    if (old != PAGE_EXECUTE_READ) {
        DWORD ignored{};
        VirtualProtect(entry, count, old, &ignored);
        RtlDeleteFunctionTable(&thunk->function);
        VirtualFree(thunk, 0, MEM_RELEASE);
        return false;
    }
    std::array<std::uint8_t, EntryPrefix.size()> patch{};
    patch.fill(0x90);
    absolute_jump(patch.data(), territory ? reinterpret_cast<std::uintptr_t>(&occupied_territory) :
                                            reinterpret_cast<std::uintptr_t>(&intercept_spawn));
    if (territory) territory_original.store(reinterpret_cast<TerritoryTest>(thunk->code.data()));
    else gate_original.store(reinterpret_cast<Execute>(thunk->code.data()));
    std::memcpy(entry, patch.data(), count);
    DWORD ignored{};
    if (!FlushInstructionCache(GetCurrentProcess(), entry, count) ||
        !VirtualProtect(entry, count, old, &ignored)) {
        std::memcpy(entry, executor.original.data(), count);
        FlushInstructionCache(GetCurrentProcess(), entry, count);
        VirtualProtect(entry, count, old, &ignored);
        if (territory) territory_original.store(nullptr);
        else gate_original.store(nullptr);
        RtlDeleteFunctionTable(&thunk->function);
        VirtualFree(thunk, 0, MEM_RELEASE);
        return false;
    }
    if (territory) return std::memcmp(entry, patch.data(), count) == 0;
    const bool installed = owned_gate(executor);
    gate_installed.store(installed);
    return installed;
}

/// Verifies that a spawner is an actual loaded placement even while its world is still linking.
bool cooked_spawn_placement(AActor* spawner) {
    constexpr auto rejected = static_cast<EObjectFlags>(RF_NeedLoad | RF_BeginDestroyed | RF_FinishDestroyed |
                                                        RF_ClassDefaultObject | RF_ArchetypeObject);
    auto* item = spawner ? spawner->GetObjectItem() : nullptr;
    return item && item->GetUObject() == spawner && item->IsValid(false) && spawner->HasAnyFlags(RF_WasLoaded) &&
           !spawner->HasAnyFlags(rejected);
}

/// Reads a supported stock enemy sublevel from an authored object path.
std::uint32_t cooked_spawn_level(std::wstring_view path) {
    if (!path.starts_with(MapDirectory)) return 0;
    const auto relative = path.substr(MapDirectory.size());
    if (relative == Map13Hummingbird) return 13;
    if (relative.size() < 3 || !relative.substr(2).starts_with(L"/Enemies/") ||
        relative.find(L":PersistentLevel.") == std::wstring_view::npos ||
        relative[0] < L'0' || relative[0] > L'9' || relative[1] < L'0' || relative[1] > L'9') return 0;
    const auto level = static_cast<std::uint32_t>((relative[0] - L'0') * 10 + relative[1] - L'0');
    return level <= 50 && supported_level(level) ? level : 0;
}

/// Matches the map key's FNV-1a normalization for the full authored placement path.
std::uint64_t placement_key(std::wstring_view path) {
    std::uint64_t hash = 14695981039346656037ull;
    for (const auto ch : path) {
        const auto lower = ch >= L'A' && ch <= L'Z' ? ch + (L'a' - L'A') : ch;
        hash = (hash ^ static_cast<unsigned>(lower)) * 1099511628211ull;
    }
    return hash ? hash : 1;
}

/// Queues the placement, never its actor pointer, class, or location.
void record_spawn_notice(AActor* spawner, bool require_native_ready = false) {
    if (!cooked_spawn_placement(spawner)) return;
    auto* world = placement_world(spawner);
    if (!usable(world)) return;
    const auto path = spawner->GetPathName();
    const auto level = cooked_spawn_level(path);
    const auto name = world->GetPathName();
    if (!level || level != travel_level(std::wstring_view(name).substr(0, name.find(L'.')))) return;
    refresh_notice_generation();
    if (notice_world != world) {
        clear_notices();
        notice_world = world;
    }
    const auto key = placement_key(path);
    const auto end = notices.begin() + notice_count;
    auto slot = std::find_if(notices.begin(), end, [key](const NoticeSlot& entry) { return entry.notice.spawner == key; });
    if (slot == end) {
        if (notice_count == notices.size()) return;
        slot = notices.begin() + notice_count++;
        *slot = NoticeSlot{{level, key}};
    }
    if (slot->source.Get() == spawner) {
        if (!require_native_ready) slot->needs_ready = false; // Reconciliation saw a real stock creation.
        return;
    }
    if (require_native_ready) {
        const auto now = game_time_ms();
        if (now < slot->next_probe) return;
        slot->next_probe = now + 250;
        if (!natural_spawn_ready(spawner)) return;
    }
    const auto identity = enemy_identity(spawner);
    if (identity.Get() != spawner) return;
    slot->latched = false;
    slot->source = identity;
    slot->needs_ready = require_native_ready;
    slot->next_territory = 0;
}

/// Recovers the scope of stock enemy sublevels while the spawner's world is still linking.
bool ordinary_cooked_spawner(AActor* spawner) {
    return cooked_spawn_placement(spawner) && cooked_spawn_level(spawner->GetPathName()) && ordinary_spawner_definition(spawner);
}

/// Recovers Deep-mode identity during early creation before the sublevel has a usable gameplay world.
bool silkfang_cooked_spawner(AActor* spawner) {
    if (!cooked_spawn_placement(spawner)) return false;
    if (!silkfang_spawner_definition(spawner, spawner->GetPathName()) || silkfang_qte_in_progress(spawner)) return false;

    auto* defaults = find(L"/Script/MadeInAbyss.Default__MIAGameInstance");
    auto* get = function(L"/Script/MadeInAbyss.MIAGameInstance:GetGameInstance", 1, 16, true);
    if (!usable(defaults) || !get || get->GetOuterPrivate() != defaults->GetClassPrivate()) return false;
    auto* result = scalar(get, L"ReturnValue", L"ObjectProperty", sizeof(UObject*), get->GetParmsSize());
    if (!result) return false;
    alignas(16) std::array<std::byte, 16> frame{};
    defaults->ProcessEvent(get, frame.data());
    auto* instance = *result->ContainerPtrToValuePtr<UObject*>(frame.data());
    return usable(instance) && instance->IsA(defaults->GetClassPrivate()) &&
           !enemy_flag(instance, L"bIsHelloMode").value_or(true);
}

/// Unknown callers and stock scripted spawners retain the original native behavior.
bool intercept_spawn(AActor* spawner, bool restore) noexcept {
    const auto original = gate_original.load();
    const auto policy = gate_policy.load();
    const unsigned role = static_cast<unsigned>(policy & 3);
    if (!original) return false; // The native patch is never published before this pointer.
    // Managed sites consume exactly one explicit host permit. BeginPlay and
    // stock wake timers cannot spend a milestone or replay a retired resident.
    if (spawner && rope_raids.owns(spawner) && (role != HostRole || (policy >> 2) != GetCurrentThreadId() ||
        restore || running_spawner != spawner || !allow_one_spawn)) return false;
    if (role && (policy >> 2) == GetCurrentThreadId()) {
        if (role == HostRole) {
            // Ordinary owner ticks (including solo play) already passed stock admission.
            // Restrict only a guest-requested replay, which consumes exactly one queue row.
            if (running_spawner && running_spawner == spawner) {
                if (restore || !allow_one_spawn) return false;
                allow_one_spawn = false;
            }
            return original(spawner, restore);
        }
        try {
            // A pending timer can run even when the viewer paused this placement's
            // tick. Keep the original queue intact for its next native owner.
            if (role == GuestRole && cooked_spawn_placement(spawner) &&
                (kuongatari_wave(spawner) || conditional_table_spawner(spawner))) return false;
            auto* world = usable(spawner) ? placement_world(spawner) : nullptr;
            if (usable(world)) {
                /// The exact Deep Silkfang remains a stock encounter on the host alone.
                if (role == GuestRole && shared_silkfang_spawner(spawner, world) && !silkfang_qte_in_progress(spawner)) {
                    if (!restore) record_spawn_notice(spawner, /*require_native_ready=*/true);
                    return false;
                }
                const auto name = world->GetPathName();
                const auto package = std::wstring_view(name).substr(0, name.find(L'.'));
                if (package.starts_with(MapDirectory) && travel_level(package) && ordinary_spawner(spawner, world)) {
                    if (role == GuestRole && !restore) record_spawn_notice(spawner, /*require_native_ready=*/true);
                    return false;
                }
            }
            if (role == GuestRole && (silkfang_cooked_spawner(spawner) || ordinary_cooked_spawner(spawner))) {
                if (!restore) record_spawn_notice(spawner, /*require_native_ready=*/true);
                return false;
            }
        } catch (...) {
            /// Missing reflection and unsupported worlds leave stock gameplay intact.
        }
    }
    return original(spawner, restore);
}

/// Confirms the reflected array matches the native field and SDK element layout.
FScriptArray* stock_array(AActor* spawner, UObject* base, const wchar_t* name, std::size_t offset,
                         std::wstring_view kind, std::size_t stride, const wchar_t* structure = nullptr) {
    auto* field = scalar(spawner, name, L"ArrayProperty", sizeof(FScriptArray), SpawnerBytes);
    auto* inner = field ? static_cast<FArrayProperty*>(field)->GetInner() : nullptr;
    if (!inner || field->GetOwnerVariant().ToUObject() != base ||
        field->GetOffset_Internal() != offset || inner->GetArrayDim() != 1 ||
        inner->GetClass().GetFName().ToString() != kind ||
        (stride && inner->GetElementSize() != stride)) return nullptr;
    if (structure) {
        auto* type = static_cast<FStructProperty*>(inner)->GetStruct().Get();
        if (!usable(type) || type->GetPathName() != structure) return nullptr;
    }
    auto* array = field->ContainerPtrToValuePtr<FScriptArray>(spawner);
    return array->Num() >= 0 && array->Num() <= QueueLimit && (array->Num() == 0 || array->GetData()) ? array : nullptr;
}

/// Verifies native state populated by stock initialization before reading a pending record.
struct State {
    UWorld* world{};
    FScriptArray* queue{};
    FScriptArray* spawned{};
    FScriptArray* classes{};
    int size_count{};
};

State state(AActor* spawner, bool require_begun = true) {
    // The private lifecycle bytes are only known for the pinned game image.
    if (!verified_executor().entry || !usable(spawner)) return {};
    auto* base = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIASpawnBase"));
    if (!usable(base) || base->GetPropertiesSize() != SpawnerBytes || !spawner->IsA(base)) return {};
    static_assert(ActorPlayOffset < ReadyOffset && ReadyOffset < SpawnerBytes);
    auto* world = placement_world(spawner);
    auto* level = spawner->GetLevel();
    if (!usable(world) || !usable(level) || level->GetWorld() != world || !object_field(spawner,L"RootComponent")) return {};
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(spawner);
    if (require_begun && (bytes[ActorPlayOffset] & ActorPlayMask) != ActorPlayStarted) return {};
    auto* queue = stock_array(spawner, base, L"SpawnStack", 0x2B0, L"StructProperty", 12,
                              L"/Script/MadeInAbyss.SpawnEnemyInfo");
    auto* spawned = stock_array(spawner, base, L"SpawnedList", 0x2A0, L"ObjectProperty", sizeof(UObject*));
    if (!queue || !spawned) return {};
    if (!queue->Num()) return {world, queue, spawned};
    auto* enemies = stock_array(spawner, base, L"SpawnEnemies", 0x220, L"ClassProperty", sizeof(UClass*));
    auto* sizes = stock_array(spawner, base, L"EnemySizeInfos", 0x268, L"StructProperty", 0,
                              L"/Script/MadeInAbyss.EnemySizeInfo");
    if (!enemies || !sizes || !sizes->Num()) return {};
    const auto index = *static_cast<const std::uint8_t*>(queue->GetData());
    if (index >= enemies->Num() || index >= sizes->Num()) return {};
    auto* selected = static_cast<UObject**>(enemies->GetData())[index];
    auto* enemy_base = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAEnemyBase"));
    auto* cdo = usable(selected) && selected->IsA<UClass>() ? static_cast<UClass*>(selected)->GetClassDefaultObject().Get() : nullptr;
    return usable(cdo) && usable(enemy_base) && cdo->IsA(enemy_base) ? State{world, queue, spawned, enemies, sizes->Num()} : State{};
}

/// Resolve an imported survivor against this placement's own class and size arrays.
std::optional<std::uint8_t> survivor_index(AActor* site, const State& state, std::wstring_view requested) {
    if (!state.classes || !state.classes->GetData()) return {};
    auto* const* classes = static_cast<UClass* const*>(state.classes->GetData());
    const auto rolled = *static_cast<const std::uint8_t*>(state.queue->GetData());
    auto* owner = site->GetClassPrivate();
    const bool table = state.classes->Num() > 1 && ambient_table_spawner(site, owner->GetSuperClass(), owner->GetPathName());
    return retry_spawn_index(state.classes->Num(), state.size_count, rolled, table, [&](int index) {
        auto* type = classes[index];
        if (!usable(type) || !type->IsA<UClass>() || type->GetPathName() != requested) return false;
        auto* base = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAEnemyBase"));
        auto* cdo = type->GetClassDefaultObject().Get();
        return usable(base) && usable(cdo) && cdo->IsA(base);
    });
}

/// The retail executor exits before attempting a spawn when its queue or readiness is empty.
bool natural_spawn_ready(AActor* spawner) {
    const auto snapshot = state(spawner, false); // Registration can invoke the executor during stock BeginPlay.
    return snapshot.queue && snapshot.queue->Num() > 0 &&
        *(reinterpret_cast<const std::uint8_t*>(spawner) + ReadyOffset) == 1;
}

/// Restores the leased readiness byte only while it still belongs to our exact live object.
struct ReadyLease {
    AActor* spawner;
    FWeakObjectPtr identity;
    FUObjectItem* item;
    std::uint8_t* readiness;
    std::uint8_t previous;

    ~ReadyLease() {
        if (readiness && item->GetUObject() == spawner && identity.SerialNumbersMatch(item)) *readiness = previous;
        running_spawner = nullptr;
        allow_one_spawn = false;
    }
};

} // namespace guest_spawn_native

/// Validates the stock territory call once for one game-thread scan.
class StockSpawnTerritory {
public:
    enum class Receiver { spawner, controller };
    explicit StockSpawnTerritory(Receiver receiver = Receiver::spawner) {
        const bool ai = receiver == Receiver::controller;
        call_ = function(ai ? L"/Script/MadeInAbyss.MIAEnemyAIController:IsTerritoryInside"
                            : L"/Script/MadeInAbyss.MIASpawnBase:IsTerritoryInside", 3, 32);
        if (!call_) return;
        const auto size = call_->GetParmsSize();
        offset_ = scalar(call_, L"Offset", L"FloatProperty", sizeof(float), size);
        if (!offset_) return;
        point_ = scalar(call_, ai ? L"Target" : L"TargetLocation", L"StructProperty", 3 * sizeof(float), size);
        result_ = static_cast<FBoolProperty*>(scalar(call_, L"ReturnValue", L"BoolProperty", 1, size));
    }

    bool ready() const { return point_ && offset_ && result_; }

    // BP_SpawnWallCrawler gives each new resident a separate, rotated
    // WallTerritory. Its own one-centimetre cylinder is not the player
    // trigger. Resolve the loaded box, including authored scale, in place.
    bool occupant(AActor* site, const Pose& point) const {
        if (!usable(site) || !finite(point)) return false;
        static const FName crawler(L"BP_SpawnWallCrawler_C", FNAME_Add);
        if (site->GetClassPrivate()->GetNamePrivate() != crawler) return contains(site,point);
        auto* area = object_field(site, L"TerritoryBox");
        auto* volume = object_field(area, L"CollisionComponent");
        if (!area || !volume || area->GetWorld() != placement_world(site) ||
            volume->GetOuterPrivate() != area || !area->HasAnyFlags(RF_WasLoaded) ||
            site->GetClassPrivate()->GetPathName() != L"/Game/MadeInAbyss/Core/AI/Spawner/BP_SpawnWallCrawler.BP_SpawnWallCrawler_C" ||
            area->GetClassPrivate()->GetPathName() != L"/Game/MadeInAbyss/Core/AI/Spawner/BP_TerritoryWallCrawler.BP_TerritoryWallCrawler_C" ||
            !menu_ui::is_a(volume,L"/Script/Engine.BoxComponent")) return false;
        ItemTransform frame{};
        std::array<float,3> extent{};
        if (!item_world_transform(volume, {}, frame) ||
            !components(volume,L"/Script/Engine.BoxComponent:GetScaledBoxExtent",extent)) return false;
        const auto q = head_rotation(frame);
        if (!(std::abs(q.dot(q)-1.f)<.001f)) return false;
        const auto& origin = frame.Translation;
        const auto local = q.inverse() * HeadRotation{point.x-origin.X,point.y-origin.Y,point.z-origin.Z,0} * q;
        return std::abs(local.x)<=extent[0] && std::abs(local.y)<=extent[1] && std::abs(local.z)<=extent[2];
    }

    /// The game's own territory shape and radius decide whether each position qualifies.
    bool contains(UObject* receiver, const Pose& pose, float offset = 0.f) const {
        if (!ready() || !finite(pose) || !usable(receiver) ||
            !receiver->IsA(static_cast<UClass*>(call_->GetOuterPrivate()))) return false;
        alignas(16) std::array<std::byte, 32> frame{};
        *point_->ContainerPtrToValuePtr<std::array<float, 3>>(frame.data()) = {pose.x, pose.y, pose.z};
        *offset_->ContainerPtrToValuePtr<float>(frame.data()) = offset;
        receiver->ProcessEvent(call_, frame.data());
        return result_->GetPropertyValueInContainer(frame.data());
    }

private:
    UFunction* call_{};
    FProperty* point_{};
    FProperty* offset_{};
    FBoolProperty* result_{};
};

/// Installs on the first known game-thread pump, before any network role is armed.
bool install_guest_spawn_gate() {
    using namespace guest_spawn_native;
    const std::lock_guard<std::mutex> lock(gate_install_mutex);
    static const bool installed = install_gate();
    return installed && gate_installed.load() && owned_gate(verified_executor());
}

/// Publishes the current role without using Unreal APIs off the game thread.
void set_guest_spawn_gate(bool hosting, bool guest, DWORD game_thread) {
    using namespace guest_spawn_native;
    const unsigned role = hosting == guest ? 0u : hosting ? HostRole : GuestRole;
    const auto next = gate_installed.load() && game_thread && role ?
        (static_cast<std::uint64_t>(game_thread) << 2) | role : 0;
    if (gate_policy.exchange(next) != next) notice_generation.fetch_add(1);
}

/// Returns the same small stock token for the host's own placement.
std::uint64_t guest_spawn_placement_key(AActor* spawner) {
    using namespace guest_spawn_native;
    if (!cooked_spawn_placement(spawner)) return 0;
    const auto path = spawner->GetPathName();
    return cooked_spawn_level(path) ? placement_key(path) : 0;
}

/// Reconciles a stock enemy discovered and suspended after its creation was missed.
void notice_existing_guest_spawn(AActor* actor) {
    using namespace guest_spawn_native;
    const auto guest_policy = (static_cast<std::uint64_t>(GetCurrentThreadId()) << 2) | GuestRole;
    if (gate_policy.load() != guest_policy || !usable(actor)) return;
    auto* world = actor->GetWorld();
    auto* source = authoritative_spawn_source(actor, world);
    if (source && !kuongatari_wave(source) && !conditional_table_spawner(source) &&
        !forest_corpse_weeper_spawner(source, world)) record_spawn_notice(source);
}

/// Reports a pending stock attempt once the possessed guest actually enters its native territory.
template<class Enqueue>
void collect_guest_spawn_notices(const Pose& pose, Enqueue enqueue) {
    using namespace guest_spawn_native;
    refresh_notice_generation();
    const auto guest_policy = (static_cast<std::uint64_t>(GetCurrentThreadId()) << 2) | GuestRole;
    const auto now = game_time_ms();
    if (gate_policy.load() != guest_policy || !notice_count || now < next_notice_scan) return;
    next_notice_scan = now + 50;
    std::size_t accepted{};
    std::optional<StockSpawnTerritory> territory;
    constexpr std::size_t DrainLimit = 4;
    constexpr std::size_t TerritoryBudget = 8;
    for (std::size_t scanned = 0, checked = 0;
         scanned < notice_count && checked < TerritoryBudget && accepted < DrainLimit; ++scanned) {
        auto& entry = notices[notice_cursor++ % notice_count];
        if (now < entry.next_territory) continue;
        auto* source = static_cast<AActor*>(entry.source.Get());
        if (!usable(source) || placement_world(source) != notice_world) continue;
        ++checked;
        entry.next_territory = now + (entry.latched ? 500 : 200);
        if (!territory) territory.emplace();
        if (!territory->contains(source, pose)) { entry.latched = false; continue; }
        if (entry.latched || (entry.needs_ready && !natural_spawn_ready(source))) continue;
        if (!enqueue(entry.notice)) break; // A full mailbox leaves the notice eligible.
        entry.latched = true;
        ++accepted;
    }
}

/// Drops callbacks accumulated for a world the game thread has already left.
void discard_guest_spawn_notices() {
    guest_spawn_native::clear_notices();
}

/// May run on the network pump before enabling map-owner execution.
bool guest_spawn_executor_ready() {
    using namespace guest_spawn_native;
    if (!gate_installed.load()) return false;
    const std::lock_guard<std::mutex> lock(gate_install_mutex);
    if (owned_gate(verified_executor())) return true;
    gate_installed.store(false);
    gate_policy.store(0);
    return false;
}

/// Registration precedes FinishSpawningActor, which may immediately try a spawn.
bool rope_raid_authorized(AActor* site) {
    using namespace guest_spawn_native;
    return gate_policy.load() == ((static_cast<std::uint64_t>(GetCurrentThreadId()) << 2) | HostRole) &&
           rope_raids.owns(site) && guest_spawn_executor_ready();
}

/// Reads only a current stock queue on the game thread.
bool has_queued_guest_spawn(AActor* spawner) {
    using namespace guest_spawn_native;
    if (!verified_executor().entry) return false;
    const auto snapshot = state(spawner);
    return snapshot.queue && snapshot.queue->Num() > 0;
}

/// Separately reports an occupied source or a missing stock queue without mutating either.
enum class RequestedSpawnStatus { unavailable, resident, waiting, queued };

RequestedSpawnStatus requested_guest_spawn_status(AActor* spawner, bool require_stock_ready) {
    using namespace guest_spawn_native;
    if (!verified_executor().entry) return RequestedSpawnStatus::unavailable;
    const auto snapshot = state(spawner);
    if (!snapshot.queue) return RequestedSpawnStatus::unavailable;
    if (snapshot.spawned->Num() != 0) return RequestedSpawnStatus::resident;
    if (snapshot.queue->Num() == 0) return RequestedSpawnStatus::unavailable;
    if (require_stock_ready && *(reinterpret_cast<const std::uint8_t*>(spawner) + ReadyOffset) != 1) {
        return RequestedSpawnStatus::waiting;
    }
    return RequestedSpawnStatus::queued;
}

/// Executes one original spawn record and confirms that the stock owner accepted the live enemy.
bool activate_guest_spawn(AActor* spawner, bool silkfang = false, std::wstring_view retry_class = {}) {
    using namespace guest_spawn_native;
    const auto& executor = verified_executor();
    const auto host_policy = (static_cast<std::uint64_t>(GetCurrentThreadId()) << 2) | HostRole;
    const auto policy = gate_policy.load();
    // Only an already validated retry may precede publication of the map role.
    if (running_spawner || (policy != host_policy && (retry_class.empty() || policy != 0)) ||
        !guest_spawn_executor_ready()) return false;
    const auto before = state(spawner);
    if (!before.queue || !before.queue->Num() || before.spawned->Num() >= QueueLimit) return false;
    std::optional<std::uint8_t> selected;
    if (!retry_class.empty()) {
        selected = survivor_index(spawner, before, retry_class);
        if (!selected) return false;
    }
    const bool managed = rope_raids.owns(spawner);
    if (managed) {
        if (policy != host_policy || silkfang || !retry_class.empty() || !rope_raids.pending(spawner) ||
            before.queue->Num() != 1 || before.spawned->Num() || !before.classes || before.classes->Num() != 1 ||
            before.size_count != 1 || !RopeRaidSite::eligible(spawner, before.world,
                *static_cast<UClass* const*>(before.classes->GetData()))) return false;
    } else if (silkfang) {
        if (before.spawned->Num() != 0 || !shared_silkfang_spawner(spawner, before.world) ||
            silkfang_qte_in_progress(spawner)) return false;
    } else if (!ordinary_spawner(spawner, before.world) &&
               (retry_class.empty() || !forest_corpse_weeper_spawner(spawner, before.world))) return false;
    auto* destroying = function(L"/Script/Engine.Actor:IsActorBeingDestroyed", 1, 8);
    auto* out = destroying ? scalar(destroying, L"ReturnValue", L"BoolProperty", 1, destroying->GetParmsSize()) : nullptr;
    if (!out) return false;
    alignas(16) std::array<std::byte, 8> frame{};
    spawner->ProcessEvent(destroying, frame.data());
    if (static_cast<FBoolProperty*>(out)->GetPropertyValueInContainer(frame.data())) return false;
    const auto identity = enemy_identity(spawner);
    auto* item = spawner->GetObjectItem();
    auto* readiness = reinterpret_cast<std::uint8_t*>(spawner) + ReadyOffset;
    MEMORY_BASIC_INFORMATION field_page{};
    const bool stock_ready = silkfang || !retry_class.empty() || native_butterfly_population(spawner);
    if (identity.Get() != spawner || !item || placement_world(spawner) != before.world ||
        VirtualQuery(readiness, &field_page, sizeof(field_page)) != sizeof(field_page) ||
        field_page.State != MEM_COMMIT || (field_page.Protect & PAGE_GUARD) ||
        (field_page.Protect & 0xff) != PAGE_READWRITE || *readiness > 1 ||
        (stock_ready && !*readiness) || gate_policy.load() != policy) return false;
    const auto queued = before.queue->Num();
    const auto live = before.spawned->Num();
    {
        const ReadyLease restore{spawner, identity, item, stock_ready ? nullptr : readiness, *readiness};
        running_spawner = spawner;
        allow_one_spawn = true;
        if (!stock_ready) *readiness = 1; // Retain native readiness for handoffs, butterflies and Silkfang.
        const auto execute = reinterpret_cast<Execute>(executor.entry);
        // Only the rolled class can differ across machines. Keep the stock placement,
        // timers and population limit. Never create a queue record or change the class table.
        auto* head = static_cast<std::uint8_t*>(before.queue->GetData());
        const auto original = *head;
        if (selected && original != *selected) *head = *selected;
        const bool executed = execute(spawner, false);
        if (selected && original != *selected && identity.Get() == spawner &&
            before.queue->Num() == queued && before.queue->GetData() == head && *head == *selected) *head = original;
        if (!executed) return false;
    }
    if (identity.Get() != spawner || !usable(spawner) || placement_world(spawner) != before.world ||
        before.queue->Num() != queued - 1 || before.spawned->Num() != live + 1 || !before.spawned->GetData()) return false;
    // Observing the newly occupied slot latches it spent, even if later
    // ownership validation fails or the stock game removes the actor.
    if (managed && rope_raids.pending(spawner)) return false;
    auto* actor = static_cast<AActor**>(before.spawned->GetData())[live];
    return usable(actor) && actor->GetWorld() == before.world && authoritative_spawn_source(actor, before.world) == spawner &&
        (retry_class.empty() || actor->GetClassPrivate()->GetPathName() == retry_class);
}
