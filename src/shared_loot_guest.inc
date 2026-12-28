/// Displays stock host loot without running a second copy of the pickup Blueprint.
class SharedLootDisplay {
    static constexpr float SpawnRange = LootViewRangeCm;
    static constexpr float KeepRange = LootKeepRangeCm;

    /// One local stock pickup, with a material clock only used for carcasses.
    struct Display {
        FWeakObjectPtr actor;
        EnemyDeathAppearance death;
        LootBodyTransform placement; // Last successfully applied stock visual transform.
        LootKind kind; // Keeps a stock fading mesh alive only through its authored tail.
        std::uint16_t corpse_skin{};
        CorpseSurface surface{};
        RemoteEffectSlot sparkle; // The looping stock marker belongs to the available pickup replica.
        std::optional<GatherSparkle> gather_sparkle{}; // Last authenticated marker setup for a mesh-backed plant.
        ULONGLONG sparkle_attempt{}; // Retry sparingly if the stock Blueprint class has not streamed in yet.
        ULONGLONG gather_retire_at{}; // Gives a reliable harvest row time to arrive after a grant.
    };

    /// Both inert meshes use private instances of the host's authored stock materials.
    struct HarvestFade {
        FWeakObjectPtr before;
        EffectIdentity before_mid, after_mid;
        ULONGLONG started{};
    };

    /// A settled plant copies the host's cooked mesh and material independently of the guest's save.
    struct HarvestedDisplay {
        FWeakObjectPtr actor;
        HarvestedPlant stock;
        std::optional<HarvestFade> fade{};
    };

    /// Measures range from the stock pickup anchor.
    static float distance_from(const LootVisual& item, Pose player) {
        return loot_distance_squared(player, item.pose);
    }

    /// Uses a separate component pose when the stock visual and interaction anchor differ.
    static LootBodyTransform visual_pose(const LootVisual& item) {
        return item.body.value_or(LootBodyTransform{{item.pose.x, item.pose.y, item.pose.z}, {0, item.pose.yaw, 0}});
    }

    /// Moves an inert pickup only when the host changes its placement.
    static bool place(AActor* actor, const LootBodyTransform& placement) {
        const auto& [point, rotation] = placement;
        FHitResult hit{};
        return actor->K2_SetActorLocationAndRotation({point[0], point[1], point[2]},
            {rotation[0], rotation[1], rotation[2]}, false, hit, true);
    }

    /// Finds the authored component template on this loaded stock Blueprint class.
    static UObject* collection_sparkle_template(UObject* owner) {
        if (!usable(owner)) return nullptr;
        const auto path = owner->GetPathName() + L":PS_CollectionPoint_GEN_VARIABLE";
        auto* stock = find(path.c_str());
        return usable(stock) && stock->GetOuterPrivate() == owner ? stock : nullptr;
    }

    /// Resolves the exact variant, falling back only through its verified gathering parents.
    static UObject* plant_sparkle_template(std::uint16_t blueprint) {
        auto digits = std::to_wstring(blueprint);
        const auto name = L"BP_GM_ItemCollecting" + std::wstring(3 - digits.size(), L'0') + digits;
        const auto path = L"/Game/MadeInAbyss/Placeables/Gimmicks/" + name + L"." + name + L"_C";
        auto* object = find(path.c_str());
        auto* type = usable(object) && object->IsA<UClass>() ? static_cast<UClass*>(object) : nullptr;
        return SharedLootNative::gather_sparkle_template(type);
    }

    /// Both audited legacy ore variants use the same cooked mining marker and parameter defaults.
    static UObject* ore_sparkle_template() {
        for (const auto* path : {
            L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_MiningPoint.BP_GM_MiningPoint_C",
            L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_MiningPoint_Crystal.BP_GM_MiningPoint_Crystal_C"
        }) {
            if (auto* stock = collection_sparkle_template(find(path))) return stock;
        }
        return nullptr;
    }

    /// Replays InitEffect's four rare deposit parameter overrides on the private replica.
    static bool tint_rare_ore_sparkle(UObject* component) {
        auto* type = component->GetClassPrivate();
        const auto rows = animation_rows({type, component}, L"InstanceParameters", L"/Script/Engine.ParticleSysParam", 32);
        if (!rows.type) return false;
        const auto extent = rows.type->GetStructureSize();
        auto* vec = scalar(rows.type, L"Vector", L"StructProperty", sizeof(std::array<float, 3>), extent);
        auto* vec_low = scalar(rows.type, L"Vector_Low", L"StructProperty", sizeof(std::array<float, 3>), extent);
        auto* strength = scalar(rows.type, L"Scalar", L"FloatProperty", sizeof(float), extent);
        auto* strength_low = scalar(rows.type, L"Scalar_Low", L"FloatProperty", sizeof(float), extent);
        if (!vec || !vec_low || !strength || !strength_low) return false;

        const FName color(L"Color", FNAME_Find), brightness(L"ScaleColor", FNAME_Find);
        const FName size(L"ParticleSize", FNAME_Find), frequency(L"ParticleSpawn", FNAME_Find);
        if (color == FName{} || brightness == FName{} || size == FName{} || frequency == FName{}) return false;
        unsigned applied{};
        for (int index = 0; index < rows.count; ++index) {
            const auto row = rows.row(index);
            const auto name = animation_field<FName>(row, L"Name", L"NameProperty");
            if (name == color) {
                *vec->ContainerPtrToValuePtr<std::array<float, 3>>(row.data) = {100.0f, 30.0f, 0.0f};
                applied |= 1;
            } else if (name == brightness) {
                *vec->ContainerPtrToValuePtr<std::array<float, 3>>(row.data) = {10.0f, 3.0f, 0.0f};
                applied |= 2;
            } else if (name == size) {
                *vec->ContainerPtrToValuePtr<std::array<float, 3>>(row.data) = {25.0f, 0.0f, 0.0f};
                *vec_low->ContainerPtrToValuePtr<std::array<float, 3>>(row.data) = {15.0f, 0.0f, 0.0f};
                applied |= 4;
            } else if (name == frequency) {
                *strength->ContainerPtrToValuePtr<float>(row.data) = 3.0f;
                *strength_low->ContainerPtrToValuePtr<float>(row.data) = 2.0f;
                applied |= 8;
            }
        }
        return applied == 15;
    }

