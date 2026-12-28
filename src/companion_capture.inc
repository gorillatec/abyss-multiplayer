/// Resolves the stock table key to the actual character. Only witnessed rows enter the cache.
std::optional<std::int32_t> database_supporter_character(std::uint16_t id) {
    if (!stock_companion_id(id) || id == 150 || id == 490 || id == 530) return std::nullopt;
    static std::array<std::pair<std::uint16_t, std::int32_t>, 32> rows{}; // Game-thread metadata only.
    static std::size_t next{};
    const auto cached = std::ranges::find_if(rows, [id](const auto& row) { return row.first == id; });
    if (cached != rows.end()) return cached->second;
    const auto character = read_stock_row(L"/Script/MadeInAbyss.MIADatabaseFunctionLibrary:GetMIASupporterInfo",
        L"/Script/MadeInAbyss.MIASupporterInfo", id, [](AnimRow row) {
            return animation_field<std::int32_t>(row, L"CharaID", L"IntProperty");
        });
    if (!character || *character <= 0 || *character > 9999) return std::nullopt;
    rows[next++ % rows.size()] = {id, *character};
    return character;
}

/// Reads one authored soft reference without loading that reference as an arbitrary UObject.
std::string companion_soft_path(AnimRow row, const wchar_t* name) {
    auto* source = row.type->GetPropertyByNameInChain(name);
    auto* library = find(L"/Script/Engine.Default__KismetSystemLibrary");
    auto* convert = function(L"/Script/Engine.KismetSystemLibrary:Conv_SoftObjectReferenceToString", 2, 96, true);
    if (!source || !usable(library) || !convert || convert->GetOuterPrivate() != library->GetClassPrivate()) return {};
    const auto width = source->GetElementSize();
    if (width <= 0 || width > 64 ||
        scalar(row.type, name, L"SoftObjectProperty", width, row.type->GetStructureSize()) != source) return {};
    const auto size = convert->GetParmsSize();
    auto* reference = scalar(convert, L"SoftObjectReference", L"SoftObjectProperty", width, size);
    auto* output = scalar(convert, L"ReturnValue", L"StrProperty", sizeof(FString), size);
    if (!reference || !output) return {};
    alignas(16) std::array<std::byte, 96> frame{};
    reference->InitializeValue_InContainer(frame.data());
    output->InitializeValue_InContainer(frame.data());
    const auto destroy = [reference, output](void* params) {
        output->DestroyValue_InContainer(params);
        reference->DestroyValue_InContainer(params);
    };
    const std::unique_ptr<void, decltype(destroy)> cleanup{frame.data(), destroy};
    reference->CopyCompleteValue(reference->ContainerPtrToValuePtr<void>(frame.data()),
                                 source->ContainerPtrToValuePtr<void>(row.data));
    library->ProcessEvent(convert, frame.data());
    const auto& result = *output->ContainerPtrToValuePtr<FString>(frame.data());
    return result.Len() > 0 && result.Len() <= 192 ?
        item_name(std::wstring_view(*result, static_cast<std::size_t>(result.Len()))) : std::string{};
}

/// Canonical stock character BlendSpace object paths are the only data-table assets executed visually.
bool companion_blend_path(std::string_view path) {
    const auto dot = path.find('.');
    const auto slash = path.rfind('/');
    return path.starts_with("/Game/MadeInAbyss/Characters/") && path.find("/BlendSpaces/") != std::string_view::npos &&
           path.find("//") == std::string_view::npos && path.find("..") == std::string_view::npos &&
           path.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_/.") == std::string_view::npos &&
           dot != std::string_view::npos && dot > slash + 1 && path.substr(slash + 1, dot - slash - 1) == path.substr(dot + 1);
}

/// Gets the stock character's authored locomotion by database ID and caches its checked path.
std::string database_companion_blend(std::int32_t character) {
    static std::array<std::pair<std::int32_t, std::string>, 32> rows{}; // Only copied asset names survive the native query.
    static std::size_t next{};
    const auto cached = std::ranges::find_if(rows, [character](const auto& row) { return row.first == character; });
    if (cached != rows.end()) return cached->second;
    auto path = read_stock_row(L"/Script/MadeInAbyss.MIADatabaseFunctionLibrary:GetMIAModularCharaInfo",
        L"/Script/MadeInAbyss.MIAModularCharaInfo", character, [](AnimRow row) { return companion_soft_path(row, L"IdleBlendSpace"); });
    if (!companion_blend_path(path)) return {};
    rows[next++ % rows.size()] = {character, path};
    return path;
}

