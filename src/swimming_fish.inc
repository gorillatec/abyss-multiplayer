/// Swimming fish are stock ACharacters outside MIAEnemyBase. Use only the remaining
/// slots in the map's existing pose feed. Caught fish still belong to the fishing game.
class SwimmingFish {
    struct Swimmer {
        FWeakObjectPtr actor;
        std::uint32_t id;
    };
    std::vector<Swimmer> swimming_;
    std::vector<Swimmer> hidden_;
    ULONGLONG next_check_{}, next_search_{};

    template<class Visit>
    static void visit(AActor* player, UWorld* world, Visit each) {
        for_each_stock_actor(player, world, L"/Script/MadeInAbyss.MIAFishBase", [&](AActor* actor) {
            if (enemy_flag(actor, L"bCaught") != false || enemy_flag(actor, L"bEating") != false ||
                !actor->GetClassPrivate()->GetPathName().starts_with(L"/Game/MadeInAbyss/Fishes/AI/BP_2")) return;
            auto* body = object_field(actor, L"Mesh");
            auto* mesh = object_field(body, L"SkeletalMesh");
            if (!mesh) return;
            auto path = item_name(mesh->GetPathName());
            if (stock_fish_mesh(path)) each(actor, body, std::move(path));
        });
    }

public:
    void capture(AActor* player, UWorld* world, const std::vector<RemotePlayer>& observers,
                 EnemyView& view, std::uint32_t& next_id, ULONGLONG now) {
        if (now < next_search_ || observers.empty() || view.enemies.size() >= MaxSharedEnemies) return;
        const auto first = view.enemies.size();
        std::erase_if(swimming_, [](const Swimmer& s) { return !usable(s.actor.Get()); });
        visit(player, world, [&](AActor* actor, UObject* body, std::string mesh) {
            if (view.enemies.size() >= MaxSharedEnemies || enemy_flag(actor, L"bHidden") != false || !visible_part(body)) return;
            std::array<float, 3> p{}, r{}, scale{};
            if (!components(body, L"/Script/Engine.SceneComponent:K2_GetComponentLocation", p) ||
                !components(body, L"/Script/Engine.SceneComponent:K2_GetComponentRotation", r) ||
                !components(body, L"/Script/Engine.SceneComponent:K2_GetComponentScale", scale) ||
                !std::ranges::all_of(scale, [&](float s) {
                    return s >= .01f && s <= 2.5f && std::abs(s - scale[0]) < .001f;
                })) return;
            const Pose pose{p[0], p[1], p[2], r[1]};
            if (!finite(pose) || std::ranges::none_of(observers, [&](const RemotePlayer& peer) {
                return peer.map == view.map && loot_distance_squared(pose, peer.pose) < LootViewRangeCm * LootViewRangeCm;
            })) return;
            auto found = std::ranges::find_if(swimming_, [actor](const Swimmer& s) { return s.actor.Get() == actor; });
            if (found == swimming_.end()) {
                const auto id = enemy_identity(actor);
                if (id.Get() != actor || swimming_.size() >= MaxSharedEnemies || next_id == UINT32_MAX) return;
                swimming_.push_back({id, ++next_id});
                found = std::prev(swimming_.end());
            }
            // The existing pose feed uses 1/1 as an alive flag. There is no gauge or hit target.
            view.enemies.push_back({found->id, std::move(mesh), pose, {1.f, 1.f}});
            view.enemies.back().swim_scale = static_cast<std::uint8_t>(std::lround(scale[0] * 100.f));
        });
        if (view.enemies.size() == first) next_search_ = now + 1000;
        std::erase_if(swimming_, [&](const Swimmer& s) {
            return std::none_of(view.enemies.begin() + first, view.enemies.end(), [&](const auto& row) { return row.id == s.id; });
        });
    }

    /// Only mask stock duplicates for which a matching display actually exists locally.
    template<class Displayed>
    void reconcile(AActor* player, UWorld* world, const EnemyView& view, ULONGLONG now, Displayed displayed) {
        if (now < next_check_) return;
        next_check_ = now + 200;
        std::vector<const EnemyVisual*> pending;
        for (const auto& row : view.enemies)
            if (stock_fish_mesh(row.mesh) && displayed(row.id)) pending.push_back(&row);
        if (pending.empty() && hidden_.empty()) return;

        // Adjacent schools of the same species can stream in independently. Keep existing
        // pairs stable as they swim past each other, then match each new arrival only once.
        struct Candidate { FWeakObjectPtr actor; std::string mesh; Pose pose; };
        std::vector<Candidate> local;
        std::vector<Swimmer> next;
        if (!pending.empty()) visit(player, world, [&](AActor* actor, UObject*, std::string mesh) {
            const auto old = std::ranges::find_if(hidden_, [actor](const auto& h) { return h.actor.Get() == actor; });
            if (old != hidden_.end()) {
                const auto pair = std::ranges::find_if(pending, [&](auto* row) { return row->id == old->id && row->mesh == mesh; });
                if (pair != pending.end()) {
                    next.push_back(*old);
                    pending.erase(pair);
                    return;
                }
            } else if (enemy_flag(actor, L"bHidden") != false) return;
            const auto id = enemy_identity(actor);
            if (id.Get() == actor) local.push_back({id, std::move(mesh), actor_pose(actor)});
        });
        for (auto* row : pending) {
            auto match = local.end();
            float closest = LootViewRangeCm * LootViewRangeCm;
            for (auto it = local.begin(); it != local.end(); ++it) {
                if (it->mesh != row->mesh) continue;
                const auto distance = loot_distance_squared(row->pose, it->pose);
                if (distance < closest) { match = it; closest = distance; }
            }
            if (match == local.end()) continue;
            next.push_back({match->actor, row->id});
            local.erase(match);
        }
        for (const auto& pair : next) {
            auto* fish = static_cast<AActor*>(pair.actor.Get());
            if (usable(fish) && enemy_flag(fish, L"bHidden") == false) fish->SetActorHiddenInGame(true);
        }
        for (const auto& old : hidden_) {
            auto* fish = static_cast<AActor*>(old.actor.Get());
            if (usable(fish) && std::ranges::none_of(next, [fish](const auto& h) { return h.actor.Get() == fish; }))
                fish->SetActorHiddenInGame(false);
        }
        hidden_.swap(next);
    }

    void clear() {
        for (const auto& old : hidden_) if (auto* fish = static_cast<AActor*>(old.actor.Get()); usable(fish))
            fish->SetActorHiddenInGame(false);
        hidden_.clear();
        swimming_.clear();
        next_check_ = next_search_ = 0;
    }

    static bool animate(UObject* body, UObject* mesh, std::string_view path) {
        const auto family = path.substr(0, path.find("/Meshes/"));
        const auto number = family.substr(family.rfind('/') + 1, 4);
        const auto gait = number == "2120" || number == "2140" ? "_IdleWalk" : "_IdleSwim";
        const auto name = "BS_" + std::string(number) + gait;
        const auto asset = std::string(family) + "/Animations/" + name + "." + name;
        auto* blend = load_typed_asset(asset, L"/Script/Engine.BlendSpace1D", L"BlendSpace1D");
        return blend && object_field(blend, L"Skeleton") == object_field(mesh, L"Skeleton") &&
               play(body, blend) && set_blend_input(body, 0.5f);
    }
};
