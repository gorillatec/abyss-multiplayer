// Included in Drive. Sample the current process's live components, including those
// outside the camera and those without a companion or enemy owner. No AI or damage writes.
using FxVec = std::array<float, 3>;
using FxOpt = std::optional<FxVec>;
struct FxTrack {
    EffectIdentity identity;
    std::string id, kind, type, actor, component, owner, owner_type, source, source_type, socket;
    std::string target, hit, basis;
    FxOpt point, rotation, velocity, direction;
    std::optional<bool> rendered;
    ULONGLONG first{}, measured{}, reported{};
    bool existing{}, seen{};
};
struct FxState {
    struct Overlap {
        void* frame;
        std::string target, actor;
        float before;
    };
    UWorld* world{};
    std::map<std::uint64_t, FxTrack> live;
    std::vector<Overlap> overlaps;
    ULONGLONG scanned{}, max_gap{};
    unsigned serial{}, scans{}, overflow{}, inactive{};
    bool busy{};
} fx;
struct FxGuard {
    bool& busy;
    explicit FxGuard(bool& flag) : busy(flag) { busy = true; }
    ~FxGuard() { busy = false; }
};

static std::string fx_vec(const FxOpt& value) {
    if (!value) return "null";
    const auto& v = *value;
    if (!std::isfinite(v[0]) || !std::isfinite(v[1]) || !std::isfinite(v[2])) return "null";
    char text[80]{};
    std::snprintf(text, sizeof(text), "[%.7g,%.7g,%.7g]", v[0], v[1], v[2]);
    return text;
}
std::string fx_text(const std::string& x) { return x.empty() ? "null" : jsonq(x); }

std::string fx_fields(const FxTrack& r, bool ended = false) {
    const auto age = elapsed() - r.first;
    return "\"id\":" + jsonq(r.id) + ",\"kind\":" + jsonq(r.kind) + ",\"type\":" + fx_text(r.type) +
        ",\"actor\":" + fx_text(r.actor) + ",\"component\":" + fx_text(r.component) +
        ",\"owner\":" + fx_text(r.owner) + ",\"owner_type\":" + fx_text(r.owner_type) +
        ",\"source\":" + fx_text(r.source) + ",\"source_type\":" + fx_text(r.source_type) +
        ",\"socket\":" + fx_text(r.socket) + ",\"target\":" + fx_text(r.target) + ",\"hit\":" + fx_text(r.hit) +
        ",\"pos\":" + fx_vec(r.point) + ",\"rot\":" + fx_vec(r.rotation) +
        ",\"velocity\":" + fx_vec(r.velocity) + ",\"direction\":" + fx_vec(r.direction) +
        ",\"rendered\":" + (!r.rendered ? "null" : *r.rendered ? "true" : "false") +
        ",\"observed_ms\":" + to_string(r.first) + ",\"sample_ms\":" + to_string(r.measured) +
        ",\"spawn_ms\":" + (r.existing ? "null" : to_string(r.first)) +
        ",\"duration_ms\":" + (ended && !r.existing ? to_string(age) : "null") +
        ",\"observed_duration_ms\":" + to_string(age) + ",\"basis\":" + jsonq(r.basis) +
        ",\"contact\":" + (r.hit.empty() ? "null" : "\"confirmed\"");
}

static UClass* fx_actor_type() {
    static auto* type = static_cast<UClass*>(find(L"/Script/Engine.Actor"));
    return type;
}
static AActor* fx_actor(UObject* object) {
    auto* type = fx_actor_type();
    for (int i = 0; usable(type) && usable(object) && i < 6; ++i) {
        if (object->IsA(type)) return static_cast<AActor*>(object);
        object = object->GetOuterPrivate();
    }
    return nullptr;
}
static std::string fx_type(UObject* object) {
    return usable(object) ? item_name(object->GetClassPrivate()->GetPathName()) : std::string{};
}
bool fx_here(UObject* object) const {
    return fx.world && usable(object) && !object->HasAnyFlags(static_cast<EObjectFlags>(RF_ArchetypeObject | RF_ClassDefaultObject)) &&
           object->GetWorld() == fx.world;
}
static std::optional<bool> fx_rendered(UObject* component) {
    auto* query = function(L"/Script/Engine.PrimitiveComponent:WasRecentlyRendered", 2, 16);
    if (!usable(component) || !query || !component->IsA(static_cast<UClass*>(query->GetOuterPrivate()))) return {};
    auto* tolerance = scalar(query, L"Tolerance", L"FloatProperty", 4, query->GetParmsSize());
    auto* result = scalar(query, L"ReturnValue", L"BoolProperty", 1, query->GetParmsSize());
    if (!tolerance || !result) return {};
    alignas(16) std::array<std::byte, 16> data{};
    *tolerance->ContainerPtrToValuePtr<float>(data.data()) = .10f;
    component->ProcessEvent(query, data.data());
    return static_cast<FBoolProperty*>(result)->GetPropertyValueInContainer(data.data());
}
static FxOpt fx_vector(UObject* component, const wchar_t* call) {
    static auto* scene = static_cast<UClass*>(find(L"/Script/Engine.SceneComponent"));
    FxVec value{};
    if (usable(component) && usable(scene) && component->IsA(scene) && components(component, call, value))
        return value;
    return {};
}

