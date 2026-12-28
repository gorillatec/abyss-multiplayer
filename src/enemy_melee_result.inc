/// A guest's actual item can still be attaching. Its admitted stock class
/// supplies the authorized group's geometry, never a remote radius.
std::optional<float> template_attack_radius(const GuestEnemyHit& strike) {
    if (strike.machete ? strike.item < 4403 || strike.item > 4409 : !mining_pick(strike.item)) return {};
    const auto name = L"BP_HoldingItem_" + std::to_wstring(strike.item) + (strike.machete ? L"Machete" : L"Pickel");
    const auto path = L"/Game/MadeInAbyss/Core/Items/Holding/" + name + L"." + name + L"_C";
    auto* type = load_stock_class(path.c_str());
    const auto* component = strike.hit.weapon_group ? L"Sphere3_charge_GEN_VARIABLE" :
                            strike.machete ? L"Sphere1_GEN_VARIABLE" : L"Sphere2_0_GEN_VARIABLE";
    auto* shape = TimedItemVisual::component(type, component, L"/Script/Engine.SphereComponent");
    if (!shape || !weapon_attack_shape(shape, strike.hit.weapon_group)) return {};
    const AnimRow row{shape->GetClassPrivate(), shape};
    const auto radius = animation_field<float>(row, L"SphereRadius", L"FloatProperty");
    const auto scale = animation_field<MeleePoint>(row, L"RelativeScale3D", L"StructProperty");
    if (!radius || !scale) return {};
    const auto measured = *radius * std::ranges::min(*scale);
    if (!(measured > 0.f && measured <= 110.f)) return {};
    return measured;
}

