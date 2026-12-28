    // An installed rope belongs to its anchor, not to the player's moving RopeActor.
    // Ship only the witnessed GimmickIndex and its occupied bit. Each machine resolves
    // its own RelatedToSetup ordinal; streaming order need not match between players.
    struct RopeEntry {
        std::int32_t item{}, map{}, ordinal{};
        float time{};
    };
    struct BorrowedRope {
        FWeakObjectPtr manager, anchor;
        RopeEntry entry;
        PeerId owner{}; // On the map owner, only the original placing peer may take it back.
        bool inserted{}, pending_removal{};
    };
    std::map<std::uint16_t, BorrowedRope> borrowed_ropes_;
    std::map<std::uint16_t, PeerId> pending_ropes_; // Authoritative placements awaiting their streamed anchor.
    ULONGLONG next_solo_ropes_{};
    bool saw_ropes_{}; // Keep watching for removal even when the last native entry disappears.
    bool rope_save_guard_{};

    static FScriptArray* rope_list(UObject* manager) {
        // FMIASetupItemInfo's four native fields are not UProperties. Gate the
        // recovered stock layout on the live element type, stride and alignment.
        static_assert(sizeof(RopeEntry) == 16);
        if (!usable(manager)) return nullptr;
        auto* rows = stock_array_view(manager, L"RopeInfos", L"StructProperty", sizeof(RopeEntry), 256);
        if (!rows) return nullptr;
        auto* field = static_cast<FArrayProperty*>(manager->GetPropertyByNameInChain(L"RopeInfos"));
        auto* type = static_cast<FStructProperty*>(field->GetInner())->GetStruct().Get();
        if (!usable(type) || type != find(L"/Script/MadeInAbyss.MIASetupItemInfo") ||
            type->GetStructureSize() != sizeof(RopeEntry) || type->GetMinAlignment() != alignof(RopeEntry)) return nullptr;
        return rows;
    }

    static std::optional<bool> installed_rope(AActor* player, AActor* anchor) {
        // The vine branch of IsSetupRope ignores CheckGimmick and returns the
        // player's current cable attachment. Never publish that as an installation.
        if (!usable(player) || !usable(anchor) || pickup_world(anchor) != player->GetWorld() ||
            checked_native_bool(player,L"/Script/MadeInAbyss.MIAPlayerBase:IsRopeInteractingGimmickRopeVine") != false)
            return {};
        auto* call = function(L"/Script/MadeInAbyss.MIAPlayerBase:IsSetupRope", 2, 16);
        if (!call || !player->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return {};
        auto* in = scalar(call,L"CheckGimmick",L"ObjectProperty",sizeof(UObject*),call->GetParmsSize());
        auto* out = scalar(call,L"ReturnValue",L"BoolProperty",1,call->GetParmsSize());
        if (!in || !out) return {};
        alignas(16) std::array<std::byte,16> frame{};
        *in->ContainerPtrToValuePtr<UObject*>(frame.data()) = anchor;
        player->ProcessEvent(call,frame.data());
        return static_cast<FBoolProperty*>(out)->GetPropertyValueInContainer(frame.data());
    }

    // These events operate on the placed cable. Player.RemoveRope would instead
    // detach the local climber and grant a refund for a positive item ID.
    static bool display_rope(AActor* anchor, bool show) {
        auto* call = anchor->GetFunctionByNameInChain(show ? L"ShowDummyRope" : L"Cleanup");
        auto* helper = object_field(anchor,L"KaginematsuHelper");
        if (!usable(call) || !helper || !object_field(helper,L"RefDummyRope") ||
            call->GetOuterPrivate() != find(L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_Kaginematsu_Logic.BP_GM_Kaginematsu_Logic_C") ||
            call->GetNumParms() != (show ? 1 : 0) || call->GetParmsSize() > 8 ||
            (show && !scalar(call,L"bNewSetup",L"BoolProperty",1,call->GetParmsSize()))) return false;
        alignas(8) std::array<std::byte,8> frame{}; // Existing placement; no equip montage.
        anchor->ProcessEvent(call,frame.data());
        auto* refresh = function(L"/Script/MadeInAbyss.MIAGimmickHelperComponent:OnClosedOptionMenu",0,0);
        if (refresh && usable(helper) && helper->IsA(static_cast<UClass*>(refresh->GetOuterPrivate())))
            helper->ProcessEvent(refresh,nullptr);
        return true;
    }

    static void withdraw_rope(BorrowedRope& loan, bool cleanup) {
        if (!loan.inserted) return;
        auto* rows = rope_list(loan.manager.Get());
        if (!rows) return;
        auto* data = static_cast<const RopeEntry*>(rows->GetData());
        for (int i=0;i<rows->Num();++i) {
            // The clock can change. Only remove our zero-ID, non-refundable row.
            if (data[i].item || data[i].map!=loan.entry.map || data[i].ordinal!=loan.entry.ordinal) continue;
            rows->Remove(i,1,sizeof(RopeEntry),alignof(RopeEntry));
            auto* anchor = static_cast<AActor*>(loan.anchor.Get());
            if (cleanup && usable(anchor)) display_rope(anchor,false);
            break;
        }
        loan.inserted = false;
    }

    bool borrow_rope(AActor* player, AActor* anchor, std::uint16_t index, PeerId owner) {
        auto* game = native_server_save.instance();
        const auto map = game ? stock_number(game,L"PlayMapNo") : std::nullopt;
        auto* manager = object_field(game,L"SetupItemManager");
        if (!rope_save_guard_ || !map || *map <= 0 || !manager || object_field(game,L"CurrentSaveGame") ||
            installed_rope(player,anchor) != false || object_field(anchor,L"InteractingCharacter")) return false;
        if (anchor->GetClassPrivate()->GetNamePrivate() == FName(L"BP_GM_HakenFoundation_C", FNAME_Find)) {
            auto* hook = anchor->GetFunctionByNameInChain(L"IsHakenSet");
            if (!usable(hook) || !native_bool(anchor,hook->GetPathName().c_str())) return false;
        }
        int ordinal=-1, count=0;
        if (!for_each_stock_actor(player,player->GetWorld(),GimmickClass,[&](AActor* actor) {
                if (actor==anchor) ordinal=count;
                ++count;
            },placement_world,L"RelatedToSetup") || ordinal < 0 || count > 1024) return false;
        // Streaming can change a live anchor's ordinal without replacing it.
        // Retire only our old marker before rebinding the same placement.
        const auto old=borrowed_ropes_.find(index);
        if (old!=borrowed_ropes_.end() && old->second.inserted) {
            withdraw_rope(old->second,false);
            if (old->second.inserted) return false;
        }
        auto* rows = rope_list(manager);
        if (!rows || rows->Num() >= 256) return false;
        auto* entries = static_cast<const RopeEntry*>(rows->GetData());
        for (int i=0;i<rows->Num();++i)
            if (entries[i].map==*map && entries[i].ordinal==ordinal) return false;
        BorrowedRope loan{FWeakObjectPtr(manager),enemy_identity(anchor),{0,*map,ordinal,0.f},owner,true};
        if (loan.manager.Get()!=manager || loan.anchor.Get()!=anchor) return false;
        const int i=rows->Add(1,sizeof(RopeEntry),alignof(RopeEntry));
        std::memcpy(static_cast<RopeEntry*>(rows->GetData())+i,&loan.entry,sizeof(loan.entry));
        if (installed_rope(player,anchor)!=true || !display_rope(anchor,true)) {
            withdraw_rope(loan,false);
            return false;
        }
        borrowed_ropes_[index]=loan;
        return true;
    }

    static bool using_rope(AActor* player, std::uint16_t index) {
        auto* cable=object_field(player,L"RopeActor");
        if (!cable || enemy_flag(cable,L"bGrabbed")==false) return false;
        const auto active=gripped_rope(player);
        return !active || active==index; // Wait out unresolved attachment transitions.
    }

    auto borrowed_at(std::uint16_t index, bool installed) {
        const auto it=borrowed_ropes_.find(index);
        // A native entry restored while our marker was withdrawn belongs to this save.
        if (!installed || it==borrowed_ropes_.end() || it->second.inserted) return it;
        borrowed_ropes_.erase(it);
        return borrowed_ropes_.end();
    }

    bool accept_rope(AActor* player, AActor* anchor, const GuestRouteRequest& event) {
        const auto& change=event.request;
        if (change.from>1 || change.to>1 || change.from==change.to || !finite(event.claimant) ||
            installed_rope(player,anchor)!=(change.from!=0)) return false;
        const auto close=[&](const wchar_t* field) {
            auto* arrow=object_field(anchor,field);
            RouteVector pos{};
            return arrow && arrow->GetOuterPrivate()==anchor &&
                components(arrow,L"/Script/Engine.SceneComponent:K2_GetComponentLocation",pos) &&
                loot_distance_squared(event.claimant,{pos[0],pos[1],pos[2]}) <= 350.f*350.f;
        };
        if (!close(L"RopeTopArrow")) {
            if (change.to) return false;
            // CanBottomApproach reads this native flag. A missed or steep ground probe
            // leaves a full-length cable, but neither bottom entry is usable.
            auto* helper = object_field(anchor,L"KaginematsuHelper");
            if (!helper || helper->GetOuterPrivate()!=anchor ||
                !menu_ui::is_a(helper,L"/Script/MadeInAbyss.MIAKaginematsuHelperComponent") ||
                enemy_flag(helper,L"bIgnoreBottomApproach") != false) return false;
            if (!close(L"RopeBottomArrow")) {
                const auto span = rope_span(anchor);
                if (!span || loot_distance_squared(event.claimant,span->bottom)>350.f*350.f) return false;
            }
        }
        const auto it=borrowed_at(change.index,change.from!=0);
        if (change.to) return it==borrowed_ropes_.end() && !pending_ropes_.contains(change.index) &&
            borrow_rope(player,anchor,change.index,event.peer);
        if (it==borrowed_ropes_.end() || it->second.owner!=event.peer || it->second.anchor.Get()!=anchor) return false;
        // Publish withdrawal immediately. Retire a cable in use only after dismount.
        it->second.pending_removal=true;
        return true;
    }

    void mirror_rope(AActor* player,AActor* actor,const RouteState& remote,MapId map,ULONGLONG now) {
        const auto local=installed_rope(player,actor);
        if (!local) return;
        auto& seen=guest_routes_[remote.index];
        if (seen.actor.Get()!=actor) seen=RouteWitness{enemy_identity(actor)};
        auto loan=borrowed_at(remote.index,*local);
        if (loan!=borrowed_ropes_.end()) {
            if (!remote.value) {
                if (using_rope(player,remote.index)) return;
                withdraw_rope(loan->second,true);
                borrowed_ropes_.erase(loan);
            } else {
                loan->second.pending_removal=false;
                if (!*local) borrow_rope(player,actor,remote.index,loan->second.owner);
            }
        } else if (*local && !remote.value) {
            if (now>=seen.pending && route_changes_.size()<MaxRouteStates) {
                route_changes_.push_back({map,remote.index,0,1});
                seen.pending=now+1500;
            }
            return;
        } else if (!*local && remote.value) {
            if (seen.local==remote && !seen.pending && route_changes_.size()<MaxRouteStates) {
                route_changes_.push_back({map,remote.index,1,0});
                seen.pending=now+1500;
            }
            if (now<seen.pending || !borrow_rope(player,actor,remote.index,0)) return;
        }
        seen.local=remote;
        seen.pending=0;
    }

    void reconcile_ropes(const RouteScan& scan, bool authority=false) {
        if (borrowed_ropes_.empty()) return;
        auto* manager=object_field(native_server_save.instance(),L"SetupItemManager");
        for (auto it=borrowed_ropes_.begin(); it!=borrowed_ropes_.end();) {
            const auto site=scan.sites.find(it->first);
            if (site!=scan.sites.end() && site->second.kind==RouteKind::rope &&
                site->second.actor.Get() && site->second.actor.Get()==it->second.anchor.Get() &&
                manager && it->second.manager.Get()==manager) {
                ++it;
            } else {
                // A streamed sector can replace an actor during the first post-Retry census.
                // Re-resolve the installation by map index, never by the retired actor's ordinal.
                if (authority && !it->second.pending_removal)
                    pending_ropes_.try_emplace(it->first,it->second.owner);
                withdraw_rope(it->second,true);
                it=borrowed_ropes_.erase(it);
            }
        }
    }

public:
    void allow_borrowed_ropes() { rope_save_guard_=true; }

    // A solo owner still has to carry placements through Retry and the next authority handoff.
    // Query only the stock setup group, without touching the multiplayer pickup census or ranges.
    std::optional<LootView> capture_solo_ropes(AActor* player, UWorld* world, MapId map, ULONGLONG now) {
        if (!map || now<next_solo_ropes_ || !usable(player) || player->GetWorld()!=world) return {};
        next_solo_ropes_=now+SampleInterval;
        RouteScan scan;
        scan.state=route_state(world);
        if (!scan.state) return {};
        auto* rows=rope_list(object_field(native_server_save.instance(),L"SetupItemManager"));
        if (!rows || (!rows->Num() && !saw_ropes_ && pending_ropes_.empty() && borrowed_ropes_.empty())) return {};
        if (!for_each_stock_actor(player,world,GimmickClass,[&](AActor* actor) {
                route_actor(scan,actor);
            },placement_world,L"RelatedToSetup")) return {};
        LootView view{map,{}};
        capture_routes(player,scan,view,true);
        if (view.routes.empty()) return {};
        return view;
    }

    // A change of map authority does not unload the surviving player's world.
    // Keep its exact native markers, including any held by a rider during Retry.
    void handoff_ropes(UWorld* world, MapId map, const RopeSeed& seed = {}) {
        if (!map || !usable(world)) { clear_ropes(); return; }
        // Surviving grips keep their live cables until the next player/anchor
        // census. Replacing them here resets the solver during a same-world Retry.
        next_host_sample_=next_guest_sample_=next_solo_ropes_=0;
        pending_ropes_.clear();
        if (seed.map==map) {
            for (const auto& row:seed.installed) pending_ropes_.emplace(row.index,row.installer);
        }
        for (auto it=borrowed_ropes_.begin();it!=borrowed_ropes_.end();) {
            auto& loan=it->second;
            auto* actor=static_cast<AActor*>(loan.anchor.Get());
            if (!usable(actor) || pickup_world(actor)!=world) {
                withdraw_rope(loan,true);
                it=borrowed_ropes_.erase(it);
                continue;
            }
            if (seed.map==map) {
                const auto prior=pending_ropes_.find(it->first);
                loan.pending_removal=prior==pending_ropes_.end();
                if (!loan.pending_removal) loan.owner=prior->second;
            }
            ++it;
        }
    }

    void clear_ropes(bool saving=false) {
        if (!saving) clear_rope_grips();
        for (auto& [index,loan] : borrowed_ropes_) withdraw_rope(loan,!saving);
        if (!saving) {
            borrowed_ropes_.clear();
            pending_ropes_.clear();
            next_solo_ropes_=0;
            saw_ropes_=false;
        }
    }

private:
