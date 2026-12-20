// Included inside Drive, read-only on the game thread. No wire position or clip
// is substituted for a failed local world, animation or visibility observation.
struct ObsLink {
    std::string type, team, source;
    std::uint32_t net{};
    int stock{};
    std::optional<float> delivered, received_yaw;
    std::string placement, wire_class, wire_clip;
};
struct ObsSample {
    std::string fields, target, clip, status, montage, anim_instance, anim_mode, sequence_path;
    std::optional<float> hp, phase, sequence_seconds;
    std::optional<bool> anim_bound, anim_playing;
    bool attack{};
};
struct ObsLast {
    std::string target, clip, status, task;
    std::optional<float> hp, phase;
    ULONGLONG tick{}, last_attack{}, task_at{};
    unsigned seen_pass{};
    bool seen{}, attacking{};
};
std::unordered_map<UObject*, ObsLink> obs_links;
std::unordered_map<std::string, ObsLast> obs_last;
UWorld* obs_world{};
AActor* obs_player{};
ULONGLONG obs_next{};
unsigned obs_pass{};
bool obs_reading{};
bool observed_party{};
std::array<std::string, MaxStockCompanions> previous_binding{};
std::array<std::string, MaxStockCompanions> observed_slot{};

static std::string entity_id(UObject* o) {
    if (!usable(o)) return {};
    const auto s = o->GetPathName();
    if (auto path = item_name(s); !path.empty()) return path;
    const int n = WideCharToMultiByte(CP_UTF8,0,s.c_str(),-1,nullptr,0,nullptr,nullptr);
    if (n<=1) return {};
    std::string out(static_cast<size_t>(n),'\0');
    WideCharToMultiByte(CP_UTF8,0,s.c_str(),-1,out.data(),n,nullptr,nullptr);
    out.pop_back();
    return out;
}
static bool obs_is(UObject* o, const wchar_t* type) {
    if (!usable(o)) return false;
    // Native script classes are shared across observations. Retry a miss or expired handle.
    static std::map<std::wstring, FWeakObjectPtr, std::less<>> classes;
    auto it=classes.find(type);
    auto* cls=it==classes.end()?nullptr:static_cast<UClass*>(it->second.Get());
    if (!usable(cls)) {
        cls=static_cast<UClass*>(find(type));
        if (!usable(cls)) return false;
        classes[type]=cls;
    }
    return o->IsA(cls);
}
std::string obs_q(std::string_view v) const { return v.empty() ? "null" : jsonq(v); }
static std::string obs_b(std::optional<bool> f) { return !f ? "null" : *f ? "true" : "false"; }
static std::string obs_n(std::optional<float> f) {
    if (!f || !std::isfinite(*f)) return "null";
    char s[48]; std::snprintf(s,sizeof s,"%.8g",*f); return s;
}
static std::string obs_xyz(float x,float y,float z) {
    if (!(std::isfinite(x)&&std::isfinite(y)&&std::isfinite(z))) return "null";
    char buf[128]; std::snprintf(buf,sizeof buf,"[%.9g,%.9g,%.9g]",x,y,z); return buf;
}
static std::string obs_vec(UObject* source,const wchar_t* query) {
    std::array<float,3> p{};
    return components(source,query,p) ? obs_xyz(p[0],p[1],p[2]) : "null";
}
static std::optional<std::int32_t> obs_int(UObject* o,const wchar_t* field) {
    if (!usable(o)) return {};
    return animation_field<std::int32_t>({o->GetClassPrivate(),o},field,L"IntProperty");
}
// A missing blackboard or getter is distinct from a valid empty TargetActor.
template<class T> static std::optional<T> obs_key(UObject* ctrl,const wchar_t* field) {
    if (!usable(ctrl) || !object_field(ctrl,L"BlackboardComponent")) return {};
    auto v=readKey<T>(ctrl,field);
    if constexpr(std::is_same_v<T,UObject*>) if (v && *v && !usable(*v)) return {};
    return v;
}
static std::string obs_class(UObject* o) {
    return usable(o) ? item_name(o->GetClassPrivate()->GetName()) : std::string{};
}
std::string obs_team(UObject* o) const {
    if (!usable(o)) return {};
    const auto it=obs_links.find(o);
    if (it!=obs_links.end()) return it->second.team;
    if (obs_is(o,L"/Script/MadeInAbyss.MIAEnemyBase")) return "enemy";
    if (obs_is(o,L"/Script/MadeInAbyss.MIAAISupporterBase"))
        return guest ? "client_companion" : "host_companion";
    return {};
}
int obs_focus(AActor* actor) const {
    for (size_t i=0;i<2;++i) if (actor && encounter_subject(i)==actor) return static_cast<int>(i);
    return -1;
}
static std::string obs_type(AActor* actor,const std::string& type) {
    if (obs_is(actor,L"/Script/MadeInAbyss.MIAEnemyBase")) return "enemy";
    if (obs_is(actor,L"/Script/MadeInAbyss.MIAAISupporterBase")) return "companion";
    if (obs_is(actor,L"/Script/MadeInAbyss.MIAFishBase")) return "fish";
    if (obs_is(actor,L"/Script/MadeInAbyss.MIAPlayerBase")) return "player";
    if (obs_is(actor,L"/Script/Engine.Pawn")) return "npc";
    if (type.find("Bullet")!=type.npos || type.find("Projectile")!=type.npos ||
        object_field(actor,L"ProjectileMovement")) return "projectile";
    if (type.find("Item")!=type.npos || type.find("Collect")!=type.npos ||
        type.find("Drop")!=type.npos || type.find("Mining")!=type.npos) return "item";
    if (obs_is(actor,L"/Script/MadeInAbyss.MIAGimmickBase")) return "gimmick";
    return "actor";
}

