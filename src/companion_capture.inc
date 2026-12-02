/// Stock visual bursts owned by the authored companion action or damage-react animation.
bool stock_companion_action_particle(std::string_view path) {
    constexpr std::string_view Paths[] = {
        "/Game/MadeInAbyss/Effects/Character/Reg/PS_Reg_Atk1_01.PS_Reg_Atk1_01",
        "/Game/MadeInAbyss/Effects/Character/Reg/PS_Reg_Atk2_01.PS_Reg_Atk2_01",
        "/Game/MadeInAbyss/Effects/Character/Reg/PS_Reg_Atk3_01.PS_Reg_Atk3_01",
        "/Game/MadeInAbyss/Effects/Character/Reg/PS_Reg_Atk4_01.PS_Reg_Atk4_01",
        "/Game/MadeInAbyss/Effects/Character/Reg/PS_Reg_Atk5_01.PS_Reg_Atk5_01",
        "/Game/MadeInAbyss/Effects/Character/Reg/PS_Reg_Chaarge_Atk1_01.PS_Reg_Chaarge_Atk1_01",
        "/Game/MadeInAbyss/Effects/Character/0001/PS_Chr0001_Evade_Trail1.PS_Chr0001_Evade_Trail1",
        "/Game/MadeInAbyss/Effects/Common/Blood/PS_Blood_S.PS_Blood_S",
        "/Game/MadeInAbyss/Effects/Common/Blood/PS_Blood_M.PS_Blood_M",
        "/Game/MadeInAbyss/Effects/Common/Blood/PS_Blood_L.PS_Blood_L",
    };
    return std::ranges::find(Paths, path) != std::end(Paths);
}

/// Samples visible stock supporters without taking ownership of their actors.
class CompanionCapture {
    static constexpr auto SupporterBase = L"/Script/MadeInAbyss.MIAAISupporterBase";
    static constexpr auto GenericSupporter = L"/Game/MadeInAbyss/Characters/Supporter/AI/BP_Supporter.BP_Supporter_C";
    static constexpr ULONGLONG SampleInterval = 33; // Companion motion is sampled at about 30 Hz.
    static constexpr ULONGLONG OutfitInterval = 1'000; // Stock modular parts change independently of motion.

    /// Known stock identities from DT_SupporterInfo and three named story-only actors.
    struct Identity {
        std::uint16_t wire{};
        std::int32_t character{};
        std::wstring_view stem;
    };
    static constexpr Identity Stock[] = {
        {1, 10, L"0010Riko"}, {2, 20, L"0020Reg"}, {3, 140, L"0140Jiruo"},
        {5, 160, L"0160Nat"}, {6, 180, L"0180Marulk"}, {7, 190, L"0190Simred"},
        {8, 210, L"0210Yelme"}, {9, 380, L"0380Tiare"}, {10, 390, L"0390Dorothea"}, {11, 400, L"0400Raoul"},
        {150, 150, L"0150Shiggy"}, {490, 490, L"0490Kanoa"}, {530, 530, L"0530SolitaryCaveRaider"}
    };

    /// Keeps one local contact long enough for a reliable cosmetic update to observe it.
    struct BloodContact {
        std::shared_ptr<const CharacterEffect> effect;
        ULONGLONG expires{};
    };

    /// Retains the weak identity and independently sampled presentation of each exact Party slot.
    struct Slot {
        FWeakObjectPtr actor{};
        FWeakObjectPtr body{}; // The live component selected for the packet's body mesh.
        ULONGLONG next_outfit{};
        EffectIdentity montage{}, sequence{}; // The actual stock action segment on this companion.
        float action_segment{}, action_elapsed{};
        std::uint32_t action_instance{}; // Reliable action identity, independent of movement updates.
        EffectCapture observed{}; // Live emitters attached to the local native body.
        std::array<BloodContact, 2> contacts{};
        ULONGLONG next_effect{};
    };

    CompanionRoster roster_{};
    std::array<Slot, MaxStockCompanions> slots_{};
    FWeakObjectPtr mode_{};
    AActor* owner_{}; // Address used for comparison only.
    UWorld* world_{}; // The current locally possessed pawn's world.
    ULONGLONG next_sample_{};
    std::uint32_t generation_{}; // Never reuse an instance as a slot is retired or the world changes.

