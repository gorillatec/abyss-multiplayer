    // The game uses a stationary dummy at each hook and a separate three-part
    // cable while climbing. Reproduce only that cable, never a second gameplay pawn.
    static std::optional<RopeSpan> rope_span(AActor* anchor) {
        const auto point=[&](const wchar_t* name,Pose& out) {
            auto* arrow=pickup_scene(anchor,name);
            RouteVector v{};
            if (!arrow || !components(arrow,L"/Script/Engine.SceneComponent:K2_GetComponentLocation",v)) return false;
            out={v[0],v[1],v[2]};
            return finite(out);
        };
        RopeSpan span{};
        if (!point(L"RopeHookPointArrow",span.top)) return {};
        // RopeBottomArrow is an interaction point under the lip of the cliff.
        // The hanging end can be more than twenty metres below that arrow.
        // Query this placement's Blueprint, just like the rider's native length
        // clamp. Kaginematsu subtracts the hook allowance from its raw RopeLength.
        std::optional<float> length;
        auto* call=anchor->GetFunctionByNameInChain(L"GetRopeLength");
        if (usable(call) && call->GetNumParms()==1 && call->GetParmsSize()<=8 &&
            call->HasAnyFunctionFlags(FUNC_BlueprintEvent) && !call->HasAnyFunctionFlags(FUNC_Static)) {
            auto* result=scalar(call,L"ReturnValue",L"FloatProperty",sizeof(float),call->GetParmsSize());
            if (result) {
                alignas(8) std::array<std::byte,8> args{};
                anchor->ProcessEvent(call,args.data());
                length=*result->ContainerPtrToValuePtr<float>(args.data());
            }
        }
        if (!length) length=animation_field<float>({anchor->GetClassPrivate(),anchor},L"RopeLength",L"FloatProperty");
        if (!length || !(*length>0 && *length<=2500.f)) {
            auto* cable=dummy_cable(anchor);
            if (!cable) return {};
            length=animation_field<float>({cable->GetClassPrivate(),cable},L"CableLength",L"FloatProperty");
        }
        if (!length || !(*length>0 && *length<=2500.f)) return {};
        span.bottom=span.top;
        span.bottom.z-=*length;
        return span;
    }

    struct GripPoint { UObject* mesh{}; FName socket{}; Pose at{}; };
    struct GripVisual {
        FWeakObjectPtr anchor, player;
        std::vector<FWeakObjectPtr> bodies, cables;
        std::array<FWeakObjectPtr,3> hidden_local{};
        RouteVector lower_hand{};
        ULONGLONG renew_at{}, retry{};
        bool used{}, hidden{}, local_rider{};
    };
    std::map<std::uint16_t,GripVisual> grips_;

    static UObject* dummy_cable(AActor* anchor) {
        auto* helper = object_field(anchor,L"KaginematsuHelper");
        auto* cable = object_field(helper,L"RefDummyRope");
        return usable(cable) && cable->GetOuterPrivate()==anchor ? cable : pickup_scene(anchor,L"Rope");
    }

    struct LocalGrip {
        UObject* rope{};
        AActor* anchor{};
        std::uint16_t index{};
    };

    // AttachTo binds the real dummy and attachment component. The player's weak
    // interaction reference is a fallback during binding, not a nearby hook override.
    static LocalGrip local_grip(AActor* player, bool require_attachment=false) {
        auto* rope=object_field(player,L"RopeActor");
        if (!rope || enemy_flag(rope,L"bGrabbed")!=true || object_field(rope,L"Owner")!=player) return {};
        auto* base=static_cast<UClass*>(find(GimmickClass));
        if (!usable(base)) return {};
        const auto resolve=[&](UObject* owner) -> LocalGrip {
            if (!usable(owner) || !owner->IsA(base) || !owner->HasAnyFlags(RF_WasLoaded)) return {};
            auto* anchor=static_cast<AActor*>(owner);
            if (pickup_world(anchor)!=player->GetWorld() || route_kind(anchor)!=RouteKind::rope) return {};
            const int index=stock_number(anchor,L"GimmickIndex").value_or(0);
            if (index<1 || index>1024) return {};
            return {rope,anchor,static_cast<std::uint16_t>(index)};
        };
        // A physical attachment to a vine or another non-placement must never
        // be attributed to a nearby interaction prompt.
        for (auto field:{L"AttachDummyRope",L"AttachComponent"}) {
            auto* part=object_field(rope,field);
            auto* owner=part ? part->GetOuterPrivate() : nullptr;
            if (usable(owner) && owner->IsA(base)) return resolve(owner);
        }
        if (require_attachment) return {};
        return resolve(animation_object(player,L"/Script/MadeInAbyss.MIAPlayerBase:GetRopeInteractingGimmick"));
    }

    static void retire_grip(GripVisual& grip,bool released=false) {
        auto* anchor=static_cast<AActor*>(grip.anchor.Get());
        auto* player=static_cast<AActor*>(grip.player.Get());
        const auto local=local_grip(player);
        const auto placed=grip.hidden && usable(player) && usable(anchor) && pickup_world(anchor)==player->GetWorld()
            ? installed_rope(player,anchor) : std::optional<bool>{false};
        // SetUnusedRope hides all three local cables on dismount. Never undo it.
        if (local.anchor && local.anchor==anchor) {
            for (const auto& id:grip.hidden_local)
                if (auto* cable=id.Get(); usable(cable) && cable->GetOuterPrivate()==local.rope)
                    pickup_visibility(cable,true,false);
        } else if (placed==true) {
            auto* cable=dummy_cable(anchor);
            // Native OnReleaseRope attracts one particle to CableMiddle once.
            // Remote releases must not run that player-zero event on this machine.
            if (released && !grip.local_rider && !grip.cables.empty() &&
                menu_ui::is_a(cable,L"/Script/MadeInAbyss.MIACableComponent"))
                menu_ui::set(cable,L"/Script/MadeInAbyss.MIACableComponent:AttractCable",
                             L"Loc",L"StructProperty",grip.lower_hand);
            pickup_visibility(cable,true,false);
        }
        const auto prior_anchor=grip.anchor, prior_player=grip.player;
        const bool defer=!placed.has_value() && local.anchor!=anchor;
        for (const auto& id:grip.cables)
            if (auto* actor=static_cast<AActor*>(id.Get()); usable(actor)) actor->K2_DestroyActor();
        grip={};
        // IsSetupRope cannot identify a hook while interacting with a vine.
        // Keep only the weak restoration obligation in this existing route slot.
        if (defer) {
            grip.hidden=true;
            grip.anchor=prior_anchor;
            grip.player=prior_player;
        }
    }

    void clear_rope_grips() {
        for (auto& [index,grip]:grips_) retire_grip(grip);
        grips_.clear();
    }

    static bool cable_length(UObject* cable,float length) {
        if (!usable(cable) || !std::isfinite(length)) return false;
        auto* field=scalar(cable,L"CableLength",L"FloatProperty",4,cable->GetClassPrivate()->GetPropertiesSize());
        if (!field) return false;
        auto* tiles=scalar(cable,L"TileMaterial",L"FloatProperty",4,cable->GetClassPrivate()->GetPropertiesSize());
        if (!tiles) return false;
        *field->ContainerPtrToValuePtr<float>(cable)=std::max(1.f,length);
        *tiles->ContainerPtrToValuePtr<float>(cable)=std::max(1.f,length/30.f);
        return true;
    }

    // A mesh with no override can still have the authored slot-zero material.
    static UObject* rope_material(UObject* cable) {
        auto* call=function(L"/Script/Engine.PrimitiveComponent:GetMaterial",2,16);
        if (call && cable->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) {
            auto* value=scalar(call,L"ReturnValue",L"ObjectProperty",sizeof(UObject*),call->GetParmsSize());
            if (value && scalar(call,L"ElementIndex",L"IntProperty",sizeof(int),call->GetParmsSize())) {
                alignas(16) std::array<std::byte,16> frame{};
                cable->ProcessEvent(call,frame.data());
                if (auto* material=*value->ContainerPtrToValuePtr<UObject*>(frame.data()); usable(material)) return material;
            }
        }
        return first_material_override(cable).value_or(nullptr);
    }

    // UE owns endpoint updates on the animated sockets and gravity on the free end.
    static AActor* grip_cable(UWorld* world,UObject* material,const GripPoint& from,const GripPoint* to,float length) {
        auto* type=static_cast<UClass*>(find(L"/Script/CableComponent.CableActor"));
        auto* attach=function(L"/Script/CableComponent.CableComponent:SetAttachEndToComponent",2,16);
        if (!usable(type) || !attach || !usable(material)) return nullptr;
        const auto& p=from.at;
        const auto seed=rope_start(p,to ? to->at : Pose{p.x,p.y,p.z-length});
        if (!seed) return nullptr;
        const auto& q=seed->rotation;
        const ItemTransform initial{{q.x,q.y,q.z,q.w},{p.x,p.y,p.z},{seed->scale,seed->scale,seed->scale}};
        auto* actor=spawn_actor(world,type,from.at,true,&initial,[&](AActor* body) {
            body->SetFlags(RF_Transient);
            auto* cable=pickup_scene(body,L"CableComponent");
            if (!cable || !cable->IsA(static_cast<UClass*>(attach->GetOuterPrivate())) ||
                !cable_length(cable,length) || enemy_flag(cable,L"bEnableCollision")!=false) return false;
            const auto size=cable->GetClassPrivate()->GetPropertiesSize();
            auto* width=scalar(cable,L"CableWidth",L"FloatProperty",4,size);
            auto* offset=scalar(cable,L"EndLocation",L"StructProperty",sizeof(RouteVector),size);
            auto* attached=scalar(cable,L"bAttachEnd",L"BoolProperty",1,size);
            auto* gravity=scalar(cable,L"CableGravityScale",L"FloatProperty",4,size);
            auto* iterations=scalar(cable,L"SolverIterations",L"IntProperty",4,size);
            if (!width || !offset || !attached || !gravity || !iterations) return false;
            *width->ContainerPtrToValuePtr<float>(cable)=3.f; // BP_Rope width in cm.
            if (!to) *gravity->ContainerPtrToValuePtr<float>(cable)=1.8f; // Native free tail.
            *iterations->ContainerPtrToValuePtr<int>(cable)=6;
            *offset->ContainerPtrToValuePtr<RouteVector>(cable)={0,0,to ? 0.f : -length};
            static_cast<FBoolProperty*>(attached)->SetPropertyValueInContainer(cable,to!=nullptr);
            if (to) {
                auto* mesh=scalar(attach,L"Component",L"ObjectProperty",sizeof(UObject*),attach->GetParmsSize());
                auto* name=scalar(attach,L"SocketName",L"NameProperty",sizeof(FName),attach->GetParmsSize());
                if (!mesh || !name) return false;
                alignas(8) std::array<std::byte,16> args{};
                *mesh->ContainerPtrToValuePtr<UObject*>(args.data())=to->mesh;
                *name->ContainerPtrToValuePtr<FName>(args.data())=to->socket;
                cable->ProcessEvent(attach,args.data());
            }
            auto* setter=mining_material_setter(cable);
            if (!setter) return false;
            alignas(8) std::array<std::byte,16> args{};
            auto* slot=scalar(setter,L"Material",L"ObjectProperty",sizeof(UObject*),setter->GetParmsSize());
            *slot->ContainerPtrToValuePtr<UObject*>(args.data())=material;
            cable->ProcessEvent(setter,args.data());
            return true;
        });
        if (!usable(actor)) return nullptr;
        auto* cable=pickup_scene(actor,L"CableComponent");
        // Scale is only for registration. The actual simulation uses world
        // positions, original material width and the live character sockets.
        if (!cable || !set_visual_scale(cable,1.f) || !renew(actor) ||
            (from.mesh && !attach_part(cable,from.mesh,from.socket))) {
            actor->K2_DestroyActor();
            return nullptr;
        }
        return actor;
    }

    bool update_grip(GripVisual& grip,AActor* anchor,UWorld* world,std::span<AActor*> bodies,ULONGLONG now) {
        auto* dummy=dummy_cable(anchor);
        const auto span=rope_span(anchor);
        if (!dummy || !span || bodies.empty()) return false;
        const float length=span->top.z-span->bottom.z;
        const bool fresh=grip.cables.empty();
        if (!fresh && grip.cables.size()!=2*bodies.size()+1) return false;
        std::array<GripPoint,2*MaxPlayers+1> points{};
        points[0].at=span->top;
        std::size_t count=1;
        for (auto* body:bodies) {
            auto* mesh=pickup_scene(body,body==grip.player.Get()?L"Mesh":L"SkeletalMeshComponent");
            if (!mesh) return false;
            // Use the same character sockets for both local and remote visuals.
            // Requesting kept equipment on a proxy can create a real inventory actor.
            static const FName belay(L"BelaySocket",FNAME_Add), left(L"WeaponSocketL",FNAME_Add), right(L"WeaponSocketR",FNAME_Add);
            for (const auto& name:{has_item_socket(mesh,belay) ? belay : left,right}) {
                ItemTransform transform{};
                if ((fresh && !has_item_socket(mesh,name)) || !item_world_transform(mesh,name,transform)) return false;
                const auto& v=transform.Translation;
                const Pose at{v.X,v.Y,v.Z};
                if (!finite(at) || loot_distance_squared(span->top,at)>(length+350.f)*(length+350.f)) return false;
                points[count++]={mesh,name,at};
            }
        }
        const auto& hand=points[count-2].at;
        grip.lower_hand={hand.x,hand.y,hand.z};
        if (fresh) {
            grip.anchor=anchor;
            for (auto* body:bodies) grip.bodies.emplace_back(body);
        }
        auto* material=fresh ? rope_material(dummy) : nullptr;
        float remaining=length;
        for (std::size_t i=0;i<count;++i) {
            auto* to=i+1<count?&points[i+1]:nullptr;
            const float segment=to?std::sqrt(loot_distance_squared(points[i].at,to->at)):std::max(5.f,remaining);
            remaining-=segment;
            if (fresh) {
                auto* cable=grip_cable(world,material,points[i],to,segment);
                if (!cable) return false;
                grip.cables.emplace_back(cable);
            } else {
                auto* actor=static_cast<AActor*>(grip.cables[i].Get());
                if (!usable(actor) || (now>=grip.renew_at && !renew(actor)) ||
                    !cable_length(pickup_scene(actor,L"CableComponent"),segment)) return false;
            }
        }
        if (now>=grip.renew_at) grip.renew_at=now+3000;
        if (enemy_flag(dummy,L"bVisible")==true) {
            pickup_visibility(dummy,false,false);
            grip.hidden=true;
        }
        return true;
    }

    // Match each reflected parameter against the running build's script struct.
    static FStructProperty* rope_param(UFunction* call, const wchar_t* name, const wchar_t* path) {
        auto* field = call ? call->GetPropertyByNameInChain(name) : nullptr;
        if (!field || field->GetClass().GetFName().ToString() != L"StructProperty") return nullptr;
        auto* param = static_cast<FStructProperty*>(field);
        auto* type = param->GetStruct().Get();
        return usable(type) && type->GetPathName() == path && type->GetStructureSize() > 0 &&
            scalar(call, name, L"StructProperty", type->GetStructureSize(), call->GetParmsSize()) == field ? param : nullptr;
    }

    // CheckRopeClimb reads CanGetOn, Catch and Top from the anchor's gameplay-tag interface.
    struct CatchTags { bool can_get_on{}, catchable{}, top{}; };
    static CatchTags catch_tags(UObject* anchor) {
        auto* call = function(L"/Script/MadeInAbyss.MIAGimmickBase:GetOwnedGameplayTags", 1, 64);
        auto* out = rope_param(call, L"TagContainer", L"/Script/GameplayTags.GameplayTagContainer");
        if (!out || !anchor->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return {};
        alignas(16) std::array<std::byte,64> frame{};
        out->InitializeValue_InContainer(frame.data());
        const auto destroy = [out](void* data) { out->DestroyValue_InContainer(data); };
        const std::unique_ptr<void, decltype(destroy)> cleanup{frame.data(), destroy};
        anchor->ProcessEvent(call, frame.data());
        const AnimRow container{out->GetStruct().Get(), out->ContainerPtrToValuePtr<void>(frame.data())};
        const auto tags = animation_rows(container, L"GameplayTags", L"/Script/GameplayTags.GameplayTag", 128);
        CatchTags flags;
        for (int i=0; i<tags.count; ++i) {
            const auto tag = animation_field<FName>(tags.row(i), L"TagName", L"NameProperty");
            if (!tag || *tag == FName{}) continue;
            if (*tag == FName(L"Event.Overlap.Gimmick.Kaginematsu.CanGetOn", FNAME_Find)) flags.can_get_on = true;
            if (*tag == FName(L"Event.Overlap.Gimmick.Kaginematsu.Catch", FNAME_Find)) flags.catchable = true;
            if (*tag == FName(L"Event.Overlap.Gimmick.Kaginematsu.Top", FNAME_Find)) flags.top = true;
        }
        return flags;
    }

    // Teleporting into the catch volume does not press Interact. Ask for exactly the
    // action selected by the stock Catch branch, without choosing a nearby gimmick.
    static bool start_catch(AActor* player, bool top) {
        auto* call = function(L"/Script/MadeInAbyss.MIACharacterBase:TryActivateAbilityByTagWithArgument", 3, 128);
        auto* tag = rope_param(call, L"Tag", L"/Script/GameplayTags.GameplayTag");
        auto* args = rope_param(call, L"args", L"/Script/MadeInAbyss.MIAExecAbilityArgument");
        if (!tag || !args || !player->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return false;
        auto* name = scalar(tag->GetStruct().Get(), L"TagName", L"NameProperty", sizeof(FName), tag->GetElementSize());
        auto* above = scalar(args->GetStruct().Get(), L"Integer0", L"IntProperty", 4, args->GetElementSize());
        auto* ok = scalar(call, L"ReturnValue", L"BoolProperty", 1, call->GetParmsSize());
        const FName action(L"Action.Rope.Catch", FNAME_Find);
        if (!name || !above || !ok || action == FName{}) return false;
        alignas(16) std::array<std::byte,128> frame{};
        *name->ContainerPtrToValuePtr<FName>(tag->ContainerPtrToValuePtr<void>(frame.data())) = action;
        *above->ContainerPtrToValuePtr<int>(args->ContainerPtrToValuePtr<void>(frame.data())) = top ? 1 : 0;
        player->ProcessEvent(call, frame.data());
        return static_cast<FBoolProperty*>(ok)->GetPropertyValueInContainer(frame.data());
    }

public:
    // No value means contact is not ready. A returned result consumes the one attempt.
    static std::optional<bool> request_rope_catch(AActor* player, UObject* anchor, bool& bound) {
        auto* interaction = object_field(player,L"GimmickInteraction");
        auto* current = object_field(interaction,L"CurrentGimmick");
        auto* preview = animation_object(player,L"/Script/MadeInAbyss.MIAPlayerBase:GetRopeInteractingGimmick");
        if (!interaction || interaction->GetOuterPrivate()!=player || (current && current!=anchor) ||
            (preview && preview!=anchor) || checked_native_bool(interaction,
                L"/Script/MadeInAbyss.MIAGimmickInteractionComponent:IsBusy")!=false ||
            !interaction_overlap(player,anchor,interaction,object_field(anchor,L"InteractionCollisionForCatch")) ||
            installed_rope(player,static_cast<AActor*>(anchor))!=true) return {};
        const auto tags = catch_tags(anchor);
        if (!tags.can_get_on || !tags.catchable || !object_field(player,L"RopeInfoSet") ||
            checkpoint_player_tag(player,L"Action.Rope.Catch")!=false ||
            checkpoint_player_tag(player,L"Flag.Player.Stamina.Penalty")!=false ||
            checkpoint_player_tag(player,L"DetrimentalEffect.Player.Starving")!=false ||
            checkpoint_player_tag(player,L"Flag.Player.OverWeight")!=false ||
            checkpoint_player_tag(player,L"State.Falling.Fatal")!=false ||
            checkpoint_player_tag(player,L"Flag.Player.Rope.Jumped")!=false) return {};
        if (!preview) {
            bound = menu_ui::set(player,L"/Script/MadeInAbyss.MIAPlayerBase:SetRopeInteractingGimmick",
                                 L"Gimmick",L"ObjectProperty",anchor);
        }
        if (animation_object(player,L"/Script/MadeInAbyss.MIAPlayerBase:GetRopeInteractingGimmick")!=anchor ||
            object_field(interaction,L"CurrentGimmick")!=current) return false;
        return current ? native_bool(player,L"/Script/MadeInAbyss.MIAPlayerBase:CheckRopeClimb") :
                         start_catch(player,tags.top);
    }

    AActor* resume_anchor(AActor* player, std::uint16_t index, const Pose& saved, Pose& top, bool allow_loan) {
        auto* world=player->GetWorld();
        RouteScan scan;
        scan.state=route_state(world);
        if (!scan.state || !for_each_stock_actor(player,world,GimmickClass,[&](AActor* a){ route_actor(scan,a); },
                                                  placement_world,L"RelatedToSetup")) return nullptr;
        const auto site=scan.sites.find(index);
        if (site==scan.sites.end() || site->second.kind!=RouteKind::rope) return nullptr;
        auto* anchor=static_cast<AActor*>(site->second.actor.Get());
        if (!usable(anchor)) return nullptr;
        const auto span=rope_span(anchor);
        if (!span || saved.z>span->top.z+100.f || saved.z<span->bottom.z-200.f ||
            std::hypot(saved.x-span->top.x,saved.y-span->top.y)>350.f) return nullptr;
        RouteVector v{};
        auto* arrow=pickup_scene(anchor,L"RopeTopArrow");
        if (arrow && components(arrow,L"/Script/Engine.SceneComponent:K2_GetComponentLocation",v))
            top={v[0],v[1],v[2],saved.yaw};
        if (installed_rope(player,anchor)!=true && !(allow_loan && borrow_rope(player,anchor,index,0))) return nullptr;
        return anchor;
    }

    static std::uint16_t gripped_rope(AActor* player) { return local_grip(player).index; }

    static bool gripped_anchor(AActor* player,UObject* anchor,bool require_attachment=false) {
        return usable(anchor) && local_grip(player,require_attachment).anchor==anchor;
    }

    void show_rope_grips(AActor* player,UWorld* world,const std::vector<RemotePlayer>& peers,
                         const std::unordered_map<PeerId,Proxy>& proxies,ULONGLONG now) {
        const auto held=local_grip(player);
        if (held.anchor) {
            // Nearby setup prompts can show the installed dummy again mid-climb.
            auto* cable=dummy_cable(held.anchor);
            if (cable && enemy_flag(cable,L"bVisible")==true) pickup_visibility(cable,false,false);
        }
        for (auto& [index,grip]:grips_) grip.used=false;
        // The rider and the observers render the same cable chain even when
        // only one player is climbing. Keep native physics and input on the rider.
        const auto local_slot = held.anchor && !peers.empty();
        for (std::size_t i=0;i<peers.size()+local_slot;++i) {
            const auto index=i==peers.size() ? held.index : peers[i].rope_anchor;
            if (!index || (i<peers.size() && !peers[i].combat_alive)) continue;
            auto& grip=grips_[index];
            if (std::exchange(grip.used,true) || now<grip.retry) continue;
            const auto host=host_routes_.find(index);
            const auto guest=guest_routes_.find(index);
            auto* anchor=host!=host_routes_.end() && host->second.kind==RouteKind::rope
                ? static_cast<AActor*>(host->second.actor.Get()) : nullptr;
            if (!usable(anchor) && guest!=guest_routes_.end() && guest->second.local.kind==RouteKind::rope)
                anchor=static_cast<AActor*>(guest->second.actor.Get());
            // A role switch can precede the first new route census. Keep the
            // same live endpoints only while the placement is still registered.
            if (!usable(anchor)) {
                anchor=static_cast<AActor*>(grip.anchor.Get());
                if (installed_rope(player,anchor)!=true) anchor=nullptr;
            }
            if (held.index==index) anchor=held.anchor;
            if (!usable(anchor) || pickup_world(anchor)!=world) {
                retire_grip(grip);
                continue;
            }
            std::array<AActor*,MaxPlayers> bodies{};
            std::size_t count=0;
            for (const auto& member:peers) {
                if (member.rope_anchor!=index || !member.combat_alive || count>=MaxGuests) continue;
                const auto it=proxies.find(member.peer);
                if (it==proxies.end() || it->second.appearance!=member.appearance) continue;
                auto* body=static_cast<AActor*>(it->second.actor.Get());
                if (usable(body) && body->GetWorld()==world) bodies[count++]=body;
            }
            auto* local=held.anchor==anchor ? held.rope : nullptr;
            if (local) bodies[count++]=player;
            std::sort(bodies.begin(),bodies.begin()+count,[](AActor* a,AActor* b){return actor_pose(a).z>actor_pose(b).z;});
            if (grip.anchor.Get()!=anchor || !std::equal(bodies.begin(),bodies.begin()+count,
                grip.bodies.begin(),grip.bodies.end(),[](AActor* body,const FWeakObjectPtr& id){return id.Get()==body;}))
                retire_grip(grip);
            if (grip.hidden && grip.anchor.Get()!=anchor) grip={};
            grip.player=player;
            grip.local_rider=local!=nullptr;
            if ((grip.cables.empty() && installed_rope(player,anchor)!=true) ||
                !update_grip(grip,anchor,world,{bodies.data(),count},now)) {
                retire_grip(grip);
                grip.retry=now+250;
            } else if (local) {
                // Only mask the stock cable after every shared segment is ready.
                // The local rope actor still drives climbing and collision.
                constexpr std::array parts{L"CableFirst",L"CableMiddle",L"CableSecond"};
                for (std::size_t part=0;part<parts.size();++part) {
                    auto* cable=pickup_scene(static_cast<AActor*>(local),parts[part]);
                    if (!cable || enemy_flag(cable,L"bVisible")!=true) continue;
                    grip.hidden_local[part]=cable;
                    if (grip.hidden_local[part].Get()==cable) pickup_visibility(cable,false,false);
                }
            }
            grip.used=true;
        }
        for (auto it=grips_.begin();it!=grips_.end();) {
            if (it->second.used) { ++it; continue; }
            auto& grip=it->second;
            if (!grip.cables.empty() || now>=grip.retry) retire_grip(grip,true);
            if (grip.hidden) {
                if (now>=grip.retry) grip.retry=now+250;
                ++it;
            } else it=grips_.erase(it);
        }
    }

private:
