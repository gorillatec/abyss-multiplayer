// Offline Session regression. Input is produced by combat.py. No native game calls.
#include "session.hpp"

#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>

using namespace abyss;

namespace {
constexpr PeerId Owner = 1, First = 2, Second = 3, Away = 4;
constexpr MapId Here = 111, Elsewhere = 222;
constexpr std::uint32_t Lifetime = 7; // Deliberately independent of the retail monster ID.

void check(bool ok, const char* step) {
    if (!ok) throw std::runtime_error(step);
}

LocalPlayer player(PeerId peer, std::uint32_t instance = 1) {
    LocalPlayer result{peer == Away ? Elsewhere : Here, {}};
    result.campaign = Campaign::deep;
    result.level = peer == Away ? 20 : 19;
    if (peer == Owner) return result;
    auto item = std::make_shared<HeldItemAppearance>();
    item->socket = "R_Weapon";
    item->mesh = peer == Second ? "/Game/MadeInAbyss/Items/4396Pickel/S_4396Pickel.S_4396Pickel"
                                : "/Game/MadeInAbyss/Items/4403Machete/S_4403Machete.S_4403Machete";
    result.held_item = item;
    auto action = std::make_shared<ActionAnimation>();
    action->asset = peer == Second ?
        "/Game/MadeInAbyss/Characters/Seeker/Animations/Pickel/A_Seeker_C_Pickel_Attack_1_Swing.A_Seeker_C_Pickel_Attack_1_Swing" :
        "/Game/MadeInAbyss/Characters/Seeker/Animations/Machete/A_Seeker_C_Machete_Atk1_Swing.A_Seeker_C_Machete_Atk1_Swing";
    action->instance = instance;
    action->clip_end = 1;
    result.action_animation = action;
    return result;
}

void test(std::uint16_t species, const std::string& mesh, float hp, const std::string& terminal, float position,
          const std::string& fallback, const std::vector<float>& powers) {
    std::map<PeerId, Session> net;
    auto& owner = net[Owner];
    owner.reset(SessionRole::host, Owner);
    for (auto id : {First, Second, Away}) {
        net[id].reset(SessionRole::guest, id);
        net[id].on_peer_joined(Owner);
        owner.on_peer_joined(id);
    }
    auto flush = [&] {
        bool sent;
        do {
            sent = false;
            for (auto& [from, sender] : net) {
                while (auto* packet = sender.next_packet()) {
                    net.at(packet->peer).on_message(from, packet->bytes.data(), packet->bytes.size(), packet->reliable);
                    sender.finish_packet();
                    sent = true;
                }
                check(!sender.overflowed(), "outbox");
            }
        } while (sent);
    };
    for (auto& [id, endpoint] : net) endpoint.update(player(id), 0);
    flush();
    EnemyView view{Here, {{Lifetime, mesh, {100, 0, 0, 0}, {hp, hp}}}};
    auto& enemy = view.enemies.front();
    if (fallback != "-") check(stock_corpse_animation(mesh) == fallback, "mesh-only corpse fallback");
    if (terminal != "-") {
        check(stock_enemy_animation(mesh, terminal), "authored death clip admission");
        auto assets = std::make_shared<EnemyPresentation>();
        assets->death = terminal;
        assets->death_position = position;
        enemy.presentation = assets;
    }
    if (species == 1201) enemy.moth_variant = MothVariant::stock_1201;
    if (species == 1202) enemy.moth_variant = MothVariant::strength_sucker;
    owner.update_enemies(view, 0);
    flush();
    for (auto id : {First, Second}) {
        const auto& rows = net[id].visible_enemies().enemies;
        check(rows.size() == 1 && rows.front().mesh == mesh && rows.front().health.current == hp &&
              rows.front().moth_variant == enemy.moth_variant, "roster");
        check(net[id].submit_enemy_hit({Lifetime, 1}) && !net[id].submit_enemy_hit({Lifetime, 1}), "guest melee");
    }
    check(!net[Away].submit_enemy_hit({Lifetime, 1}), "other map melee");
    flush();
    const auto hits = owner.take_enemy_hits();
    check(hits.size() == 2 && hits[0].peer == First && hits[0].damage == 25 &&
          hits[1].peer == Second && hits[1].damage == 30, "owner validation");
    for (const auto& hit : hits) {
        check(hit.hit.enemy == Lifetime && hit.appearance && owner.confirm_enemy_hit(
            {hit, static_cast<std::uint8_t>(hit.machete ? 2 : 1), 0}), "confirmation");
    }
    // Nominal table powers are test values for measured proxy HP loss. No damage formula is simulated.
    for (float amount : powers) {
        check(!owner.send_enemy_damage({First, Here, Lifetime, amount, 0, species}) &&
               owner.send_enemy_damage({First, Here, Lifetime, amount, hits[0].appearance, species}), "owner damage");
    }
    flush();
    for (auto id : {First, Second}) {
        const auto receipt = net[id].take_confirmed_enemy_hits();
        check(receipt.size() == 1 && receipt[0].hit.enemy == Lifetime &&
              receipt[0].hit.attack == 1 && receipt[0].cue == (id == First ? 2 : 1), "guest receipt");
    }
    const auto damage = net[First].take_enemy_damage();
    check(damage.size() == powers.size() && net[Second].take_enemy_damage().empty() &&
          net[Away].take_enemy_damage().empty(), "damage routing");
    for (std::size_t i = 0; i < damage.size(); ++i) {
        check(damage[i].enemy == Lifetime && damage[i].amount == powers[i] &&
              damage[i].stock_enemy_id == species && damage[i].serial == i + 1, "attributed damage");
    }

    // Supply synthetic health changes, then retire that exact roster lifetime.
    for (const auto now : {100, 200}) {
        enemy.health.current = now == 100 ? hp / 2 : 0;
        owner.update_enemies(view, now);
        flush();
        for (auto id : {First, Second}) {
            const auto& rows = net[id].visible_enemies().enemies;
            check(rows.size() == 1 && rows[0].id == Lifetime &&
                  rows[0].health.current == enemy.health.current, "health and death");
            if (enemy.presentation) {
                check(rows[0].presentation && rows[0].presentation->death == terminal &&
                      rows[0].presentation->death_position == position, "retained death pose");
            }
        }
    }
    net[First].update(player(First, 2), 210);
    check(!net[First].submit_enemy_hit({Lifetime, 2}), "dead target");
    owner.update_enemies({Here, {}}, 300);
    flush();
    for (auto id : {First, Second, Away}) check(net[id].visible_enemies().enemies.empty(), "retire");
}
} // namespace

int main() {
    check(stock_corpse_animation("/Game/Invalid").empty(), "invalid corpse mesh");
    std::string line;
    while (std::getline(std::cin, line)) {
        std::istringstream input(line);
        std::string variant, mesh, terminal, fallback;
        std::uint16_t species;
        float hp, position, value;
        if (!(input >> variant >> species >> mesh >> hp >> terminal >> position >> fallback)) return 2;
        std::vector<float> powers;
        while (input >> value) powers.push_back(value);
        if (!input.eof()) return 2;
        try {
            test(species, mesh, hp, terminal, position, fallback, powers);
            std::cout << variant << "\tpass\n";
        } catch (const std::exception& error) {
            std::cout << variant << "\tfail: " << error.what() << '\n';
            return 1;
        }
    }
}