    /// Matches the full cooked named AI class, including its generated object.
    static bool named_class(std::wstring_view path, std::wstring_view stem) {
        const auto consume = [&](std::wstring_view prefix) {
            if (!path.starts_with(prefix)) return false;
            path.remove_prefix(prefix.size());
            return true;
        };
        return consume(L"/Game/MadeInAbyss/Characters/") && consume(stem) && consume(L"/AI/BP_") &&
               consume(stem) && consume(L"AI.BP_") && consume(stem) && path == L"AI_C";
    }

    /// Reads the native supporter's own identifiers, never the combat dummy's fields.
    static std::uint16_t stock_identity(AActor* actor) {
        const auto character = animation_field<std::int32_t>({actor->GetClassPrivate(), actor}, L"CharaID", L"IntProperty");
        const auto supporter = animation_field<std::int32_t>({actor->GetClassPrivate(), actor}, L"SupporterID", L"IntProperty").value_or(0);
        const auto path = actor->GetClassPrivate()->GetPathName();
        for (const auto& profile : Stock) {
            const bool exact_named = named_class(path, profile.stem);
            if (character != profile.character && !(exact_named && profile.character == 10 && character == 0)) continue;
            const bool story_only = profile.wire == profile.character;
            if ((exact_named && (supporter <= 0 || (!story_only && supporter == profile.wire))) ||
                (path == GenericSupporter && !story_only && supporter == profile.wire)) return profile.wire;
        }
        return 0;
    }

    /// Uses the live stock mesh as the display origin and preserves native world velocity.
    static std::optional<Pose> mesh_pose(AActor* actor, UObject* selected) {
        auto* body = usable(selected) ? selected : object_field(actor, L"Mesh");
        auto* type = static_cast<UClass*>(find(MeshComponentClass));
        if (!body || !usable(type) || !body->IsA(type) || body->GetOuterPrivate() != actor) return std::nullopt;
        std::array<float, 3> position{}, rotation{}, velocity{};
        if (!components(body, L"/Script/Engine.SceneComponent:K2_GetComponentLocation", position) ||
            !components(body, L"/Script/Engine.SceneComponent:K2_GetComponentRotation", rotation) ||
            !components(actor, L"/Script/Engine.Actor:GetVelocity", velocity)) return std::nullopt;
        const Pose pose{position[0], position[1], position[2], rotation[1], {velocity[0], velocity[1], velocity[2]}};
        return finite(pose) ? std::optional(pose) : std::nullopt;
    }

    /// Uses the existing stock outfit capture, adding named parts that have different slot names.
    static CharacterAppearance companion_outfit(AActor* actor, FWeakObjectPtr& body) {
        const auto look = appearance(actor, actor_pose(actor));
        CharacterAppearance outfit{};
        body = FWeakObjectPtr{};
        outfit.meshes[0] = mesh_path(look.asset);
        if (outfit.meshes[0].empty()) return outfit;
        for (std::size_t slot = 1; slot < look.parts.size(); ++slot) outfit.meshes[slot] = mesh_path(look.parts[slot].asset);

        auto* primary = object_field(actor, L"Mesh");
        if (primary && primary->GetOuterPrivate() == actor && object_field(primary, L"SkeletalMesh") == look.asset &&
            visible_part(primary)) body = primary;
        auto& hair = outfit.meshes[static_cast<std::size_t>(MeshSlot::hair)];
        auto& hat = outfit.meshes[static_cast<std::size_t>(MeshSlot::hat)];
        auto* skeleton = object_field(look.asset, L"Skeleton");
        auto* type = static_cast<UClass*>(find(MeshComponentClass));
        if (!skeleton || !usable(type) || (body.Get() && !hair.empty() && !hat.empty())) return outfit;
        const auto parts = actor->K2_GetComponentsByClass(type);
        if (parts.Num() < 0 || parts.Num() > 32) return outfit;
        for (auto* component : parts) {
            auto* mesh = usable(component) && component->GetOuterPrivate() == actor ? object_field(component, L"SkeletalMesh") : nullptr;
            if (!mesh || object_field(mesh, L"Skeleton") != skeleton || !visible_part(component)) continue;
            if (!body.Get() && mesh == look.asset) body = component;
            const auto name = mesh->GetName();
            if (hair.empty() && name == L"SK_0010_HairBkpk") hair = mesh_path(mesh);
            if (hat.empty() && name == L"SK_0020_Helmet") hat = mesh_path(mesh);
        }
        return outfit;
    }

