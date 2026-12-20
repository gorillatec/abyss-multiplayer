# A read-only view into the exact widget owned by the network actor. Generated
# headers live in the test build tree. No accessors enter the game mod.
set(bridge "${src}/game_bridge.cpp")
set(plates "${src}/enemy_labels.inc")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${bridge}" "${plates}")
file(READ "${bridge}" source)
set(member "    std::vector<EnemyDamage> incoming_enemy_damage;")
set(report "                if (!applied || !after || *after > 0.0f) {")
foreach(marker IN ITEMS member report)
    string(FIND "${source}" "${${marker}}" at)
    if(at LESS 0)
        message(FATAL_ERROR "The damage observation location has changed")
    endif()
endforeach()
string(REPLACE "${member}" "    struct DamageReadback { EnemyDamage event; float before, after; bool applied; ULONGLONG at; };
    std::vector<DamageReadback> observed_damage;
${member}" source "${source}")
string(REPLACE "${report}" "                if (observed_damage.size()<32) observed_damage.push_back({damage,*before,after.value_or(-1.f),applied,GetTickCount64()});
${report}" source "${source}")
file(READ "${plates}" widgets)
set(supporters "${src}/companion_guard.inc")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${supporters}")
file(READ "${supporters}" support_code)
function(add_view text needle replacement output)
    string(FIND "${text}" "${needle}" at)
    if(at LESS 0)
        message(FATAL_ERROR "Update combat test widget readback for the changed game bridge")
    endif()
    string(REPLACE "${needle}" "${replacement}" modified "${text}")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/${output}" "${modified}")
endfunction()
add_view("${support_code}" "class LiveSupport {" [=[class LiveSupport {
public:
    const CompanionDisplay& observed_display() const { return display_; }
    bool observed_loan(AActor* pawn,AActor* leader,UWorld* world) const {
        for (std::size_t i=0;i<links.size();++i) {
            const auto& loan=native_.borrowed_[i];
            if (links[i].pawn.Get()==pawn && loan.capture.actor.Get()==pawn)
                return CompanionGuards::loan_valid(loan,i,leader,world);
        }
        return false;
    }
private:]=] "companion_guard.inc")
add_view("${widgets}" "class Plate {" [=[class Plate {
public:
    UObject* observed_widget() const { return widget_.Get(); }
private:]=] "enemy_labels.inc")
set(method "    AActor* visual_enemy(std::uint32_t id, UWorld* world) const {")
set(observer [=[    const Replica* observed_replica(std::uint32_t id, AActor* actor) const {
        const auto row = replicas_.find(id);
        return row != replicas_.end() && row->second.actor.Get() == actor ? &row->second : nullptr;
    }
    UObject* observed_gauge(AActor* actor) const {
        for (const auto& [id, visual] : replicas_)
            if (visual.actor.Get() == actor) return visual.label.observed_widget();
        return nullptr;
    }
]=])
include("${CMAKE_CURRENT_LIST_DIR}/arena_view.cmake")
add_view("${source}" "${method}" "${observer}${method}" "combat_bridge.inc")
include_directories("${CMAKE_CURRENT_BINARY_DIR}")
