// Retail melee impact cues referenced by the enemy damage sound fields. Zero means no verified cue.
constexpr std::array<std::string_view, 8> StockContactCues{
    "/Game/MadeInAbyss/Sounds/CueDamage/A_DamageMeatPickel_Cue.A_DamageMeatPickel_Cue",
    "/Game/MadeInAbyss/Sounds/CueDamage/A_DamageMeatMachete_Cue.A_DamageMeatMachete_Cue",
    "/Game/MadeInAbyss/Sounds/CueDamage/A_DamageCarapacePickel_Cue.A_DamageCarapacePickel_Cue",
    "/Game/MadeInAbyss/Sounds/CueDamage/A_DamageCarapaceMachete_Cue.A_DamageCarapaceMachete_Cue",
    "/Game/MadeInAbyss/Sounds/CueDamage/A_DamageSoftbodyPickel_Cue.A_DamageSoftbodyPickel_Cue",
    "/Game/MadeInAbyss/Sounds/CueDamage/A_DamageSoftbodyMachete_Cue.A_DamageSoftbodyMachete_Cue",
    "/Game/MadeInAbyss/Sounds/CueDamage/A_DamageMetalPickel_Cue.A_DamageMetalPickel_Cue",
    "/Game/MadeInAbyss/Sounds/CueDamage/A_DamageMetalMachete_Cue.A_DamageMetalMachete_Cue",
};
static_assert(StockContactCues.size() == MaxEnemyContactCue);

// Selects the live native enemy's stock impact material for the authenticated weapon family.
std::uint8_t stock_contact_cue(AActor* enemy, bool machete) {
    auto* sound = object_field(enemy, machete ? L"DamageFromMachete" : L"DamageFromPickel");
    auto* type = static_cast<UClass*>(find(L"/Script/Engine.SoundCue"));
    if (!sound || !usable(type) || !sound->IsA(type)) return 0;
    const auto path = item_name(sound->GetPathName()); // Compare the full object path, including the package leaf.
    const auto cue = std::find(StockContactCues.begin(), StockContactCues.end(), path);
    return cue == StockContactCues.end() ? 0 : static_cast<std::uint8_t>(cue - StockContactCues.begin() + 1);
}

// Plays an authenticated confirmed contact locally without calling its weapon or damage Blueprint.
bool play_stock_contact(AActor* actor, std::uint8_t cue) {
    if (!usable(actor) || !cue || cue > StockContactCues.size()) return false;
    ActionSound sound; // Uses the existing spatial stock SoundCue playback, at normal gain and pitch.
    sound.asset = StockContactCues[cue - 1];
    return play_action_sound(actor, sound);
}
