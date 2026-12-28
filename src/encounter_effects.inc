/// A stock, cosmetic-only post process host. The Croaker explosion Blueprint also deals
/// damage, so only its local templates and curve may be used on a viewer.
class EncounterEffects {
    static constexpr auto Roar = L"/Game/MadeInAbyss/Effects/Enemy/1090/BluePrints/BP_1090RoarPP.BP_1090RoarPP_C";
    static constexpr auto Blast = L"/Game/MadeInAbyss/Enemies/1190Frog/Blueprints/BP_Ene1190_Explosion.BP_Ene1190_Explosion_C";
    static constexpr auto Area = L"/Game/MadeInAbyss/Core/Projectiles/BP_ExplosionBase.BP_ExplosionBase_C";
    static constexpr auto Spin = L"/Game/MadeInAbyss/Enemies/1280Kame/Blueprints/BP_1280RotationAttack.BP_1280RotationAttack_C";
    struct Observed { FWeakObjectPtr actor; SceneCueKind kind; std::uint8_t stage{}; };
    std::vector<Observed> observed_;
    std::vector<SceneCue> bursts_;
    struct Active {
        FWeakObjectPtr actor;
        ULONGLONG expires;
        bool emitter{};
        void stop() const {
            if (auto* object = actor.Get(); usable(object)) {
                if (emitter) EnemyProjectileDisplay::retire(object);
                else static_cast<AActor*>(object)->K2_DestroyActor();
            }
        }
    };
    std::vector<Active> active_;

