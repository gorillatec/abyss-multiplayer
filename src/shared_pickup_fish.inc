    /// Identifies the stock fillet actor produced by fishing.
    static constexpr auto FilletClass =
        L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_FishOnGround.BP_GM_FishOnGround_C";

    /// A caught fish owned by the current world and ready for its stock interaction.
    struct FilletPickup {
        UObject* body{}; // Authored fish SkeletalMeshComponent, including the active pose.
        std::string mesh; // Verified retail fish asset, independent of any enemy roster.
        std::int32_t fish{}; // Live stock FishNo used by the Blueprint's GetItems roll.
    };

    /// Restricts the stock reward path to a real, unstarted fishing result in this world.
    static std::optional<FilletPickup> fish_on_ground(AActor* actor, bool require_available = true) {
        if (!usable(actor) || !usable(actor->GetWorld()) || actor->HasAnyFlags(RF_WasLoaded) ||
            actor->GetClassPrivate()->GetPathName() != FilletClass || stock_number(actor, L"InteractionPhase") != 0 ||
            object_field(actor, L"InteractingCharacter")) return std::nullopt;
        const auto fish = stock_number(actor, L"FishNo");
        if (!fish || *fish < 2010 || *fish > 2170 || *fish % 10) return std::nullopt; // Retail DT_FishInfomation rows.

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

    /// Keeps the completed phase and uses the fish Blueprint's normal terminal actor destruction.
    static bool consume_fish(AActor* actor) {
        if (!fish_on_ground(actor)) return false;
        auto* phase = stock_integer(actor, L"InteractionPhase");
        if (!phase || *phase != 0) return false;
        const auto prior = hide(actor, false); // The exact phase gate also disallows stale stock interaction input.
        if (!prior) return false;
        *phase = 2; // The Blueprint marks a successful fillet with this phase before actor cleanup.
        actor->K2_DestroyActor();
        if (!usable(prior->actor.Get())) return true;
        *phase = 0;
        restore(*prior);
        return false;
    }