// Owner IDs are measured here. Never fill the client's missing identities from host packets.
void fx_origin(FxTrack& row, UObject* component, AActor* actor) {
    row.actor = entity_id(actor);
    row.component = entity_id(component);
    auto* parent = object_field(component, L"AttachParent");
    auto* owner = component && row.kind != "projectile" ? actor : fx_actor(object_field(actor, L"Owner"));
    auto* source = fx_actor(object_field(actor, L"Instigator"));
    if (!source) source = fx_actor(object_field(actor, L"RefEnemy"));
    if (!source) source = fx_actor(parent);
    if (!source) source = owner;
    if (source && source->GetClassPrivate()->GetNamePrivate() == FName(L"WorldSettings", FNAME_Find)) source = nullptr;
    row.owner = entity_id(owner);
    row.owner_type = fx_type(owner);
    row.source = entity_id(source);
    row.source_type = fx_type(source);
    if (component) {
        auto socket = animation_field<FName>({component->GetClassPrivate(), component}, L"AttachSocketName", L"NameProperty");
        if (socket && *socket != FName{}) row.socket = item_name(socket->ToString());
    }
}

void fx_measure(FxTrack& row, UObject* node, AActor* actor, UObject* movement = nullptr) {
    const auto old = row.point;
    const auto when = row.measured;
    row.measured = elapsed();
    row.point = fx_vector(node, L"/Script/Engine.SceneComponent:K2_GetComponentLocation");
    row.rotation = fx_vector(node, L"/Script/Engine.SceneComponent:K2_GetComponentRotation");
    if (row.kind != "audio") row.rendered = fx_rendered(node);
    if (movement) {
        row.velocity = animation_field<FxVec>({movement->GetClassPrivate(), movement}, L"Velocity", L"StructProperty");
        auto* target = scalar(movement, L"HomingTargetComponent", L"WeakObjectProperty",
                              sizeof(FWeakObjectPtr), movement->GetClassPrivate()->GetPropertiesSize());
        if (target) row.target = entity_id(fx_actor(target->ContainerPtrToValuePtr<FWeakObjectPtr>(movement)->Get()));
    } else if (old && row.point && row.measured > when) {
        const float factor = 1000.f/float(row.measured-when);
        const auto& p = *row.point;
        row.velocity = FxVec{(p[0]-(*old)[0])*factor,(p[1]-(*old)[1])*factor,(p[2]-(*old)[2])*factor};
    }
    if (row.kind == "projectile" && row.target.empty() && actor)
        row.target = entity_id(fx_actor(object_field(actor, L"TargetActor")));
    row.direction.reset();
    if (row.velocity) {
        const auto& v = *row.velocity;
        const float len = std::hypot(v[0],v[1],v[2]);
        if (std::isfinite(len) && len > .001f) row.direction = FxVec{v[0]/len,v[1]/len,v[2]/len};
    }
    if (!row.direction && row.rotation && row.kind != "audio") {
        const auto& rot = *row.rotation;
        const float pitch = rot[0]*DegreesToRadians, yaw = rot[1]*DegreesToRadians;
        row.direction = FxVec{std::cos(pitch)*std::cos(yaw),std::cos(pitch)*std::sin(yaw),std::sin(pitch)};
    }
}

