    /// Identifies the stock fillet actor produced by fishing.
    static constexpr auto FilletClass =
        L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_FishOnGround.BP_GM_FishOnGround_C";

    /// A caught fish owned by the current world and ready for its stock interaction.
    struct FilletPickup {
        UObject* body{}; // Authored fish SkeletalMeshComponent, including the active pose.
        std::string mesh; // Verified retail fish asset, independent of any enemy roster.
        std::int32_t fish{}; // Live stock FishNo used by the Blueprint's GetItems roll.
    };

    /// Copy the single TArray<int32> return value. The engine allocator frees it on scope exit.
    static std::vector<std::int32_t> fish_catalog() {
        auto* library = find(L"/Script/MadeInAbyss.Default__MIADatabaseFunctionLibrary");
        auto* call = function(L"/Script/MadeInAbyss.MIADatabaseFunctionLibrary:GetFishList", 1, sizeof(FScriptArray), true);
        if (!usable(library) || !call || call->GetOuterPrivate() != library->GetClassPrivate()) return {};
        auto* out = scalar(call, L"ReturnValue", L"ArrayProperty", sizeof(FScriptArray), call->GetParmsSize());
        if (!out || !out->HasAnyPropertyFlags(CPF_ReturnParm)) return {};
        auto* inner = static_cast<FArrayProperty*>(out)->GetInner();
        if (!inner || inner->GetArrayDim() != 1 || inner->GetElementSize() != sizeof(std::int32_t) ||
            inner->GetClass().GetFName().ToString() != L"IntProperty") return {};

        FScriptArray result{};
        library->ProcessEvent(call, &result);
        const auto count = result.NumUnchecked();
        const auto* first = static_cast<const std::int32_t*>(result.GetData());
        if (!first || count <= 0 || count > result.Max() || count > 4096) return {};
        std::vector<std::int32_t> ids;
        ids.reserve(count);
        for (int i = 0; i < count; ++i) {
            if (first[i] > 0) ids.push_back(first[i]);
        }
        std::sort(ids.begin(), ids.end());
        ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
        return ids;
    }

    /// Game thread only. Retry while the database loads and discard the copy on world travel.
    static bool known_fish(UWorld* world, std::int32_t id) {
        static FWeakObjectPtr catalog_world;
        static std::vector<std::int32_t> ids;
        static ULONGLONG retry_at{};
        if (!world || id <= 0) return false;
        if (catalog_world.Get() != world) {
            catalog_world = world;
            ids.clear();
            retry_at = 0;
        }
        if (ids.empty()) {
            const auto now = game_time_ms();
            if (now < retry_at) return false;
            retry_at = now + 1000;
            ids = fish_catalog();
        }
        return std::binary_search(ids.begin(), ids.end(), id);
    }

    /// Restricts the stock reward path to a real, unstarted fishing result in this world.
    static std::optional<FilletPickup> fish_on_ground(AActor* actor, bool require_available = true) {
        if (!usable(actor) || !usable(actor->GetWorld()) || actor->HasAnyFlags(RF_WasLoaded) ||
            actor->GetClassPrivate()->GetPathName() != FilletClass || stock_number(actor, L"InteractionPhase") != 0 ||
            object_field(actor, L"InteractingCharacter")) return std::nullopt;
        const auto fish = stock_number(actor, L"FishNo");
        if (!fish || !known_fish(actor->GetWorld(), *fish)) return std::nullopt;

        auto* body = object_field(actor, L"SkeletalMesh");
        auto* body_type = static_cast<UClass*>(find(MeshComponentClass));
        auto* asset = object_field(body, L"SkeletalMesh");
        auto* asset_type = static_cast<UClass*>(find(L"/Script/Engine.SkeletalMesh"));
        if (!body || body->GetOuterPrivate() != actor || !usable(body_type) || !body->IsA(body_type) ||
            !asset || !usable(asset_type) || !asset->IsA(asset_type)) return std::nullopt;
        auto mesh = item_name(asset->GetPathName());
        if (!stock_fish_mesh(mesh)) return std::nullopt;
        if (require_available) {
            auto* collision = object_field(actor, L"InteractionCollision");
            auto* sphere = static_cast<UClass*>(find(L"/Script/Engine.SphereComponent"));
            const auto enabled = collision && usable(sphere) && collision->IsA(sphere) && collision->GetOuterPrivate() == actor ?
                mining_collision(collision) : std::nullopt; // The same native primitive enum used by mining.
            if (!enabled || (*enabled != 1 && *enabled != 3) || !interactable(actor) || !visible_part(body)) return std::nullopt;
        }
        return FilletPickup{body, std::move(mesh), *fish};
    }

    /// Starts the stock fish fade and preserves the cut tail without awarding items to the host.
    static bool consume_fish(AActor* actor) {
        if (!fish_on_ground(actor)) return false;
        auto* phase = stock_integer(actor, L"InteractionPhase"); // Stock phase 2 ends normal cut input.
        auto* enabled = static_cast<FBoolProperty*>(scalar(actor, L"bInteractable", L"BoolProperty", 1,
                                                          actor->GetClassPrivate()->GetPropertiesSize()));
        auto* fade = actor->GetFunctionByNameInChain(L"FishFadeOut"); // This Blueprint entry only plays its timeline.
        auto* timeline = object_field(actor, L"Timeline_FadeOut");
        auto* timeline_class = find(L"/Script/Engine.TimelineComponent");
        auto* lifespan = function(L"/Script/Engine.Actor:SetLifeSpan", 1, 8);
        auto* duration = lifespan ? scalar(lifespan, L"InLifespan", L"FloatProperty", sizeof(float),
                                           lifespan->GetParmsSize()) : nullptr;
        if (!phase || *phase != 0 || !enabled || !usable(fade) || fade->GetOuterPrivate() != actor->GetClassPrivate() ||
            fade->GetNumParms() || fade->GetParmsSize() || !timeline || !usable(timeline_class) ||
            timeline->GetClassPrivate() != timeline_class || timeline->GetOuterPrivate() != actor ||
            native_float(timeline, L"/Script/Engine.TimelineComponent:GetTimelineLength") != 1.0f || !duration) return false;

        *phase = 2;
        enabled->SetPropertyValueInContainer(actor, false);
        actor->SetActorEnableCollision(false);
        actor->SetActorTickEnabled(false); // Its interaction tick expects a local cutting pawn. The component ticks separately.
        actor->ProcessEvent(fade, nullptr);
        alignas(8) std::array<std::byte, 8> frame{};
        *duration->ContainerPtrToValuePtr<float>(frame.data()) = MaxFishFadeMs / 1000.0f;
        actor->ProcessEvent(lifespan, frame.data()); // Retire at the end of the stock cut tail.
        return true;
    }