/// Accepts stock character/body effect paths only after the caller verifies the authored notify.
bool stock_companion_action_particle(std::string_view path) {
    return path.starts_with("/Game/MadeInAbyss/Effects/Character/") ||
           path.starts_with("/Game/MadeInAbyss/Effects/Common/Blood/");
}

/// Samples visible stock supporters without taking ownership of their actors.
class CompanionCapture {
    friend class CompanionGuards;
    friend class LiveSupport;
    friend class PeerHealthHud;

    /// Mark only our temporary actors before the stock Blueprint registers them with the local Party.
    /// The mark lives on the transient actor, never on a save, class default or global actor list.
    static bool borrowed(AActor* actor, bool mark = false) {
        if (!actor->HasAnyFlags(RF_Transient)) return false;
        auto* field = scalar(actor, L"Tags", L"ArrayProperty", sizeof(FScriptArray), actor->GetClassPrivate()->GetPropertiesSize());
        auto* inner = field ? static_cast<FArrayProperty*>(field)->GetInner() : nullptr;
        if (!inner || inner->GetClass().GetFName().ToString() != L"NameProperty" || inner->GetElementSize() != sizeof(FName)) return false;
        auto* tags = field->ContainerPtrToValuePtr<FScriptArray>(actor);
        const auto* data = static_cast<const FName*>(tags->GetData());
        if (tags->Num() < 0 || tags->Num() > 64 || tags->Num() > tags->Max() || (tags->Num() && !data)) return false;
        static const FName guest(L"AbyssMultiplayer_BorrowedSupporter", FNAME_Add);
        if (tags->Num() && std::find(data, data + tags->Num(), guest) != data + tags->Num()) return true;
        if (!mark || tags->Num() == 64) return false;
        const int i = tags->Add(1, sizeof(FName), alignof(FName));
        static_cast<FName*>(tags->GetData())[i] = guest;
        return true;
    }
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
        FWeakObjectPtr held_mesh{}; // Exact visible stock mesh behind the published tool.
        FWeakObjectPtr locomotion{}; ///< Last active AI blend, even when its path was unsupported.
        std::optional<HeldItemAppearance> pending_grip; // Offsets settle before another descriptor is sent.
        ULONGLONG next_held{};
        ActionCapture action;
        std::array<std::string, 4> action_particles; // The same checked authored bursts the receiver presents.
        ULONGLONG retain_particles_until{}; // Prevents replay of a lingering emitter after the action ends.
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

    /// Discard stale supporters during transitions without resetting the current pawn's sample timer.
    void clear_party() {
        roster_ = {};
        slots_ = {};
        mode_ = FWeakObjectPtr{};
    }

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