/// Sweep only host components. A failed query or a miss cannot establish body damage.
UObject* contact_shape(AActor* host, AActor* enemy, AActor* pawn, const GuestEnemyHit& strike, UObject* item, StockHitPoint& contact,
                       const MeleeSurfaces& surfaces, FName& hit_group, const EnemyMirror& mirror, GameBridge::Log log) {
    const auto reject = [log](const char* why) -> UObject* { if (log) log(why); return nullptr; };
    using V = std::array<float, 3>;
    const auto& p = strike.attacker;
    if (!strike.hit.sample || !finite(p) || !valid_enemy_sweep(strike.hit) ||
        (strike.machete && strike.hit.has_section()) ||
        (strike.hit.weapon_group && (!strike.machete || strike.traversal)))
        return reject("Host melee lacks a finite pose or bounded weapon samples.");
    const auto& d = *strike.hit.sample;
    const float reach = std::hypot(float(d[0]), float(d[1]), float(d[2]));
    const V from{p.x, p.y, p.z}, to{p.x + d[0], p.y + d[1], p.z + d[2]};
    if (!(reach > 0.f && reach <= 275.f)) return reject("Host melee sample exceeds reach.");
    const bool edge = !strike.traversal && !forward_melee_sample(p,d);
    // The sphere center can already be underground when its leading edge
    // touches a low animal. Test visibility to the actual host impact instead.
    // A nearby host can stand inside the guest's swing. The game's enemy-only
    // sweep passes through both players. Keep the terrain check consistent.
    const std::array ignored{host, pawn, enemy, static_cast<AActor*>(item)};
    struct Sweep { V a, b; };
    std::array<Sweep,2> paths{};
    std::size_t count{};
    const auto add = [&](const auto& start, const auto& end) {
        const V a{p.x+start[0],p.y+start[1],p.z+start[2]};
        const V b{p.x+end[0],p.y+end[1],p.z+end[2]};
        const auto clear = [&](const V& at) { return stock_visibility(pawn,from,at,ignored); };
        // A pick can emerge from the floor midway through a valid swing.
        // Clip the hidden prefix instead of losing the rest of the sweep.
        paths[count++] = {visible_sweep_start(a,b,clear), b};
    };
    add(strike.hit.prior.value_or(d),d);
    if (strike.hit.has_section()) {
        const auto end = strike.hit.section_center();
        if (strike.traversal || forward_melee_sample(p,end)) add(strike.hit.section_start(),end);
    }
    auto* sphere = item ? stock_attack_sphere(item, strike.hit.weapon_group) : nullptr;
    if (item && !sphere) return reject("Host melee has no owned attack sphere.");
    const auto radius = item ? stock_attack_radius(sphere) : template_attack_radius(strike);
    if (!usable(enemy) || !usable(pawn) || !enemy->GetActorEnableCollision() || pawn->GetWorld() != enemy->GetWorld())
        return reject("Host melee lost the active target or its collision.");
    auto* mesh = object_field(enemy, L"Mesh");
    if (!radius) return reject("Host melee has no valid stock attack radius.");
    if (edge && ((!strike.hit.prior && (strike.machete || !possible_pick_edge(p,strike.hit) ||
                   melee_forward_distance(p,d[0],d[1]) <= -*radius)) ||
                 melee_forward_distance(p,d[0],d[1]) < -*radius-1.f))
        return reject("Host melee weapon sample is behind the attacker.");
    const auto visible = [&](const V& q) {
        return (!edge || melee_forward_distance(p,q[0]-p.x,q[1]-p.y)>0.f) &&
               std::hypot(q[0]-p.x,q[1]-p.y,q[2]-p.z) <= 275.f + *radius && stock_visibility(pawn, from, q, ignored);
    };
    bool touched{}, eligible{}, obstructed{};
    const auto trace = [&](const V& a, const V& b, UObject* required = nullptr) -> UObject* {
        float first = 2.f;
        UObject* selected{};
        sweep_melee(pawn, item, false, a, b, *radius, [&](AActor* target, StockHitPoint hit, float time, bool inside) {
            if (target != enemy || time >= first || (required && hit.shape != required)) return;
            touched = true;
            const auto group = surfaces.group(enemy, hit.shape);
            if (!group) return;
            eligible = true;
            if (!visible(hit.point) || (a != b && !stock_visibility(pawn, a, hit.point, ignored))) {
                obstructed = true;
                return;
            }
            auto& v = hit.normal;
            auto length = std::hypot(v[0],v[1],v[2]);
            if (inside && length < .001f) {
                // The scene query proved the contact. Only its visual normal is missing.
                v = {p.x-hit.point[0], p.y-hit.point[1], p.z-hit.point[2]};
                length = std::hypot(v[0], v[1], v[2]);
                if (length > .001f) for (auto& axis : v) axis /= length;
                else v = {0,0,1};
            } else if (!(length > .5f && length < 1.5f)) return;
            first = time;
            hit_group = *group;
            contact = hit;
            selected = hit.shape;
        });
        return selected;
    };
    const auto casts = std::span(paths).first(count);
    for (const auto& path : casts) {
        if (auto* part=trace(path.a,path.b)) return part;
    }
    // Reproject only a measured path onto a recent host pose. The current
    // shape, both lines of sight and the owner's reach must still agree.
    const auto replay = [&](float limit, UObject* required, auto project, auto restore) {
        for (const auto& path : casts) {
            const auto a = project(path.a), b = project(path.b);
            const auto moved = std::max(ContactPose::distance(path.a,a),ContactPose::distance(path.b,b));
            if (!(moved>.01f && moved<=limit) || !trace(a,b,required)) continue;
            const auto old = restore(contact.point);
            if (ContactPose::distance(old,contact.point)<=limit && visible(old) &&
                stock_visibility(pawn,old,contact.point,ignored) &&
                (path.a==path.b || stock_visibility(pawn,path.a,old,ignored))) return true;
        }
        return false;
    };
    ItemTransform transform{};
    if (!eligible && mesh && mesh->GetOuterPrivate()==enemy && item_world_transform(mesh,{},transform)) {
        const auto at = sampled_mesh_pose(transform);
        const float limit = ContactPose::angular_limit(std::hypot(to[0]-at.x,to[1]-at.y));
        for (const auto& prior : mirror.melee_origins(enemy, strike.hit.enemy, at)) {
            if (!prior) break;
            const auto project = [](const V& point, const Pose& a, const Pose& b) -> V {
                const auto yaw = (b.yaw-a.yaw) * DegreesToRadians;
                const auto x = point[0]-a.x, y = point[1]-a.y;
                return {b.x + x*std::cos(yaw) - y*std::sin(yaw), b.y + x*std::sin(yaw) + y*std::cos(yaw),
                        b.z + (point[2]-a.z)};
            };
            if (replay(limit,nullptr,[&](const V& q){return project(q,*prior,at);},
                       [&](const V& q){return project(q,at,*prior);})) {
                if (log) log("Host confirmed a moving body against its recent position.");
                return contact.shape;
            }
        }
    }
    if (!eligible && mirror.recent_part_hit(enemy,strike.hit.enemy,
        [&](UObject* component,FName group,const ContactPose& previous,const ContactPose& current,float limit) {
            return surfaces.group(enemy,component)==group &&
                   replay(limit,component,[&](const V& q){return previous.in_frame(current,q);},
                          [&](const V& q){return current.in_frame(previous,q);}) && hit_group==group;
        })) {
        if (log) log("Host verified the same moving weak point against a recent pose.");
        return contact.shape;
    }
    // A non-query shape cannot consume a legitimate later contact. A
    // blocked hit on a valid target still closes the retry path.
    contact.scene_miss = !eligible;
    return reject(obstructed ? "Host melee contact was out of reach or occluded." :
                  eligible ? "Host melee contact had no usable impact direction." :
                  touched ? "Host melee contact failed the component query checks." :
                            "Host melee sweep did not touch the reported enemy.");
}

/// The retail calculator needs a current combo before it evaluates weak collisions.
/// Only the temporary guest pawn may start one. Stock start also disables foot IK.
bool with_guest_combo(AActor* pawn, const FWeakObjectPtr& identity, bool charged, const auto& calculate) {
    auto* valid = function(L"/Script/MadeInAbyss.MIASeekerBase:IsValidCurrentCombo", 1, 8);
    auto* ready = valid ? static_cast<FBoolProperty*>(scalar(valid, L"ReturnValue", L"BoolProperty", 1, valid->GetParmsSize())) : nullptr;
    if (!ready || !pawn->IsA(static_cast<UClass*>(valid->GetOuterPrivate()))) return false;
    const auto active = [&] {
        if (identity.Get() != pawn || !usable(pawn)) return false;
        alignas(8) std::array<std::byte, 8> frame{};
        pawn->ProcessEvent(valid, frame.data());
        return ready->GetPropertyValueInContainer(frame.data());
    };
    // The native attack may already own this combo. Never end it on its behalf.
    if (active()) return calculate() && active();
    if (identity.Get() != pawn || !object_field(pawn, L"ComboInfoSet") || !object_field(pawn, L"MeleeAttackInfoSet")) return false;
    auto* start = function(L"/Script/MadeInAbyss.MIASeekerBase:OnComboStart", 1, 8);
    auto* end = function(L"/Script/MadeInAbyss.MIASeekerBase:OnComboEnd", 1, 8);
    if (!start || !end || start->GetOuterPrivate() != valid->GetOuterPrivate() || end->GetOuterPrivate() != valid->GetOuterPrivate()) return false;
    auto* attack = scalar(start, L"attackType", L"EnumProperty", 1, start->GetParmsSize());
    auto* foot = static_cast<FBoolProperty*>(scalar(end, L"bEnableFootIK", L"BoolProperty", 1, end->GetParmsSize()));
    if (!attack || !foot) return false;
    struct Finish {
        const FWeakObjectPtr& pawn;
        UFunction* end;
        alignas(8) std::array<std::byte, 8> frame{};
        ~Finish() {
            auto* live = pawn.Get();
            if (!usable(live) || object_field(live, L"Controller") ||
                enemy_flag(live, L"bPlayableCharacter") != false) return;
            // A start delegate can interrupt before OnComboStart disables foot IK.
            // End a partial combo even when its attack row was missing, but never
            // broadcast a second end if stock already cleared the combo.
            if (native_bool(live, L"/Script/MadeInAbyss.MIASeekerBase:IsComboEnd")) {
                menu_ui::set(live, L"/Script/MadeInAbyss.MIACharacterBase:EnableFootIK",
                             L"bEnable", L"BoolProperty", true);
            } else {
                live->ProcessEvent(end, frame.data());
            }
        }
    } finish{identity, end};
    foot->SetPropertyValueInContainer(finish.frame.data(), true);
    alignas(8) std::array<std::byte, 8> frame{};
    *attack->ContainerPtrToValuePtr<std::uint8_t>(frame.data()) = charged ? 1 : 0; // EMIAComboAttackType
    pawn->ProcessEvent(start, frame.data());
    return active() && calculate() && active();
}