// Observe the real party before and after the normal disconnect path. A slot
// can belong to a visitor even though the native controller lives on the host.
std::array<std::string,MaxStockCompanions> party_ids(AActor* pawn,UWorld* world){
    std::array<std::string,MaxStockCompanions> ids{};
    const auto* slots=stock_party_slots(stock_party_mode(pawn,world));
    if (!slots || slots->Num()<1) {ids.fill("unknown");return ids;}
    auto* entries=static_cast<UObject* const*>(slots->GetData());
    for (int i=1; i<slots->Num() && i<=static_cast<int>(ids.size()); ++i)
        ids[i-1]=entity_id(entries[i]);
    return ids;
}
void observe_party_return(AActor* pawn,UWorld* world){
    const auto ids=party_ids(pawn,world);
    const bool verified=ids==observed_slot && !std::ranges::any_of(ids,[](const auto& id){return id=="unknown";});
    record("support_teardown","\"active\":"+obs_b(bridge.impl_->live_support.active())+
           ",\"same_party\":"+obs_b(verified)+",\"slot_one\":"+obs_q(ids.front()));
}
void observe_support(AActor* pawn,UWorld* w) {
    auto& game=*bridge.impl_;
    const auto& support=game.live_support;
    if (!observed_party && !support.active()) {
        observed_slot=party_ids(pawn,w);
        observed_party=observed_slot[0]!="unknown" && (!encounter_.companion_id || !observed_slot[0].empty());
    }
    for (std::size_t i=0;i<support.links.size();++i) {
        const auto& link=support.links[i];
        const auto& key=link.key;
        auto* body=static_cast<AActor*>(link.pawn.Get());
        AActor* display{};
        if (key.token && usable(body) && body->GetWorld()==w && key.slot<MaxStockCompanions) {
            obs_links[body]={"companion","client_companion","native",0,key.id};
            if (guest && support.suspended[i].Get()==body) {
                RemotePlayer local{};
                local.peer=Guest;
                local.map=key.map;
                local.appearance=key.appearance;
                local.companions[i].instance=key.instance;
                display=support.observed_display().swoop_target(local,i).first;
                if (usable(display)) {
                    auto& view=obs_links[display];
                    view={"companion","client_companion","replica",0,key.id};
                    view.delivered=link.hp;
                }
            }
        }
        std::string binding;
        if (key.token) binding=to_string(key.token)+"/"+to_string(static_cast<unsigned>(key.phase))+
                             "/"+entity_id(body)+"/"+entity_id(display);
        if (previous_binding[i]==binding) continue;
        previous_binding[i]=std::move(binding);
        record("support_binding","\"seat\":"+to_string(i+1)+",\"slot\":"+to_string(key.slot)+
            ",\"stock_id\":"+to_string(key.id)+",\"instance\":"+to_string(key.instance)+
            ",\"token\":"+to_string(key.token)+",\"phase\":"+to_string(static_cast<unsigned>(key.phase))+
            ",\"state\":"+obs_b(key.token && key.phase==SupportPhase::state)+
            ",\"pawn\":"+obs_q(entity_id(body))+",\"display\":"+obs_q(entity_id(display))+
            ",\"brain_held\":"+obs_b(bird_curse_flag(object_field(object_field(body,L"Controller"),L"BrainComponent"),
                                                     L"/Script/AIModule.BrainComponent:IsPaused"))+
            ",\"suspended\":"+obs_b(support.suspended[i].Get()!=nullptr),true);
    }
}
void obs_refresh(AActor* pawn,UWorld* w) {
    obs_world=w;
    obs_player=pawn;
    obs_links.clear();
    const auto local=encounter_player_role();
    const auto remote=guest ? "host" : "client";
    obs_links[pawn]={"player",local,"native"};
    auto* slots=stock_party_slots(stock_party_mode(pawn,w));
    if (slots && slots->Num()>1) {
        auto* rows=static_cast<UObject**>(slots->GetData());
        for (int i=1;i<slots->Num();++i)
            if (obs_is(rows[i],L"/Script/MadeInAbyss.MIAAISupporterBase"))
                obs_links[rows[i]]={"companion",encounter_companion_role(),"native"};
    }
    if (baseline) return;
    auto& game=*bridge.impl_;
    for (const auto& target:game.guest_targets.active_targets()) {
        if (usable(target.pawn) && target.pawn->GetWorld()==w) obs_links[target.pawn]={"proxy","client","proxy"};
    }
    for (const auto& [peer,proxy]:game.proxies) {
        auto* body=proxy.actor.Get();
        if (usable(body)) obs_links[body]={"player",remote,"replica"};
        if (auto* shape=proxy.collision.actor();usable(shape)) obs_links[shape]={"proxy",remote,"proxy"};
    }
    for (const auto& player:session.visible_remotes()) {
        for (std::size_t i=0;i<player.companions.size();++i) {
            const auto& member=player.companions[i];
            if (!member.instance) continue;
            auto [body,cap]=game.companion_display.swoop_target(player,i);
            auto team=guest ? "host_companion":"client_companion";
            if (usable(body)) obs_links[body]={"companion",team,"replica",0,member.stock_id};
            if (usable(cap)) obs_links[cap]={"proxy",team,"proxy",0,member.stock_id};
        }
    }
    observe_support(pawn,w);
    const auto& view=guest ? session.visible_enemies() : game.enemy_mirror.roster();
    for (const auto& row:view.enemies) {
        auto* actor=guest ? game.enemy_mirror.visual_enemy(row.id,w) : game.enemy_mirror.live_enemy(w,row.id);
        if (!usable(actor)) continue;
        const auto fish=stock_fish_mesh(row.mesh);
        auto& link=obs_links[actor];
        link.type=fish?"fish":"enemy"; link.source=guest?"replica":"native";
        link.team=fish?"":"enemy"; link.net=row.id;
        if (guest) {
            if (!fish) link.delivered=row.health.current;
            link.received_yaw=row.pose.yaw;
            if (row.spawn_anchor) {
                link.placement=row.spawn_anchor->placement;
                link.wire_class=row.spawn_anchor->enemy_class;
            }
            if (row.animation) link.wire_clip=row.animation->asset;
            if (row.presentation) link.stock=row.presentation->gauge_id;
        }
    }
    // A corpse can outlive its wire roster row. Preserve the witnessed weak actor identity
    // only until its lifetime ends. A replacement actor must earn its own link.
    if (guest) for (std::size_t i=0;i<encounter_.subjects.size();++i) {
        const auto& subject=encounter_.subjects[i];
        const auto& site=i?spec.secondary:spec.primary;
        auto* body=encounter_subject(i);
        if (subject.linked && subject.network && (site.kind=="enemy_fauna" || site.kind=="plant_hazard") && body &&
            body->GetWorld()==w && !obs_links.contains(body))
            obs_links[body]={"enemy","enemy","replica",subject.network,site.stock_id};
    }
}
static std::string obs_status(AActor* actor) {
    auto* state=checkpoint_abnormal_manager(actor);
    if (!state) {
        auto* native=object_field(actor,L"AbnormalState");
        if (obs_is(native,L"/Script/MadeInAbyss.MIAAbnormalState")) state=native;
    }
    const auto conditions=checkpoint_conditions(state);
    const auto curse=checkpoint_player_tag(actor,L"State.AbyssCursing");
    auto* status=status_manager(actor);
    std::optional<float> load;
    if (status) load=animation_field<float>({status->GetClassPrivate(),status},L"RisingLoadGauge",L"FloatProperty");
    std::string body="{\"curse\":"+obs_b(curse)+",\"rising_load\":"+obs_n(load)+",\"mask\":"+
                     (conditions ? to_string(conditions->conditions):"null");
    if (conditions) {
        constexpr const char* keys[]{"blue_poison","red_poison","tama_poison","numbness","arm_injury","leg_injury"};
        for(size_t i=0;i<std::size(keys);++i) {
            body+=",\""+std::string(keys[i])+"\":";
            body+=(conditions->conditions & (1u<<i)) ? obs_n(conditions->timers[i]) : "null";
        }
    }
    return body+"}";
}
static bool obs_attack(std::string_view name) {
    for (auto token:{"Attack","Atk_","Bite","Spit","JumpPress","Swoop","Rush","Shoot","Throw","Charge"})
        if (name.find(token)!=name.npos) return true;
    return false;
}
// Native methods live for the process. Resolve each optional query once. A
// missing signature is unknown, including when a newer loader lacks the call.
static std::optional<bool> obs_playback(UObject* node,UFunction* call,UObject* montage=nullptr) {
    if (!usable(node) || !usable(call) || !node->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return {};
    const auto size=call->GetParmsSize();
    auto* result=scalar(call,L"ReturnValue",L"BoolProperty",1,size);
    if (!result || size>16) return {};
    alignas(16) std::array<std::byte,16> frame{};
    if (montage) {
        auto* input=scalar(call,L"Montage",L"ObjectProperty",sizeof(UObject*),size);
        if (!input || !obs_is(montage,L"/Script/Engine.AnimMontage")) return {};
        *input->ContainerPtrToValuePtr<UObject*>(frame.data())=montage;
    }
    node->ProcessEvent(call,frame.data());
    return static_cast<FBoolProperty*>(result)->GetPropertyValueInContainer(frame.data());
}
void obs_animation(UObject* body,ObsSample& row,AActor* subject) {
    auto* anim=animation_object(body,L"/Script/Engine.SkeletalMeshComponent:GetAnimInstance");
    if (subject && obs_is(anim,L"/Script/Engine.AnimInstance")) {
        row.anim_instance=entity_id(anim);
        row.anim_mode="graph";
        auto* mesh=animation_object(anim,L"/Script/Engine.AnimInstance:GetOwningComponent");
        auto* owner=animation_object(body,L"/Script/Engine.ActorComponent:GetOwner");
        if (mesh && owner) row.anim_bound=(mesh==body && owner==subject);
    }
    auto* action=animation_object(anim,L"/Script/Engine.AnimInstance:GetCurrentActiveMontage");
    if (action) {
        row.montage=key(action);
        row.phase=montage_value(anim,action,L"/Script/Engine.AnimInstance:Montage_GetPosition");
        if (subject) {
            static auto* playing=function(L"/Script/Engine.AnimInstance:Montage_IsPlaying",2,16);
            row.anim_mode="montage";
            row.anim_playing=obs_playback(anim,playing,action);
        }
        if (row.phase) if(auto part=sample_montage(action,*row.phase,1.f)) {
            row.clip=key(part->sequence);
            if (subject && obs_is(part->sequence,L"/Script/Engine.AnimSequence")) {
                row.sequence_path=entity_id(part->sequence);
                row.sequence_seconds=part->position; // Sequence-local, not montage timeline.
            }
        }
        if (row.clip.empty()) row.clip=key(action);
    } else if (obs_is(anim,L"/Script/Engine.AnimSingleNodeInstance")) {
        auto* track=animation_object(anim,L"/Script/Engine.AnimSingleNodeInstance:GetAnimationAsset");
        if (track) row.clip=key(track);
        // Retail exposes playback position on the mesh for a single-node animation.
        row.phase=native_float(body,L"/Script/Engine.SkeletalMeshComponent:GetPosition");
        if (subject) {
            static auto* playing=function(L"/Script/Engine.SkeletalMeshComponent:IsPlaying",1,8);
            row.anim_mode="single_node";
            row.anim_playing=obs_playback(body,playing);
            if (obs_is(track,L"/Script/Engine.AnimSequence")) {
                row.sequence_path=entity_id(track);
                row.sequence_seconds=row.phase;
            }
        }
    }
    row.attack=obs_attack(row.clip);
}
// The retail game moves the player onto a component, not necessarily a character root.
std::string obs_support(AActor* actor) {
    auto* movement=object_field(actor,L"CharacterMovement");
    if(!usable(movement))return {};
    auto structure=[](AnimRow holder,const wchar_t* name,const wchar_t* expected)->AnimRow {
        auto* type=static_cast<UScriptStruct*>(find(expected));
        if(!usable(type)||!usable(holder.type)||!holder.data||type->GetStructureSize()<=0)return {};
        auto* prop=scalar(holder.type,name,L"StructProperty",type->GetStructureSize(),holder.type->GetStructureSize());
        if(!prop||static_cast<FStructProperty*>(prop)->GetStruct().Get()!=type)return {};
        return {type,prop->ContainerPtrToValuePtr<void>(holder.data)};
    };
    auto based=structure({actor->GetClassPrivate(),actor},L"BasedMovement",L"/Script/Engine.BasedMovementInfo");
    auto* base=based.type?animation_field<UObject*>(based,L"MovementBase",L"ObjectProperty").value_or(nullptr):nullptr;
    auto floor=structure({movement->GetClassPrivate(),movement},L"CurrentFloor",L"/Script/Engine.FindFloorResult");
    auto hit=structure(floor,L"HitResult",L"/Script/Engine.HitResult");
    auto* shape=hit.type?scalar(hit.type,L"Component",L"WeakObjectProperty",sizeof(FWeakObjectPtr),hit.type->GetStructureSize()):nullptr;
    auto* ground=shape?shape->ContainerPtrToValuePtr<FWeakObjectPtr>(hit.data)->Get():nullptr;
    std::optional<bool> walk;
    if(floor.type) for (int width:{4,1}) if(auto* bit=scalar(floor.type,L"bWalkableFloor",L"BoolProperty",width,floor.type->GetStructureSize())){
        walk=static_cast<FBoolProperty*>(bit)->GetPropertyValueInContainer(floor.data);break;
    }
    bool supported=native_bool(movement,L"/Script/Engine.NavMovementComponent:IsMovingOnGround");
    return ",\"grounded\":"+obs_b(supported)+",\"walkable\":"+obs_b(walk)+
       ",\"movement_base\":"+obs_q(entity_id(base))+",\"floor_component\":"+obs_q(entity_id(ground))+
       ",\"standing_on\":"+obs_q(supported&&walk==true&&usable(base)&&base==ground?entity_id(base->GetOuterPrivate()):"");
}

// Inspect actual slot materials and texture overrides in their parent chains.
// A missing texture property is not evidence that the material has no textures.
std::string obs_materials(UObject* body) {
    auto* call=function(L"/Script/Engine.PrimitiveComponent:GetNumMaterials",1,8);
    if(!usable(body)||!call||!body->IsA(static_cast<UClass*>(call->GetOuterPrivate())))return {};
    auto* ret=scalar(call,L"ReturnValue",L"IntProperty",4,call->GetParmsSize());
    if(!ret)return {};
    alignas(8) std::array<std::byte,8> frame{};
    body->ProcessEvent(call,frame.data());
    int count=*ret->ContainerPtrToValuePtr<int>(frame.data());
    if(count<0||count>64)return {};
    auto* type=static_cast<UScriptStruct*>(find(L"/Script/Engine.TextureParameterValue"));
    auto* info=static_cast<UScriptStruct*>(find(L"/Script/Engine.MaterialParameterInfo"));
    std::string mats="[",textures="[";
    for(int i=0;i<count;++i) {
        auto* mat=ReplicaMaterial::material_at(body,i);
        if(i)mats+=",";
        if(obs_is(mat,L"/Script/Engine.MaterialInstanceDynamic"))mat=object_field(mat,L"Parent");
        mats+=obs_q(entity_id(mat));
        if(!usable(type))continue;
        std::set<std::string> names;
        int depth=0;
        for(auto* node=ReplicaMaterial::material_at(body,i);usable(node)&&depth++<8;node=object_field(node,L"Parent")){
            const int stride=type->GetStructureSize();
            auto* array=stock_array_view(node,L"TextureParameterValues",L"StructProperty",stride,128);
            if(!array)break;
            for(int j=0;j<array->Num();++j){
                AnimRow param{type,static_cast<std::byte*>(array->GetData())+stride*j};
                auto* tex=animation_field<UObject*>(param,L"ParameterValue",L"ObjectProperty").value_or(nullptr);
                if(!usable(tex))continue;
                auto* keyField=usable(info)?scalar(type,L"ParameterInfo",L"StructProperty",info->GetStructureSize(),stride):nullptr;
                auto name=keyField?animation_field<FName>({info,keyField->ContainerPtrToValuePtr<void>(param.data)},L"Name",L"NameProperty"):std::optional<FName>{};
                auto label=name?item_name(name->ToString()):to_string(j);
                if(!names.insert(label).second)continue;
                if(textures.size()>1)textures+=",";
                textures+=jsonq(to_string(i)+":"+label+":"+entity_id(tex));
            }

        }
    }
    return ",\"materials\":"+mats+"],\"textures\":"+(textures.size()>1?textures+"]":"null");
}
static std::optional<int> obs_visibility(UObject* control) {
    if(!usable(control))return {};
    auto* get=function(L"/Script/UMG.Widget:GetVisibility",1,8);
    if(!get||!control->IsA(static_cast<UClass*>(get->GetOuterPrivate())))return {};
    auto* value=scalar(get,L"ReturnValue",L"EnumProperty",1,get->GetParmsSize());
    if(!value)return {};
    alignas(8) std::array<std::byte,8> buf{};
    control->ProcessEvent(get,buf.data());
    return *value->ContainerPtrToValuePtr<std::uint8_t>(buf.data());
}
static std::optional<std::string> obs_nameplate_text(UObject* control) {
    if(!menu_ui::is_a(control,L"/Script/UMG.TextBlock"))return {};
    auto* get=function(L"/Script/UMG.TextBlock:GetText",1,32);
    auto* out=text_parameter(get,L"ReturnValue");
    if(!out)return {};
    alignas(16) std::array<std::byte,32> buf{};
    out->InitializeValue_InContainer(buf.data());
    control->ProcessEvent(get,buf.data());
    const auto text=out->ContainerPtrToValuePtr<FText>(buf.data())->ToString();
    out->DestroyValue_InContainer(buf.data());
    if(text.empty())return std::string{};
    if(text.size()>512)return {};
    const int count=WideCharToMultiByte(CP_UTF8,0,text.c_str(),-1,nullptr,0,nullptr,nullptr);
    if(count<=1)return {};
    std::string utf8(static_cast<size_t>(count),'\0');
    WideCharToMultiByte(CP_UTF8,0,text.c_str(),-1,utf8.data(),count,nullptr,nullptr);
    utf8.pop_back();
    return utf8;
}
std::string obs_gauge(AActor* actor,const ObsLink* link) {
    const bool replica=link&&link->source=="replica";
    auto* plate=object_field(actor,L"BP_EnemyHPGaugeComponent");
    auto* widget=object_field(plate,L"EnemyHPGauge");
    std::optional<bool> known=usable(widget);
    std::string binding="component";
    if(replica){
        widget=bridge.impl_->enemy_mirror.observed_gauge(actor);
        known=usable(widget);
        binding="replica_widget";
    }
    auto* panel=object_field(widget,L"StatusPanel");
    auto* textSlot=object_field(widget,L"TextSlot");
    auto* name=textSlot&&menu_ui::is_a(textSlot,L"/Script/UMG.PanelWidget")?menu_ui::child_at(textSlot,0):nullptr;
    auto label=usable(name)?obs_nameplate_text(name):std::optional<std::string>{};
    const auto root=obs_visibility(widget),pane=obs_visibility(panel),slotVis=obs_visibility(textSlot),text=obs_visibility(name);
    auto alpha=native_float(panel,L"/Script/UMG.Widget:GetRenderOpacity");
    auto rootAlpha=native_float(widget,L"/Script/UMG.Widget:GetRenderOpacity");
    const auto viewport=usable(widget)?std::optional<bool>(menu_ui::button_state(widget,L"/Script/UMG.UserWidget:IsInViewport")):std::nullopt;
    const auto hidden=[](std::optional<int> v){return v==1||v==2;};
    std::optional<bool> shown;
    if(known==false||viewport==false||hidden(root)||hidden(pane)||hidden(slotVis)||hidden(text)||
       (alpha&&*alpha<=.01f)||(rootAlpha&&*rootAlpha<=.01f)||(label&&label->empty()))shown=false;
    else if(known==true&&viewport==true&&root&&text&&label&&(!panel||pane)&&(!textSlot||slotVis))shown=true;
    const auto visibility=[](std::optional<int> v){return v?to_string(*v):"null";};
    return ",\"gauge_eligible\":"+obs_b(replica?link->stock>0:enemy_labels::capture(actor,actor_pose(actor)).id!=0)+
           ",\"gauge_present\":"+obs_b(known)+",\"gauge_visible\":"+obs_b(shown)+
           ",\"gauge_widget\":"+obs_q(entity_id(widget))+",\"gauge_binding\":"+jsonq(binding)+
           ",\"gauge_text\":"+(label?jsonq(*label):"null")+",\"gauge_viewport\":"+obs_b(viewport)+
           ",\"gauge_root_visibility\":"+visibility(root)+",\"gauge_panel_visibility\":"+visibility(pane)+
           ",\"gauge_slot_visibility\":"+visibility(slotVis)+",\"gauge_text_visibility\":"+visibility(text)+
           ",\"gauge_alpha\":"+obs_n(alpha)+",\"gauge_root_alpha\":"+obs_n(rootAlpha);
}


ObsSample obs_sample(AActor* actor,bool snapshot=false) {
    ObsSample row;
    const auto id=entity_id(actor);
    const auto cls=obs_class(actor);
    auto it=obs_links.find(actor);
    const ObsLink* link=it==obs_links.end()?nullptr:&it->second;
    const std::string type=link?link->type:obs_type(actor,cls);
    const int focus=obs_focus(actor);
    const auto pose=actor_pose(actor);
    const auto rot=actor->K2_GetActorRotation();
    const bool character=obs_is(actor,L"/Script/MadeInAbyss.MIACharacterBase");
    const bool replicated=link && link->source=="replica";
    auto* controller=character||type=="fish"||type=="npc" ? object_field(actor,L"Controller"):nullptr;
    const auto target=obs_key<UObject*>(controller,L"TargetActor");
    auto* victim=target.value_or(nullptr);
    if (target) row.target=victim?obs_team(victim):"none";
    const auto attack=obs_int(actor,L"AttackID");
    auto* owner=object_field(actor,L"Owner");
    auto* site=object_field(actor,L"OwnerSpawner");
    const auto team=obs_team(actor);
    int stock_id=0;
    if (type=="enemy") stock_id=obs_int(actor,L"EnemyId").value_or(0);
    else if (type=="companion") stock_id=obs_int(actor,L"SupporterID").value_or(0);
    else if (type=="fish") stock_id=obs_int(actor,L"FishID").value_or(0);
    else if (type=="item") stock_id=obs_int(actor,L"ItemId").value_or(0);
    if (stock_id<=0 && link && link->stock>0) stock_id=link->stock;
    auto* body=object_field(actor,replicated?L"SkeletalMeshComponent":L"Mesh");
    if (!obs_is(body,MeshComponentClass)) body=nullptr;
    const bool media=spec.arena() && (focus>=0 || type=="player" || type=="companion");
    std::optional<bool> visible;
    if(body) {
        obs_animation(body,row,media?actor:nullptr);
        visible=visible_part(body);
    }
    if (character) {
        row.hp=native_float(actor,L"/Script/MadeInAbyss.MIACharacterBase:GetHealth");
        row.status=obs_status(actor);
    }
    auto last=obs_last.find(id);
    const bool observed_task=last!=obs_last.end()&&elapsed()<=last->second.task_at+250;
    const auto hidden=enemy_flag(actor,L"bHidden");
    auto& out=row.fields;
    out.reserve(880);
    out="\"id\":"+obs_q(id)+",\"class\":"+obs_q(cls)+",\"type\":"+obs_q(type)+
        ",\"source\":"+obs_q(link?link->source:"native")+",\"team\":"+obs_q(team)+
        ",\"net_id\":"+(link&&link->net?to_string(link->net):"null")+
        ",\"stock_id\":"+(stock_id>0?to_string(stock_id):"null")+
        ",\"focus_index\":"+(focus>=0?to_string(focus):"null")+
        ",\"owner\":"+obs_q(entity_id(owner))+
        ",\"spawn_site\":"+obs_q(site?entity_id(site):link?link->placement:"")+
        ",\"position\":"+obs_xyz(pose.x,pose.y,pose.z)+
        ",\"rotation\":"+obs_xyz(float(rot.GetPitch()),float(rot.GetYaw()),float(rot.GetRoll()))+
        ",\"health\":"+obs_n(row.hp)+",\"hidden\":"+obs_b(hidden)+
        ",\"collision\":"+obs_b(actor->GetActorEnableCollision())+
        ",\"tick\":"+obs_b(actor->IsActorTickEnabled())+
        ",\"ai_state\":"+(observed_task?obs_q(last->second.task):"null")+
        ",\"target\":"+obs_q(row.target)+",\"target_id\":"+obs_q(entity_id(victim))+
        ",\"attack\":"+(attack?to_string(*attack):"null")+
        ",\"clip\":"+obs_q(row.clip)+",\"statuses\":"+(row.status.empty()?"null":row.status);
    if (replicated) {
        out+=",\"wire_class\":"+obs_q(link->wire_class)+",\"wire_clip\":"+obs_q(link->wire_clip)+
             ",\"received_health\":"+obs_n(link->delivered)+",\"received_yaw\":"+obs_n(link->received_yaw);
        if (guest && link->net && type=="enemy") {
            const auto* applied=bridge.impl_->enemy_mirror.observed_replica(link->net,actor);
            out+=",\"actor_bound\":"+obs_b(applied!=nullptr);
            if (applied) out+=",\"actor_target_yaw\":"+obs_n(applied->target.yaw)+
                ",\"actor_pose_yaw\":"+obs_n(applied->pose.yaw)+",\"applied_health\":"+obs_n(applied->health.current);
        }
    }
    if (character||body||focus>=0||type=="fish"||type=="projectile") {
        out+=",\"velocity\":"+obs_vec(actor,L"/Script/Engine.Actor:GetVelocity")+
             ",\"controller\":"+obs_q(entity_id(controller))+
             ",\"mesh\":"+obs_q(entity_id(object_field(body,L"SkeletalMesh")))+
             ",\"mesh_visible\":"+obs_b(visible)+
             ",\"mesh_position\":"+obs_vec(body,L"/Script/Engine.SceneComponent:K2_GetComponentLocation")+
             ",\"mesh_rotation\":"+obs_vec(body,L"/Script/Engine.SceneComponent:K2_GetComponentRotation")+
             ",\"clip_seconds\":"+obs_n(row.phase);
    }
    if (controller) {
        auto condition=obs_key<std::int32_t>(controller,L"ConditionIndex");
        auto aim=obs_key<UObject*>(controller,L"PlayerActor");
        out+=",\"condition_index\":"+(condition?to_string(*condition):"null")+
             ",\"player_key\":"+obs_q(entity_id(aim.value_or(nullptr)));
        if (obs_is(victim,L"/Script/Engine.Actor")) {
            auto dist=gap(pose,actor_pose(static_cast<AActor*>(victim)));
            out+=",\"target_distance_cm\":"+obs_n(dist);
        }
    }
    if(actor==obs_player)out+=obs_support(actor);
    if(media) {
        out+=",\"anim_mode\":"+obs_q(row.anim_mode)+",\"anim_instance\":"+obs_q(row.anim_instance)+
             ",\"anim_bound\":"+obs_b(row.anim_bound)+",\"anim_playing\":"+obs_b(row.anim_playing)+
             ",\"sequence_path\":"+obs_q(row.sequence_path)+",\"sequence_seconds\":"+obs_n(row.sequence_seconds);
        if(focus<0)out+=",\"montage\":"+obs_q(row.montage)+",\"rendered\":"+obs_b(fx_rendered(body));
    }
    if(focus>=0) {
        const auto dying=[](const std::string& s){return s.find("Dead")!=s.npos||s.find("Death")!=s.npos||s.find("Die")!=s.npos;};
        out+=",\"montage\":"+obs_q(row.montage)+",\"death_clip\":"+obs_q(dying(row.clip)?row.clip:dying(row.montage)?row.montage:"")+
             ",\"rendered\":"+obs_b(fx_rendered(body));
        if(snapshot) {
            out+=obs_materials(body);
            if(type=="enemy")out+=obs_gauge(actor,link);
        }
    }
    return row;
}

struct ObsGuard {
    bool& active;
    explicit ObsGuard(bool& v):active(v){active=true;}
    ~ObsGuard(){active=false;}
};
std::string world_entities(AActor* pawn,UWorld* w) {
    if (obs_reading||!usable(pawn)||!usable(w)||pawn->GetWorld()!=w) return "null";
    ObsGuard lock(obs_reading);
    obs_refresh(pawn,w);
    std::string out="[";
    out.reserve(256*1024);
    bool ok=for_each_stock_actor(pawn,w,L"/Script/Engine.Actor",[&](AActor* a) {
        if (out.size()>1) out+=',';
        out+='{';out+=obs_sample(a,true).fields;out+='}';
    });
    if (!ok) return "null";
    out+=']';
    return out;
}
void observe_reset(){
    obs_world=nullptr;
    observed_party=false;previous_binding={};observed_slot={};
    obs_links.clear(); obs_last.clear();
    obs_player=nullptr;
    obs_next=0;obs_pass=0;
}
void measure_stats(AActor* pawn){
        auto* status = status_manager(pawn);
        if (!status || status->GetOuterPrivate() != pawn) return;
        auto* type = static_cast<UScriptStruct*>(find(L"/Script/MadeInAbyss.MIALvParameter"));
        auto* param = usable(type) ? scalar(status, L"Parameter", L"StructProperty", type->GetStructureSize(),
                                            status->GetClassPrivate()->GetPropertiesSize()) : nullptr;
        if (!param || static_cast<FStructProperty*>(param)->GetStruct().Get() != type) return;
        const AnimRow fields{type,param->ContainerPtrToValuePtr<void>(status)};
        const auto read = [&](const wchar_t* field) {
            return animation_field<float>(fields, field, L"FloatProperty").value_or(-1.f);
        };
        int result = -1, correction = -1;
        auto* def = function(L"/Script/MadeInAbyss.MIACharacterStatus:GetDefensePower", 2, 16);
        if (def && status->IsA(static_cast<UClass*>(def->GetOuterPrivate()))) {
            auto* power = scalar(def,L"Value",L"IntProperty",4,def->GetParmsSize());
            auto* delta = scalar(def,L"Correction",L"IntProperty",4,def->GetParmsSize());
            if (power && delta) {
                alignas(16) std::array<std::byte,16> frame{};
                status->ProcessEvent(def,frame.data());
                result = *power->ContainerPtrToValuePtr<int>(frame.data());
                correction = *delta->ContainerPtrToValuePtr<int>(frame.data());
            }
        }
        const auto hand=checkpoint_native::held_item_id(pawn).value_or(-1);
        record("pawn_stats","\"item_id\":"+to_string(hand)+"," +"\"id\":"+jsonq(entity_id(pawn))+",\"power\":"+to_string(result)+
               ",\"correction\":"+to_string(correction)+",\"base_defense\":"+to_string(read(L"Defensive"))+
               ",\"base_offense\":"+to_string(read(L"Offensive"))+",\"life\":"+to_string(read(L"Life"))+
               ",\"max_hp\":"+to_string(native_float(pawn,L"/Script/MadeInAbyss.MIACharacterBase:GetMaxHealth").value_or(-1.f)));
}
void obs_watch(AActor* a,UWorld* w,ULONGLONG now) {
    if (!usable(a)||a->GetWorld()!=w) return;
    const auto id=entity_id(a);
    if (id.empty()) return;
    auto& last=obs_last[id];
    if (last.seen_pass==obs_pass) return;
    last.seen_pass=obs_pass;
    auto s=obs_sample(a);
    const bool selected=obs_focus(a)>=0;
    const auto subject=selected?"focus":"participant";
    s.fields+=",\"subject\":"+jsonq(subject);
    // A visual may join mid-attack. Its first observation is not an AI spawn timestamp.
    if(!last.seen && (a==obs_player || bridge.impl_->guest_targets.owns_pawn(a))) measure_stats(a);
    if (!last.seen) record("spawn",s.fields+",\"basis\":\"first_observed\"",selected);
    if (!s.target.empty() && s.target!=last.target) {
        const bool acquired=last.target.empty()||last.target=="none";
        if (s.target!="none") record(acquired?"aggro":"switch",s.fields+",\"previous_target\":"+obs_q(last.target),selected);
        else if (!last.target.empty()) record("disengage",s.fields+",\"previous_target\":"+obs_q(last.target));
    }
    const bool restarted=last.phase&&s.phase&&*s.phase+.08f<*last.phase;
    if (s.attack&&(!last.attacking||s.clip!=last.clip||restarted)) {
        record("attack",s.fields+",\"basis\":\"clip_start\",\"since_attack_ms\":"+
               (last.last_attack?to_string(now-last.last_attack):"null"),selected);
        last.last_attack=now;
    }
    if (last.hp&&s.hp&&*last.hp>*s.hp) {
        record("hit",s.fields+",\"victim_id\":"+obs_q(id)+",\"victim\":"+obs_q(obs_team(a))+
               ",\"method\":\"observed_hp_delta\",\"damage\":"+obs_n(*last.hp-*s.hp)+
               ",\"before\":"+obs_n(last.hp)+",\"after\":"+obs_n(s.hp),true);
        if (*s.hp<=0) record("death",s.fields+",\"basis\":\"local_hp\"",true);
    }
    if (!last.status.empty() && last.status!=s.status && !s.status.empty())
        record("status",s.fields+",\"previous_status\":"+last.status);
    if (last.clip!=s.clip || restarted) record("animation",s.fields);
    record("motion",s.fields);
    last.seen=true;
    last.hp=s.hp;last.phase=s.phase;last.attacking=s.attack;
    last.clip=std::move(s.clip);last.target=std::move(s.target);last.status=std::move(s.status);
}
void observe_tick(AActor* pawn,UWorld* w,ULONGLONG now) {
    if (obs_reading||!usable(pawn)||!usable(w)||pawn->GetWorld()!=w) return;
    if (w!=obs_world) observe_reset();
    if (now<obs_next) return;
    ObsGuard lock(obs_reading);
    obs_next=now+66; ++obs_pass;
    obs_refresh(pawn,w);
    for (auto& [o,link]:obs_links) {
        if (link.type=="player"||link.type=="companion"||link.type=="proxy")
            obs_watch(static_cast<AActor*>(o),w,now);
    }
    obs_watch(encounter_subject(0),w,now);
    obs_watch(encounter_subject(1),w,now);
    for (auto it=obs_last.begin();it!=obs_last.end();) {
        if (it->second.seen_pass==obs_pass) {++it;continue;}
        if (it->second.seen) record("despawn","\"id\":"+obs_q(it->first)+",\"basis\":\"tracking_ended\"");
        it=obs_last.erase(it);
    }
}
// Observe real stock task, contact, damage and lifecycle callbacks. These are
// distinct from sampled health deltas. Never emit a second damage claim.
void observe_event(UObject* o,UFunction* f,void* args,bool after) {
    if (!after||obs_reading||!obs_world||!o||!f) return;
    static const FName execute(L"ReceiveExecuteAI",FNAME_Add),tick(L"ReceiveTickAI",FNAME_Add),
        damage(L"EventSendDamage",FNAME_Add),received(L"OnDamaged",FNAME_Add),
        post(L"BP_OnPostTakeDamage",FNAME_Add),any(L"ReceiveAnyDamage",FNAME_Add),
        contact(L"OnHitCollisionOverlap",FNAME_Add),dead(L"OnDeaded",FNAME_Add),
        knock(L"Knockback",FNAME_Add),lost(L"OnShowLost",FNAME_Add),
        attack(L"OnNotifyHitColsOn",FNAME_Add),off(L"OnNotifyHitColsOff",FNAME_Add),
        fire(L"OnNotifyAimFireBegin",FNAME_Add),retire(L"OnPreDisappear",FNAME_Add),
        endPlay(L"ReceiveEndPlay",FNAME_Add),removed(L"ReceiveDestroyed",FNAME_Add),
        point(L"ReceivePointDamage",FNAME_Add),condition(L"BP_OnDetrimentalEffectAdd",FNAME_Add);
    const auto fn=f->GetNamePrivate();
    if (fn==endPlay || fn==removed) {
        for (std::size_t i=0;i<encounter_.subjects.size();++i) {
            const auto& subject=encounter_.subjects[i];
            if (subject.observed && subject.actor.Get()==o)
                record("actor_retired","\"focus_index\":"+to_string(i)+",\"net_id\":"+to_string(subject.network)+
                       ",\"id\":"+obs_q(entity_id(o))+",\"method\":"+obs_q(key(f)),true);
        }
        return;
    }
    if (fn!=execute&&fn!=tick&&fn!=damage&&fn!=received&&fn!=post&&fn!=any&&fn!=contact&&
        fn!=dead&&fn!=knock&&fn!=lost&&fn!=attack&&fn!=off&&fn!=fire&&fn!=retire&&fn!=point&&fn!=condition) return;
    if (!usable(o)||!usable(f)) return;
    ObsGuard lock(obs_reading);
    auto object=[&](const wchar_t* field)->UObject* {
        auto* p=args?scalar(f,field,L"ObjectProperty",sizeof(UObject*),f->GetParmsSize()):nullptr;
        return p?*p->ContainerPtrToValuePtr<UObject*>(args):nullptr;
    };
    const bool task=fn==execute||fn==tick;
    auto* current=task?object(L"ControlledPawn"):o;
    if (!obs_is(current,L"/Script/Engine.Actor")) return;
    auto* actor=static_cast<AActor*>(current);
    if (actor->GetWorld()!=obs_world) return;
    const int index=obs_focus(actor);
    auto tag=obs_links.find(actor);
    if (index<0 && (tag==obs_links.end()||tag->second.type=="enemy"||tag->second.type=="fish")) return;
    const auto id=entity_id(actor);
    const auto prefix="\"id\":"+obs_q(id)+",\"team\":"+obs_q(obs_team(actor))+
       ",\"focus_index\":"+(index>=0?to_string(index):"null")+",\"method\":"+obs_q(key(f));
    if (task) {
        if (!obs_is(o,L"/Script/AIModule.BTTask_BlueprintBase")) return;
        auto& prev=obs_last[id];
        auto task_name=obs_class(o);
        prev.task_at=elapsed();
        if (fn==execute || prev.task!=task_name)
            record("ai",prefix+",\"ai_state\":"+obs_q(task_name));
        prev.task=std::move(task_name);
        return;
    }
    if (fn==condition || fn==post || fn==point || fn==damage) {
        auto* v=args?scalar(f,fn==point?L"ShotFromDirection":L"HitFromDirection",L"StructProperty",12,f->GetParmsSize()):nullptr;
        auto* direction=v?v->ContainerPtrToValuePtr<float>(args):nullptr;
        auto* source=object(L"DamageType");
        const auto* field=fn==condition?L"State":L"reactType";
        auto* prop=args?scalar(f,field,L"EnumProperty",1,f->GetParmsSize()):nullptr;
        if (!prop && args) prop=scalar(f,field,L"ByteProperty",1,f->GetParmsSize());
        auto* cls=args?scalar(f,L"DamageTypeClass",L"ClassProperty",sizeof(UClass*),f->GetParmsSize()):nullptr;
        record("native_response",prefix+",\"damage_type\":"+obs_q(entity_id(
                cls?*cls->ContainerPtrToValuePtr<UClass*>(args):usable(source)?source->GetClassPrivate():nullptr))+
            ",\"direction\":"+(direction?obs_xyz(direction[0],direction[1],direction[2]):"null")+
            (fn==condition?",\"condition\":" : ",\"reaction\":")+
            (prop?to_string(*prop->ContainerPtrToValuePtr<std::uint8_t>(args)):"null"));
        if (fn==condition || fn==point) return;
    }
    if(fn==post||fn==any||fn==received) {
        auto* amount=args?scalar(f,fn==received?L"damageAmount":L"Damage",L"FloatProperty",4,f->GetParmsSize()):nullptr;
        record("damage_callback",prefix+",\"victim_id\":"+obs_q(id)+",\"victim\":"+obs_q(obs_team(actor))+
            ",\"causer\":"+obs_q(entity_id(object(L"DamageCauser")))+",\"damage\":"+
            (amount?obs_n(*amount->ContainerPtrToValuePtr<float>(args)):"null"),true);
    } else if (fn==damage||fn==contact) {
        auto* who=object(fn==damage?L"DamagedActor":L"OtherActor");
        record("contact",prefix+",\"victim_id\":"+obs_q(entity_id(who))+",\"victim\":"+obs_q(obs_team(who)),true);
    } else if (fn==attack||fn==off||fn==fire) {
        record("attack_window",prefix,fn!=off);
    } else record(fn==dead?"death_callback":fn==knock?"knockback":fn==lost?"lost":"pre_despawn",prefix,fn==dead);
}