    /// Use the harmless stock effect's sphere and timeline with the explosion's native settings.
    static bool configure_blast(AActor* effect, UClass* source) {
        auto* sphere = object_field(effect, L"PParea");
        auto* screen = object_field(effect, L"PostProcess");
        auto* timeline = object_field(effect, L"PostProcessCurve");
        auto* shape = find((std::wstring(Blast) + L":Sphere_GEN_VARIABLE").c_str());
        auto* settings = find((std::wstring(Blast) + L":PostProcess_GEN_VARIABLE").c_str());
        auto* curve = find((std::wstring(Blast) + L":CurveFloat_0").c_str());
        if (!sphere || !screen || !timeline || !usable(shape) || !usable(settings) || !usable(curve) ||
            curve->GetOuterPrivate() != source || curve->GetClassPrivate() != find(L"/Script/Engine.CurveFloat") ||
            shape->GetOuterPrivate() != source || settings->GetOuterPrivate() != source ||
            sphere->GetClassPrivate() != shape->GetClassPrivate() || screen->GetClassPrivate() != settings->GetClassPrivate() ||
            timeline->GetClassPrivate() != find(L"/Script/Engine.TimelineComponent")) return false;
        const auto radius = animation_field<float>({shape->GetClassPrivate(), shape}, L"SphereRadius", L"FloatProperty");
        auto* config = screen->GetPropertyByNameInChain(L"Settings");
        auto* set_radius = function(L"/Script/Engine.SphereComponent:SetSphereRadius", 2, 8);
        auto* set_curve = function(L"/Script/Engine.TimelineComponent:SetFloatCurve", 2, 16);
        auto* set_length = function(L"/Script/Engine.TimelineComponent:SetTimelineLength", 1, 8);
        if (!radius || !(*radius > 0 && *radius <= 5000) || !config ||
            config->GetClass().GetFName().ToString() != L"StructProperty" ||
            static_cast<FStructProperty*>(config)->GetStruct().Get() != find(L"/Script/Engine.PostProcessSettings") ||
            !set_radius || !set_curve || !set_length) return false;
        auto* r = scalar(set_radius, L"InSphereRadius", L"FloatProperty", sizeof(float), set_radius->GetParmsSize());
        auto* c = scalar(set_curve, L"NewFloatCurve", L"ObjectProperty", sizeof(UObject*), set_curve->GetParmsSize());
        auto* t = scalar(set_curve, L"FloatTrackName", L"NameProperty", sizeof(FName), set_curve->GetParmsSize());
        auto* length = scalar(set_length, L"NewLength", L"FloatProperty", sizeof(float), set_length->GetParmsSize());
        if (!r || !c || !t || !length) return false;
        config->CopyCompleteValue(config->ContainerPtrToValuePtr<void>(screen),
                                  config->ContainerPtrToValuePtr<void>(settings));
        alignas(16) std::array<std::byte, 16> args{};
        *r->ContainerPtrToValuePtr<float>(args.data()) = *radius;
        sphere->ProcessEvent(set_radius, args.data());
        *c->ContainerPtrToValuePtr<UObject*>(args.data()) = curve;
        *t->ContainerPtrToValuePtr<FName>(args.data()) = FName(L"BlendWeight", FNAME_Add);
        timeline->ProcessEvent(set_curve, args.data());
        *length->ContainerPtrToValuePtr<float>(args.data()) = 0.8f; // The cooked PostProcessCurve length.
        timeline->ProcessEvent(set_length, args.data());
        return true;
    }

public:
    // Direct Blueprint calls bypass montage notifies and can retire the
    // source actor immediately. Capture the successful component, once.
    template<class Enemies>
    void emitted(UObject* context, UObject* component, UWorld* world, MapId map, const Enemies& enemies) {
        if (!map || !usable(world) || !usable(context) || !usable(component) || bursts_.size() >= MaxSceneCues ||
            component->GetWorld() != world) return;
        auto* asset = object_field(component, L"Template");
        if (!usable(asset)) return;
        const auto path = item_name(asset->GetPathName());
        const auto visual = std::ranges::find(StockBursts, path, &EnemyBurst::particle);
        if (visual == std::end(StockBursts) || visual->source != BurstSource::emitter) return;
        // AtLocation supplies WorldContextObject. Attached supplies the
        // target component. Resolve only this world and an actual resident.
        auto* actor_type = static_cast<UClass*>(find(L"/Script/Engine.Actor"));
        if (!usable(actor_type)) return;
        auto* source = context->IsA(actor_type) ? context : context->GetOuterPrivate();
        SceneCue cue{SceneCueKind::enemy_burst, map};
        for (int i = 0; i < 3 && usable(source) && source->IsA(actor_type) && source->GetWorld() == world; ++i) {
            cue.enemy = enemies.live_enemy_id(static_cast<AActor*>(source));
            if (cue.enemy) break;
            source = object_field(source, L"Owner");
        }
        std::array<float,3> position{}, rotation{};
        if (!cue.enemy || !components(component, L"/Script/Engine.SceneComponent:K2_GetComponentLocation", position) ||
            !components(component, L"/Script/Engine.SceneComponent:K2_GetComponentRotation", rotation)) return;
        cue.position = {position[0], position[1], position[2], rotation[1]};
        cue.pitch = rotation[0];
        cue.roll = rotation[2];
        cue.stage = static_cast<std::uint8_t>(visual - std::begin(StockBursts));
        bursts_.push_back(cue);
    }