/// Keep the weapon, weapon kind and effects together through the synchronous stock hit.
AActor* guest_melee_causer(AActor* pawn, UObject* item, const StockHitPoint& contact, UObject* library,
                           UScriptStruct* result_type, void* attack_result, const auto& current) {
    auto* type = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIADamageCauser"));
    auto* damage = static_cast<UScriptStruct*>(find(L"/Script/MadeInAbyss.MIADamageType"));
    auto* normal = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIADamageType_Normal"));
    auto* merge = function(L"/Script/MadeInAbyss.MIABattleFunctionLibrary:GetDamageTypeFromAttackResult", 3, 128, true);
    if (!usable(type) || !usable(damage) || !usable(normal) || !merge || merge->GetOuterPrivate() != library->GetClassPrivate()) return nullptr;
    auto* input = enemy_hit_result(merge, L"AttackResult", result_type);
    auto* extra = scalar(merge, L"ExtraDamageTypeClass", L"ClassProperty", sizeof(UClass*), merge->GetParmsSize());
    auto* output = enemy_hit_result(merge, L"ReturnValue", damage);
    if (!input || !extra || !output) return nullptr;
    alignas(16) std::array<std::byte, 128> frame{};
    input->CopyCompleteValue(input->ContainerPtrToValuePtr<void>(frame.data()), attack_result);
    *extra->ContainerPtrToValuePtr<UClass*>(frame.data()) = normal;
    library->ProcessEvent(merge, frame.data());

    if (!current()) return nullptr;
    const auto& p = contact.point;
    return spawn_actor(pawn->GetWorld(), type, {p[0], p[1], p[2]}, true, nullptr, [&](AActor* actor) {
        if (!current()) return false;
        const auto record = checkpoint_native::object_record(actor);
        auto* causer = scalar(actor, L"Causer", L"ObjectProperty", sizeof(UObject*), record.size);
        auto* instigator = scalar(actor, L"Instigator", L"ObjectProperty", sizeof(UObject*), record.size);
        auto hit = checkpoint_native::struct_record(record, L"AttackResult", L"/Script/MadeInAbyss.AttackResult");
        auto kind = checkpoint_native::struct_record(record, L"DamageType", L"/Script/MadeInAbyss.MIADamageType");
        if (!causer || !instigator || hit.type != result_type || kind.type != damage) return false;
        *causer->ContainerPtrToValuePtr<UObject*>(actor) = item;
        *instigator->ContainerPtrToValuePtr<UObject*>(actor) = pawn;
        input->CopyCompleteValue(hit.data, attack_result);
        output->CopyCompleteValue(kind.data, output->ContainerPtrToValuePtr<void>(frame.data()));
        return true;
    });
}