    /// Attaches the stock marker with the exact Blueprint particle parameters.
    static bool spawn_collection_sparkle(AActor* actor, UObject* stock, CharacterEffect effect, RemoteEffectSlot& sparkle,
                                         bool fruit, std::uint16_t ore = 0) {
        constexpr std::string_view Grass =
            "/Game/MadeInAbyss/Effects/Map/Gimmick/CollectionPoint/PS_Collection_PointGrass.PS_Collection_PointGrass";
        constexpr std::string_view Default =
            "/Game/MadeInAbyss/Effects/Map/Gimmick/CollectionPoint/PS_Collection_Point.PS_Collection_Point";
        constexpr std::string_view Mining =
            "/Game/MadeInAbyss/Effects/Map/Gimmick/CollectionPoint/PS_Collection_Point_Mining.PS_Collection_Point_Mining";
        auto* particle_type = static_cast<UClass*>(find(L"/Script/Engine.ParticleSystemComponent"));
        if (!usable(stock) || !usable(particle_type) || stock->GetClassPrivate() != particle_type) return false;
        auto* asset = object_field(stock, L"Template");
        effect.asset = asset ? item_name(asset->GetPathName()) : std::string{};
        if (ore ? (ore > 2 || effect.asset != Mining) :
            (effect.asset != Grass && (fruit || (effect.asset != Default && effect.asset != StockBaitMarker)))) return false;

        const auto size = particle_type->GetPropertiesSize();
        auto* parameters = scalar(stock, L"InstanceParameters", L"ArrayProperty", sizeof(FScriptArray), size);
        auto* inner = parameters ? static_cast<FArrayProperty*>(parameters)->GetInner() : nullptr;
        auto* row = inner && inner->GetClass().GetFName().ToString() == L"StructProperty" ?
            static_cast<FStructProperty*>(inner)->GetStruct().Get() : nullptr;
        auto* draw_distance = scalar(stock, L"LDMaxDrawDistance", L"FloatProperty", sizeof(float), size);
        auto* cull = function(L"/Script/Engine.PrimitiveComponent:SetCullDistance", 1, 8);
        auto* distance = cull ? scalar(cull, L"NewCullDistance", L"FloatProperty", sizeof(float), cull->GetParmsSize()) : nullptr;
        auto* activate = function(L"/Script/Engine.ActorComponent:Activate", 1, 8);
        if (!usable(row) || row->GetPathName() != L"/Script/Engine.ParticleSysParam" ||
            parameters->GetOwnerVariant().ToUObject() != particle_type || !draw_distance || !distance || !activate ||
            !scalar(activate, L"bReset", L"BoolProperty", 1, activate->GetParmsSize()) ||
            !stock->IsA(static_cast<UClass*>(cull->GetOuterPrivate())) ||
            !stock->IsA(static_cast<UClass*>(activate->GetOuterPrivate()))) return false;
        const auto* source = parameters->ContainerPtrToValuePtr<FScriptArray>(stock);
        const auto authored_distance = *draw_distance->ContainerPtrToValuePtr<float>(stock);
        const auto max_distance = ore && authored_distance == 0.0f ? 2500.0f : authored_distance;
        if (source->Num() <= 0 || source->Num() > 32 || source->Max() < source->Num() || !source->GetData() ||
            !std::isfinite(max_distance) || max_distance <= 0.0f || max_distance > KeepRange) return false;

        if (!spawn_remote_effect(sparkle, actor, effect, false, false)) return false;
        auto* component = owned_effect_component(sparkle);
        if (!component || component->GetOuterPrivate() != actor || component->GetClassPrivate() != particle_type) {
            stop_remote_effect(sparkle);
            return false;
        }
        parameters->CopyCompleteValue(parameters->ContainerPtrToValuePtr<void>(component), source);
        if (ore == 2 && !tint_rare_ore_sparkle(component)) {
            stop_remote_effect(sparkle);
            return false;
        }
        alignas(8) std::array<std::byte, 8> frame{};
        *distance->ContainerPtrToValuePtr<float>(frame.data()) = max_distance;
        component->ProcessEvent(cull, frame.data());
        frame = {};
        component->ProcessEvent(activate, frame.data()); // Stock AttachToTree also activates without resetting.
        return true;
    }

    /// Configure the stock emitter before activating it, including pickups made entirely of particles.
    static void show_pickup_sparkle(AActor* actor, Display& display, const LootVisual& item, ULONGLONG now) {
        if (display.gather_sparkle != item.sparkle) {
            stop_remote_effect(display.sparkle);
            display.gather_sparkle = item.sparkle;
            display.sparkle_attempt = 0;
        }
        const bool fruit = display.kind == LootKind::fruit && item.mesh == StockAppleMesh;
        const bool ore = display.kind == LootKind::ore;
        const bool marker = display.kind == LootKind::gather_marker && stock_bait_marker(item.mesh);
        if ((!fruit && !marker && ((!mesh_gather_loot(display.kind) && !ore) || !item.sparkle ||
                         !valid_gather_sparkle(*item.sparkle) || (ore && item.sparkle->blueprint > 2))) ||
            display.sparkle.spawned ||
            now < display.sparkle_attempt) return;
        display.sparkle_attempt = now + 1000;
        CharacterEffect effect;
        effect.instance = item.id;
        UObject* stock{};
        if (marker) {
            stock = SharedLootNative::bait_marker(item.mesh); // Actor already has the emitter's world transform.
        } else if (fruit) {
            stock = collection_sparkle_template(find(L"/Game/MadeInAbyss/Placeables/Gimmicks/BP_GM_Apple.BP_GM_Apple_C"));
            effect.rotation[0] = -90.0f; // AppleMesh is pitched +90 relative to the native marker root.
        } else {
            stock = ore ? ore_sparkle_template() : plant_sparkle_template(item.sparkle->blueprint);
            effect.location = item.sparkle->location;
            effect.rotation = item.sparkle->rotation;
            effect.scale = item.sparkle->scale;
        }
        spawn_collection_sparkle(actor, stock, std::move(effect), display.sparkle, fruit,
                                 ore ? item.sparkle->blueprint : 0);
    }

public:
    /// The same host row can be a newly killed enemy or a body loaded on rejoin.
    AActor* carcass_actor(UWorld* world, const LootVisual& item, const EnemyMirror& enemies) const {
        auto* actor = item.enemy ? enemies.visual_enemy(item.enemy, world) : nullptr;
        if (!actor) {
            const auto found = display_.find(item.id);
            if (found == display_.end() || found->second.kind != LootKind::corpse) return nullptr;
            actor = static_cast<AActor*>(found->second.actor.Get());
        }
        return usable(actor) && actor->GetWorld() == world ? actor : nullptr;
    }

    // Only offer a turn when the normal forward interaction missed. The nearest
    // physical surface can be a tail or wing far from the gimmick's origin.
    std::uint32_t facing_carcass(AActor* player, UWorld* world, const LootView& view,
                                 const EnemyMirror& enemies, Pose& facing) const {
        const std::array<float,3> origin{facing.x, facing.y, facing.z - 35.f};
        float best = std::hypot(90.f, 40.f, 50.f); // Furthest corner of the stock box.
        std::uint32_t selected{};
        for (const auto& item : view.items) {
            if (item.kind != LootKind::corpse || item.fade_ms || !valid_loot_reach(item.reach)) continue;
            const auto& offset = item.reach.offset;
            const float x = item.pose.x + offset[0] - origin[0], y = item.pose.y + offset[1] - origin[1];
            if (std::hypot(x,y) > item.reach.radius + best ||
                std::abs(item.pose.z + offset[2] - origin[2]) > item.reach.half_height + 50.f) continue;
            auto* actor = carcass_actor(world, item, enemies);
            if (!actor) continue;
            auto* mesh = object_field(actor, L"SkeletalMeshComponent");
            if (!mesh) mesh = object_field(actor, L"Mesh");
            const auto surface = nearest_stock_body(mesh, origin, best);
            if (!surface) continue;
            float dx = surface->point[0] - origin[0], dy = surface->point[1] - origin[1];
            const float distance = std::hypot(dx, dy, surface->point[2] - origin[2]);
            if (std::hypot(dx,dy) < 1.f) { dx = x; dy = y; }
            Pose turn = facing;
            turn.yaw = std::atan2(dy, dx) / DegreesToRadians;
            if (!close_to_loot(turn,item) || !SharedLootNative::stock_corpse_reachable(
                    actor, SharedLootNative::carcass_contacts(player,turn))) continue;
            selected = item.id;
            best = distance;
            facing.yaw = turn.yaw;
        }
        return selected;
    }