    /// Publishes a fresh descriptor only when the stock montage segment restarts or its timing changes.
    static void sample_action(AActor* actor, Slot& slot, CompanionSample& row) {
        const auto current = capture_action(actor);
        if (!current) {
            row.action_animation.reset();
            return;
        }
        const auto& previous = row.action_animation;
        const bool restarted = !previous || !slot.montage.matches(current->montage) || !slot.sequence.matches(current->sequence) ||
            slot.action_segment != current->segment_start || slot.action_elapsed - current->segment_elapsed > 0.04f ||
            previous->clip_start != current->clip_start || previous->clip_end != current->clip_end;
        const bool changed = restarted || std::abs(previous->play_rate - current->rate) > 0.05f || previous->looping != current->looping;
        slot.action_segment = current->segment_start;
        slot.action_elapsed = current->segment_elapsed;
        if (!changed) return;
        auto path = action_path(current->sequence);
        if (path.empty() || current->rate > 16.0f) {
            row.action_animation.reset();
            return;
        }
        if (restarted && ++slot.action_instance == 0) ++slot.action_instance;
        slot.montage = EffectIdentity(current->montage);
        slot.sequence = EffectIdentity(current->sequence);
        auto action = std::make_shared<ActionAnimation>();
        action->asset = std::move(path);
        action->instance = slot.action_instance;
        action->position = current->position;
        action->play_rate = current->rate;
        action->clip_start = current->clip_start;
        action->clip_end = current->clip_end;
        action->blend_out = montage_blend_out(current->montage);
        action->looping = current->looping;
        row.action_animation = std::move(action);
    }

    /// Observes only this companion's stock body attachments and confirmed native hit contacts.
    static void sample_effects(AActor* actor, Slot& slot, CompanionSample& row, ULONGLONG now) {
        if (now < slot.next_effect) return;
        slot.next_effect = now + (row.action_animation ? SampleInterval : 100);
        auto* body = object_field(actor, L"Mesh");
        auto* anchor = slot.body.Get();
        if (!usable(anchor)) anchor = body;
        EffectCapture current;
        current.serial = slot.observed.serial;
        for (auto& contact : slot.contacts) {
            if (now >= contact.expires) contact = {};
            if (!contact.effect) continue;
            current.active[current.count++].details = contact.effect;
        }
        collect_effects(body, anchor, nullptr, EffectAnchor::body, slot.observed, current);
        std::sort(current.active.begin(), current.active.begin() + current.count, [](const auto& a, const auto& b) {
            return a.details->instance < b.details->instance;
        });
        const bool same = current.count == slot.observed.count &&
            std::equal(current.active.begin(), current.active.begin() + current.count, slot.observed.active.begin(),
                [](const auto& a, const auto& b) { return a.details == b.details; });
        slot.observed = std::move(current);
        if (same) return;
        row.effects.reset();
        if (slot.observed.count) {
            auto effects = std::make_shared<CharacterEffects>();
            for (std::size_t index = 0; index < slot.observed.count; ++index) {
                const auto& detail = *slot.observed.active[index].details;
                // The verified damage event owns contact blood. Other attached injury emitters remain independent.
                if (!stock_companion_action_particle(detail.asset) &&
                    (detail.asset != StockContactBlood[0] || !slot.observed.active[index].component.address)) {
                    effects->active.push_back(detail);
                }
            }
            if (!effects->active.empty()) row.effects = std::move(effects);
        }
    }

    /// Requires the current native slot occupant, not just a cached actor from the previous sample.
    std::optional<std::size_t> owned_slot(const UObject* actor) const {
        if (!actor) return std::nullopt;
        auto* mode = static_cast<AActor*>(mode_.Get());
        const auto* party = stock_party_slots(mode);
        const auto* entries = party ? static_cast<UObject* const*>(party->GetData()) : nullptr;
        if (!entries || entries[0] != owner_) return std::nullopt;
        for (std::size_t index = 0; index < slots_.size(); ++index) {
            if (slots_[index].actor.Get() == actor && entries[index + 1] == actor) return index;
        }
        return std::nullopt;
    }

public:
    /// Matches a previously discovered genuine native local supporter still in its assigned Party slot.
    bool owns(const UObject* actor) const { return owned_slot(actor).has_value(); }

    /// Retains a verified stock hit at the actual contact, expressed relative to the local mesh origin.
    void observe_damage(AActor* victim, const std::array<float, 3>& point, const std::array<float, 3>& normal,
                        ULONGLONG now) {
        const auto index = owned_slot(victim);
        if (!index || !std::ranges::all_of(point, [](float value) { return std::isfinite(value); }) ||
            !std::ranges::all_of(normal, [](float value) { return std::isfinite(value); })) return;
        const auto magnitude = std::hypot(normal[0], normal[1], normal[2]);
        if (magnitude < 0.5f || magnitude > 1.5f) return; // No stock surface normal means no localized burst.
        auto& slot = slots_[*index];
        const auto pose = mesh_pose(victim, slot.body.Get());
        if (!pose) return;
        const auto dx = point[0] - pose->x;
        const auto dy = point[1] - pose->y;
        const auto dz = point[2] - pose->z;
        if (std::hypot(dx, dy, dz) > 240.0f) return;
        const auto angle = pose->yaw * DegreesToRadians;
        CharacterEffect effect;
        effect.asset = StockContactBlood[0];
        effect.location = {dx * std::cos(angle) + dy * std::sin(angle), dy * std::cos(angle) - dx * std::sin(angle), dz};
        effect.rotation = stock_blood_rotation(normal);
        effect.rotation[1] = std::remainder(effect.rotation[1] - pose->yaw, 360.0f);
        effect.instance = slot.observed.next();
        if (!valid_remote_effect(effect)) return;
        auto& contact = *std::ranges::min_element(slot.contacts, {}, &BloodContact::expires);
        contact = {std::make_shared<const CharacterEffect>(std::move(effect)), now + 300};
        slot.next_effect = 0;
    }

    /// Returns one companion row per stock slot of the currently possessed local player.
    CompanionRoster sample(AActor* pawn, ULONGLONG now) {
        auto* world = usable(pawn) ? pawn->GetWorld() : nullptr;
        if (owner_ != pawn || world_ != world) {
            clear();
            owner_ = pawn;
            world_ = world;
        }
        if (!usable(world)) return {};
        if (now < next_sample_) return roster_;
        next_sample_ = now + SampleInterval;

        auto* controller = object_field(pawn, L"Controller");
        auto* type = static_cast<UClass*>(find(SupporterBase));
        if (!controller || object_field(controller, L"Pawn") != pawn || !locally_controlled(controller) || !usable(type)) {
            clear();
            return {};
        }
        auto* mode = static_cast<AActor*>(mode_.Get());
        if (!mode) {
            mode = stock_party_mode(pawn, world);
            mode_ = mode;
        }
        const auto* party = stock_party_slots(mode);
        const auto* entries = party ? static_cast<UObject* const*>(party->GetData()) : nullptr;
        if (!entries || entries[0] != pawn) {
            clear();
            return {};
        }

        // Copy the checked stock prefix before calling native component getters.
        std::array<UObject*, MaxStockCompanions> supporters{};
        static_assert(MaxStockCompanions + 1 == StockPartySlots);
        std::copy_n(entries + 1, supporters.size(), supporters.begin());
        for (std::size_t index = 0; index < supporters.size(); ++index) {
            auto& slot = slots_[index];
            auto& row = roster_[index];
            auto* actor = usable(supporters[index]) && supporters[index]->IsA(type) ? static_cast<AActor*>(supporters[index]) : nullptr;
            if (!actor || pickup_world(actor) != world || enemy_flag(actor, L"bHidden").value_or(true) ||
                animation_field<std::int32_t>({actor->GetClassPrivate(), actor}, L"Index", L"IntProperty") != static_cast<std::int32_t>(index)) {
                slot = Slot{};
                row = {};
                continue;
            }
            if (slot.actor.Get() != actor) {
                slot = Slot{};
                row = {};
                const auto id = stock_identity(actor);
                if (!stock_companion_id(id)) continue;
                slot.actor = enemy_identity(actor);
                if (slot.actor.Get() != actor) continue;
                if (++generation_ == 0) ++generation_;
                row.stock_id = id;
                row.instance = generation_;
            }
            if (now >= slot.next_outfit) {
                slot.next_outfit = now + OutfitInterval;
                auto outfit = companion_outfit(actor, slot.body);
                if (!outfit.meshes[0].empty() && (!row.assets || !(*row.assets == outfit))) {
                    row.assets = std::make_shared<const CharacterAppearance>(std::move(outfit));
                }
            }
            const auto pose = mesh_pose(actor, slot.body.Get());
            if (!pose) {
                slot = Slot{};
                row = {};
                continue;
            }
            row.pose = *pose;
            sample_action(actor, slot, row);
            sample_effects(actor, slot, row, now);
        }
        return roster_;
    }

    /// Releases cached identities and snapshots on departure, preserving instance uniqueness.
    void clear() {
        roster_ = {};
        slots_ = {};
        mode_ = FWeakObjectPtr{};
        owner_ = nullptr;
        world_ = nullptr;
        next_sample_ = 0;
    }
};