static std::uint64_t fx_key(UObject* object, bool projectile) {
    return std::uint64_t(static_cast<std::uint32_t>(object->GetInternalIndex())) * 2 + projectile;
}
void fx_stop(const FxTrack& r, std::string_view reason) {
    write_effect("stop",fx_fields(r,true)+",\"reason\":"+jsonq(reason));
}
FxTrack* fx_touch(UObject* object, UObject* node, AActor* actor, std::string_view kind, std::string_view type,
                  std::string_view basis, UObject* movement = nullptr) {
    const auto token = fx_key(object, kind == "projectile");
    auto it = fx.live.find(token);
    if (it != fx.live.end() && (!it->second.identity.matches(object) || it->second.type != type)) {
        fx_stop(it->second,"slot_or_asset_changed");
        fx.live.erase(it);
        it = fx.live.end();
    }
    if (it == fx.live.end() && fx.live.size() >= 8192) { ++fx.overflow; return nullptr; }
    const bool created = it == fx.live.end();
    auto& row = created ? fx.live[token] : it->second;
    row.seen = true;
    if (created) {
        row.identity = EffectIdentity(object);
        row.kind = kind;
        row.id = "fx-" + to_string(++fx.serial);
        row.type = type;
        row.basis = basis;
        row.first = elapsed();
        row.existing = !fx.scans && basis != "begin_play" && basis != "dispatch";
        fx_origin(row, node, actor);
    }
    if (created || elapsed() - row.measured >= 30) {
        fx_measure(row,node,actor,movement);
        if (created || (kind == "projectile" && elapsed() - row.reported >= 80)) {
            write_effect(created ? (row.existing ? "present" : "spawn") : "sample",
                         fx_fields(row), created && !row.existing && kind == "projectile");
            row.reported = row.measured;
        }
    }
    return &row;
}


// Keep native flight and the guest's visual-only flight in the same type namespace.
// A particle is also logged under its own asset ID for the separate VFX comparison.
static const StockProjectileVisual* fx_family(std::string_view path) {
    for (const auto& v : StockProjectileVisuals) if (v.flight == path) return &v;
    return nullptr;
}

FxTrack* fx_projectile(AActor* actor, UObject* movement, std::string_view origin) {
    if (!fx_here(actor)) return nullptr;
    auto* root = object_field(actor, L"RootComponent");
    if (!movement) movement = object_field(actor, L"ProjectileMovement");
    const auto path = actor->GetClassPrivate()->GetPathName();
    static auto* base = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAProjectileBase"));
    if (!movement && !(usable(base) && actor->IsA(base)) && !path.contains(L"/Projectiles/") &&
        !path.contains(L"/Projectile/") && !std::ranges::any_of(StockProjectileVisuals,
              [&](const auto& v){return path == v.actor;})) return nullptr;
    return fx_touch(actor,root,actor,"projectile",item_name(path),origin,movement);
}

void fx_component(UObject* node, std::string_view kind, std::string_view basis) {
    if (!fx_here(node)) return;
    auto* owner = fx_actor(node);
    if (kind == "movement") {
        if (owner) fx_projectile(owner,node,basis);
        return;
    }
    if (kind == "actor") {
        if (owner && !fx.live.contains(fx_key(owner,true))) fx_projectile(owner,nullptr,basis);
        return;
    }
    auto* asset = object_field(node,kind=="audio"?L"Sound":kind=="decal"?L"DecalMaterial":L"Template");
    if (!asset && kind=="particle") asset=object_field(node,L"Asset"); // Niagara
    if (!asset) return;
    const bool active = kind=="audio" ? native_bool(node,L"/Script/Engine.AudioComponent:IsPlaying") :
                        kind=="decal" ? visible_part(node) : enemy_flag(node,L"bIsActive").value_or(false);
    if (!active) { ++fx.inactive; return; }
    const auto path = item_name(asset->GetPathName());
    auto* row = fx_touch(node,node,owner,kind,path,basis);
    if (!row || kind!="particle" || !guest) return;
    if (const auto* family = fx_family(path)) {
        if (owner && owner->GetClassPrivate()->GetPathName()==family->actor) return;
        auto* flight=fx_touch(node,node,owner,"projectile",item_name(family->actor),"visual_only");
        if (flight) flight->rendered = row->rendered;
    }
}

void effects_begin(AActor* actor) {
    if (fx.busy || !fx.world || !fx_here(actor)) return;
    FxGuard guard(fx.busy);
    fx_projectile(actor,nullptr,"begin_play");
}

static UObject* fx_object(UFunction* fn, void* data, const wchar_t* key) {
    auto* field = data ? scalar(fn,key,L"ObjectProperty",sizeof(UObject*),fn->GetParmsSize()) : nullptr;
    auto* object = field ? *field->ContainerPtrToValuePtr<UObject*>(data) : nullptr;
    return usable(object) ? object : nullptr;
}
static FxOpt fx_arg(UFunction* fn, void* data, const wchar_t* key) {
    auto* field = data ? scalar(fn,key,L"StructProperty",sizeof(FxVec),fn->GetParmsSize()) : nullptr;
    if (!field) return {};
    return *field->ContainerPtrToValuePtr<FxVec>(data);
}

// Some native area effects pass no DamageCauser. Only credit a contact when
// the same actor actually lost health inside this specific overlap callback.
void fx_area(UObject* receiver,UFunction* fn,void* frame,bool after) {
    if (after && fx.overlaps.empty()) return;
    auto* other=fx_object(fn,frame,L"OtherActor");
    if (!after) {
        if (!fx_here(other) || !fx_here(receiver)) return;
        const auto name=receiver->GetClassPrivate()->GetPathName();
        if (!name.starts_with(L"/Game/MadeInAbyss/Enemies/") && !name.starts_with(L"/Game/MadeInAbyss/Effects/")) return;
        const auto before=native_float(other,L"/Script/MadeInAbyss.MIACharacterBase:GetHealth");
        if (!before || *before<=0.f) return;
        if (fx.overlaps.size()>=128) { ++fx.overflow; return; }
        fx.overlaps.push_back({frame,entity_id(other),entity_id(fx_actor(receiver)),*before});
        return;
    }
    const auto pos=std::ranges::find(fx.overlaps,frame,&FxState::Overlap::frame);
    if (pos==fx.overlaps.end()) return;
    const auto pending=std::move(*pos);
    fx.overlaps.erase(pos);
    if (pending.actor.empty() || !fx_here(other) || entity_id(other)!=pending.target) return;
    const auto current=native_float(other,L"/Script/MadeInAbyss.MIACharacterBase:GetHealth");
    if (!current || *current>=pending.before) return;
    for (auto& [token,row]:fx.live) {
        if (row.actor!=pending.actor || row.kind!="particle") continue;
        row.hit=pending.target;
        write_effect("hit",fx_fields(row)+",\"callback\":\"owner_overlap_health_loss\",\"damage\":"+
                     to_string(pending.before-*current),true);
    }
}

void fx_contact(UObject* receiver,UFunction* fn,void* frame,bool damage,bool overlap) {
    auto* causer = damage ? fx_object(fn,frame,L"DamageCauser") : receiver;
    if (!fx_here(causer)) return;
    if (auto* nested=object_field(causer,L"Causer"); fx_here(nested)) causer=nested;
    auto* actor = fx_actor(causer);
    if (!actor) return;
    auto* other = damage ? receiver : fx_object(fn,frame,L"Other");
    if (!other) other = fx_object(fn,frame,L"OtherActor");
    auto where = fx_arg(fn,frame,L"HitLocation");
    // UE's bounce/stop delegate wraps the target in a reflected FHitResult.
    if (!other && frame) {
        auto* hit = static_cast<UScriptStruct*>(find(L"/Script/Engine.HitResult"));
        if (usable(hit)) {
            for (const auto* name : {L"Hit",L"ImpactResult",L"SweepResult"}) {
                auto* field=enemy_hit_result(fn,name,hit);
                if (!field) continue;
                auto* data=field->ContainerPtrToValuePtr<void>(frame);
                auto* target=scalar(hit,L"Actor",L"WeakObjectProperty",sizeof(FWeakObjectPtr),hit->GetStructureSize());
                auto* point=scalar(hit,L"ImpactPoint",L"StructProperty",sizeof(FxVec),hit->GetStructureSize());
                if (target) other=target->ContainerPtrToValuePtr<FWeakObjectPtr>(data)->Get();
                if (point) where=*point->ContainerPtrToValuePtr<FxVec>(data);
                break;
            }
        }
    }
    auto* row=fx_projectile(actor,nullptr,"contact");
    if (!row) return;
    const auto id=entity_id(other);
    const auto details=",\"callback\":"+jsonq(item_name(fn->GetName()))+",\"other\":"+fx_text(id)+
                       ",\"impact_pos\":"+fx_vec(where);
    if (overlap || (!row->hit.empty() && row->hit==id)) {
        write_effect(overlap?"overlap":"confirmation",fx_fields(*row)+details);
        return;
    }
    row->hit=id;
    write_effect("hit",fx_fields(*row)+details,true);
}