    /// Reconciles display-only loot actors with the authoritative same-map roster.
    void show(UWorld* world, MapId map, Pose player, const LootView& view, const EnemyMirror& enemies,
              const SharedLootNative& native, ULONGLONG now, GameBridge::Log log, ReplicaBudget& budget) {
        if (view.map != map) {
            clear();
            return;
        }
        const auto find_item = [&](std::uint32_t id) -> const LootVisual* {
            const auto item = std::lower_bound(view.items.begin(), view.items.end(), id,
                [](const LootVisual& row, std::uint32_t key) { return row.id < key; });
            return item != view.items.end() && item->id == id ? &*item : nullptr;
        };
        const auto mirrored = [&](const LootVisual& item) {
            return item.enemy && enemies.visual_enemy(item.enemy, world);
        };
        for (auto entry = display_.begin(); entry != display_.end();) {
            auto* actor = static_cast<AActor*>(entry->second.actor.Get());
            const auto* item = find_item(entry->first);
            auto& death = entry->second.death;
            const bool visible = item && distance_from(*item, player) <= KeepRange * KeepRange && !mirrored(*item) &&
                item->corpse_skin == entry->second.corpse_skin &&
                ((item->kind == LootKind::fruit) == (entry->second.kind == LootKind::fruit));
            const bool retained = death.fade_started() ? death.fading(now) || (visible && item->kind == LootKind::corpse) : visible;
            if (retained && usable(actor) && actor->GetWorld() == world) {
                if (item) {
                    entry->second.gather_retire_at = 0;
                    const auto placement = visual_pose(*item);
                    if (placement != entry->second.placement && place(actor, placement)) entry->second.placement = placement;
                    show_pickup_sparkle(actor, entry->second, *item, now);
                }
                if (carve_loot(entry->second.kind)) {
                    const bool corpse = entry->second.kind == LootKind::corpse;
                    if (corpse && (!item || item->fade_ms) && actor->GetActorEnableCollision()) actor->SetActorEnableCollision(false);
                    if (corpse && item && !item->fade_ms && item->surface!=entry->second.surface) {
                        auto* body=object_field(actor,L"SkeletalMeshComponent");
                        EnemyMirror::bind_carcass(actor,body,object_field(body,L"SkeletalMesh"),item->surface);
                        entry->second.surface=item->surface;
                    }
                    death.update(actor, now, item ? item->fade_ms : 0, corpse && item && !item->fade_ms, log,
                                 corpse ? MaxCorpseFadeMs : MaxFishFadeMs);
                }
                ++entry;
            } else {
                stop_remote_effect(entry->second.sparkle);
                if (!item && usable(actor) && actor->GetWorld() == world && gather_loot(entry->second.kind) &&
                    entry->second.kind != LootKind::gather_marker) {
                    const auto spent = std::ranges::find(view.harvested_plants, entry->first, &HarvestedPlant::source_id);
                    if (spent == view.harvested_plants.end() ||
                        (!native.gathering_animation(spent->placement) && !harvested_.contains(spent->placement))) {
                        auto& deadline = entry->second.gather_retire_at;
                        if (!deadline) deadline = now + 350;
                        if (now < deadline) {
                            ++entry;
                            continue;
                        }
                    }
                }
                if (usable(actor)) {
                    if (gather_loot(entry->second.kind)) actor->SetActorHiddenInGame(true);
                    actor->K2_DestroyActor();
                }
                entry = display_.erase(entry);
            }
        }
        if (now >= renew_at_) {
            renew_at_ = now + 3000;
            for (const auto& [id, entry] : display_) {
                if (auto* actor = static_cast<AActor*>(entry.actor.Get()); usable(actor)) renew(actor);
            }
            for (const auto& [placement, entry] : harvested_) {
                if (auto* actor = static_cast<AActor*>(entry.actor.Get()); usable(actor)) renew(actor);
                if (entry.fade) {
                    if (auto* before = static_cast<AActor*>(entry.fade->before.Get()); usable(before)) renew(before);
                }
            }
        }
        if (now < spawn_at_) return;
        std::erase_if(retry_at_, [&](const auto& retry) { return !find_item(retry.first); });
        while (budget.take(ReplicaBudget::pickup)) {
            if (!spawn_nearest(world, player, view, enemies, now, log)) {
                spawn_at_ = now + 100; // Nothing pending. Resume the inexpensive idle cadence.
                break;
            }
        }
    }

    /// Pick from the current authoritative snapshot so travel or pickup never leaves stale work queued.
    bool spawn_nearest(UWorld* world, Pose player, const LootView& view, const EnemyMirror& enemies,
                       ULONGLONG now, GameBridge::Log log) {
        const LootVisual* nearest_source{};
        const LootVisual* retry_source{}; // Give new items priority over a failed or still-streaming asset.
        auto oldest = now;
        float nearest_distance = SpawnRange * SpawnRange;
        for (const auto& item : view.items) {
            if (item.fade_ms) continue; // An unseen corpse must not pop into existence just to fade.
            const auto distance = distance_from(item, player);
            if (distance >= nearest_distance) continue;
            if (display_.contains(item.id) || (item.enemy && enemies.visual_enemy(item.enemy, world))) continue;
            if (const auto retry = retry_at_.find(item.id); retry != retry_at_.end()) {
                if (retry->second <= oldest) {
                    oldest = retry->second;
                    retry_source = &item;
                }
                continue;
            }
            nearest_source = &item;
            nearest_distance = distance;
        }
        if (!nearest_source) nearest_source = retry_source;
        if (!nearest_source) return false;
        if (auto* actor = spawn(world, *nearest_source); usable(actor)) {
            const auto identity = enemy_identity(actor);
            if (identity.Get() == actor) {
                Display visual{identity, {}, visual_pose(*nearest_source), nearest_source->kind, nearest_source->corpse_skin,
                               nearest_source->surface};
                if (nearest_source->kind == LootKind::corpse) visual.death.update(actor, now, 0, true, log);
                show_pickup_sparkle(actor, visual, *nearest_source, now);
                display_.emplace(nearest_source->id, std::move(visual));
                retry_at_.erase(nearest_source->id);
                return true;
            }
            actor->K2_DestroyActor();
        }
        retry_at_[nearest_source->id] = now + 1500;
        return true;
    }

