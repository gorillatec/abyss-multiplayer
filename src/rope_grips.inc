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
        auto length=animation_field<float>({anchor->GetClassPrivate(),anchor},L"RopeLength",L"FloatProperty");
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
        ULONGLONG renew_at{}, retry{};
        bool used{}, hidden{};
    };
    std::map<std::uint16_t,GripVisual> grips_;

    static UObject* dummy_cable(AActor* anchor) {
        auto* helper = object_field(anchor,L"KaginematsuHelper");
        auto* cable = object_field(helper,L"RefDummyRope");
        return usable(cable) && cable->GetOuterPrivate()==anchor ? cable : pickup_scene(anchor,L"Rope");
    }

    static void retire_grip(GripVisual& grip) {
        for (const auto& id:grip.hidden_local)
            if (auto* cable=id.Get(); usable(cable)) pickup_visibility(cable,true,false);
        for (const auto& id:grip.cables)
            if (auto* actor=static_cast<AActor*>(id.Get()); usable(actor)) actor->K2_DestroyActor();
        auto* anchor=static_cast<AActor*>(grip.anchor.Get());
        auto* player=static_cast<AActor*>(grip.player.Get());
        if (grip.hidden && usable(anchor) && usable(player) && installed_rope(player,anchor)==true &&
            gripped_rope(player)!=stock_number(anchor,L"GimmickIndex").value_or(0))
            pickup_visibility(dummy_cable(anchor),true,false);
        grip={};
    }

    struct Swing {
        FWeakObjectPtr anchor;
        Pose hand;
        ULONGLONG last{}, released{};
    };
    std::map<std::uint16_t,Swing> swings_;

    // Keep the installed cable physical. On release pull it toward the departing grip
    // briefly, then let the game's cable solver supply gravity and damping.
    void swing_ropes(AActor* player, const std::vector<RemotePlayer>& peers, ULONGLONG now) {
        const auto local = gripped_rope(player);
        const auto track = [&](std::uint16_t index, const Pose& pose, AActor* anchor) {
            if (!index || !usable(anchor) || !finite(pose) || anchor->GetWorld()!=player->GetWorld()) return;
            auto& swing = swings_[index];
            if (swing.last!=now || pose.z < swing.hand.z) swing={enemy_identity(anchor),pose,now,0};
            auto* cable = dummy_cable(anchor);
            if (cable && enemy_flag(cable,L"bVisible")==true) pickup_visibility(cable,false,false);
        };
        if (local) {
            auto* attached=object_field(object_field(player,L"RopeActor"),L"AttachDummyRope");
            auto* anchor=animation_object(player,L"/Script/MadeInAbyss.MIAPlayerBase:GetRopeInteractingGimmick");
            if (!anchor && attached) anchor=attached->GetOuterPrivate();
            Pose hand=actor_pose(player);
            RouteVector velocity{};
            if (components(player,L"/Script/Engine.Actor:GetVelocity",velocity))
                hand.velocity={velocity[0],velocity[1],velocity[2]};
            if (menu_ui::is_a(anchor,GimmickClass)) track(local,hand,static_cast<AActor*>(anchor));
        }
        for (const auto& peer:peers) {
            const auto grip=grips_.find(peer.rope_anchor);
            if (grip!=grips_.end() && !grip->second.cables.empty())
                track(peer.rope_anchor,peer.pose,static_cast<AActor*>(grip->second.anchor.Get()));
        }
        std::erase_if(swings_,[&](const auto& row) {
            auto& s=swings_.at(row.first);
            if (s.last==now) return false;
            auto* anchor=static_cast<AActor*>(s.anchor.Get());
            if (!usable(anchor) || anchor->GetWorld()!=player->GetWorld() || now-s.last>550) return true;
            auto* cable=dummy_cable(anchor);
            if (!cable) return true;
            if (!s.released) {
                if (installed_rope(player,anchor)!=true) return true;
                pickup_visibility(cable,true,false);
                s.released=now;
            }
            const float t=static_cast<float>(now-s.last)*0.001f;
            const auto& p=s.hand;
            const RouteVector target{p.x+t*p.velocity.x,p.y+t*p.velocity.y,p.z};
            if (finite(p) && menu_ui::is_a(cable,L"/Script/MadeInAbyss.MIACableComponent"))
                menu_ui::set(cable,L"/Script/MadeInAbyss.MIACableComponent:AttractCable",L"Loc",L"StructProperty",target);
            return t>=0.15f;
        });
    }

    void clear_rope_grips() {
        swings_.clear();
        for (auto& [index,grip]:grips_) retire_grip(grip);
        grips_.clear();
    }

    static bool cable_length(UObject* cable,float length) {
        if (!usable(cable) || !std::isfinite(length)) return false;
        auto* field=scalar(cable,L"CableLength",L"FloatProperty",4,cable->GetClassPrivate()->GetPropertiesSize());
        if (!field) return false;
        *field->ContainerPtrToValuePtr<float>(cable)=std::max(1.f,length);
        return true;
    }

    // UE owns endpoint updates on the animated sockets and gravity on the free end.
    static AActor* grip_cable(UWorld* world,UObject* material,const GripPoint& from,const GripPoint* to,float length) {
        auto* type=static_cast<UClass*>(find(L"/Script/CableComponent.CableActor"));
        auto* attach=function(L"/Script/CableComponent.CableComponent:SetAttachEndToComponent",2,16);
        if (!usable(type) || !attach || !usable(material)) return nullptr;
        auto* actor=spawn_actor(world,type,from.at,true,nullptr,[&](AActor* body) {
            auto* cable=pickup_scene(body,L"CableComponent");
            if (!cable || !cable->IsA(static_cast<UClass*>(attach->GetOuterPrivate())) ||
                !cable_length(cable,length) || enemy_flag(cable,L"bEnableCollision")!=false) return false;
            const auto size=cable->GetClassPrivate()->GetPropertiesSize();
            auto* width=scalar(cable,L"CableWidth",L"FloatProperty",4,size);
            auto* offset=scalar(cable,L"EndLocation",L"StructProperty",sizeof(RouteVector),size);
            auto* attached=scalar(cable,L"bAttachEnd",L"BoolProperty",1,size);
            auto* tiles=scalar(cable,L"TileMaterial",L"FloatProperty",4,size);
            auto* iterations=scalar(cable,L"SolverIterations",L"IntProperty",4,size);
            if (!width || !offset || !attached || !tiles || !iterations) return false;
            *width->ContainerPtrToValuePtr<float>(cable)=3.f; // BP_Rope width in cm.
            *tiles->ContainerPtrToValuePtr<float>(cable)=std::max(1.f,length/30.f);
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
        if (!cable || !renew(actor) || (from.mesh && !attach_part(cable,from.mesh,from.socket))) {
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
            for (auto socket:{L"WeaponSocketL",L"WeaponSocketR"}) {
                const FName name(socket,FNAME_Find);
                ItemTransform transform{};
                if ((fresh && !has_item_socket(mesh,name)) || !item_world_transform(mesh,name,transform)) return false;
                const auto& v=transform.Translation;
                const Pose at{v.X,v.Y,v.Z};
                if (!finite(at) || loot_distance_squared(span->top,at)>(length+350.f)*(length+350.f)) return false;
                points[count++]={mesh,name,at};
            }
        }
        if (fresh) {
            grip.anchor=anchor;
            for (auto* body:bodies) grip.bodies.emplace_back(body);
        }
        float remaining=length;
        for (std::size_t i=0;i<count;++i) {
            auto* to=i+1<count?&points[i+1]:nullptr;
            const float segment=to?std::sqrt(loot_distance_squared(points[i].at,to->at)):std::max(5.f,remaining);
            remaining-=segment;
            if (fresh) {
                auto* cable=grip_cable(world,first_material_override(dummy).value_or(nullptr),points[i],to,segment);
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

public:
    AActor* resume_anchor(AActor* player, std::uint16_t index, const Pose& saved, Pose& top) {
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
        if (installed_rope(player,anchor)!=true && !borrow_rope(player,anchor,index,0)) return nullptr;
        return anchor;
    }

    static std::uint16_t gripped_rope(AActor* player) {
        auto* rope=object_field(player,L"RopeActor");
        if (!rope || enemy_flag(rope,L"bGrabbed")!=true || object_field(rope,L"Owner")!=player) return 0;
        auto* attached=object_field(rope,L"AttachDummyRope");
        if (!attached) attached=object_field(rope,L"AttachComponent");
        auto* owner=attached ? attached->GetOuterPrivate() : nullptr;
        auto* base=static_cast<UClass*>(find(GimmickClass));
        if (!usable(base)) return 0;
        if (!usable(owner) || !owner->IsA(base))
            owner=animation_object(player,L"/Script/MadeInAbyss.MIAPlayerBase:GetRopeInteractingGimmick");
        if (!usable(owner) || !owner->IsA(base) || !owner->HasAnyFlags(RF_WasLoaded)) return 0;
        auto* anchor=static_cast<AActor*>(owner);
        if (pickup_world(anchor)!=player->GetWorld() || route_kind(anchor)!=RouteKind::rope) return 0;
        const int index=stock_number(anchor,L"GimmickIndex").value_or(0);
        return index>0 && index<=1024?static_cast<std::uint16_t>(index):0;
    }

    void show_rope_grips(AActor* player,UWorld* world,const std::vector<RemotePlayer>& peers,
                         const std::unordered_map<PeerId,Proxy>& proxies,ULONGLONG now) {
        for (auto& [index,grip]:grips_) grip.used=false;
        for (const auto& peer:peers) {
            const auto index=peer.rope_anchor;
            if (!index || !peer.combat_alive) continue;
            auto& grip=grips_[index];
            if (std::exchange(grip.used,true) || now<grip.retry) continue;
            const auto host=host_routes_.find(index);
            const auto guest=guest_routes_.find(index);
            auto* anchor=static_cast<AActor*>(host!=host_routes_.end() && host->second.kind==RouteKind::rope
                ? host->second.actor.Get() : guest!=guest_routes_.end() && guest->second.local.kind==RouteKind::rope
                ? guest->second.actor.Get() : nullptr);
            if (!usable(anchor) || pickup_world(anchor)!=world) { grip.used=false; continue; }
            std::array<AActor*,MaxPlayers> bodies{};
            std::size_t count=0;
            for (const auto& member:peers) {
                if (member.rope_anchor!=index || !member.combat_alive || count>=MaxGuests) continue;
                const auto it=proxies.find(member.peer);
                if (it==proxies.end() || it->second.appearance!=member.appearance) continue;
                auto* body=static_cast<AActor*>(it->second.actor.Get());
                if (usable(body) && body->GetWorld()==world) bodies[count++]=body;
            }
            auto* local=count && gripped_rope(player)==index ? object_field(player,L"RopeActor") : nullptr;
            if (local) bodies[count++]=player;
            std::sort(bodies.begin(),bodies.begin()+count,[](AActor* a,AActor* b){return actor_pose(a).z>actor_pose(b).z;});
            if (grip.anchor.Get()!=anchor || !std::equal(bodies.begin(),bodies.begin()+count,
                grip.bodies.begin(),grip.bodies.end(),[](AActor* body,const FWeakObjectPtr& id){return id.Get()==body;}))
                retire_grip(grip);
            grip.player=player;
            if ((grip.cables.empty() && installed_rope(player,anchor)!=true) ||
                !update_grip(grip,anchor,world,{bodies.data(),count},now)) {
                retire_grip(grip);
                grip.retry=now+250;
            } else if (local) {
                // Only mask the stock cable after every shared segment is ready.
                // The local rope actor still drives climbing and collision.
                constexpr std::array parts{L"CableFirst",L"CableMiddle",L"CableSecond"};
                for (std::size_t i=0;i<parts.size();++i) {
                    auto* cable=pickup_scene(static_cast<AActor*>(local),parts[i]);
                    if (!cable || enemy_flag(cable,L"bVisible")!=true) continue;
                    grip.hidden_local[i]=cable;
                    if (grip.hidden_local[i].Get()==cable) pickup_visibility(cable,false,false);
                }
            }
            grip.used=true;
        }
        for (auto it=grips_.begin();it!=grips_.end();) {
            if (it->second.used) { ++it; continue; }
            retire_grip(it->second);
            it=grips_.erase(it);
        }
        swing_ropes(player,peers,now);
    }

private:
