/// Bridges only the stock Silkfang web bind and its release.
class SilkfangTrapBridge {
    static constexpr std::uint8_t SpidersThread = 3; // Stock ETrapType::SpidersThread.
    static constexpr auto StrandClass =
        L"/Game/MadeInAbyss/Enemies/1070Gokouge/Blueprints/BP_Ene1070_String.BP_Ene1070_String_C";
    static constexpr auto PlayerLogic =
        L"/Game/MadeInAbyss/Core/Characters/Player/BP_PlayerCoreLogic.BP_PlayerCoreLogic_C";

    /// Describes a verified bind on the current host companion.
    struct HostLease {
        HostSilkfangTrap event;
        FWeakObjectPtr victim;
        FWeakObjectPtr strand;
        ULONGLONG expires{};
    };
    std::optional<HostLease> host_; // The native host owns one guest target at a time.
    std::uint32_t next_id_{}; // Unique across the successive leases in this process.
    FWeakObjectPtr guest_; // The local stock pawn affected by our receipt.
    std::uint32_t guest_id_{};
    ULONGLONG guest_until_{};

    /// Checks a stock trap type argument and returns its reflected field.
    static FProperty* type_field(UFunction* call) {
        if (!call) return nullptr;
        const auto size = call->GetParmsSize();
        auto* type = scalar(call, L"TrapType", L"EnumProperty", 1, size);
        return type ? type : scalar(call, L"TrapType", L"ByteProperty", 1, size);
    }