    /// Presents the host's exact collected look even if this save has no native plant at that spot.
    void show_harvested(UWorld* world, Pose player, const std::vector<HarvestedPlant>& plants,
                        const SharedLootNative& native, ULONGLONG now, ReplicaBudget& budget) {
        const auto find_plant = [&](std::uint64_t placement) -> const HarvestedPlant* {
            const auto found = std::ranges::lower_bound(plants, placement, {}, &HarvestedPlant::placement);
            return found != plants.end() && found->placement == placement ? &*found : nullptr;
        };
        const auto distance = [&](const HarvestedPlant& plant) {
            const auto& point = plant.body.position;
            return loot_distance_squared(player, {point[0], point[1], point[2]});
        };
        for (auto entry = harvested_.begin(); entry != harvested_.end();) {
            auto* actor = static_cast<AActor*>(entry->second.actor.Get());
            const auto* plant = find_plant(entry->first);
            if (plant && *plant == entry->second.stock && usable(actor) && actor->GetWorld() == world &&
                distance(*plant) < KeepRange * KeepRange && !native.gathering_animation(entry->first)) {
                if (entry->second.fade) update_harvest_fade(entry->second, actor, now);
                ++entry;
            } else {
                retire_harvested(entry->second);
                entry = harvested_.erase(entry);
            }
        }
        std::erase_if(harvest_retry_, [&](const auto& retry) { return !find_plant(retry.first); });
        const HarvestedPlant* nearest{};
        float nearest_distance = SpawnRange * SpawnRange;
        for (const auto& plant : plants) {
            const auto range = distance(plant);
            if (range >= nearest_distance || harvested_.contains(plant.placement) ||
                native.gathering_animation(plant.placement)) continue;
            const auto retry = harvest_retry_.find(plant.placement);
            if (retry != harvest_retry_.end() && now < retry->second) continue;
            nearest = &plant;
            nearest_distance = range;
        }
        if (!nearest || !budget.take(ReplicaBudget::pickup)) return;
        if (auto* actor = spawn_harvest(world, *nearest)) {
            const auto identity = enemy_identity(actor);
            if (identity.Get() == actor) {
                HarvestedDisplay display{identity, *nearest};
                start_harvest_fade(world, display, actor, now);
                harvested_.emplace(nearest->placement, std::move(display));
                harvest_retry_.erase(nearest->placement);
                return;
            }
            retire_harvest(actor);
        }
        harvest_retry_.insert_or_assign(nearest->placement, now + 1500);
    }

    /// Retires only display actors created by this module.
    /// Hides only the prompt currently borrowed by this module.
    void clear() {
        for (auto& [id, entry] : display_) {
            stop_remote_effect(entry.sparkle);
            if (auto* actor = static_cast<AActor*>(entry.actor.Get()); usable(actor)) actor->K2_DestroyActor();
        }
        display_.clear();
        retry_at_.clear();
        for (auto& [placement, entry] : harvested_) retire_harvested(entry);
        harvested_.clear();
        harvest_retry_.clear();
        renew_at_ = spawn_at_ = 0;
    }

private:
    /// Removes the collisionless stock display together with its owned mesh component.
    static void retire_harvest(AActor* actor) {
        if (!usable(actor)) return;
        actor->SetActorHiddenInGame(true);
        actor->K2_DestroyActor();
    }

    /// Retires both sides of the handoff on travel, departure, or range eviction.
    static void retire_harvested(HarvestedDisplay& display) {
        if (display.fade) retire_harvest(static_cast<AActor*>(display.fade->before.Get()));
        retire_harvest(static_cast<AActor*>(display.actor.Get()));
    }