void fx_dispatch(UObject* receiver,UFunction* fn,void* frame,bool sound) {
    auto* context = fx_object(fn,frame,L"WorldContextObject");
    if (!context) context=fx_object(fn,frame,L"WorldContext");
    if (!context) context=fx_object(fn,frame,L"Actor");
    if (!context) context=fx_object(fn,frame,L"AttachToComponent");
    if (!context) context=receiver;
    if (!fx_here(context) && !(receiver->HasAnyFlags(RF_ClassDefaultObject) &&
        fn->GetOuterPrivate()->GetPathName()==L"/Script/MadeInAbyss.LibSound")) return;
    auto* asset=fx_object(fn,frame,sound?L"Sound":L"EmitterTemplate");
    if (!asset && !sound) asset=fx_object(fn,frame,L"SystemTemplate");
    FxTrack r;
    r.kind=sound?"audio":"particle";
    r.basis="dispatch_only";
    r.id="call-"+to_string(++fx.serial);
    r.first=r.measured=elapsed();
    r.type=asset ? item_name(asset->GetPathName()) : item_name(fn->GetPathName());
    r.point=fx_arg(fn,frame,L"Location");
    r.rotation=fx_arg(fn,frame,L"Rotation");
    auto* owner=fx_actor(context);
    if (owner) {
        r.actor=r.owner=r.source=entity_id(owner);
        r.owner_type=r.source_type=fx_type(owner);
        if (!r.point) r.point=fx_vector(object_field(owner,L"RootComponent"),L"/Script/Engine.SceneComponent:K2_GetComponentLocation");
    }
    write_effect("dispatch",fx_fields(r)+",\"callback\":"+jsonq(item_name(fn->GetName())));
}

void effects_event(UObject* o,UFunction* f,void* frame,bool after) {
    if (!fx.world || fx.busy || !o || !f) return;
    const auto name=f->GetNamePrivate();
    static const FName hit(L"ReceiveHit",FNAME_Add),hurt(L"BP_OnPostTakeDamage",FNAME_Add),
        begin(L"ReceiveActorBeginOverlap",FNAME_Add),tick(L"ReceiveTick",FNAME_Add),
        destroy(L"ReceiveDestroyed",FNAME_Add),end(L"ReceiveEndPlay",FNAME_Add);
    if (name==tick) return;
    if (name==destroy || name==end) {
        if (!usable(o)) return;
        const auto it=fx.live.find(fx_key(o,true));
        if (it!=fx.live.end() && it->second.identity.matches(o)) {
            FxGuard guard(fx.busy);
            fx_stop(it->second,"actor_end");
            fx.live.erase(it);
        }
        return;
    }
    if (!frame) return;
    // Most incoming calls are unrelated animation ticks. Only decode a callback's
    // name once per encounter, even when it belongs to a generated Blueprint.
    enum class FxEvent { other, contact, damage, overlap, sound, particle };
    static std::unordered_map<std::uint32_t, FxEvent> names;
    const auto code = name.GetComparisonIndex().ToUnstableInt();
    auto idx=names.find(code);
    if (idx==names.end()) {
        const auto text=name.ToString();
        auto value=FxEvent::other;
        if (name==hurt) value=FxEvent::damage;
        else if (name==hit || text.contains(L"OnProjectileBounce") || text.contains(L"OnProjectileStop") ||
                 text.contains(L"ComponentHitSignature")) value=FxEvent::contact;
        else if (name==begin || text.contains(L"ComponentBeginOverlapSignature")) value=FxEvent::overlap;
        else if (text.starts_with(L"PlaySound") || text.starts_with(L"SpawnSound") || text==L"PlayActionSe" || text==L"PlayActionVoice" ||
                 text==L"PlayBgm" || text==L"PlaySE" || text==L"PlayReactionVoice" || text==L"PlaySystemSe") value=FxEvent::sound;
        else if (text.starts_with(L"SpawnEmitter") || text.starts_with(L"SpawnSystem")) value=FxEvent::particle;
        if (names.size()>=16384) names.clear();
        idx=names.emplace(code,value).first;
    }
    const auto type=idx->second;
    if (type==FxEvent::other || !usable(f)) return;
    FxGuard guard(fx.busy);
    if (type==FxEvent::overlap) fx_area(o,f,frame,after);
    if (after) {
        if (type==FxEvent::particle || type==FxEvent::sound) {
            auto* created=fx_object(f,frame,L"ReturnValue");
            auto* base=static_cast<UClass*>(find(type==FxEvent::particle?L"/Script/Engine.FXSystemComponent":L"/Script/Engine.AudioComponent"));
            if (created && usable(base) && created->IsA(base))
                fx_component(created,type==FxEvent::particle?"particle":"audio","dispatch");
        }
        return;
    }
    if (!usable(o)) return;
    if (type==FxEvent::sound || type==FxEvent::particle) fx_dispatch(o,f,frame,type==FxEvent::sound);
    else fx_contact(o,f,frame,type==FxEvent::damage,type==FxEvent::overlap);
}


