# This view is built only into the copied-profile combat probe. Keep the existing
# executable verification, thread check and one-use native spawn permission.
set(executor "${src}/guest_spawn_executor.inc")
set(view "${src}/guest_enemy_view.inc")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${executor}" "${view}")
file(READ "${executor}" stock_executor)
file(READ "${view}" stock_view)

set(passive "if (authority.capture && guest_triggers_host_spawns.load() && !restore_seed)")
string(FIND "${source}" "${passive}" passive_at)
if(passive_at LESS 0)
    message(FATAL_ERROR "Update the arena guard for the changed guest spawn pump")
endif()
string(REPLACE "${passive}" "if (!guest_spawn_native::arena_level && authority.capture && guest_triggers_host_spawns.load() && !restore_seed)" source "${source}")

# Preserve proxy movement, Party membership, collision and LiveSupport recall.
# Omit only the two multiplayer paths that can explicitly select a human.
foreach(targeting IN ITEMS "const bool scan_targets = player_zero_targets.needs_scan(now);"
                           "player_zero_targets.aim_rock_walker(receiver, event, frame, pawn_hint, world_hint, map, guest_targets, finished, moving);")
    string(FIND "${source}" "${targeting}" index)
    if(index LESS 0)
        message(FATAL_ERROR "Review the changed human targeting path in the test bridge")
    endif()
    if(targeting MATCHES "^const bool")
        set(guard "const bool scan_targets = !guest_spawn_native::arena_watch && player_zero_targets.needs_scan(now);")
    else()
        set(guard "if (!guest_spawn_native::arena_watch) ${targeting}")
    endif()
    string(REPLACE "${targeting}" "${guard}" source "${source}")
endforeach()

# Keep the conservative spectator exclusion distance separate from the actual
# service radius used to check companion proximity. Neither implies acquisition.
set(target_file "${src}/enemy_guest_target.inc")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${target_file}")
file(READ "${target_file}" targeting_source)
set(tree "bool reads_party_target(UObject* tree) {")
string(FIND "${targeting_source}" "${tree}" location)
if(location LESS 0)
    message(FATAL_ERROR "Recheck the native party target service traversal")
endif()
string(REPLACE "${tree}" "bool reads_party_target(UObject* tree,float* reach=nullptr,float* exposure=nullptr) {" targeting_source "${targeting_source}")
add_view("${targeting_source}" "            party_target = true;" [=[            if (reach || exposure) {
                const AnimRow config{service_type,service};
                const auto include=[&](std::optional<float> distance,float margin=0.f){
                    if (!distance || !std::isfinite(*distance) || *distance<=0.f || !std::isfinite(*distance+margin))
                        return false;
                    if (reach) *reach=std::max(*reach,*distance+margin);
                    if (exposure) *exposure=std::max(*exposure,*distance);
                    return true;
                };
                if (service_type==territory) {
                    const auto maximum=animation_field<float>(config,L"RadiusMax",L"FloatProperty");
                    const auto margin=animation_field<float>(config,L"RadiusOffset",L"FloatProperty");
                    if (!margin || !std::isfinite(*margin) || !include(maximum,std::max(0.f,*margin))) return false;
                } else {
                    const auto rows=animation_rows(config,L"RangeInfos",L"/Script/MadeInAbyss.MIADecoratorRangeInfo",32);
                    if (rows.count<1) return false;
                    for (int k=0;k<rows.count;++k)
                        if (!include(animation_field<float>(rows.row(k),L"Length",L"FloatProperty"))) return false;
                }
            }
            party_target = true;]=] "enemy_guest_target.inc")

