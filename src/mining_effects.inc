    /// Keep weak placement identities from the existing census. Never search the world for an impact.
    struct MineSite {
        FWeakObjectPtr actor;
        std::uint8_t last_stage{};
        ULONGLONG retry_until{};
    };
    std::unordered_map<int, MineSite> effect_sites_;
    std::vector<SceneCue> mining_events_;
    struct BreakSound { FWeakObjectPtr source; ULONGLONG when; ActionSound cue; };
    std::vector<BreakSound> break_sounds_;

    MineSite& remember_mine(AActor* actor, const MiningNode& node) {
        auto& site = effect_sites_[node.index];
        if (site.actor.Get() != actor) site = {enemy_identity(actor)};
        return site;
    }

    /// The actor's RockAnimations array determines the exact local stone or crystal sequence.
    static UObject* rock_clip(AActor* actor, int stage) {
        if (!usable(actor) || stage < 1 || stage > 8) return nullptr;
        const auto* list = stock_array_view(actor, L"RockAnimations", L"ObjectProperty", sizeof(UObject*));
        if (!list || list->Num() < stage || list->Num() > 8) return nullptr;
        auto* asset = static_cast<UObject* const*>(list->GetData())[stage - 1];
        return usable(asset) && asset->GetClassPrivate() == find(L"/Script/Engine.AnimSequence") &&
            asset->GetPathName().starts_with(L"/Game/MadeInAbyss/Maps/Gimmicks/005/Animations/A_GM_Mining") ? asset : nullptr;
    }

    /// A locally executed stock hit already played here. Forward just its placement and stage.
    void mining_contact(AActor* actor, MapId map, int index, int stage) {
        if (index <= 0 || index >= GlassRockIndexBit || !map || !rock_clip(actor, stage) ||
            mining_events_.size() >= MaxSceneCues) return;
        auto found = effect_sites_.find(index);
        if (found == effect_sites_.end() || found->second.actor.Get() != actor) return;
        auto& site = found->second;
        if (site.last_stage == stage) return;
        site.last_stage = static_cast<std::uint8_t>(stage);
        site.retry_until = 0;
        mining_events_.push_back({SceneCueKind::mine, map, actor_pose(actor),
                                  static_cast<std::uint16_t>(index), site.last_stage});
    }

    /// Both Blueprint families call PlayAnimation on RockSkeletalMeshLogic at contact.
    void sample_impact(AActor* actor, const MiningNode& node, MapId map, MineSite& site) {
        auto* body = object_field(actor, L"RockSkeletalMeshLogic");
        if (!body || body->GetOuterPrivate() != actor ||
            !native_bool(body, L"/Script/Engine.SkeletalMeshComponent:IsPlaying")) return;
        auto* graph = animation_object(body, L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance");
        auto* single = static_cast<UClass*>(find(L"/Script/Engine.AnimSingleNodeInstance"));
        if (!graph || !usable(single) || !graph->IsA(single)) return;
        auto* clip = animation_object(graph, L"/Script/Engine.AnimSingleNodeInstance:GetAnimationAsset");
        if (!clip) return;
        for (int stage = 1; stage <= node.terminal_count; ++stage) {
            if (clip != rock_clip(actor, stage)) continue;
            site.retry_until = 0;
            mining_contact(actor, map, node.index, stage);
            return;
        }
    }

    /// Observe an in-progress interaction during the regular scan as well as the native callback.
    void watch_mine(AActor* actor, const MiningNode& node, AActor* player, MapId map) {
        auto& site = remember_mine(actor, node);
        if (object_field(actor, L"InteractingCharacter") == player)
            sample_impact(actor, node, map, site);
    }

public:
    /// Capture the validated site during the callback, then read the finished animation binding on tick.
    void on_mining_hit(UObject* receiver, UFunction* call, const FWeakObjectPtr& controlled, UWorld* world) {
        static const FName hit(L"OnGimmickHit", FNAME_Add);
        if (!call || call->GetNamePrivate() != hit) return;
        auto* player = static_cast<AActor*>(controlled.Get());
        if (!usable(receiver) || !usable(player) ||
            player->GetWorld() != world || object_field(receiver, L"InteractingCharacter") != player) return;
        auto* base = static_cast<UClass*>(find(GimmickClass));
        if (!usable(base) || !receiver->IsA(base) || receiver->GetFunctionByNameInChain(L"OnGimmickHit") != call) return;
        auto* actor = static_cast<AActor*>(receiver);
        const auto node = mining_node(actor, world);
        if (!node || node->index >= GlassRockIndexBit) return;
        remember_mine(actor, *node).retry_until = game_time_ms() + 220;
        pending_site_ = node->index;
    }

    /// Play approved presentation notifies only. Never execute interaction or reward Blueprint callbacks.
    bool show_mining(const SceneCue& cue, UWorld* world, ULONGLONG now) {
        const auto it = effect_sites_.find(cue.node);
        if (it == effect_sites_.end()) return false;
        auto* actor = static_cast<AActor*>(it->second.actor.Get());
        if (!usable(actor) || pickup_world(actor) != world || loot_distance_squared(cue.position, actor_pose(actor)) > 100.f * 100.f)
            return false;
        auto* clip = rock_clip(actor, cue.stage);
        auto* body = object_field(actor, L"RockSkeletalMeshLogic");
        if (!clip || !body || body->GetOuterPrivate() != actor) return false;
        const auto rows = animation_rows({clip->GetClassPrivate(),clip}, L"Notifies", L"/Script/Engine.AnimNotifyEvent", 16);
        bool played{};
        for (int i = 0; i < rows.count; ++i) {
            const auto row = rows.row(i);
            auto* notify = animation_field<UObject*>(row, L"Notify", L"ObjectProperty").value_or(nullptr);
            if (!usable(notify) || notify->GetOuterPrivate() != clip) continue;
            const AnimRow data{notify->GetClassPrivate(),notify};
            const auto type = data.type->GetPathName();
            if (type == L"/Script/Engine.AnimNotify_PlayParticleEffect") {
                auto* asset = object_field(notify,L"PSTemplate");
                if (!asset || !asset->GetPathName().starts_with(L"/Game/MadeInAbyss/Effects/Map/Gimmick/GM_Mining/")) continue;
                const auto socket = animation_field<FName>(data,L"SocketName",L"NameProperty").value_or(FName{});
                const auto offset = animation_field<std::array<float,3>>(data,L"LocationOffset",L"StructProperty");
                ItemTransform transform{};
                if (!offset || !item_world_transform(body, socket, transform)) continue;
                const auto point = effect_position(transform,*offset);
                if (spawn_stock_particle(actor, item_name(asset->GetPathName()), point, {})) played = true;
            } else if (type.ends_with(L"/AN_PlayGimmickSe.AN_PlayGimmickSe_C") && break_sounds_.size() < MaxSceneCues) {
                auto* bank = object_field(notify,L"Bank");
                const auto at = action_notify_time(row,0.f,action_length(clip).value_or(0.f));
                if (bank && at && *at <= .5f && bank->GetPathName().starts_with(L"/Game/MadeInAbyss/Sounds/SeGimmick/")) {
                    break_sounds_.push_back({it->second.actor, now + static_cast<ULONGLONG>(*at * 1000), {item_name(bank->GetPathName())}});
                    played = true; // An emitter miss must not queue the same break sound on every retry.
                }
            }
        }
        return played;
    }

    template<class Emit>
    void update_impacts(UWorld* world, MapId map, ULONGLONG now, Emit emit) {
        if (pending_site_) {
            auto site = effect_sites_.find(pending_site_);
            if (site != effect_sites_.end() && site->second.retry_until > now) {
                auto* actor = static_cast<AActor*>(site->second.actor.Get());
                const auto node = mining_node(actor, world);
                if (node && node->index == pending_site_) sample_impact(actor, *node, map, site->second);
            }
            if (site == effect_sites_.end() || site->second.retry_until <= now) pending_site_ = 0;
        }
        for (const auto& event : mining_events_) if (event.map == map) emit(event);
        mining_events_.clear();
        std::erase_if(break_sounds_, [&](const auto& sound) {
            if (now < sound.when) return false;
            auto* actor = static_cast<AActor*>(sound.source.Get());
            if (usable(actor) && pickup_world(actor) == world && now - sound.when < 180)
                play_action_sound(actor,sound.cue);
            return true;
        });
    }

    void clear_impacts() {
        effect_sites_.clear();
        mining_events_.clear();
        break_sounds_.clear();
        pending_site_ = 0;
    }

private:
    int pending_site_{}; // Only one native interaction can own this player's hands.