    /// Capture a real activation, independent of which enemy variant or ability created it.
    void observe(AActor* actor, AActor* host, UWorld* world, MapId map, const EnemyGuestTargets& guests) {
        if (!usable(actor) || !usable(world) || actor->GetWorld() != world) return;
        static const FName roar(L"BP_1090RoarPP_C", FNAME_Add), blast(L"BP_Ene1190_Explosion_C", FNAME_Add);
        static const FName area(L"BP_ExplosionBase_C", FNAME_Add), spin(L"BP_1280RotationAttack_C", FNAME_Add);
        auto* type = actor->GetClassPrivate();
        const auto name = type->GetNamePrivate();
        static const FName pollen(L"BP_1420PollenBase_C", FNAME_Add), explosion(L"BP_1420ExplosionBase_C", FNAME_Add);
        auto* base = type->GetSuperClass();
        if (usable(base) && (base->GetNamePrivate() == pollen || base->GetNamePrivate() == explosion)) {
            auto* plant = static_cast<AActor*>(object_field(actor, L"Owner"));
            if (!plant || plant->GetWorld() != world || !ordinary_enemy(plant, world)) return;
            const auto id = animation_field<std::int32_t>({plant->GetClassPrivate(),plant}, L"EnemyId", L"IntProperty");
            if (!id || *id < 1420 || *id > 1422) return;
            const bool warning = base->GetNamePrivate() == pollen;
            const auto short_name = L"BP_" + std::to_wstring(*id) + (warning ? L"Pollen" : L"Explosion");
            if (type->GetPathName() != L"/Game/MadeInAbyss/Enemies/1420BakuhaShokubutu/Blueprints/" +
                                       short_name + L"." + short_name + L"_C") return;
            if (warning) {
                if (animation_field<UClass*>({plant->GetClassPrivate(),plant}, L"PollenClass", L"ClassProperty") != type) return;
                EnemyCombatTargets::aim_pollen(actor, plant, host, world, map, guests);
            }
            // Only mirror a real stock activation, including a real explosion.
            // Never infer damage or an explosion from the warning's deadline.
            if (!usable(actor) || observed_.size() >= MaxSceneCues ||
                std::ranges::any_of(observed_, [actor](const auto& e){return e.actor.Get()==actor;})) return;
            const auto key = enemy_identity(actor);
            if (key.Get() == actor) observed_.push_back({key,SceneCueKind::pollen,
                static_cast<std::uint8_t>(*id - 1420 + (warning ? 0 : 3))});
            return;
        }
        if (observed_.size() >= MaxSceneCues) return;
        const bool burst = usable(base) && base->GetNamePrivate() == area && base->GetPathName() == Area;
        const auto* path = name == roar ? Roar : name == blast ? Blast : name == spin ? Spin : nullptr;
        if ((!burst && (!path || type->GetPathName() != path)) ||
            std::ranges::any_of(observed_, [actor](const auto& entry) { return entry.actor.Get() == actor; })) return;
        const auto key = enemy_identity(actor);
        const auto kind = burst || name == spin ? SceneCueKind::enemy_burst :
                          name == roar ? SceneCueKind::roar : SceneCueKind::blast;
        if (key.Get() == actor) observed_.push_back({key, kind});
    }

    /// Delay one tick so the Blueprint can finish attachment before sampling the effect origin.
    template<class Enemies, class Emit>
    void update(UWorld* world, MapId map, bool owner, ULONGLONG now, const Enemies& enemies, Emit emit) {
        if (owner) for (const auto& cue : bursts_) if (cue.map == map) emit(cue);
        bursts_.clear();
        for (const auto& entry : observed_) {
            auto* actor = static_cast<AActor*>(entry.actor.Get());
            if (!owner || !usable(actor) || actor->GetWorld() != world) continue;
            if (entry.kind == SceneCueKind::pollen) {
                const auto pose = actor_pose(actor);
                if (finite(pose)) emit(SceneCue{entry.kind, map, pose, 0, entry.stage});
                continue;
            }
            if (entry.kind == SceneCueKind::enemy_burst) {
                // BP_ExplosionBase also handles item damage. Only a real
                // enemy's activation and its matching local template qualify.
                auto* parent = static_cast<AActor*>(object_field(actor, L"Owner"));
                if (!usable(parent) || parent->GetWorld() != world) continue;
                SceneCue cue{entry.kind, map, actor_pose(actor)};
                cue.enemy = enemies.live_enemy_id(parent);
                if (!cue.enemy || !finite(cue.position)) continue;
                const bool attached = actor->GetClassPrivate()->GetPathName() == Spin;
                auto* asset = attached ? object_field(parent, L"RotationEffect") : object_field(actor, L"EmitterTemlate");
                if (!usable(asset)) continue;
                const auto path = item_name(asset->GetPathName());
                const auto selected = std::ranges::find(StockBursts, path, &EnemyBurst::particle);
                if (selected == std::end(StockBursts) ||
                    selected->source != (attached ? BurstSource::rotation : BurstSource::explosion)) continue;
                cue.stage = static_cast<std::uint8_t>(selected - std::begin(StockBursts));
                const auto rotation = actor->K2_GetActorRotation();
                cue.pitch = static_cast<float>(rotation.GetPitch());
                cue.roll = static_cast<float>(rotation.GetRoll());
                emit(cue);
                continue;
            }
            auto* screen = object_field(actor, L"PostProcess");
            const auto pose = actor_pose(actor);
            if (screen && screen->GetOuterPrivate() == actor && finite(pose)) emit(SceneCue{entry.kind, map, pose});
        }
        observed_.clear();
        std::erase_if(active_, [=](const Active& entry) {
            auto* actor = entry.actor.Get();
            if (!usable(actor)) return true;
            if (!owner && actor->GetWorld() == world && now < entry.expires) return false;
            entry.stop();
            return true;
        });
    }

