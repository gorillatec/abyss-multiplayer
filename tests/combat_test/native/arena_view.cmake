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

set(intercept "bool intercept_spawn(AActor* spawner, bool restore) noexcept {")
set(gate [=[thread_local std::uint32_t arena_level{};
thread_local unsigned arena_blocked{};
thread_local AActor* arena_permit{};

bool intercept_spawn(AActor* spawner, bool restore) noexcept {
    // The guest may still be travelling when its first stock queues fire.
    // Match the authored package before relying on the new world's role.
    if (arena_level && spawner && !(spawner == arena_permit && spawner == running_spawner && allow_one_spawn && !restore)) {
        try {
            if (cooked_spawn_placement(spawner) && cooked_spawn_level(spawner->GetPathName()) == arena_level) {
                ++arena_blocked;
                return false;
            }
            auto* world = usable(spawner) ? placement_world(spawner) : nullptr;
            if (usable(world)) {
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
            !ordinary_enemy(actor,world) || !enemy_has_no_qte(actor)) return false;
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