    /// Creates the stock actor-owned slot-zero MID from the mesh's current material.
    static UObject* harvest_mid(UObject* component) {
        auto* call = function(L"/Script/Engine.PrimitiveComponent:CreateDynamicMaterialInstance", 4, 32);
        if (!usable(component) || !call || !component->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return nullptr;
        const auto size = call->GetParmsSize();
        auto* result = scalar(call, L"ReturnValue", L"ObjectProperty", sizeof(UObject*), size);
        if (!result || !scalar(call, L"ElementIndex", L"IntProperty", sizeof(std::int32_t), size) ||
            !scalar(call, L"SourceMaterial", L"ObjectProperty", sizeof(UObject*), size) ||
            !scalar(call, L"OptionalName", L"NameProperty", sizeof(FName), size)) return nullptr;
        alignas(16) std::array<std::byte, 32> frame{}; // Slot zero and the existing stock material.
        component->ProcessEvent(call, frame.data());
        auto* material = *result->ContainerPtrToValuePtr<UObject*>(frame.data());
        return usable(material) && material->GetOuterPrivate() == component &&
            material->GetClassPrivate() == find(L"/Script/Engine.MaterialInstanceDynamic") &&
            SharedLootNative::first_material_override(component) == material ? material : nullptr;
    }

    /// Resolves the installed stock MID even when the engine has not assigned it a weak serial.
    static UObject* harvest_fade_mid(AActor* actor, const EffectIdentity& identity) {
        auto* component = object_field(actor, L"StaticMeshComponent");
        if (!component || !identity.address) return nullptr;
        auto* material = identity.weak.Get();
        if (!material) material = SharedLootNative::first_material_override(component).value_or(nullptr);
        return usable(material) && material->GetOuterPrivate() == component && identity.matches(material) ? material : nullptr;
    }

    /// Adopts a previously visible pickup. A late join has no outgoing actor and shows settled gray.
    void start_harvest_fade(UWorld* world, HarvestedDisplay& display, AActor* after, ULONGLONG now) {
        const auto& plant = display.stock;
        if (!plant.source_id || !plant.before_ms || !plant.after_ms) return;
        auto old = display_.find(plant.source_id);
        if (old == display_.end() || !gather_loot(old->second.kind) || old->second.kind == LootKind::gather_marker) return;
        auto* before = static_cast<AActor*>(old->second.actor.Get());
        auto* body = usable(before) && before->GetWorld() == world ? object_field(before, L"StaticMeshComponent") : nullptr;
        if (!body) return;
        if (!plant.before_material.empty()) {
            const auto path = harvest_material_path(plant.mesh, plant.before_material);
            auto* material = path.empty() ? nullptr :
                load_typed_asset(path, L"/Script/Engine.MaterialInstanceConstant", L"MaterialInstanceConstant");
            if (!material || !apply_harvest_material(body, material)) return;
        }
        auto* before_mid = harvest_mid(body);
        auto* after_mid = harvest_mid(object_field(after, L"StaticMeshComponent"));
        if (!before_mid || !after_mid) return;
        HarvestFade fade{old->second.actor, EffectIdentity(before_mid), EffectIdentity(after_mid), now};
        if (!SharedLootNative::stock_fade_alpha(before_mid, 1.0f) || !SharedLootNative::stock_fade_alpha(after_mid, 0.0f)) return;
        stop_remote_effect(old->second.sparkle); // Stock harvest deactivates the collection marker before the old mesh retires.
        display.fade = fade;
        display_.erase(old);
    }

    /// Advances the two authored linear Alpha tracks independently, then keeps the gray mesh opaque.
    static void update_harvest_fade(HarvestedDisplay& display, AActor* after, ULONGLONG now) {
        auto& fade = *display.fade;
        const auto elapsed = now - fade.started;
        const auto phase = [elapsed](std::uint16_t duration) {
            return static_cast<float>(std::min(elapsed, static_cast<ULONGLONG>(duration))) / duration;
        };
        if (auto* before = static_cast<AActor*>(fade.before.Get()); usable(before)) {
            if (elapsed >= display.stock.before_ms ||
                !SharedLootNative::stock_fade_alpha(harvest_fade_mid(before, fade.before_mid), 1.0f - phase(display.stock.before_ms))) {
                retire_harvest(before);
                fade.before = FWeakObjectPtr{};
            }
        }
        if (fade.after_mid.address) {
            auto* after_mid = harvest_fade_mid(after, fade.after_mid);
            if (SharedLootNative::stock_fade_alpha(after_mid, phase(display.stock.after_ms))) {
                if (elapsed >= display.stock.after_ms) fade.after_mid = {};
            } else {
                auto* body = object_field(after, L"StaticMeshComponent");
                const auto& path = display.stock.material;
                auto* stock = path.empty() ? nullptr :
                    load_typed_asset(path, L"/Script/Engine.MaterialInstanceConstant", L"MaterialInstanceConstant");
                if (body && (path.empty() || stock)) apply_harvest_material(body, stock);
                fade.after_mid = {};
            }
        }
        if (!fade.before.Get() && !fade.after_mid.address) display.fade.reset();
    }

    /// Creates an inert plant using the host's settled material instead of a guest fade instance.
    static AActor* spawn_harvest(UWorld* world, const HarvestedPlant& plant) {
        if (!valid_harvested_plant_assets(plant.mesh, plant.material)) return nullptr;
        auto* mesh = load_typed_asset(plant.mesh, L"/Script/Engine.StaticMesh", L"StaticMesh");
        auto* material = plant.material.empty() ? nullptr : load_typed_asset(plant.material,
            L"/Script/Engine.MaterialInstanceConstant", L"MaterialInstanceConstant");
        auto* type = static_cast<UClass*>(find(L"/Script/Engine.StaticMeshActor"));
        if (!mesh || !usable(type) || (!plant.material.empty() && !material)) return nullptr;
        const auto& [point, rotation] = plant.body;
        auto* actor = spawn_actor(world, type, {point[0], point[1], point[2], rotation[1]}, true);
        if (!usable(actor)) return nullptr;
        actor->SetActorTickEnabled(false);
        auto* component = object_field(actor, L"StaticMeshComponent");
        if (component && bind_item_static_mesh(component, mesh) && place(actor, plant.body) &&
            (!material || apply_harvest_material(component, material)) && renew(actor)) return actor;
        retire_harvest(actor);
        return nullptr;
    }

    /// Applies only the authored first material slot of the collected stock mesh.
    static bool apply_harvest_material(UObject* component, UObject* material) {
        auto* call = function(L"/Script/Engine.PrimitiveComponent:SetMaterial", 2, 16);
        auto* slot = call ? scalar(call, L"ElementIndex", L"IntProperty", sizeof(std::int32_t), call->GetParmsSize()) : nullptr;
        auto* value = call ? scalar(call, L"Material", L"ObjectProperty", sizeof(UObject*), call->GetParmsSize()) : nullptr;
        if (!slot || !value || !component->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return false;
        alignas(16) std::array<std::byte, 16> frame{}; // Authored slot 0.
        *value->ContainerPtrToValuePtr<UObject*>(frame.data()) = material;
        component->ProcessEvent(call, frame.data());
        return true;
    }

    // Both legacy mining point Blueprints give their half-scale rock MIA_WorldStatic.
    // The local duplicate is suppressed, so the displayed rock must answer the
    // rider's native sweeps. Never restore the separate interaction sphere.
    static void ore_collision(AActor* actor, UObject* mesh) {
        using Collision = RemotePlayerCollision;
        static const FName profile(L"MIA_WorldStatic", FNAME_Find);
        auto* call = function(L"/Script/Engine.PrimitiveComponent:SetCollisionProfileName", 2, 16);
        if (!call || !mesh->IsA(static_cast<UClass*>(call->GetOuterPrivate())) || profile == FName{}) return;
        auto* name = scalar(call, L"InCollisionProfileName", L"NameProperty", sizeof(FName), call->GetParmsSize());
        if (!name || !scalar(call, L"bUpdateOverlaps", L"BoolProperty", 1, call->GetParmsSize())) return;
        alignas(16) std::array<std::byte,16> frame{};
        *name->ContainerPtrToValuePtr<FName>(frame.data()) = profile;
        mesh->ProcessEvent(call, frame.data());
        if (Collision::set_enum(mesh, L"/Script/Engine.PrimitiveComponent:SetCollisionEnabled", L"NewType", Collision::QueryOnly) &&
            Collision::player_response(mesh) == Collision::Block) actor->SetActorEnableCollision(true);
    }

    /// Uses a stock mesh or a stock collection marker on an inert actor.
    static AActor* spawn(UWorld* world, const LootVisual& item) {
        const bool marker = item.kind == LootKind::gather_marker;
        const bool skeletal = skeletal_loot(item.kind);
        auto* mesh = marker ? nullptr : skeletal ? load_typed_asset(item.mesh, L"/Script/Engine.SkeletalMesh", L"SkeletalMesh") :
                                                  load_typed_asset(item.mesh, L"/Script/Engine.StaticMesh", L"StaticMesh");
        const bool skeletal_actor = skeletal || marker; // A marker attaches to this actor's owned root and retires with it.
        auto* type = static_cast<UClass*>(find(skeletal_actor ? MeshActorClass : L"/Script/Engine.StaticMeshActor"));
        const auto placement = visual_pose(item);
        const auto& [point, rotation] = placement;
        const Pose pose{point[0], point[1], point[2], rotation[1]};
        auto* actor = (mesh || marker) && usable(type) ? spawn_actor(world, type, pose, true) : nullptr;
        if (!usable(actor)) return nullptr;
        actor->SetActorEnableCollision(false);
        actor->SetActorTickEnabled(false);
        auto* component = object_field(actor, skeletal_actor ? L"SkeletalMeshComponent" : L"StaticMeshComponent");
        // AStaticMeshActor starts static. Bind first so UE accepts the full pitch and roll on slopes.
        bool ready = component && (marker ? stock_bait_marker(item.mesh) && make_movable(component) :
            skeletal ? bind_mesh(component, mesh) : bind_item_static_mesh(component, mesh));
        if (ready && item.body) ready = place(actor, placement);
        if (ready && item.kind == LootKind::corpse) {
            ready = apply_enemy_materials(component, item.mesh, item.corpse_skin) && corpse_pose(component, mesh, item);
            if (ready) EnemyMirror::bind_carcass(actor, component, mesh, item.surface);
        } else if (ready && item.kind == LootKind::ore) {
            ready = set_visual_scale(component, 0.5f);
            if (ready) ore_collision(actor, component);
        }
        if (ready && renew(actor)) return actor;
        actor->K2_DestroyActor();
        return nullptr;
    }

    /// The normal stock death clips have a pose at their last frame.
    static bool corpse_pose(UObject* component, UObject* mesh, const LootVisual& item) {
        auto* sequence = stock_corpse_sequence(mesh, item.mesh, item.corpse_skin);
        const auto duration = action_length(sequence);
        if (!duration) return false;
        auto playback = prepare_action(component, sequence, *duration, 0);
        return seek_sequence(playback, std::max(0.0f, *duration - 0.015f));
    }

    std::unordered_map<std::uint32_t, Display> display_; // Only host roster entries may create displays.
    std::unordered_map<std::uint32_t, ULONGLONG> retry_at_; ///< One retry deadline per missing roster visual.
    std::unordered_map<std::uint64_t, HarvestedDisplay> harvested_;
    std::unordered_map<std::uint64_t, ULONGLONG> harvest_retry_; // Bounded retries while stock packages stream in.
    ULONGLONG renew_at_{};
    ULONGLONG spawn_at_{};
};

/// Borrows the local player's shipped action prompt only while stock has no action selected.
class SharedLootPrompt {
public:
    /// Shows a borrowed stock prompt while a nearby shared item has no native interaction.
    void update(AActor* player, std::uint32_t item, LootKind kind, bool stock_interaction) {
        auto* help = action_help(player);
        if (!item || !help || stock_interaction) {
            clear();
            return;
        }
        if (item_ != item || owner_.Get() != player) {
            clear();
            const auto owner = enemy_identity(player);
            if (owner.Get() != player || opened(help).value_or(true) || !show(help, kind)) return;
            owner_ = owner;
            item_ = item;
        }
    }

    /// Uses the actual stock action event, before the controller clears its one-frame input state.
    std::uint32_t activation(UObject* receiver, UFunction* event) const {
        if (!item_ || !receiver || !event || owner_.Get() != receiver) return 0;
        // Show uses Activate. OK and RU dispatch AltAction and SpAction respectively.
        static const FName activate(L"OnPressedRL", FNAME_Add);
        return event->GetNamePrivate() == activate && opened(action_help(receiver)).value_or(false) ? item_ : 0;
    }

    /// A stock system can replace our prompt without our cleanup hiding its message.
    void stock_event(UObject* receiver, UFunction* event) {
        if (changing_ || !item_ || !receiver || !event || receiver != action_help(owner_.Get())) return;
        static const FName show_name(L"Show", FNAME_Add);
        static const FName hide_name(L"Hide", FNAME_Add);
        if (event->GetNamePrivate() == show_name || event->GetNamePrivate() == hide_name) {
            item_ = 0;
            owner_ = FWeakObjectPtr{};
        }
    }

    void clear() {
        auto* help = item_ ? action_help(owner_.Get()) : nullptr;
        item_ = 0;
        owner_ = FWeakObjectPtr{};
        auto* call = method(help, L"Hide", 1, 8);
        auto* value = call ? scalar(call, L"bImmediately", L"BoolProperty", 1, call->GetParmsSize()) : nullptr;
        if (!value) return;
        alignas(16) std::array<std::byte, 8> frame{};
        static_cast<FBoolProperty*>(value)->SetPropertyValueInContainer(frame.data(), true);
        help->ProcessEvent(call, frame.data());
    }

private:
    /// Returns the exact stock action prompt component owned by the player.
    static UObject* action_help(UObject* player) {
        auto* help = object_field(player, L"ActionHelpComponent");
        constexpr auto Path = L"/Game/MadeInAbyss/Core/Gimmicks/BP_GimmickActionHelpWithInterfaceComponent."
                              L"BP_GimmickActionHelpWithInterfaceComponent_C";
        return help && help->GetOuterPrivate() == player && help->GetClassPrivate()->GetPathName() == Path ? help : nullptr;
    }

    /// Resolves a reflected method only when its parameter count and frame size are bounded.
    static UFunction* method(UObject* object, const wchar_t* name, unsigned parameters, unsigned limit) {
        auto* call = usable(object) ? object->GetFunctionByNameInChain(name) : nullptr;
        return usable(call) && call->GetNumParms() == parameters && call->GetParmsSize() <= limit ? call : nullptr;
    }

    /// Reads the stock prompt state, preserving unknown when its ABI is unavailable.
    static std::optional<bool> opened(UObject* help) {
        auto* call = method(help, L"IsOpenedHelp", 1, 8);
        auto* result = call ? scalar(call, L"ReturnValue", L"BoolProperty", 1, call->GetParmsSize()) : nullptr;
        if (!result) return std::nullopt;
        alignas(16) std::array<std::byte, 8> frame{};
        help->ProcessEvent(call, frame.data());
        return static_cast<FBoolProperty*>(result)->GetPropertyValueInContainer(frame.data());
    }

    /// Invokes the stock prompt with a localized action label for the loot kind.
    bool show(UObject* help, LootKind kind) {
        auto* call = method(help, L"Show", 2, 48);
        auto* convert = function(L"/Script/Engine.KismetTextLibrary:Conv_StringToText", 2, 48, true);
        auto* library = find(L"/Script/Engine.Default__KismetTextLibrary");
        if (!call || !convert || !usable(library) ||
            convert->GetOuterPrivate() != library->GetClassPrivate()) return false;
        const auto size = call->GetParmsSize();
        auto* activate = scalar(call, L"gimmickInput", L"EnumProperty", 1, size);
        if (!activate) activate = scalar(call, L"gimmickInput", L"ByteProperty", 1, size);
        auto* label = text_parameter(call, L"HelpText");
        auto* input = scalar(convert, L"InString", L"StrProperty", sizeof(FString), convert->GetParmsSize());
        auto* text = text_parameter(convert, L"ReturnValue");
        if (!activate || !label || !input || !text) return false;
        const auto* prompt = kind == LootKind::ore ? L"Excavate" : kind == LootKind::gather_take_out ? L"Take" :
            carve_loot(kind) ? L"Dismantle" : gather_loot(kind) ? L"Gather" : L"Pick up";
        const FString name{prompt};
        alignas(16) std::array<std::byte, 48> conversion{};
        alignas(16) std::array<std::byte, 48> frame{};
        *activate->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = 0; // EGimmickInput::Activate.
        input->InitializeValue_InContainer(conversion.data());
        text->InitializeValue_InContainer(conversion.data());
        label->InitializeValue_InContainer(frame.data());
        input->CopyCompleteValue(input->ContainerPtrToValuePtr<void>(conversion.data()), &name);
        library->ProcessEvent(convert, conversion.data());
        label->CopyCompleteValue(label->ContainerPtrToValuePtr<void>(frame.data()),
                                 text->ContainerPtrToValuePtr<void>(conversion.data()));
        changing_ = true;
        help->ProcessEvent(call, frame.data());
        changing_ = false;
        label->DestroyValue_InContainer(frame.data());
        text->DestroyValue_InContainer(conversion.data());
        input->DestroyValue_InContainer(conversion.data());
        return true;
    }

    FWeakObjectPtr owner_; // The player who owns the stock prompt component.
    std::uint32_t item_{}; // Current authoritative source displayed by the borrowed prompt.
    bool changing_{}; // Our reflected Show call must not release its own prompt.
};

/// Confirms a unique quest item in the actual native Important tab.
std::optional<bool> important_loot_present(AActor* player, std::uint32_t item) {
    auto* world = player->GetWorld();
    auto* instance = object_field(world, L"OwningGameInstance");
    auto* call = function(L"/Script/MadeInAbyss.MIAGameInstance:HasItem", 5, 16);
    if (!instance || !call || !instance->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return std::nullopt;
    const auto size = call->GetParmsSize();
    auto* id = scalar(call, L"ID", L"IntProperty", 4, size);
    auto* bag = scalar(call, L"bImportant", L"BoolProperty", 1, size);
    auto* result = scalar(call, L"ReturnValue", L"BoolProperty", 1, size);
    if (!id || !bag || !result || !scalar(call, L"bBackpack", L"BoolProperty", 1, size) ||
        !scalar(call, L"bItembox", L"BoolProperty", 1, size)) return std::nullopt;
    alignas(16) std::array<std::byte, 16> frame{};
    *id->ContainerPtrToValuePtr<std::uint32_t>(frame.data()) = item;
    static_cast<FBoolProperty*>(bag)->SetPropertyValueInContainer(frame.data(), true);
    instance->ProcessEvent(call, frame.data());
    return static_cast<FBoolProperty*>(result)->GetPropertyValueInContainer(frame.data());
}

/// An interface is not a superclass. Require the concrete native implementation before dispatch.
UFunction* native_interface_method(UObject* component, const wchar_t* interface_path,
                                   const wchar_t* path, unsigned count, std::size_t capacity) {
    if (!usable(component) || !UClass::MemberOffsets.contains(L"Interfaces")) return nullptr;
    auto* call = function(path, count, capacity);
    auto* owner = call ? static_cast<UClass*>(call->GetOuterPrivate()) : nullptr;
    if (!usable(owner) || owner != find(interface_path) ||
        !owner->HasAnyClassFlags(CLASS_Interface)) return nullptr;
    for (auto* type = component->GetClassPrivate(); usable(type); type = type->GetSuperClass()) {
        for (const auto& entry : type->GetInterfaces()) {
            if (entry.Class != owner) continue;
            if (entry.bImplementedByK2 || entry.PointerOffset <= 0 ||
                component->GetFunctionByNameInChain(call->GetNamePrivate()) != call) return nullptr;
            return call;
        }
    }
    return nullptr;
}

UFunction* stock_backpack_method(AActor* player, UObject* component, const wchar_t* path, unsigned count, std::size_t capacity) {
    if (!usable(player) || !usable(component) || component->GetOuterPrivate() != player ||
        !player->GetWorld() || component->GetWorld() != player->GetWorld() ||
        component->GetClassPrivate() != find(L"/Script/MadeInAbyss.MIABackPackComponent")) return nullptr;
    return native_interface_method(component, L"/Script/MadeInAbyss.MIABagInterface", path, count, capacity);
}

/// Mining and grant receipts need the full count, including the copy assigned to an equipment slot.
std::optional<std::int32_t> stock_item_quantity(AActor* player, std::uint32_t item, bool important) {
    if (!usable(player) || !item || item > static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max())) return std::nullopt;
    if (important) {
        const auto owned = important_loot_present(player, item);
        return owned ? std::optional<std::int32_t>(*owned ? 1 : 0) : std::nullopt;
    }
    auto* backpack = object_field(player, L"BackpackComponent");
    auto* call = stock_backpack_method(player, backpack, L"/Script/MadeInAbyss.MIABagInterface:GetHaveItemNum", 2, 8);
    auto* id = call ? scalar(call, L"ID", L"IntProperty", 4, call->GetParmsSize()) : nullptr;
    auto* result = call ? scalar(call, L"ReturnValue", L"IntProperty", 4, call->GetParmsSize()) : nullptr;
    if (!id || !result || id->GetOffset_Internal() != 0 || result->GetOffset_Internal() != 4) return std::nullopt;
    alignas(16) std::array<std::byte, 8> frame{};
    *id->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = static_cast<std::int32_t>(item);
    auto* quantity = result->ContainerPtrToValuePtr<std::int32_t>(frame.data());
    *quantity = -1; // A missing return must not look like an empty bag.
    backpack->ProcessEvent(call, frame.data());
    if (*quantity < 0) return std::nullopt;
    return *quantity;
}

/// Distinguishes confirmed inventory writes from a pending or unreadable result.
enum class StockLootResult { waiting, granted, unverified };

/// Uses the same on-screen receipt as a stock pickup, after a native count increase.
void show_stock_loot_receipt(AActor* player, std::uint32_t item) {
    auto* controller = object_field(player, L"Controller");
    if (!controller || object_field(controller, L"Pawn") != player || controller->GetClassPrivate()->GetPathName() !=
        L"/Game/MadeInAbyss/Core/GameModes/BP_AbyssPlayerController.BP_AbyssPlayerController_C") return;
    auto* call = controller->GetFunctionByNameInChain(L"SetGetItemLog");
    if (!usable(call) || call->GetNumParms() != 2 || call->GetParmsSize() > 8) return;
    auto* id = scalar(call, L"ItemId", L"IntProperty", 4, call->GetParmsSize());
    auto* result = scalar(call, L"ReturnValue", L"BoolProperty", 1, call->GetParmsSize());
    if (!id || !result) return;
    alignas(16) std::array<std::byte, 8> frame{};
    *id->ContainerPtrToValuePtr<std::uint32_t>(frame.data()) = item;
    controller->ProcessEvent(call, frame.data());
}

/// Apply a pickup to the possessed pawn and retain only measured shortfalls after a write.
StockLootResult apply_stock_loot(AActor* player, LootGrant& grant, GameBridge::Log log) {
    auto* controller = object_field(player, L"Controller");
    auto* backpack = object_field(player, L"BackpackComponent");
    if (!controller || !backpack || !locally_controlled(controller)) return StockLootResult::waiting;
    const auto same_recipient = [&] {
        return object_field(controller, L"Pawn") == player && object_field(player, L"Controller") == controller &&
               object_field(player, L"BackpackComponent") == backpack;
    };
    if (!same_recipient()) return StockLootResult::waiting;
    auto* check = function(L"/Script/MadeInAbyss.MIAPlayerBase:CanAddItems", 2, 32);
    auto* add = function(L"/Script/MadeInAbyss.MIAPlayerBase:AddItems", 1, 32);
    auto* type = static_cast<UScriptStruct*>(find(L"/Script/MadeInAbyss.MIAItem"));
    auto* make = function(L"/Script/MadeInAbyss.MIADatabaseFunctionLibrary:MakeMIAItem", 4, 64, true);
    auto* library = find(L"/Script/MadeInAbyss.Default__MIADatabaseFunctionLibrary");
    if (!usable(type) || !make || !usable(library) || make->GetOuterPrivate() != library->GetClassPrivate()) {
        return StockLootResult::waiting;
    }
    const auto stride = type->GetStructureSize(); // The installed retail struct includes a fourth dword.
    if (stride < 12 || stride > 48) return StockLootResult::waiting;
    const auto list_field = [&](UFunction* call) -> FProperty* {
        if (!call || !player->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return nullptr;
        auto* array = scalar(call, L"List", L"ArrayProperty", sizeof(FScriptArray), call->GetParmsSize());
        auto* inner = array ? static_cast<FArrayProperty*>(array)->GetInner() : nullptr;
        return inner && array->GetOffset_Internal() == 0 && inner->GetElementSize() == stride &&
            inner->GetClass().GetFName().ToString() == L"StructProperty" &&
            static_cast<FStructProperty*>(inner)->GetStruct().Get() == type ? array : nullptr;
    };
    auto* list_param = list_field(check);
    auto* result = check ? scalar(check, L"ReturnValue", L"BoolProperty", 1, check->GetParmsSize()) : nullptr;
    if (!list_param || !list_field(add) || !result || grant.items.empty() || grant.items.size() > MaxLootStacks) {
        return StockLootResult::waiting;
    }
    const auto make_size = make->GetParmsSize();
    auto* id = scalar(make, L"ID", L"IntProperty", 4, make_size);
    if (!id) id = scalar(make, L"Id", L"IntProperty", 4, make_size);
    auto* count = scalar(make, L"Num", L"IntProperty", 4, make_size);
    auto* work = scalar(make, L"Work", L"IntProperty", 4, make_size);
    auto* item_result = scalar(make, L"ReturnValue", L"StructProperty", stride, make_size);
    if (!id || !count || !work || !item_result || static_cast<FStructProperty*>(item_result)->GetStruct().Get() != type) {
        return StockLootResult::waiting;
    }

    struct ItemReadback {
        std::int32_t quantity{};
        bool important{};
        std::uint32_t requested{};
        bool ambiguous{};
    };
    std::unordered_map<std::uint32_t, ItemReadback> before; // Duplicate stock rows share one quantity check.
    for (const auto& item : grant.items) {
        if (const auto earlier = before.find(item.item); earlier != before.end()) {
            if (earlier->second.important) return StockLootResult::unverified;
            earlier->second.requested += item.amount;
            continue;
        }
        // IsImportantItem(false) also covers unknown IDs. Validate the incoming row
        // before asking the native item constructor to resolve its durability.
        if (!read_stock_row(L"/Script/MadeInAbyss.MIADatabaseFunctionLibrary:GetMIAItemInfomation",
            L"/Script/MadeInAbyss.MIAItemInfomation", static_cast<std::int32_t>(item.item),
            [](AnimRow) { return true; })) return StockLootResult::unverified;
        const auto important = SharedLootNative::important_item(static_cast<std::int32_t>(item.item));
        if (!important) return StockLootResult::waiting;
        if (grant.survey && (*important || grant.items.size() != 1)) return StockLootResult::unverified;
        if (*important && item.amount != 1) return StockLootResult::unverified;
        const auto quantity = stock_item_quantity(player, item.item, *important);
        if (!quantity) return StockLootResult::waiting;
        before.emplace(item.item, ItemReadback{*quantity, *important, item.amount});
    }
    std::erase_if(grant.items, [&](const LootStack& row) {
        const auto& owned = before.at(row.item);
        return owned.important && owned.quantity != 0; // A prior local quest receipt satisfies this unique item.
    });
    if (grant.items.empty()) return StockLootResult::granted;
    if (grant.survey && !SharedLootNative::gather_survey_receipt(player, false)) return StockLootResult::waiting;
    alignas(16) std::array<std::byte, 32> frame{};
    const auto destroy = [](FScriptArray* value) { std::destroy_at(value); };
    const std::unique_ptr<FScriptArray, decltype(destroy)> list{::new (frame.data()) FScriptArray{}, destroy};
    list->Add(static_cast<int>(grant.items.size()), stride, alignof(std::int32_t));
    for (std::size_t index = 0; index < grant.items.size(); ++index) {
        const auto& item = grant.items[index];
        alignas(16) std::array<std::byte, 64> native{};
        *id->ContainerPtrToValuePtr<std::uint32_t>(native.data()) = item.item;
        *count->ContainerPtrToValuePtr<std::uint32_t>(native.data()) = item.amount;
        *work->ContainerPtrToValuePtr<std::int32_t>(native.data()) = item.work;
        library->ProcessEvent(make, native.data());
        auto* entry = static_cast<std::byte*>(list->GetData()) + index * stride;
        std::memcpy(entry, item_result->ContainerPtrToValuePtr<void>(native.data()), stride);
    }
    if (!same_recipient()) return StockLootResult::waiting;
    // CanAddItems checks the player and item list. Only the quantity change proves delivery.
    player->ProcessEvent(check, frame.data());
    if (!static_cast<FBoolProperty*>(result)->GetPropertyValueInContainer(frame.data()) ||
        !same_recipient()) return StockLootResult::waiting;
    player->ProcessEvent(add, frame.data()); // Stock AddItems also sets acquisition flags for both bags.
    if (!same_recipient()) return StockLootResult::unverified;
    bool verified = true; // An unreadable write must never be credited or blindly replayed.
    for (auto& [item, receipt] : before) {
        auto& quantity = receipt.quantity;
        if (receipt.important && quantity != 0) continue; // Already-owned entries were removed from the native batch.
        const auto current = stock_item_quantity(player, item, receipt.important);
        // A concurrent removal or an unexpectedly large gain makes the amount attributable
        // to this grant unknowable. Replaying the full stack could award it twice.
        if (!current || *current < quantity || static_cast<std::uint32_t>(*current - quantity) > receipt.requested) {
            verified = false;
            receipt.ambiguous = true;
            continue;
        }
        if (*current > quantity) {
            if (grant.survey) {
                verified &= SharedLootNative::gather_survey_receipt(player, true);
                grant.survey = false; // A backpack retry cannot count the same stock node again.
            }
            show_stock_loot_receipt(player, item);
            if (!same_recipient()) return StockLootResult::unverified;
            if (log) {
                char line[100];
                std::snprintf(line, sizeof(line), "Guest verified shared item %u quantity %d -> %d.", item, quantity, *current);
                log(line);
            }
        }
        quantity = std::max(0, *current - quantity);
    }
    for (auto& item : grant.items) {
        auto& receipt = before.at(item.item);
        // Never replay an ambiguous write. Other IDs can still have a known shortfall.
        if (receipt.ambiguous) { item.amount = 0; continue; }
        auto& granted = receipt.quantity;
        const auto amount = std::min(item.amount, static_cast<std::uint32_t>(granted));
        item.amount -= amount;
        granted -= static_cast<std::int32_t>(amount);
    }
    std::erase_if(grant.items, [](const LootStack& item) { return item.amount == 0; });
    if (!verified) {
        if (grant.items.empty()) return StockLootResult::unverified;
        if (log) log("Shared pickup partly unverified. Retrying only measured shortfalls.");
    }
    return grant.items.empty() ? StockLootResult::granted : StockLootResult::waiting;
}