set(intercept "bool intercept_spawn(AActor* spawner, bool restore) noexcept {")
set(gate [=[thread_local std::uint32_t arena_level{};
thread_local bool arena_watch{};
thread_local unsigned arena_blocked{};
thread_local AActor* arena_permit{};

// Only the stock game can start a resident encounter. Match one approved
// authored site and one class, then defer to the unchanged production gate.
struct ArenaResident { std::wstring path, type; bool used{}; };
thread_local std::array<ArenaResident,2> arena_residents{};
bool arena_resident_site(AActor* site, std::wstring_view type) {
    if (!cooked_spawn_placement(site) || !spawns_only(site,type) || enemy_flag(site,L"bEventBattle")!=false)
        return false;
    const auto path=site->GetPathName();
    const auto invoke=enemy_flag(site,L"bInvokeEvent");
    if (!invoke || !path.starts_with(MapDirectory)) return false;
    const auto relative=std::wstring_view(path).substr(MapDirectory.size());
    if (stock_spawner_placement(relative)==StockSpawnerPlacement::forest_bird)
        return *invoke && type==ForestCorpseWeeperClass;
    return stock_resident_spawner(relative,stock_blueprint_package(site->GetClassPrivate()->GetPathName(),
        L"/Game/MadeInAbyss/Core/AI/Spawner/"),stock_blueprint_package(type,L"/Game/MadeInAbyss/Enemies/"),
        *invoke)!=ResidentSpawner::none;
}

bool arena_first_resident(AActor* site) {
    if (gate_policy.load()!=((static_cast<std::uint64_t>(GetCurrentThreadId())<<2)|HostRole)) return false;
    for (auto& entry:arena_residents) {
        if (entry.used || entry.path.empty() || site->GetPathName()!=entry.path ||
            !arena_resident_site(site,entry.type) || !natural_spawn_ready(site)) continue;
        auto* occupants=stock_spawned_enemies(site);
        if (!occupants || occupants->Num()) return false;
        entry.used=true;
        return true;
    }
    return false;
}

bool intercept_spawn(AActor* spawner, bool restore) noexcept {
    // The guest may still be travelling when its first stock queues fire.
    // Match the authored package before relying on the new world's role.
    if (arena_level && spawner && !(spawner == arena_permit && spawner == running_spawner && allow_one_spawn && !restore)) {
        try {
            if (cooked_spawn_placement(spawner) && cooked_spawn_level(spawner->GetPathName()) == arena_level) {
                if (restore || running_spawner || !arena_first_resident(spawner)) {
                    ++arena_blocked;
                    return false;
                }
            } else if (auto* world=usable(spawner) ? placement_world(spawner) : nullptr; usable(world)) {
                const auto path = world->GetPathName();
                if (travel_level(std::wstring_view(path).substr(0, path.find(L'.'))) == arena_level) {
                    ++arena_blocked;
                    return false;
                }
            }
        } catch (...) { return false; }
    }]=])
add_view("${stock_executor}" "${intercept}" "${gate}" "guest_spawn_executor.inc")

# The existing handoff hold leaves a frozen subject visible for capture while
# disabling contact and AI. Expose only checked acquisition/readback here.
set(keep "    bool hold_supporter(AActor* actor, GameBridge::Log log = nullptr) {")
set(hold [=[    bool arena_hold(AActor* actor, UWorld* world, bool visible) {
        if (!usable(actor) || actor->GetWorld()!=world || (world_ && world_!=world) ||
            (!ordinary_enemy(actor,world) && !view_only_silkfang(actor,world)) || !enemy_has_no_qte(actor)) return false;
        world_=world;
        const Api api;
        const auto existing=std::ranges::find_if(saved_,[&](const Saved& s){return s.actor.Get()==actor;});
        if (existing!=saved_.end()) return existing->stand_in==visible && still_suspended(api,*existing,actor);
        const auto before=saved_.size();
        if (visible) transfers_.push_back({enemy_identity(actor),0,{},{},0,{}});
        suppress(api,actor);
        transfers_.clear();
        return saved_.size()==before+1 && saved_.back().actor.Get()==actor && saved_.back().stand_in==visible &&
               still_suspended(api,saved_.back(),actor);
    }

]=])
add_view("${stock_view}" "${keep}" "${hold}${keep}" "guest_enemy_view.inc")