    /// Runs the same stock release used by the web's normal destruction path.
    static void release_native(AActor* actor) {
        if (!usable(actor) || !usable(actor->GetWorld())) return;
        auto* call = function(L"/Script/MadeInAbyss.MIACharacterBase:ReleaseTrap", 1, 8);
        auto* type = type_field(call);
        if (!type || !actor->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return;
        alignas(8) std::array<std::byte, 8> frame{};
        *type->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = SpidersThread;
        actor->ProcessEvent(call, frame.data());
    }

    /// Reads the stock result without taking ownership of an unrelated active root effect.
    static std::optional<bool> rooted(AActor* actor) {
        auto* call = function(L"/Script/MadeInAbyss.MIACharacterBase:HasGameplayTag", 2, 24);
        if (!call || !usable(actor) || !actor->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return std::nullopt;
        const auto size = call->GetParmsSize();
        auto* tag = scalar(call, L"Tag", L"StructProperty", sizeof(FName), size);
        auto* result = static_cast<FBoolProperty*>(scalar(call, L"ReturnValue", L"BoolProperty", 1, size));
        auto* structure = tag ? static_cast<FStructProperty*>(tag)->GetStruct().Get() : nullptr;
        if (!result || !usable(structure) || structure->GetPathName() != L"/Script/GameplayTags.GameplayTag") return std::nullopt;
        static const FName name(L"State.Rooting", FNAME_Find);
        if (name == FName{}) return std::nullopt;
        alignas(16) std::array<std::byte, 24> frame{};
        *tag->ContainerPtrToValuePtr<FName>(frame.data()) = name;
        actor->ProcessEvent(call, frame.data());
        return result->GetPropertyValueInContainer(frame.data());
    }

    /// Reads only the successful duration returned by the native web callback.
    static std::optional<std::uint16_t> bind_duration(UFunction* call, void* frame) {
        const auto size = call->GetParmsSize();
        auto* duration = scalar(call, L"BindTime", L"FloatProperty", sizeof(float), size);
        auto* applied = static_cast<FBoolProperty*>(scalar(call, L"ReturnValue", L"BoolProperty", 1, size));
        if (!duration || !applied || !applied->GetPropertyValueInContainer(frame)) return std::nullopt;
        const auto seconds = *duration->ContainerPtrToValuePtr<float>(frame);
        if (!std::isfinite(seconds) || seconds <= 0 || seconds > MaxSilkfangBindMs / 1000.0f) return std::nullopt;
        return static_cast<std::uint16_t>(std::ceil(seconds * 1000.0f));
    }

    /// A runtime-created strand must still belong to the exact audited world encounter.
    static bool stock_strand(AActor* strand, AActor* victim, UWorld* world) {
        if (!usable(strand) || strand->GetWorld() != world ||
            strand->GetClassPrivate()->GetPathName() != StrandClass ||
            object_field(strand, L"BindCharacter") != victim) return false;
        auto* owner = object_field(strand, L"Owner");
        auto* instigator = object_field(strand, L"Instigator");
        return owner && (!instigator || instigator == owner) &&
               view_only_silkfang(static_cast<AActor*>(owner), world);
    }

    /// Reports the end of an already witnessed native bind.
    std::optional<HostSilkfangTrap> end_host(bool recover_proxy = false) {
        const auto lease = std::exchange(host_, std::nullopt);
        if (!lease) return std::nullopt;
        if (recover_proxy) {
            // An abruptly destroyed strand can skip ReleaseTrap and leave the stock root looping.
            auto* victim = static_cast<AActor*>(lease->victim.Get());
            if (rooted(victim).value_or(false)) release_native(victim);
        }
        auto event = lease->event;
        event.trap.duration_ms = 0;
        return event;
    }

public:
    /// Avoids inspecting the native Party when there is no bind to track.
    bool host_bound() const { return host_.has_value(); }

    /// Observes the actual stock trap callback after it has run on the leased companion.
    std::optional<HostSilkfangTrap> observe(AActor* host, const EnemyGuestTarget& target, UFunction* event,
                                           void* frame, ULONGLONG now) {
        static const FName bind(L"OnBindByTrap", FNAME_Add);
        static const FName release(L"OnReleaseTrap", FNAME_Add);
        const auto name = event->GetNamePrivate();
        const bool is_bind = name == bind;
        if (!is_bind && name != release) return std::nullopt;
        if (event->GetOuterPrivate() != find(PlayerLogic) || event->GetNumParms() != (is_bind ? 3 : 1)) return std::nullopt;
        auto* type = type_field(event);
        if (!type || *type->ContainerPtrToValuePtr<std::uint8_t>(frame) != SpidersThread) return std::nullopt;
        if (!is_bind) {
            return host_ && host_->victim.Get() == target.pawn ? end_host() : std::nullopt;
        }
        const auto duration = bind_duration(event, frame);
        auto* world = target.pawn->GetWorld();
        if (!duration || host_ || !guest_combat_world(host, world)) return std::nullopt;
        AActor* source{};
        bool ambiguous{}; // A second strand would make the native callback's provenance ambiguous.
        const bool enumerated = for_each_stock_actor(host, world, StrandClass, [&](AActor* strand) {
            if (!stock_strand(strand, target.pawn, world)) return;
            ambiguous |= source != nullptr;
            source = strand;
        });
        if (!enumerated || !source || ambiguous) return std::nullopt;
        const auto strand = enemy_identity(source);
        const auto victim = enemy_identity(target.pawn);
        if (strand.Get() != source || victim.Get() != target.pawn) return std::nullopt;
        if (++next_id_ == 0) ++next_id_;
        const HostSilkfangTrap receipt{target.peer, target.appearance, {target.map, next_id_, *duration}};
        host_ = HostLease{receipt, victim, strand, now + *duration};
        return receipt;
    }

    /// Releases the remote lease if the native source or victim is gone.
    std::optional<HostSilkfangTrap> update_host(const std::optional<EnemyGuestTarget>& target,
                                                MapId map, ULONGLONG now) {
        if (!host_) return std::nullopt;
        if (!target || target->peer != host_->event.peer || target->appearance != host_->event.appearance ||
            map != host_->event.trap.map ||
            host_->victim.Get() != target->pawn || !host_->strand.Get() || now >= host_->expires) return end_host(true);
        return std::nullopt;
    }

    /// Applies a confirmed bind or release to this client's real possessed pawn.
    bool apply(AActor* actor, const SilkfangTrap& trap, ULONGLONG now) {
        if (!trap.duration_ms) {
            if (trap.id == guest_id_) clear_guest();
            return false;
        }
        if (guest_id_ || rooted(actor).value_or(true)) return false;
        auto* call = function(L"/Script/MadeInAbyss.MIACharacterBase:BindByTrap", 3, 16);
        auto* type = type_field(call);
        const auto pawn = enemy_identity(actor);
        if (!type || pawn.Get() != actor || !actor->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return false;
        alignas(16) std::array<std::byte, 16> frame{};
        *type->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = SpidersThread;
        actor->ProcessEvent(call, frame.data());
        const auto native = bind_duration(call, frame.data());
        if (!native && !rooted(actor).value_or(false)) return false;
        guest_ = pawn;
        guest_id_ = trap.id;
        guest_until_ = now + std::min(native.value_or(trap.duration_ms), trap.duration_ms);
        return true;
    }

    /// Ends only the root ability whose native activation this bridge witnessed.
    void clear_guest() {
        auto* actor = static_cast<AActor*>(guest_.Get());
        const bool owned = std::exchange(guest_id_, 0) != 0;
        guest_ = FWeakObjectPtr{};
        guest_until_ = 0;
        if (owned) release_native(actor);
    }

    /// A missed release cannot keep the local pawn rooted after travel or disconnect.
    void update_guest(AActor* actor, bool shared, ULONGLONG now) {
        if (guest_id_ && (!shared || guest_.Get() != actor || now >= guest_until_)) clear_guest();
    }

    /// Native state belongs to the outgoing world.
    void clear() {
        end_host(true);
        clear_guest();
    }
};