// FindAllOf also finds detached world emitters and orphan sound components that
// are absent from any actor's owned component list. Poll once per engine tick with
// the indexed UObject table. Bound the cost of older loaders' full-object scans.
void effects_tick(AActor* pawn, UWorld* world, ULONGLONG now) {
    if (fx.busy || !usable(pawn) || !usable(world) || pawn->GetWorld()!=world) return;
    if (fx.world && fx.world!=world) effects_finish();
    fx.world=world;
    const bool indexed=UnrealInitializer::ShouldUseHashTables();
    if (fx.scans && (!indexed && now-fx.scanned<100)) return;
    FxGuard guard(fx.busy);
    if (fx.scans) fx.max_gap=std::max(fx.max_gap,now-fx.scanned);
    fx.scanned=now;
    for (auto& [token,row] : fx.live) row.seen=false;
    std::vector<UObject*> found;
    const auto scan=[&](const wchar_t* name,std::string_view kind) {
        found.clear();
        UObjectGlobals::FindAllOf(name,found);
        for (auto* object : found) fx_component(object,kind,"world_scan");
    };
    // Native projectiles do not have to inherit MIAProjectileBase or retain an active emitter.
    scan(L"ProjectileMovementComponent","movement");
    scan(L"MIAProjectileBase","actor");
    scan(L"FXSystemComponent","particle");
    scan(L"AudioComponent","audio");
    scan(L"DecalComponent","decal");
    ++fx.scans;
    for (auto it=fx.live.begin();it!=fx.live.end();) {
        auto& r=it->second;
        if (r.seen) { ++it; continue; }
        if (r.kind=="projectile" && r.basis!="visual_only") {
            auto* object=r.identity.weak.Get();
            if (fx_here(object) && object->IsA(fx_actor_type())) {
                auto* actor=static_cast<AActor*>(object);
                fx_measure(r,object_field(actor,L"RootComponent"),actor);
                ++it;
                continue;
            }
        }
        fx_stop(r,"inactive_or_removed");
        it=fx.live.erase(it);
    }
}

std::string effects_snapshot() {
    std::string text="[";
    for (auto& [token,r] : fx.live) {
        if (text.size()>1) text+=',';
        text+="{"+fx_fields(r)+"}";
    }
    return text+"]";
}

void effects_reset() { fx=FxState{}; }
void effects_finish() {
    if (!fx.world || fx.busy) return;
    fx.busy=true;
    for (const auto& [token,r] : fx.live)
        write_effect("censored",fx_fields(r)+",\"reason\":\"encounter_boundary\"");
    write_effect("coverage","\"scans\":"+to_string(fx.scans)+",\"max_gap_ms\":"+to_string(fx.max_gap)+
        ",\"overflow\":"+to_string(fx.overflow)+",\"dropped\":"+to_string(fx.overflow+fx.overlaps.size())+
        ",\"inactive_observations\":"+to_string(fx.inactive)+
        ",\"indexed\":"+(UnrealInitializer::ShouldUseHashTables()?"true":"false")+
        ",\"limits\":\"Tick-level observation. Native one-shot dispatches outside reflection or between scans can be missed. Active components do not prove audibility or pixels. Unknown sources and contacts are null.\"");
    effects_reset();
}
