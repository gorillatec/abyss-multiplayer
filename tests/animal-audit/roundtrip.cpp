#include "session.hpp"
#include "enemy_materials.hpp"

#include <array>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>

namespace {

using namespace abyss;

/// Local deterministic map IDs and authenticated endpoints for one isolated audit case.
constexpr MapId LocalMap = 101;
constexpr MapId OtherMap = 102;
constexpr PeerId Host = 1;
constexpr PeerId Viewer = 2;
constexpr PeerId OtherViewer = 3;

/// Brings a transport-independent host and two guests through the normal session admission path.
struct Loopback {
    Session host;
    Session guest;
    Session other;

    Loopback() {
        host.reset(SessionRole::host, Host);
        guest.reset(SessionRole::guest, Viewer);
        other.reset(SessionRole::guest, OtherViewer);
        guest.on_peer_joined(Host);
        other.on_peer_joined(Host);
        host.on_peer_joined(Viewer);
        host.on_peer_joined(OtherViewer);
        host.update(LocalPlayer{LocalMap, {}, 1, Campaign::deep}, 0);
        guest.update(LocalPlayer{LocalMap, {}, 1, Campaign::deep}, 0);
        other.update(LocalPlayer{OtherMap, {}, 2, Campaign::deep}, 0);
        flush();
    }

    /// Routes fully encoded production packets through the real receive path in queue order.
    void flush() {
        do {
            move(Host, host);
            move(Viewer, guest);
            move(OtherViewer, other);
        } while (host.next_packet() || guest.next_packet() || other.next_packet());
    }

    void move(PeerId from, Session& sender) {
        while (const auto* packet = sender.next_packet()) {
            auto& destination = packet->peer == Host ? host : packet->peer == Viewer ? guest : other;
            destination.on_message(from, packet->bytes.data(), packet->bytes.size(), packet->reliable);
            sender.finish_packet();
        }
    }
};

/// Tests a fish through its actual replicated stock fillet roster.
std::string_view fish_case(Loopback& network, const std::string& mesh) {
    LootVisual fish{1, LootKind::fish, 0, mesh, {10, 20, 30, 90}, LootBodyTransform{}};
    fish.reach = {{}, 75, 75};
    network.host.update_loot({LocalMap, {fish}});
    network.flush();
    if (network.other.visible_loot().map) return "wrong_map_received";
    const auto& view = network.guest.visible_loot();
    return view.items.size() == 1 && view.items.front() == fish ? "passed" : "mesh_rejected";
}

/// Tests one real mesh or asset reference using the production enemy roster and detail channels.
std::string_view enemy_case(Loopback& network, std::string_view kind, const std::string& mesh,
                            const std::string& asset, std::string_view variant) {
    EnemyVisual expected{1, mesh, {10, 20, 30, 90}, {50, 100}};
    if (variant == "1201") expected.moth_variant = MothVariant::stock_1201;
    if (variant == "strength_sucker") expected.moth_variant = MothVariant::strength_sucker;
    if (kind == "animation" || kind == "authored_animation") {
        auto animation = std::make_shared<ActionAnimation>();
        animation->asset = asset;
        animation->instance = 1;
        animation->clip_end = 1.0f;
        animation->position = 0.5f;
        animation->play_rate = 1.0f;
        expected.animation = std::move(animation);
    } else if (kind != "enemy_mesh") {
        auto presentation = std::make_shared<EnemyPresentation>();
        if (kind == "bank") presentation->sound_bank = asset;
        else if (kind == "impact") presentation->impacts[0] = asset;
        else if (kind == "blood") presentation->blood = asset;
        else if (kind == "death") {
            presentation->death = asset;
            presentation->death_position = 1.0f;
        } else return "unknown_case";
        expected.presentation = std::move(presentation);
    }
    if (variant.substr(0, 5) == "skin-") {
        auto presentation = expected.presentation ? std::make_shared<EnemyPresentation>(*expected.presentation) :
                                                    std::make_shared<EnemyPresentation>();
        const auto id = std::stoul(std::string(variant.substr(5)));
        if (id > 65535 || !enemy_materials::lookup(mesh, static_cast<std::uint16_t>(id))) return "unknown_case";
        presentation->material_id = static_cast<std::uint16_t>(id);
        expected.presentation = std::move(presentation);
    }
    network.host.update_enemies({LocalMap, {expected}}, 100);
    network.flush();
    if (network.other.visible_enemies().map) return "wrong_map_received";
    const auto& view = network.guest.visible_enemies();
    if (view.enemies.size() != 1 || view.enemies.front().mesh != mesh) return "mesh_rejected";
    const auto& actual = view.enemies.front();
    if (actual.id != expected.id || !(actual.health == expected.health) || actual.pose.x != expected.pose.x ||
        actual.pose.y != expected.pose.y || actual.pose.z != expected.pose.z || actual.pose.yaw != expected.pose.yaw ||
        actual.moth_variant != expected.moth_variant) return "roster_mismatch";
    if (expected.animation && (!actual.animation || actual.animation->asset != asset ||
        actual.animation->instance != expected.animation->instance)) return "animation_rejected";
    if (expected.presentation && (!actual.presentation || !(*actual.presentation == *expected.presentation))) {
        return "presentation_rejected";
    }
    return "passed";
}

/// Reads five tab-separated fields, preserving empty payload or variant fields.
bool fields_from(std::string line, std::array<std::string, 5>& fields) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    std::size_t start{};
    for (std::size_t index = 0; index + 1 < fields.size(); ++index) {
        const auto end = line.find('\t', start);
        if (end == std::string::npos) return false;
        fields[index] = line.substr(start, end - start);
        start = end + 1;
    }
    fields.back() = line.substr(start);
    return !fields.front().empty() && !fields[1].empty() && !fields[2].empty() &&
        fields.back().find('\t') == std::string::npos;
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::cerr << "Usage: animal_replication_audit CASES.tsv RESULTS.tsv\n";
        return 2;
    }
    std::ifstream input(argv[1]);
    std::ofstream output(argv[2]);
    if (!input || !output) return 2;
    std::string line;
    if (!std::getline(input, line)) return 2;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line != "animal\tcase\tmesh\tasset\tvariant") return 2;
    output << "animal\tcase\tmesh\tasset\tvariant\tresult\n";
    std::size_t cases{};
    std::size_t passed{};
    bool integrity_error{};
    while (std::getline(input, line)) {
        if (line.empty()) continue;
        std::array<std::string, 5> fields;
        if (!fields_from(line, fields)) return 2;
        Loopback network;
        const auto& [animal, kind, mesh, asset, variant] = fields;
        const auto result = kind == "fish_mesh" ? fish_case(network, mesh) : enemy_case(network, kind, mesh, asset, variant);
        output << animal << '\t' << kind << '\t' << mesh << '\t' << asset << '\t' << variant << '\t' << result << '\n';
        ++cases;
        if (result == "passed") ++passed;
        if (result == "wrong_map_received" || result == "roster_mismatch" || result == "unknown_case") integrity_error = true;
    }
    std::cout << "Production packet round trips: " << passed << '/' << cases << " passed\n";
    return cases && passed == cases && output && !integrity_error ? 0 : 1;
}