    /// Accepts a stock named class only when its cooked family agrees with the database character.
    static bool named_character_class(std::wstring_view path, std::int32_t character) {
        constexpr std::wstring_view Root = L"/Game/MadeInAbyss/Characters/";
        if (!path.starts_with(Root)) return false;
        auto stem = path.substr(Root.size());
        stem = stem.substr(0, stem.find(L'/'));
        if (stem.size() < 5 || stem.size() > 64 ||
            stem.find_first_not_of(L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_") != std::wstring_view::npos) return false;
        std::int32_t code{};
        for (const auto piece : stem.substr(0, 4)) {
            if (piece < L'0' || piece > L'9') return false;
            code = code * 10 + (piece - L'0');
        }
        return code == character && named_class(path, stem);
    }

    /// Reads the native supporter's own identifiers, never the combat dummy's fields.
    static std::uint16_t stock_identity(AActor* actor) {
        const auto character = animation_field<std::int32_t>({actor->GetClassPrivate(), actor}, L"CharaID", L"IntProperty");
        const auto supporter = animation_field<std::int32_t>({actor->GetClassPrivate(), actor}, L"SupporterID", L"IntProperty").value_or(0);
        const auto path = actor->GetClassPrivate()->GetPathName();
        if (supporter > 0 && supporter <= 999) {
            const auto id = static_cast<std::uint16_t>(supporter);
            if (const auto stock = database_supporter_character(id)) {
                if (character == *stock && (path == GenericSupporter || named_character_class(path, *stock))) return id;
                // Stock Riko's named AI archetype may still carry an unset CharaID.
                return id == 1 && *stock == 10 && character == 0 && named_class(path, L"0010Riko") ? id : 0;
            }
        }
        for (const auto& profile : Stock) {
            const bool exact_named = named_class(path, profile.stem);
            if (character != profile.character && !(exact_named && profile.character == 10 && character == 0)) continue;
            const bool story_only = profile.wire == profile.character;
            if ((exact_named && (supporter <= 0 || (!story_only && supporter == profile.wire))) ||
                (path == GenericSupporter && !story_only && supporter == profile.wire)) return profile.wire;
        }
        return 0;
    }

    // Only synthetic guards or builds without a reflected speed getter need this default.
    static constexpr float FallbackSpeed = 420.f;
    static float movement_scale(AActor* actor, const Velocity& v) {
        if (v.x == 0 && v.y == 0 && v.z == 0) return 0.f;
        float limit = FallbackSpeed;
        if (auto* movement = actor ? object_field(actor, L"CharacterMovement") : nullptr; usable(movement)) {
            if (const auto scale = native_float(actor, L"/Script/MadeInAbyss.MIACharacterBase:GetMovementSpeedScale"))
                return std::clamp(*scale, 0.f, 1.f);
            limit = native_float(movement, L"/Script/Engine.MovementComponent:GetMaxSpeed").value_or(FallbackSpeed);
        }
        return std::min(1.f, std::hypot(v.x, v.y, v.z) / std::max(limit, 1.f));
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

    /// Read the same visible, socket-aware outfit as a player. No second scan for named gear.
    static CharacterAppearance companion_outfit(AActor* actor, FWeakObjectPtr& body) {
        const auto look = appearance(actor, actor_pose(actor));
        CharacterAppearance outfit{};
        body = look.source;
        outfit.meshes[0] = mesh_path(look.asset);
        for (std::size_t i = 1; i < look.parts.size(); ++i) outfit.meshes[i] = mesh_path(look.parts[i].asset);
        return outfit;
    }

    /// The AI graph's active locomotion is independent of the character database's portrait blend.
    static void sample_locomotion(AActor* actor, UObject* body, Slot& slot, CompanionSample& row) {
        const bool equipped = stock_menu_flag(actor, L"bWeaponEquipped");
        auto* anim = object_field(actor, L"RefAnimAI");
        if (!anim) anim = object_field(body, L"AnimScriptInstance");
        auto* blend = object_field(anim, equipped ? L"IdleWalkRunWeapon" : L"IdleWalkRun");
        if (!blend) {
            auto* set = object_field(actor, equipped ? L"HumanWeaponSet" : L"HumanBareHandsSet");
            blend = object_field(set, equipped ? L"EquipedIdleWalkRun" : L"IdleWalkRun"); // Retail spelling.
        }
        if (!blend && !equipped) blend = object_field(actor, L"IdleWalkRunAsset");
        if (blend && slot.locomotion.Get() == blend) return;
        slot.locomotion = blend;
        row.locomotion.reset();
        if (!blend) return;
        constexpr std::string_view root = "/Game/MadeInAbyss/Characters/";
        const auto path = item_name(blend->GetPathName());
        if (!companion_blend_path(path)) return;
        const std::string_view key = std::string_view(path).substr(root.size(), path.find('.') - root.size());
        if (valid_companion_locomotion(key)) row.locomotion = std::make_shared<const std::string>(key);
    }

    /// A drawn arrow is a separate stock mesh. Only its visible, mounted state belongs to the tool.
    static void sample_attachment(UObject* tool, CompanionSample& row) {
        const auto* children = tool && row.held_item && row.held_item->skeletal ? effect_children(tool) : nullptr;
        if (children) {
            const auto* items = static_cast<UObject* const*>(children->GetData());
            static const FName mount(L"MuzzleSocket", FNAME_Add);
            for (int i = 0; i < children->Num(); ++i) {
                auto* part = items[i];
                auto* mesh = object_field(part, L"StaticMesh");
                if (!mesh || part->GetOuterPrivate() != tool->GetOuterPrivate() ||
                    animation_field<FName>({part->GetClassPrivate(), part}, L"AttachSocketName", L"NameProperty") != mount ||
                    !visible_part(part)) continue;
                HeldItemAppearance item{};
                item.mesh = item_name(mesh->GetPathName());
                item.socket = "MuzzleSocket";
                if (!stock_item_mesh(item.mesh) || !component_offset(part, tool, mount, item) || !valid_held_item(item)) continue;
                if (!row.attachment || !same_held_visual(*row.attachment, item))
                    row.attachment = std::make_shared<const HeldItemAppearance>(std::move(item));
                return;
            }
        }
        row.attachment.reset();
    }

    /// Samples held equipment independently of movement and reuses its description while the grip is stable.
    static void sample_tool(AActor* actor, Slot& slot, CompanionSample& row, ULONGLONG now) {
        if (now < slot.next_held) return;
        slot.next_held = now + (row.action_animation ? 67 : 100);
        auto* body = slot.body.Get();
        if (!usable(body)) body = object_field(actor, L"Mesh");
        sample_locomotion(actor, body, slot, row);
        UObject* mesh{};
        auto current = usable(body) ? capture_held_item(actor, &mesh, body) : std::nullopt;
        slot.held_mesh = mesh;
        update_held_grip(row.held_item, slot.pending_grip, std::move(current));
        sample_attachment(mesh, row);
    }

    /// Publishes a fresh descriptor only when the stock montage segment restarts or its timing changes.
    static void sample_action(AActor* actor, Slot& slot, CompanionSample& row, ULONGLONG now) {
        const auto current = capture_action(actor);
        if (!current) {
            if (row.action_animation) slot.retain_particles_until = now + 250;
            row.action_animation.reset();
            return;
        }
        // Reg's stock fall montage loops its one section. A wrap is still the same carry.
        static const FName reg_fall(L"AM_0025_Jump_Loop", FNAME_Add);
        const bool falling = row.stock_id == 2 && current->montage->GetNamePrivate() == reg_fall;
        if (slot.action.update(*current, row.action_animation, falling)) {
            ActionPlayback marked; // Decode the render-only notifies once, without starting their original events.
            marked.length = action_length(current->sequence).value_or(0.0f);
            if (marked.length > 0.0f) read_action_particles(marked, current->sequence, *row.action_animation, false, stock_companion_action_particle);
            for (std::size_t index = 0; index < slot.action_particles.size(); ++index) {
                slot.action_particles[index] = std::move(marked.particles[index].effect.asset);
            }
        }
    }

    /// Observes only this companion's stock body attachments and confirmed native hit contacts.
    static void sample_effects(AActor* actor, Slot& slot, CompanionSample& row, ULONGLONG now) {
        if (now < slot.next_effect) return;
        slot.next_effect = now + (row.action_animation ? SampleInterval : 100);
        auto* body = object_field(actor, L"Mesh");
        auto* anchor = slot.body.Get();
        if (!usable(anchor)) anchor = body;
        auto* tool = row.held_item ? slot.held_mesh.Get() : nullptr;
        if (tool && !visible_part(tool)) tool = nullptr;
        auto* item = usable(tool) ? tool->GetOuterPrivate() : nullptr;
        auto* root = item ? object_field(item, L"RootComponent") : nullptr;
        if (!root || root->GetOuterPrivate() != item) root = tool;
        EffectCapture current;
        current.serial = slot.observed.serial;
        for (auto& contact : slot.contacts) {
            if (now >= contact.expires) contact = {};
            if (!contact.effect) continue;
            current.active[current.count++].details = contact.effect;
        }
        if (row.action_animation) collect_trails(body, tool, active_trails(body), slot.observed, current);
        auto* pawn_root = object_field(actor, L"RootComponent");
        collect_effects(pawn_root && pawn_root->GetOuterPrivate() == actor ? pawn_root : body, anchor, root,
                        EffectAnchor::body, slot.observed, current);
        if (tool) collect_effects(root, tool, nullptr, EffectAnchor::held_item, slot.observed, current);
        if (!slot.observed.replace(std::move(current))) return;
        row.effects.reset();
        if (slot.observed.count) {
            auto effects = std::make_shared<CharacterEffects>();
            for (std::size_t index = 0; index < slot.observed.count; ++index) {
                const auto& detail = *slot.observed.active[index].details;
                // The verified damage event owns contact blood. Other attached injury emitters remain independent.
                const bool authored = (row.action_animation || now < slot.retain_particles_until) &&
                    std::ranges::find(slot.action_particles, detail.asset) != slot.action_particles.end();
                if (!authored &&
                    (detail.asset != StockHumanHitBlood || !slot.observed.active[index].component.address)) {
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
    /// Resolves the recorded stock identity consistently for the companion renderer.
    static std::int32_t character_for_display(std::uint16_t id) {
        if (const auto character = database_supporter_character(id)) return *character;
        const auto fallback = std::ranges::find(Stock, id, &Identity::wire);
        return fallback == std::end(Stock) ? 0 : fallback->character;
    }

    /// Matches a previously discovered genuine native local supporter still in its assigned Party slot.
    bool owns(const UObject* actor) const { return owned_slot(actor).has_value(); }

    /// The already sampled local party, including the current action of each living supporter.
    const CompanionRoster& roster() const { return roster_; }

    /// Copies the native Party slot identity before the stock companion finishes its death event.
    bool describe_death(const UObject* actor, BirdBody& body) const {
        const auto slot = owned_slot(actor);
        if (!slot || !roster_[*slot].instance || !roster_[*slot].assets) return false;
        body.companion_slot = static_cast<std::uint8_t>(*slot + 1);
        body.companion_instance = roster_[*slot].instance;
        body.assets = roster_[*slot].assets;
        return true;
    }

    /// Resolves only a living roster identity that still occupies its original native Party slot.
    AActor* party_pawn(std::uint8_t slot, std::uint32_t instance) const {
        if (!slot || slot > slots_.size() || !instance || roster_[slot - 1].instance != instance) return nullptr;
        auto* actor = static_cast<AActor*>(slots_[slot - 1].actor.Get());
        return usable(actor) && owned_slot(actor) == static_cast<std::size_t>(slot - 1) ? actor : nullptr;
    }

    /// A spawn-manager query must belong to a living local supporter and a pawn this viewer parked.
    bool reject_parked_enemy(AActor* ally, AActor* target, UWorld* world, const GuestEnemyView& view) const {
        if (!world || world_ != world || !usable(ally) || ally->GetWorld() != world ||
            !view.parked_target(target, world)) return false;
        const auto slot = owned_slot(ally);
        if (!slot || !roster_[*slot].instance || !roster_[*slot].capsule || borrowed(ally) ||
            enemy_flag(ally, L"bIsDisabled") != false || enemy_flag(ally, L"bHidden") != false) return false;
        auto* ai = object_field(ally, L"Controller");
        return ai && ai->GetWorld() == world && object_field(ai, L"Pawn") == ally;
    }

    /// Native behavior services can bypass a reflected query. Never replace the target with a visual actor.
    void release_parked_targets(AActor* player, UWorld* world, const GuestEnemyView& view, ULONGLONG now) const {
        if (owner_ != player || world_ != world || !view.count() || next_sample_ != now + SampleInterval) return;
        for (std::size_t i = 0; i < roster_.size(); ++i) {
            const auto& row = roster_[i];
            if (!row.instance || !row.capsule) continue;
            const auto slot = static_cast<std::uint8_t>(i + 1);
            auto* ally = party_pawn(slot, row.instance);
            if (!ally || ally->GetWorld() != world || borrowed(ally) ||
                enemy_flag(ally, L"bIsDisabled") != false || enemy_flag(ally, L"bHidden") != false) continue;
            auto* ai = object_field(ally, L"Controller");
            if (!ai || ai->GetWorld() != world || object_field(ai, L"Pawn") != ally) continue;
            auto* target = PlayerZeroEnemyTargets::blackboard_target(ai).value_or(nullptr);
            if (!view.parked_target(target, world)) continue;
            // A stock draw or stow montage is not an attack. The clip comes from this tick's local sample.
            const std::string_view clip = row.action_animation ? std::string_view(row.action_animation->asset) : std::string_view{};
            const bool changing_weapon = (clip.ends_with("_Equip") || clip.ends_with("_Unequip")) && action_sound_weapon(clip);
            if (!changing_weapon && !PlayerZeroEnemyTargets::between_attacks(ally)) continue;
            if (party_pawn(slot, row.instance) == ally && object_field(ally, L"Controller") == ai &&
                object_field(ai, L"Pawn") == ally && PlayerZeroEnemyTargets::blackboard_target(ai) == target)
                PlayerZeroEnemyTargets::blackboard_target(ai, nullptr, true);
        }
    }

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
        effect.asset = StockHumanHitBlood;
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
    CompanionRoster sample(AActor* pawn, ULONGLONG now, std::span<const FWeakObjectPtr> suspended = {}) {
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
            clear_party();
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
            clear_party();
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
            // Preserve the original slot identity only while this exact supporter is paused for its host binding.
            if (actor && index < suspended.size() && suspended[index].Get() == actor && slot.actor.Get() == actor &&
                actor->GetWorld() == world && row.instance && row.stock_id) continue;
            if (!actor || borrowed(actor) || pickup_world(actor) != world || enemy_flag(actor, L"bHidden").value_or(true) ||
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
            row.pose.stride.speed = movement_scale(actor, row.pose.velocity);
            // Keep the stock death animation visible while withdrawing its movement and grab target.
            if (!actor->GetActorEnableCollision() || !PeerHealthHud::living(actor)) row.capsule.reset();
            else if (!row.capsule) row.capsule = RemotePlayerCollision::measure(actor, row.pose);
            sample_action(actor, slot, row, now);
            sample_tool(actor, slot, row, now);
            sample_effects(actor, slot, row, now);
        }
        return roster_;
    }

    /// Releases cached identities and snapshots on departure, preserving instance uniqueness.
    void clear() {
        clear_party();
        owner_ = nullptr;
        world_ = nullptr;
        next_sample_ = 0;
    }
};