/// A sequence pawn starts with local equipment. The host has already identified
/// the guest's stock weapon from their admitted mesh and matching attack clip.
/// Change only the private pawn's hand. The real player's gear and bag stay intact.
bool EnemyGuestTargets::prepare_melee_hand(AActor* pawn, const GuestEnemyHit& strike, ULONGLONG now, ULONGLONG expires) {
    if (!usable(pawn) || !pawn->HasAnyFlags(RF_Transient) || now >= expires ||
        (strike.machete ? strike.item < 4403 || strike.item > 4409 : !mining_pick(strike.item))) return false;
    const auto it = std::ranges::find(leases_, strike.peer, &Lease::guest_);
    if (it == leases_.end()) return false;
    auto* host = static_cast<AActor*>(it->host_.Get());
    auto* manager = holding_manager(pawn);
    const auto owned = [&] {
        const auto target = it->active_target();
        return target && target->peer == strike.peer && target->pawn == pawn &&
               target->map == strike.map && target->appearance == strike.appearance &&
               it->host_.Get() == host && host != pawn && usable(host) && usable(manager) &&
               manager->GetOuterPrivate() == pawn && object_field(pawn, L"HoldingItemManagerComponent") == manager &&
               Lease::hide_owned_items(pawn, host);
    };
    if (!owned()) return false;
    const auto held = checkpoint_native::held_item_id(pawn);
    if (!held) return false;
    const auto correct_actor = [&] {
        auto* item = object_field(manager, L"CurrentHoldingItem");
        return item && object_field(item, L"Owner") == pawn &&
               checkpoint_native::hand_id(item, L"/Script/MadeInAbyss.MIAHoldingItemBase:GetItemId") == strike.item;
    };
    if (*held != strike.item || !correct_actor()) {
        if (now < it->equip_until_ || melee_hit_stops.pending(pawn->GetWorld(), pawn) ||
            !Lease::independent_storage(pawn, host, true)) return false;
        auto* mesh = object_field(manager, L"TargetSkeletalMeshComp");
        // A sequence pawn may have a private manager but no attachment mesh.
        // ChangeHoldingItem cannot create its first weapon until this is bound.
        if (!mesh) {
            mesh = object_field(pawn, L"Mesh");
            if (!mesh || mesh->GetOuterPrivate() != pawn || !menu_ui::is_a(mesh, MeshComponentClass) ||
                !menu_ui::set(manager, L"/Script/MadeInAbyss.MIAHoldingItemManagerComponent:SetTargetSkeletalMeshComponent",
                              L"MeshComp", L"ObjectProperty", mesh) || !owned() ||
                object_field(manager, L"TargetSkeletalMeshComp") != mesh) return false;
            if (it->log_) it->log_("Host bound the guest combat pawn's private weapon mesh.");
        }
        if (mesh->GetOuterPrivate() != pawn) return false;
        it->equip_until_ = expires;
        if (it->log_) {
            char line[128]{};
            std::snprintf(line, sizeof(line), "Host syncing guest melee hand from %d to %u for enemy %u.",
                          *held, static_cast<unsigned>(strike.item), strike.hit.enemy);
            it->log_(line);
        }
        const bool changed = checkpoint_native::change_hand(pawn, strike.item);
        // Attachment callbacks can retire the pawn or complete on a later tick.
        if (!owned() || !changed || !correct_actor()) return false;
    }
    it->equip_until_ = 0;
    return true;
}

// Deep Ozen's CalcDamage credits only player zero. Preserve the real proxy and
// weapon for the hit, then supply the two stock finisher fields on the exact
// lethal branch. OnShowGauge(false) runs after the death and pending-kill
// checks and before the graph calls IsPlayQTE. Never start or resolve a QTE.
struct OzenGuestStrike {
    static inline thread_local OzenGuestStrike* current{};
    const FWeakObjectPtr& victim;
    const FWeakObjectPtr& causer;
    std::uint8_t weapon;
    bool received{};

    OzenGuestStrike(AActor* enemy, const FWeakObjectPtr& target, const FWeakObjectPtr& source, std::uint8_t kind)
        : victim(target), causer(source), weapon(kind) {
        if (!current && combat_story(enemy, enemy->GetWorld()) == &DeepOzen) current = this;
    }
    ~OzenGuestStrike() { if (current == this) current = nullptr; }

    void observe(UObject* receiver, UFunction* event, void* frame) {
        if (!receiver || receiver != victim.Get() || !event || !frame || !causer.Get()) return;
        static const FName damage(L"ReceiveAnyDamage", FNAME_Add), gauge(L"OnShowGauge", FNAME_Add);
        const auto name = event->GetNamePrivate();
        if (name == damage) {
            auto* source = scalar(event, L"DamageCauser", L"ObjectProperty", sizeof(UObject*), event->GetParmsSize());
            received = source && *source->ContainerPtrToValuePtr<UObject*>(frame) == causer.Get();
            return;
        }
        if (!received || name != gauge || event->GetNumParms() != 1) return;
        auto* show = scalar(event, L"bShow", L"BoolProperty", 1, event->GetParmsSize());
        auto* boss = static_cast<AActor*>(receiver);
        if (!show || static_cast<FBoolProperty*>(show)->GetPropertyValueInContainer(frame) ||
            PeerHealthHud::dead(boss) != true || combat_story(boss, boss->GetWorld()) != &DeepOzen) return;
        const auto size = boss->GetClassPrivate()->GetPropertiesSize();
        auto* flag = static_cast<FBoolProperty*>(scalar(boss, L"bKilledByPlayer", L"BoolProperty", 1, size));
        auto* kind = scalar(boss, L"KilledWeapon", L"EnumProperty", 1, size);
        if (!kind) kind = scalar(boss, L"KilledWeapon", L"ByteProperty", 1, size);
        if (!flag || !kind || flag->GetPropertyValueInContainer(boss)) return;
        *kind->ContainerPtrToValuePtr<std::uint8_t>(boss) = weapon;
        flag->SetPropertyValueInContainer(boss, true);
        current = nullptr;
    }
};