    /// Only play the local Cascade asset. The explosion and rotation actors deal damage.
    enum class BurstResult { waiting, spawned, rejected };
    static BurstResult show_burst(AActor* replica, const SceneCue& cue) {
        if (cue.stage >= std::size(StockBursts) || !usable(replica) || !finite(cue.position)) return BurstResult::rejected;
        const auto& visual = StockBursts[cue.stage];
        bool dispatched{};
        if (visual.source != BurstSource::rotation) {
            if (spawn_stock_particle(replica, visual.particle, {cue.position.x, cue.position.y, cue.position.z + visual.offset_z},
                                     {cue.pitch, cue.position.yaw, cue.roll}, &dispatched, visual.scale)) return BurstResult::spawned;
        } else {
            CharacterEffect effect;
            effect.asset = visual.particle;
            effect.socket = "@00";
            RemoteEffectSlot burst{};
            if (spawn_remote_effect(burst, replica, effect, false, true, nullptr, &dispatched)) return BurstResult::spawned;
        }
        // Retry only before engine dispatch. An unverified return may already have spawned a particle.
        return dispatched ? BurstResult::rejected : BurstResult::waiting;
    }

    /// The stock timeline applies spatial attenuation locally and destroys its own visual actor.
    bool show(AActor* player, const SceneCue& event, ULONGLONG now) {
        if (event.kind == SceneCueKind::pollen) {
            if (!usable(player) || !finite(event.position) || event.stage >= 6) return false;
            const bool warning = event.stage < 3;
            if (warning && active_.size() >= 8) return false;
            const std::string asset = warning ? "PS_Ene1420_Pollen_Convergence" :
                "PS_Ene" + std::to_string(1420 + event.stage - 3) + "_Pollen_Explosion";
            auto* emitter = spawn_stock_particle(player, "/Game/MadeInAbyss/Effects/Enemy/1420/" + asset + "." + asset,
                {event.position.x, event.position.y, event.position.z}, {});
            if (!emitter) return false;
            if (warning) {
                FWeakObjectPtr key;
                key = emitter;
                if (key.Get() != emitter) { EnemyProjectileDisplay::retire(emitter); return false; }
                active_.push_back({key,now + (4000u >> event.stage),true});
            }
            return true;
        }
        if (!usable(player) || !finite(event.position) || active_.size() >= 8 ||
            (event.kind != SceneCueKind::roar && event.kind != SceneCueKind::blast)) return false;
        const bool blast = event.kind == SceneCueKind::blast;
        auto* source = blast ? load_stock_class(Blast) : nullptr;
        if (blast && usable(source)) {
            auto* particle = find((std::wstring(Blast) + L":ParticleSystem_GEN_VARIABLE").c_str());
            auto* asset = usable(particle) && particle->GetOuterPrivate() == source ? object_field(particle, L"Template") : nullptr;
            const auto offset = usable(particle) ? animation_field<std::array<float,3>>(
                {particle->GetClassPrivate(), particle}, L"RelativeLocation", L"StructProperty") : std::nullopt;
            if (asset && offset && asset->GetPathName().starts_with(L"/Game/MadeInAbyss/Effects/Enemy/1190/"))
                spawn_stock_particle(player, item_name(asset->GetPathName()), {event.position.x, event.position.y,
                    event.position.z + (*offset)[2]}, {});
        }
        auto* type = load_stock_class(Roar);
        if (!usable(type) || (blast && !usable(source))) return false;
        auto* actor = spawn_actor(player->GetWorld(), type, event.position, true);
        if (!actor) return false;
        const auto key = enemy_identity(actor);
        if (key.Get() != actor || (blast && !configure_blast(actor, source))) {
            actor->K2_DestroyActor();
            return false;
        }
        active_.push_back({key, now + (blast ? 1100 : 2800)});
        return true;
    }

    void clear() {
        bursts_.clear();
        observed_.clear();
        for (const auto& entry : active_) entry.stop();
        active_.clear();
    }
};
