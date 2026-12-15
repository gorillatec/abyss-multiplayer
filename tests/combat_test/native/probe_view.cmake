# A read-only view into the exact widget owned by the network actor. Generated
# headers live in the test build tree. No accessors enter the game mod.
set(bridge "${src}/game_bridge.cpp")
set(plates "${src}/enemy_labels.inc")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${bridge}" "${plates}")
file(READ "${bridge}" source)
file(READ "${plates}" widgets)
function(add_view text needle replacement output)
    string(FIND "${text}" "${needle}" at)
    if(at LESS 0)
        message(FATAL_ERROR "Update combat test widget readback for the changed game bridge")
    endif()
    string(REPLACE "${needle}" "${replacement}" modified "${text}")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/${output}" "${modified}")
endfunction()
add_view("${widgets}" "class Plate {" [=[class Plate {
public:
    UObject* observed_widget() const { return widget_.Get(); }
private:]=] "enemy_labels.inc")
set(method "    AActor* visual_enemy(std::uint32_t id, UWorld* world) const {")
set(observer [=[    UObject* observed_gauge(AActor* actor) const {
        for (const auto& [id, visual] : replicas_)
            if (visual.actor.Get() == actor) return visual.label.observed_widget();
        return nullptr;
    }
]=])
add_view("${source}" "${method}" "${observer}${method}" "combat_bridge.inc")
include_directories("${CMAKE_CURRENT_BINARY_DIR}")