/// The ordinary guest path uses one stock calculation and one point-damage call.
bool apply_enemy_hit(AActor* host, AActor* enemy, AActor* pawn, const GuestEnemyHit& strike, StockHitPoint& contact,
                     const EnemyMirror& mirror, const EnemyGuestTargets& guests, bool& critical, GameBridge::Log log) {
    const auto reject = [log](const char* why) { if (log) log(why); return false; };
    if (!usable(enemy) || !pawn || !ordinary_enemy_damage_target(enemy,true)) return false;
    auto* world = enemy->GetWorld();
    if (!usable(world) || !usable(pawn) || enemy == pawn || pawn->GetWorld() != world ||
        pawn->GetClassPrivate()->GetPathName() != L"/Game/MadeInAbyss/Maps/Sequence/Common/BP_Player_Seq.BP_Player_Seq_C" ||
        enemy_flag(pawn, L"bPlayableCharacter") != false || object_field(pawn, L"Controller"))
        return reject("Host melee proxy is ineligible.");
    // A verified story resident uses the same cached defense, critical and
    // weak-point calculation. Base weapon power alone bypasses all three.
    if (!enemy_has_no_qte(enemy)) return reject("Host melee target has a QTE or no sequence field.");
    if (!pawn->HasAnyFlags(RF_Transient) || !status_manager(pawn)) return reject("Host melee proxy is ineligible.");
    if (!strike.item || checkpoint_native::held_item_id(pawn) != strike.item)
        return reject("Host melee proxy does not hold the admitted item.");
    auto* item = object_field(holding_manager(pawn), L"CurrentHoldingItem");
    auto* type = static_cast<UClass*>(find(L"/Script/MadeInAbyss.MIAHoldingItem_MeleeWeaponBase"));
    if (!item || !usable(type) || !item->IsA(type) || object_field(item, L"Owner") != pawn)
        return reject("Host melee item class or owner mismatch.");
    const auto blocked = stock_melee_blocked(item, enemy);
    if (!blocked) return reject("Host melee invincibility query unavailable.");
    auto* fn=function(L"/Script/MadeInAbyss.MIABattleFunctionLibrary:CalcAttackResultFromMeleeWeapon",4,128,true);
    auto* lib=find(L"/Script/MadeInAbyss.Default__MIABattleFunctionLibrary");
    auto* output=static_cast<UScriptStruct*>(find(L"/Script/MadeInAbyss.AttackResult"));
    if (!usable(lib) || !fn || fn->GetOuterPrivate()!=lib->GetClassPrivate() || !usable(output)) return reject("Host melee calculator unavailable.");
    auto* result=enemy_hit_result(fn,L"AttackResult",output);
    if (!result) return reject("Host melee calculator result field unavailable.");
    const MeleeSurfaces surfaces;
    FName hit_group{};
    auto* shape = contact_shape(host, enemy, pawn, strike, item, contact, surfaces, hit_group, mirror, log);
    if (!shape) return false;
    if (*blocked) {
        contact.blocked = true;
        return reject("Stock melee guard blocked a verified guest weapon contact.");
    }
    alignas(16) std::array<std::byte,128> args{};
    const auto put=[&](const wchar_t* name,UObject* obj){
        auto* p=scalar(fn,name,L"ObjectProperty",sizeof(UObject*),fn->GetParmsSize());
        if (!p) return false;
        *p->ContainerPtrToValuePtr<UObject*>(args.data())=obj;
        return true;
    };
    // The native inattention check compares this exact pawn with the enemy's TargetActor.
    if (!put(L"Attacker",pawn)||!put(L"Target",enemy)||!put(L"Collision",shape)) return reject("Host melee calculator input mismatch.");
    auto* amount=scalar(output,L"Damage",L"FloatProperty",4,output->GetStructureSize());
    auto* kind=scalar(output,L"WeaponKind",L"EnumProperty",1,output->GetStructureSize());
    if (!kind) kind=scalar(output,L"WeaponKind",L"ByteProperty",1,output->GetStructureSize());
    if (!kind||!amount) return reject("Host melee weapon kind or damage field unavailable.");
    auto* weak = scalar(output,L"bWeak",L"BoolProperty",1,output->GetStructureSize());
    if (!weak) return reject("Host melee weak flag unavailable.");
    const bool body = hit_group == FName{};
    const auto owner = enemy_identity(pawn);
    const auto victim = enemy_identity(enemy);
    const auto weapon = enemy_identity(static_cast<AActor*>(item));
    const EffectIdentity part(shape);
    const auto current_shape = [&] {
        return usable(shape) && part.matches(shape) && surfaces.group(enemy, shape) == hit_group;
    };
    // Combo delegates can release a guest slot or retire the roster entry
    // while the old actors are still alive. Only use the host-traced target.
    const auto bound = [&] {
        const auto target = guests.active_target(strike.peer);
        return target && target->pawn == pawn && target->appearance == strike.appearance &&
               target->map == strike.map && mirror.live_enemy(world, strike.hit.enemy) == enemy;
    };
    const auto current = [&] {
        return owner.Get() == pawn && victim.Get() == enemy && weapon.Get() == item &&
               pawn->GetWorld() == world && enemy->GetWorld() == world && item->GetWorld() == world &&
               status_manager(pawn) && !object_field(pawn, L"Controller") && enemy_flag(pawn, L"bPlayableCharacter") == false &&
               object_field(holding_manager(pawn), L"CurrentHoldingItem") == item && object_field(item, L"Owner") == pawn &&
               current_shape();
    };
    if (!current() || !with_guest_combo(pawn, owner, strike.charged, [&] {
            if (!bound() || !current() || checkpoint_native::held_item_id(pawn) != strike.item ||
                !enemy_target_context(enemy, object_field(enemy, L"Controller"))) return false;
            lib->ProcessEvent(fn, args.data());
            return true;
        }) || !current()) return reject("Host melee lost its proxy, weapon, contact or stock combo.");
    auto* fields = result->ContainerPtrToValuePtr<void>(args.data());
    const float damage = *amount->ContainerPtrToValuePtr<float>(fields);
    const auto family = *kind->ContainerPtrToValuePtr<std::uint8_t>(fields);
    const bool weak_hit = static_cast<FBoolProperty*>(weak)->GetPropertyValueInContainer(fields);
    if (family != (strike.machete ? 6 : 1) || !(damage > 0.f && damage <= 10000.f) || (body && weak_hit))
        return reject("Host melee rejected inconsistent stock attack result.");
    if (log) log(body ? "Host melee confirmed a native body contact." :
                 weak_hit ? "Host melee confirmed a stock weak hit." : "Host melee touched a tagged component without a stock weak result.");
    auto* wrapper = guest_melee_causer(pawn, item, contact, lib, output, fields, current);
    if (!wrapper) return reject("Host melee could not prepare the stock damage causer.");
    const auto source = enemy_identity(wrapper);
    if (source.Get() != wrapper) {
        if (usable(wrapper)) wrapper->K2_DestroyActor();
        return reject("Host melee could not pin its temporary damage causer.");
    }
    struct Retire {
        const FWeakObjectPtr& source;
        ~Retire() {
            if (auto* live = source.Get(); usable(live)) static_cast<AActor*>(live)->K2_DestroyActor();
        }
    } retire{source};
    if (!bound() || !current() || !ordinary_enemy_damage_target(enemy,true) ||
        object_field(wrapper, L"Causer") != item || object_field(wrapper, L"Instigator") != pawn) return false;
    OzenGuestStrike finisher(enemy, victim, source, family);
    if (!apply_stock_point_damage(enemy, wrapper, nullptr, strike.attacker, damage, &contact)) return false;
    critical = stock_critical_hit(output, fields);
    return true;
}
