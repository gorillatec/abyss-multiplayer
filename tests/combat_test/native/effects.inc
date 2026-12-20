// Included in Drive. Sample the current process's live components, including those
// outside the camera and those without a companion or enemy owner. No AI or damage writes.
using FxVec = std::array<float, 3>;
using FxOpt = std::optional<FxVec>;
struct FxPlayback {
    std::optional<bool> active, playing;
    std::optional<int> particles;
    std::string attachment, source_basis, audio_int_params;
    int focus{-1};
};
struct FxTrack {
    EffectIdentity identity;
    std::string id, kind, type, actor, component, owner, owner_type, source, source_type, socket;
    std::string target, hit, basis;
    FxOpt point, rotation, velocity, direction;
    std::optional<bool> rendered;
    FxPlayback playback;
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
    ULONGLONG first_active{}, last_active{}, active_gap{}, scan_us{}, max_scan_us{};
    unsigned serial{}, scans{}, overflow{}, inactive{};
    unsigned active_scans{}, audio_unknown{}, particle_unknown{};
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
    std::string media;
    if (spec.arena() && (r.kind=="audio" || r.kind=="particle")) {
        const auto& p=r.playback;
        media=",\"active\":"+obs_b(p.active)+",\"playing\":"+obs_b(p.playing)+
            ",\"particle_count\":"+(p.particles?to_string(*p.particles):"null")+
            ",\"attachment\":"+fx_text(p.attachment)+",\"source_basis\":"+fx_text(p.source_basis)+
            ",\"focus_index\":"+(p.focus>=0?to_string(p.focus):"null");
        if (r.kind=="audio") media+=",\"audio_int_params\":"+
            (p.audio_int_params.empty()?std::string("null"):p.audio_int_params);
    }
    return "\"id\":" + jsonq(r.id) + ",\"kind\":" + jsonq(r.kind) + ",\"type\":" + fx_text(r.type) +
        ",\"actor\":" + fx_text(r.actor) + ",\"component\":" + fx_text(r.component) +
        ",\"owner\":" + fx_text(r.owner) + ",\"owner_type\":" + fx_text(r.owner_type) +
        ",\"source\":" + fx_text(r.source) + ",\"source_type\":" + fx_text(r.source_type) +
        ",\"socket\":" + fx_text(r.socket) + ",\"target\":" + fx_text(r.target) + ",\"hit\":" + fx_text(r.hit) +
        ",\"pos\":" + fx_vec(r.point) + ",\"rot\":" + fx_vec(r.rotation) +
        ",\"velocity\":" + fx_vec(r.velocity) + ",\"direction\":" + fx_vec(r.direction) +
        ",\"rendered\":" + obs_b(r.rendered) + media +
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
    static auto* query = function(L"/Script/Engine.PrimitiveComponent:WasRecentlyRendered", 2, 16);
    if (!usable(component) || !usable(query) || !component->IsA(static_cast<UClass*>(query->GetOuterPrivate()))) return {};
    auto* tolerance = scalar(query, L"Tolerance", L"FloatProperty", 4, query->GetParmsSize());
    auto* result = scalar(query, L"ReturnValue", L"BoolProperty", 1, query->GetParmsSize());
    if (!tolerance || !result) return {};
    alignas(16) std::array<std::byte, 16> data{};
    *tolerance->ContainerPtrToValuePtr<float>(data.data()) = .10f;
    component->ProcessEvent(query, data.data());
    return static_cast<FBoolProperty*>(result)->GetPropertyValueInContainer(data.data());
}
// Cascade can report live particles independently of activation or visibility.
// Niagara does not implement this query. Never borrow a count from its template.
static std::optional<int> fx_particles(UObject* component) {
    static auto* call=function(L"/Script/Engine.ParticleSystemComponent:GetNumActiveParticles",1,8);
    if (!usable(component) || !usable(call) || !component->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return {};
    auto* count=scalar(call,L"ReturnValue",L"IntProperty",sizeof(int),call->GetParmsSize());
    if (!count) return {};
    alignas(16) std::array<std::byte,8> frame{};
    component->ProcessEvent(call,frame.data());
    const auto value=*count->ContainerPtrToValuePtr<int>(frame.data());
    return value>=0?std::optional<int>(value):std::nullopt;
}
// Several stock sounds use a single cue bank. Record available switches on
// the playing component independently of the arguments sent to PlayEnemySe.
static std::string fx_audio_params(UObject* node) {
    auto rows=animation_rows({node->GetClassPrivate(),node},L"InstanceParameters",L"/Script/Engine.AudioComponentParam",32);
    if (!rows.count) return {};
    std::vector<std::string> entries;
    for (int i=0;i<rows.count;++i) {
        auto name=animation_field<FName>(rows.row(i),L"ParamName",L"NameProperty");
        auto value=animation_field<int>(rows.row(i),L"IntParam",L"IntProperty");
        if (!name || !value) return {};
        const auto key_name=item_name(name->ToString());
        if (key_name.empty()) return {};
        entries.push_back("["+jsonq(key_name)+","+to_string(*value)+"]");
    }
    std::ranges::sort(entries);
    std::string out="[";
    for (const auto& entry:entries) { if (out.size()>1) out+=','; out+=entry; }
    return out+"]";
}
static FxOpt fx_vector(UObject* component, const wchar_t* call) {
    static auto* scene = static_cast<UClass*>(find(L"/Script/Engine.SceneComponent"));
    FxVec value{};
    if (usable(component) && usable(scene) && component->IsA(scene) && components(component, call, value))
        return value;
    return {};
}

// A component may belong to WorldSettings while attached to a character's
// weapon. Follow live scene parents first. Never infer a source by proximity.
AActor* fx_media_source(FxPlayback& read,UObject* parent,AActor* owner) {
    read.attachment=entity_id(parent);
    const auto valid=[&](UObject* a) {
        return fx_here(a) && obs_is(a,L"/Script/Engine.Actor") && !obs_is(a,L"/Script/Engine.WorldSettings");
    };
    auto* actor=valid(owner)?owner:nullptr;
    if (actor) read.source_basis="owner";
    for (int i=0; i<8 && fx_here(parent) && obs_is(parent,L"/Script/Engine.SceneComponent"); ++i) {
        auto* attached=animation_object(parent,L"/Script/Engine.ActorComponent:GetOwner");
        if (valid(attached)) {
            actor=static_cast<AActor*>(attached);
            read.source_basis="attachment";
            // Stop at the first character, even when carried by another actor.
            if (obs_focus(actor)>=0 || obs_is(actor,L"/Script/Engine.Pawn") || obs_is(actor,MeshActorClass)) break;
        }
        parent=object_field(parent,L"AttachParent");
    }
    if (actor && obs_focus(actor)<0 && !obs_is(actor,L"/Script/Engine.Pawn") && !obs_is(actor,MeshActorClass)) {
        auto* source=object_field(actor,L"RefEnemy");
        if (valid(source)) read.source_basis="ref_enemy";
        else {
            source=object_field(actor,L"Instigator");
            if (valid(source)) read.source_basis="instigator";
        }
        if (valid(source)) actor=static_cast<AActor*>(source);
    }
    read.focus=obs_focus(actor);
    return actor;
}

// Owner IDs are measured here. Never fill the client's missing identities from host packets.
void fx_origin(FxTrack& row, UObject* component, AActor* actor) {
    row.actor = entity_id(actor);
    row.component = entity_id(component);
    auto* parent = object_field(component, L"AttachParent");
    auto* owner = component && row.kind != "projectile" ? actor : fx_actor(object_field(actor, L"Owner"));
    AActor* source{};
    if (spec.arena() && (row.kind=="audio" || row.kind=="particle"))
        source=fx_media_source(row.playback,parent,owner);
    else {
        source = fx_actor(object_field(actor, L"Instigator"));
        if (!source) source = fx_actor(object_field(actor, L"RefEnemy"));
        if (!source) source = fx_actor(parent);
        if (!source) source = owner;
        if (source && source->GetClassPrivate()->GetNamePrivate() == FName(L"WorldSettings", FNAME_Find)) source = nullptr;
    }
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
    if (row.kind != "audio") row.rendered = fx_rendered(node);
    if (spec.compact) return; // Compact logs do not compare flight trajectories.
    row.rotation = fx_vector(node, L"/Script/Engine.SceneComponent:K2_GetComponentRotation");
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
void fx_stop(const FxTrack& r, std::string_view cause) {
    write_effect("stop",fx_fields(r,true)+",\"reason\":"+jsonq(cause));
}
FxTrack* fx_touch(UObject* object, UObject* node, AActor* actor, std::string_view kind, std::string_view type,
                  std::string_view basis, UObject* movement = nullptr, FxTrack* measured = nullptr) {
    const auto token = fx_key(object, kind == "projectile");
    auto it = fx.live.find(token);
    // Reused audio/particle pools may attach the same asset to another actor.
    const auto changed=[&](const FxTrack& r) {
        return measured && (r.source!=measured->source || r.owner!=measured->owner ||
            r.playback.attachment!=measured->playback.attachment || r.socket!=measured->socket);
    };
    if (it != fx.live.end() && (!it->second.identity.matches(object) || it->second.type != type || changed(it->second))) {
        fx_stop(it->second,measured?"identity_or_attachment_changed":"slot_or_asset_changed");
        fx.live.erase(it);
        it = fx.live.end();
    }
    if (it == fx.live.end() && fx.live.size() >= 8192) { ++fx.overflow; return nullptr; }
    const bool created = it == fx.live.end();
    auto& row = created ? fx.live[token] : it->second;
    if (created) {
        if (measured) row=std::move(*measured);
        row.identity = EffectIdentity(object);
        row.kind = kind;
        row.id = "fx-" + to_string(++fx.serial);
        row.type = type;
        row.basis = basis;
        row.first = elapsed();
        row.existing = !fx.scans && basis != "begin_play" && basis != "dispatch";
        if (!measured) fx_origin(row, node, actor);
    }
    row.seen = true;
    if (created || measured || elapsed() - row.measured >= 30) {
        const auto rendered=row.rendered;
        const bool emitting=row.playback.particles.value_or(0)>0;
        const auto focus=row.playback.focus;
        const bool params=measured && !created && row.playback.audio_int_params!=measured->playback.audio_int_params;
        if (measured && !created) row.playback=std::move(measured->playback);
        fx_measure(row,node,actor,movement);
        const bool update=measured && (params || focus!=row.playback.focus || rendered!=row.rendered ||
            emitting!=(row.playback.particles.value_or(0)>0) || elapsed()-row.reported>=
            (row.playback.focus>=0?100u:500u));
        if (created || update || (kind == "projectile" && elapsed() - row.reported >= 80)) {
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
    const bool media=spec.arena() && (kind=="audio" || kind=="particle");
    if (!media && !asset) return;
    std::optional<FxTrack> measured;
    if (media) {
        static auto* is_active=function(L"/Script/Engine.ActorComponent:IsActive",1,8);
        static auto* playing=function(L"/Script/Engine.AudioComponent:IsPlaying",1,8);
        const auto live=obs_playback(node,kind=="audio"?playing:is_active);
        if (!live || (*live && !asset)) {
            if (kind=="audio") ++fx.audio_unknown; else ++fx.particle_unknown;
            return;
        }
        if (!*live) { ++fx.inactive; return; }
        auto& read=measured.emplace().playback;
        if (kind=="audio") {
            read.playing=live;
            read.active=obs_playback(node,is_active);
            if (!read.active) ++fx.audio_unknown;
            read.audio_int_params=fx_audio_params(node);
        } else {
            read.active=live;
            read.particles=fx_particles(node);
        }
        auto* actual=animation_object(node,L"/Script/Engine.ActorComponent:GetOwner");
        owner=fx_here(actual) && obs_is(actual,L"/Script/Engine.Actor")?static_cast<AActor*>(actual):nullptr;
        measured->kind=kind;
        fx_origin(*measured,node,owner);
    } else {
        const bool live = kind=="audio" ? native_bool(node,L"/Script/Engine.AudioComponent:IsPlaying") :
                            kind=="decal" ? visible_part(node) : enemy_flag(node,L"bIsActive").value_or(false);
        if (!live) { ++fx.inactive; return; }
    }
    const auto path = entity_id(asset);
    auto* row = fx_touch(node,node,owner,kind,path,basis,nullptr,measured?&*measured:nullptr);
    if (spec.compact) return;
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
                 text==L"PlayEnemySe" || text==L"PlayAdvSe" ||
                 text==L"PlayBgm" || text==L"PlaySE" || text==L"PlayReactionVoice" || text==L"PlaySystemSe") value=FxEvent::sound;
        else if (text.starts_with(L"SpawnEmitter") || text.starts_with(L"SpawnSystem")) value=FxEvent::particle;
        if (names.size()>=16384) names.clear();
        idx=names.emplace(code,value).first;
    }
    const auto type=idx->second;
    if (spec.compact && (!after || (type!=FxEvent::particle && type!=FxEvent::sound))) return;
    if (type==FxEvent::other || !usable(f)) return;
    FxGuard guard(fx.busy);
    if (type==FxEvent::overlap) fx_area(o,f,frame,after);
    if (after) {
        if (type==FxEvent::particle || type==FxEvent::sound) {
            auto* created=fx_object(f,frame,L"ReturnValue");
            if (obs_is(created,type==FxEvent::particle?L"/Script/Engine.FXSystemComponent":L"/Script/Engine.AudioComponent"))
                fx_component(created,type==FxEvent::particle?"particle":"audio","dispatch");
        }
        return;
    }
    if (!usable(o)) return;
    if (type==FxEvent::sound || type==FxEvent::particle) fx_dispatch(o,f,frame,type==FxEvent::sound);
    else fx_contact(o,f,frame,type==FxEvent::damage,type==FxEvent::overlap);
}


// FindAllOf also finds detached world emitters and orphan sound components that
// are absent from any actor's owned component list. Bound both arena sweep rates.
// Return-value callbacks can still witness short-lived components between sweeps.
void effects_tick(AActor* pawn, UWorld* world, ULONGLONG now) {
    if (fx.busy || !usable(pawn) || !usable(world) || pawn->GetWorld()!=world) return;
    if (fx.world && fx.world!=world) effects_finish();
    fx.world=world;
    const bool indexed=UnrealInitializer::ShouldUseHashTables();
    const auto interval=indexed?(spec.arena()?66u:0u):100u;
    if (fx.scans && now-fx.scanned<interval) return;
    FxGuard guard(fx.busy);
    const auto begun=std::chrono::steady_clock::now();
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
    if (!spec.compact) {
        scan(L"ProjectileMovementComponent","movement");
        scan(L"MIAProjectileBase","actor");
    }
    scan(L"FXSystemComponent","particle");
    scan(L"AudioComponent","audio");
    if (!spec.compact) scan(L"DecalComponent","decal");
    ++fx.scans;
    if (startAt && now>=startAt && now-startAt<spec.duration_ms && phase==Phase::play) {
        const auto at=now-startAt;
        if (!fx.active_scans++) fx.first_active=at;
        else fx.active_gap=std::max(fx.active_gap,at-fx.last_active);
        fx.last_active=at;
    }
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
    const auto duration=std::chrono::steady_clock::now()-begun;
    const auto us=static_cast<ULONGLONG>(std::chrono::duration_cast<std::chrono::microseconds>(duration).count());
    fx.scan_us+=us;
    fx.max_scan_us=std::max(fx.max_scan_us,us);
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
        ",\"scope\":\"world\",\"active_scans\":"+to_string(fx.active_scans)+
        ",\"first_active_ms\":"+(fx.active_scans?to_string(fx.first_active):"null")+
        ",\"last_active_ms\":"+(fx.active_scans?to_string(fx.last_active):"null")+
        ",\"max_active_gap_ms\":"+(fx.active_scans>1?to_string(fx.active_gap):"null")+
        ",\"audio_unknown\":"+to_string(fx.audio_unknown)+",\"particle_unknown\":"+to_string(fx.particle_unknown)+
        ",\"scan_us\":"+to_string(fx.scan_us)+",\"max_scan_us\":"+to_string(fx.max_scan_us)+
        ",\"overflow\":"+to_string(fx.overflow)+",\"dropped\":"+to_string(fx.overflow+fx.overlaps.size())+
        ",\"inactive_observations\":"+to_string(fx.inactive)+
        ",\"indexed\":"+(UnrealInitializer::ShouldUseHashTables()?"true":"false")+
        ",\"limits\":\"Sampled engine state. Fire-and-forget sounds and brief or pooled effects between scans can be missed. Playback and recent rendering do not prove audibility or pixels. A null particle count is unavailable. Stop rows retain the last live sample.\"");
    effects_reset();
}
