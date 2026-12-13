    struct HelpRequest {
        PeerId peer{};
        std::uint32_t appearance{}, token{};
    };
    // The network pump exchanges values only. Actor and input leases stay on the game thread.
    std::optional<HelpRequest> help_request;
    std::uint32_t help_approved{};
    std::vector<RemotePlayer> guardian_parties, guardian_updates;
    CompanionGuards companion_guards;
    RescuePose rescue_pose;
    std::uint32_t rescue_serial{};
    ULONGLONG rescue_expires{};
    bool finishing_rescue{};

    /// Remove only the stock death tag set by the lethal hit we just deferred.
    static bool death_tag(AActor* player, bool dying) {
        const auto current = checkpoint_player_tag(player, L"State.Death");
        if (!current || *current == dying) return current.has_value();
        auto* call = function(dying ? L"/Script/MadeInAbyss.MIACharacterBase:AddGameplayTag" :
            L"/Script/MadeInAbyss.MIACharacterBase:RemoveGameplayTag", 1, 16);
        auto* tag = call ? scalar(call, L"Tag", L"StructProperty", sizeof(FName), call->GetParmsSize()) : nullptr;
        const FName state(L"State.Death", FNAME_Find);
        if (!tag || state == FName{} || !player->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return false;
        alignas(16) std::array<std::byte, 16> frame{};
        *tag->ContainerPtrToValuePtr<FName>(frame.data()) = state;
        player->ProcessEvent(call, frame.data());
        return checkpoint_player_tag(player, L"State.Death") == dying;
    }
    bool rescue_allowed{};
    bool rescue_consumed{};

    /// A named rescue belongs to one controlled pawn, map visit and knockdown.
    void release_rescue(AActor* player, bool stand) {
        if (!downed()) return;
        rescue_id = 0;
        if (stand) native_server_save.block_defeat(nullptr);
        rescue_expires = 0;
        rescue_pose.release(player, stand);
        next_health_sample = next_action_sample = next_live_sample = 0;
        const std::lock_guard lock(mailbox);
        help_approved = 0;
    }

    /// Intercept the first lethal callback before BP_PlayerLogic starts its death sequencer.
    bool begin_rescue(AActor* player) {
        if (finishing_rescue || downed() || !rescue_allowed || !session_running.load() ||
            !map || !supported_level(level) || native_server_save.loading() || stock_hud_hidden) return false;
        {
            const std::lock_guard lock(mailbox);
            if (player_death || restore_request || spawn_role == SpawnRole::idle ||
                std::none_of(desired.begin(), desired.end(), [&](const auto& peer) {
                    return peer.map == map && peer.peer && peer.appearance && peer.combat_alive && !peer.downed;
                })) return false;
        }
        const auto hp = native_float(player, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth");
        auto* status = status_manager(player);
        if (!status || !hp || *hp > 0 || !rescue_pose.movement.acquire(player, true)) return false;
        if (++rescue_serial == 0) ++rescue_serial;
        rescue_id = rescue_serial;
        rescue_expires = game_time_ms() + RescueWindowMs;
        if (!recover_life(status, RescueHealth - *hp) || !PeerHealthHud::living(player)) {
            release_rescue(player, false);
            return false;
        }
        native_server_save.block_defeat(world_hint);
        death_tag(player, false);
        cancel_loot_action();
        if (carrying_bird && grip.victim == pvp_local_id && !grip.companion_slot && !updating_birds) release_bird(true);
        next_health_sample = next_action_sample = 0;
        if (log) log("Teammate rescue window opened for 10 seconds with 30 HP.");
        return true;
    }

    /// Process the real pawn's remaining hit points before accepting any late approval.
    bool update_rescue(AActor* player, ULONGLONG now) {
        if (!downed()) return false;
        if (!session_running.load() || !rescue_pose.movement.owns(player)) {
            release_rescue(player, false);
            return false;
        }
        const auto health = native_float(player, L"/Script/MadeInAbyss.MIACharacterBase:GetHealth");
        if (!health) return false;
        if (*health <= 0 || now >= rescue_expires) {
            finishing_rescue = true;
            release_rescue(player, false);
            if (*health > 0) recover_life(status_manager(player), -*health);
            // RecoveryLife can exhaust the gauge without invoking the Blueprint event.
            if (!retry_snapshot() && PeerHealthHud::dead(player) == true) {
                death_tag(player, true);
                auto* died = player->GetFunctionByNameInChain(L"BP_OnDied");
                if (usable(died) && !died->GetNumParms() && !died->GetParmsSize()) player->ProcessEvent(died, nullptr);
            }
            finishing_rescue = false;
            if (log) log("Teammate rescue ended. Returned to the stock death sequence.");
            return true;
        }
        bool rescued{};
        {
            const std::lock_guard lock(mailbox);
            rescued = std::exchange(help_approved, 0u) == rescue_id;
        }
        if (rescued) {
            release_rescue(player, true);
            relayed_death_enemy_ = 0;
            relayed_death_pawn_ = FWeakObjectPtr{};
            if (log) log("The host approved a nearby teammate rescue.");
        } else {
            if (*health > RescueHealth) recover_life(status_manager(player), RescueHealth - *health);
            rescue_pose.update(player, now);
        }
        return false;
    }

    /// Use the existing interaction key. A nearby rescue takes priority over shared loot.
    void offer_rescue(const Pose& origin, const std::vector<RemotePlayer>& peers) {
        rescue_consumed = false;
        if (downed() || !rescue_allowed || !(loot_button.load() & 2u)) return;
        const RemotePlayer* target{};
        float range = RescueRadius * RescueRadius;
        for (const auto& peer : peers) {
            if (!peer.downed || peer.map != map || !peer.combat_alive) continue;
            const float distance = loot_distance_squared(origin, peer.pose);
            if (distance <= range) { range = distance; target = &peer; }
        }
        if (!target) return;
        const std::lock_guard lock(mailbox);
        help_request = HelpRequest{target->peer, target->appearance, target->downed};
        rescue_consumed = true;
    }
