namespace enemy_labels {

struct Gauge {
    std::uint16_t id{};
    std::int16_t z{};
};

/// Advertise eligibility only. The owner's camera and local show/hide state belong to that player.
Gauge capture(AActor* actor, const Pose& mesh) {
    auto* plate = object_field(actor, L"BP_EnemyHPGaugeComponent");
    if (!plate || plate->GetOuterPrivate() != actor || enemy_flag(actor, L"bEnableGauge") != true ||
        enemy_flag(actor, L"bInitializedHPGauge") != true || enemy_flag(actor, L"bSpawnSequence") != false) return {};
    const AnimRow row{actor->GetClassPrivate(), actor};
    const auto id = animation_field<std::int32_t>(row, L"EnemyId", L"IntProperty").value_or(0);
    const auto offset = animation_field<float>(row, L"PlateOffsetZ", L"FloatProperty");
    if (id < 1000 || id > 1999 || !offset) return {};
    const auto height = actor_pose(actor).z + *offset - mesh.z;
    if (!std::isfinite(height) || std::abs(height) > 4096.f) return {};
    return {static_cast<std::uint16_t>(id), static_cast<std::int16_t>(std::lround(height))};
}

/// A live encounter such as Deep Ozen may have no retry anchor. Only use a stock owner
/// that still lists this pawn, never a phantom that merely copied its parent's spawner.
std::uint64_t tracked_site(AActor* actor) {
    auto* owner = object_field(actor, L"OwnerSpawner");
    return owner && owner->GetWorld() == actor->GetWorld() && spawner_tracks_enemy(owner, actor) ?
        guest_spawn_placement_key(static_cast<AActor*>(owner)) : 0;
}

/// A different local lottery can retire the authored spawner before the viewer arrives.
/// Only match a cooked placement key, its native species and the current map. No geometry
/// is taken from the sender. The stock spawner remains authoritative when it exists.
using Location = std::array<float, 3>;

struct RadialSite {
    std::uint64_t key;
    std::uint16_t level, id;
    Location origin;
    float radius, height;

    bool contains(const Pose& local) const {
        return local.z >= origin[2] && local.z < origin[2] + height &&
               std::hypot(local.x - origin[0], local.y - origin[1]) <= radius;
    }
};

struct BoxSite {
    std::uint64_t key;
    std::uint32_t level;
    Location center, entry, exit;

    // The nested boxes are axis-aligned. Include the viewer's upright capsule at the edges.
    bool overlaps(AActor* player, const Pose& local, bool inside) const {
        const auto& extent = inside ? exit : entry;
        const float x = std::max(0.f, std::abs(local.x - center[0]) - extent[0]);
        const float y = std::max(0.f, std::abs(local.y - center[1]) - extent[1]);
        const float z = std::max(0.f, std::abs(local.z - center[2]) - extent[2]);
        if (x == 0 && y == 0 && z == 0) return true;
        auto* body = object_field(player, L"CapsuleComponent");
        const auto radius = native_float(body, L"/Script/Engine.CapsuleComponent:GetScaledCapsuleRadius");
        const auto half = native_float(body, L"/Script/Engine.CapsuleComponent:GetScaledCapsuleHalfHeight");
        if (!radius || !half || !(*radius > 0 && *half >= *radius && *half < 500)) return false;
        const float tip = std::max(0.f, z - (*half - *radius));
        return x * x + y * y + tip * tip <= *radius * *radius;
    }
};

/// MIASpawnBase territory fields from the random/exclusive M##_Enemies placements.
constexpr RadialSite RandomSites[] = {
    {0xb71916f2e59ca671ull, 1, 1070, {1783, 276, 1168.7198f}, 1000, 400}, // Spawn_Gokouge
    {0x921481694d51d5e0ull, 2, 1070, {2195, -1075, -384.89966f}, 1000, 400}, // Spawn_Gokouge
    {0x7f03c6709eebe3dfull, 3, 1070, {-10, 0, 0.110260002f}, 1200, 200}, // Spawn_Gokouge_A
    {0x7f03c7709eebe592ull, 3, 1070, {-180, 2530, 15.5704956f}, 1100, 400}, // Spawn_Gokouge_B
    {0x5599c9e2a2df13caull, 4, 1070, {1775, 1410, 1217.2699f}, 1000, 400}, // Spawn_Gokouge
    {0x75b8d08676525f74ull, 6, 1020, {-280, -280, 329.59668f}, 1400, 500}, // Spawn_Zarigani_1
    {0x1360d9b9c130664cull, 6, 1070, {4420, 2500, 808.8085f}, 1200, 400}, // Spawn_Gokouge
    {0x971325fd6673d939ull, 7, 1070, {4010, -410, -329.88974f}, 1100, 500}, // BP_SpawnGokouge
    {0x2202c37960576b01ull, 7, 1020, {667.268066f, 1.62804413f, 3309.59668f}, 2300, 500}, // Spawn_Zarigani_A
    {0x9b284ee1047b798aull, 8, 1110, {-8208.99023f, -1041.6853f, 3976.0459f}, 1600, 400}, // Spawn_Benikuchinawa_A
    {0x9b284de1047b77d7ull, 8, 1110, {-1789.13306f, 3284.51978f, -70}, 1600, 800}, // Spawn_Benikuchinawa_B
    {0x9b284ce1047b7624ull, 8, 1110, {-841.709839f, 195, -69.9997559f}, 1600, 800}, // Spawn_Benikuchinawa_C
    {0xeefe8dec4a74a689ull, 9, 1070, {-2715, 1445, 1295.5706f}, 1000, 400}, // Spawn_Gokouge_A
    {0x0c3e65914697732dull, 10, 1100, {-1657.05273f, 1546.72681f, 45.0789185f}, 1200, 1000}, // Spawn_Nakikabane_A
    {0x0c3e629146976e14ull, 10, 1100, {-110.257256f, -2684.34912f, -98.7889404f}, 1700, 1200}, // Spawn_Nakikabane_B
    {0xf1615b604ff00b84ull, 11, 1100, {-1100.25732f, -4354.34912f, 90}, 1800, 1200}, // Spawn_Nakikabane_A
    {0xf1615e604ff0109dull, 11, 1100, {-2760.25732f, -4354.34912f, 90}, 1800, 1200}, // Spawn_Nakikabane_B
    {0xf1615d604ff00eeaull, 11, 1100, {909.742676f, -9844.34961f, 2262.71509f}, 1800, 1200}, // Spawn_Nakikabane_C
    {0xf16158604ff0066bull, 11, 1100, {-2893.70728f, -7725.80469f, 1189.95398f}, 1800, 1200}, // Spawn_Nakikabane_D
    {0xf16157604ff004b8ull, 11, 1100, {99.7426758f, -2884.34912f, 120}, 1000, 2000}, // Spawn_Nakikabane_E
    {0xd6eb0d04b1d0b2fbull, 12, 1021, {2550.69629f, -2763.28711f, 1554.13953f}, 1000, 400}, // Spawn_Zarigani_A
    {0xe6175766c66af322ull, 13, 1021, {-699.303711f, -1043.28711f, -3532.09326f}, 1000, 400}, // Spawn_Zarigani_A
    {0x7509dcd8817dde31ull, 14, 1021, {-2569.30371f, 5106.71289f, -1582.08875f}, 1000, 400}, // Spawn_Zarigani_A
    {0x3e20696377e6945bull, 15, 1021, {-3824.30371f, 6606.71289f, -3577.12793f}, 1000, 400}, // Spawn_Zarigani_0
    {0x603782757d3306beull, 17, 1021, {-2501.13062f, -185.404678f, 200.09874f}, 1000, 300}, // Spawn_Zarigani_A
    {0x603781757d33050bull, 17, 1021, {1476.82666f, -1520.38184f, 189.597656f}, 800, 300}, // Spawn_Zarigani_B
    {0x603780757d330358ull, 17, 1021, {2351.77783f, 403.554016f, 189.597656f}, 800, 300}, // Spawn_Zarigani_C
    {0xbf42bc5691dbd010ull, 18, 1090, {21.0989685f, -15.1730347f, -60}, 1200, 500}, // Spawn_Ottobus_A
    {0xbf42bf5691dbd529ull, 18, 1090, {3403.09912f, -4410.17285f, -1050.03784f}, 600, 400}, // Spawn_Ottobus_B
    {0x922b31e29a775c64ull, 19, 1021, {-2314.30371f, 1236.71289f, 2520.76367f}, 1000, 500}, // Spawn_Zarigani_A
    {0x922b34e29a77617dull, 19, 1021, {-794.308105f, -1813.29041f, 2868.44775f}, 1000, 500}, // Spawn_Zarigani_B
    {0x922b33e29a775fcaull, 19, 1021, {-794.308105f, 6151.70947f, 1995.28589f}, 1000, 600}, // Spawn_Zarigani_C
    {0x933c629fb8e90f88ull, 20, 1110, {-1023.30371f, 6691.71289f, 1762.77173f}, 2750, 800}, // Spawn_Benikuchinawa_A
    {0x933c659fb8e914a1ull, 20, 1110, {-2385.30371f, 1781.71289f, 2272.24023f}, 2420, 800}, // Spawn_Benikuchinawa_B
    {0x933c649fb8e912eeull, 20, 1110, {3398.69629f, 4384.71289f, 2063.34912f}, 2500, 800}, // Spawn_Benikuchinawa_C
    {0xaaa29eb7b12f0d3aull, 26, 1022, {-2583.6709f, 31.0789776f, 7818.63623f}, 800, 300}, // Spawn_Zarigani_A
    {0xaaa29db7b12f0b87ull, 26, 1022, {-1190, 2060, 5520}, 656.128601f, 300}, // Spawn_Zarigani_B
    {0xaaa29cb7b12f09d4ull, 26, 1022, {-1165, -2165, 4090.83423f}, 800, 300}, // Spawn_Zarigani_C
    {0x3c462ffdb5dcf48cull, 30, 1140, {1498.69629f, 8481.71289f, 5001.70996f}, 1850, 400}, // Spawn_Tamaugachi_A
    {0xaa8176bc7474e9f1ull, 30, 1140, {-3868.33789f, -1216.27734f, 5340.229f}, 1650, 400}, // Spawn_Tamaugachi_B
    {0x42f77838de593b3eull, 30, 1140, {2434.30908f, 4047.06152f, 1303.62329f}, 1040, 400}, // Spawn_Tamaugachi_C
    {0x678cf957d6e36ad3ull, 30, 1140, {40, 0, 2076.65625f}, 1800, 500}, // Spawn_Tamaugachi_D
    {0xda4a4776d6a6bd16ull, 33, 1140, {23, -9500, 2856.55688f}, 1300, 200}, // Spawn_Tamaugachi_A1
    {0xda4dcf76d6a9da05ull, 33, 1140, {-870.969971f, -5717.60596f, 2856.12866f}, 1409.81738f, 400}, // Spawn_Tamaugachi_B1
    {0xda515376d6acf028ull, 33, 1140, {4121.61816f, 4155.52783f, 1292.78577f}, 2634.51636f, 400}, // Spawn_Tamaugachi_C1
    {0x5ae23e0652eb58efull, 34, 1290, {-2970, -5330, -3046.35352f}, 1419.05237f, 500}, // Spawn_Kujaku_A
    {0xc8adf7538f228d7eull, 35, 1290, {510, -1960, -1181.96082f}, 2100, 800}, // Spawn_Kujaku_A
    {0xe5c1893b77c2cbcfull, 38, 1140, {3436.10742f, -3194.36523f, 3600}, 1670, 500}, // Spawn_Tamaugachi_A_0
    {0x4d18aadefbdd8c6dull, 39, 1320, {1358, -2169, 568.628235f}, 2000, 1200}, // Spawn_Ryugu
    {0x5e2d4d08ba8a1501ull, 40, 1320, {2883, -11804, 61.2724609f}, 2487.2019f, 1780.21802f}, // Spawn_Ryugu_A
    {0x5e2d4a08ba8a0fe8ull, 40, 1320, {6602, -4404, 507.814697f}, 2500, 2500}, // Spawn_Ryugu_B
    {0x55a7092ae639edd3ull, 41, 1300, {-1541.75146f, -1478.94568f, 5.00006104f}, 1000, 500}, // Spawn_Kani_A
    {0x55a70a2ae639ef86ull, 41, 1300, {188.248535f, 956.054321f, 5.49998474f}, 1000, 700}, // Spawn_Kani_B
    {0x55a70b2ae639f139ull, 41, 1300, {-731.751465f, 3041.0542f, -4.38171387f}, 1000, 600}, // Spawn_Kani_C
    {0x9b7fbafbdbf245f5ull, 41, 1150, {-2770, 4950, -295.700012f}, 1500, 1000}, // Spawn_Kassho_A
    {0x9b7fb7fbdbf240dcull, 41, 1150, {-5245, 645, -302}, 1500, 1000}, // Spawn_Kassho_B
    {0x9b7fb8fbdbf2428full, 41, 1150, {2810, -230, -265}, 1500, 1000}, // Spawn_Kassho_C
    {0xebac899a8c96d91cull, 42, 1310, {1003, -2486, 2003.10742f}, 1000, 500}, // Spawn_LearfySeaDragon_A
    {0xebac8c9a8c96de35ull, 42, 1310, {-4492, 239, 1988.10742f}, 1000, 500}, // Spawn_LearfySeaDragon_B
    {0xa58ae5c3792eab63ull, 43, 1310, {-4557, -2536, 2349.5498f}, 1000, 500}, // Spawn_LearfySeaDragon_A
    {0xa58ae6c3792ead16ull, 43, 1310, {-732, -2896, 2502.07983f}, 800, 500}, // Spawn_LearfySeaDragon_B
    {0xf58eda71d5927b7eull, 45, 1320, {12830, 11470, -707.401001f}, 3000, 1000}, // Spawn_Ryugu
    {0xaffec13cc7cbe130ull, 46, 1300, {-2171.75146f, -1928.94568f, -39.2682648f}, 1000, 650}, // Spawn_Kani_A
    {0xaffec43cc7cbe649ull, 46, 1300, {-260, 475, -161.999985f}, 1000, 650}, // Spawn_Kani_B
    {0xaffec33cc7cbe496ull, 46, 1300, {-870, 2420, -125}, 1000, 650}, // Spawn_Kani_C
    {0xaffec63cc7cbe9afull, 46, 1300, {2790, 220, -165.908676f}, 1000, 650}, // Spawn_Kani_D
    {0xe0cbf9e525b184ceull, 46, 1150, {-2770, 4950, -311}, 1500, 1000}, // Spawn_Kassho_A
    {0xe0cbf8e525b1831bull, 46, 1150, {6925, 245, -295}, 1500, 1000}, // Spawn_Kassho_B
    {0xe0cbf7e525b18168ull, 46, 1150, {-6585, 740, -290}, 1500, 1000}, // Spawn_Kassho_C
    {0x1a817239b463d31dull, 47, 1300, {-1805.30859f, -6521.20312f, -23.0259705f}, 900, 500}, // Spawn_Kani_A
    {0x1a816f39b463ce04ull, 47, 1300, {-6191.479f, -1274.47778f, -17.5489502f}, 1000, 500}, // Spawn_Kani_B
    {0x1a817039b463cfb7ull, 47, 1300, {1868.521f, 5004.52246f, -17.5489502f}, 1000, 500}, // Spawn_Kani_C
    {0x1a816d39b463ca9eull, 47, 1300, {4074.34937f, 3122.46021f, -17.5489502f}, 1000, 500}, // Spawn_Kani_D
    {0x1a816e39b463cc51ull, 47, 1300, {4390.50879f, -2239.20728f, -17.5489502f}, 1000, 500}, // Spawn_Kani_E
    {0x8f6ac21f425cb76full, 47, 1150, {-875.437012f, -4071.89697f, -300}, 1500, 1000}, // Spawn_Kassho_A
    {0x8f6ac31f425cb922ull, 47, 1150, {-2159.33594f, 11.7200003f, -300}, 1500, 1000}, // Spawn_Kassho_B
    {0x8f6ac41f425cbad5ull, 47, 1150, {1646.16296f, 1655.36597f, -300}, 1500, 1000}, // Spawn_Kassho_C
    {0x83ae18a844504169ull, 48, 1320, {29570, -13230, 210}, 2200, 1000}, // Spawn_Ryugu_1
};

/// BP_SpawnMadokajaku's Inside center and both BoxExtent values. Outside is attached to Inside.
constexpr BoxSite BoxSites[] = {
    {0xa9711ed85b192976ull, 21, {1629.7207f, -590.756714f, 3297.51514f}, {300, 1600, 1400}, {300, 1900, 1700}}, // Spawn_Madokajaku_A
    {0x28e190a0345eca92ull, 21, {1633.7207f, -1949.75671f, 874.231445f}, {300, 1700, 2100}, {300, 2000, 2400}}, // Spawn_Madokajaku_B_2
    {0x219278a0309cdfcaull, 21, {1622.7207f, 852.569946f, 416.63269f}, {200, 2300, 1200}, {200, 2600, 1500}}, // Spawn_Madokajaku_C_3
    {0xa97123d85b1931f5ull, 21, {1639.7207f, 789.243286f, 2597.51514f}, {300, 1600, 1400}, {300, 1900, 1700}}, // Spawn_Madokajaku_D
    {0xa7ef7cafc8e88506ull, 22, {1599.80872f, -1218.75256f, 4047.875f}, {300, 1500, 1500}, {300, 1800, 1800}}, // Spawn_Madokajaku_A_0
    {0x9987dea413e316a0ull, 22, {2519.25977f, -5588.61621f, 2772.42529f}, {800, 800, 200}, {1000, 1000, 400}}, // Spawn_Madokajaku_B
    {0x9987dfa413e31853ull, 22, {1659.80872f, -2368.75269f, 1337.875f}, {300, 1500, 1500}, {300, 1800, 1800}}, // Spawn_Madokajaku_C
    {0x904927f2af29789dull, 25, {1690, -1110, 2490}, {300, 1500, 2600}, {300, 1800, 2800}}, // Spawn_Madokajaku_A_0
    {0x8820f2f2aaaf6bceull, 25, {1690, -1000, -700}, {300, 1500, 1800}, {300, 1800, 2100}}, // Spawn_Madokajaku_B_2
    {0x20741da0567df8fbull, 28, {1500, -260, 1920}, {200, 1400, 1400}, {200, 1700, 1700}}, // Spawn_Madokajaku_A_1
    {0x533160fec883079aull, 28, {1510, -1240, 3450}, {200, 1400, 1400}, {200, 1700, 1700}}, // Spawn_Madokajaku_B
};

/// Find the viewer's own copy of a placement. Rescan only for missing or newly streamed actors.
class Territories {
    std::unordered_map<std::uint64_t, FWeakObjectPtr> sites_;
    ULONGLONG next_scan_{};
    UWorld* world_{};
    std::uint32_t level_{};
public:
    bool contains(AActor* player, const EnemyPresentation& data, const Pose& pose, ULONGLONG now, bool& inside) {
        const auto key = data.gauge_site;
        if (!key || !usable(player) || !finite(pose)) return false;
        auto* world = player->GetWorld();
        if (!world) return false;
        if (world_ != world) {
            world_ = world;
            sites_.clear();
            next_scan_ = 0;
            inside = false;
            const auto path = world->GetPathName();
            level_ = path.starts_with(MapDirectory) ? travel_level(std::wstring_view(path).substr(0, path.find(L'.'))) : 0;
        }
        const auto resolve = [&]() -> AActor* {
            const auto found = sites_.find(key);
            auto* actor = found == sites_.end() ? nullptr : found->second.Get();
            return usable(actor) && actor->GetWorld() == world ? static_cast<AActor*>(actor) : nullptr;
        };
        auto* site = resolve();
        if (!site && now >= next_scan_) {
            next_scan_ = now + 1000;
            sites_.clear();
            // Index all streamed placements once. A guest's random roll may have no resident.
            for_each_stock_actor(player, world, L"/Script/MadeInAbyss.MIASpawnBase", [&](AActor* spawner) {
                const auto path = spawner->GetPathName();
                if (path.starts_with(MapDirectory))
                    sites_.try_emplace(guest_spawn_native::placement_key(path), enemy_identity(spawner));
            }, placement_world);
            site = resolve();
        }
        if (data.gauge_id == 1120) {
            const bool latched = site && enemy_flag(site, L"bUseBoxTerritory") == true &&
                                 enemy_flag(site, L"bInsideBoxTerritory") == true;
            const auto* box = std::ranges::find(BoxSites, key, &BoxSite::key);
            if (box == std::end(BoxSites) || box->level != level_) return latched;
            inside = box->overlaps(player, pose, inside || latched);
            return inside;
        }
        if (site) return StockSpawnTerritory{}.contains(site, pose);
        const auto* radial = std::ranges::find(RandomSites, key, &RadialSite::key);
        return radial != std::end(RandomSites) && radial->level == level_ &&
               radial->id == data.gauge_id && radial->contains(pose);
    }
};

/// One stock screen-space gauge per visible enemy. The Blueprint supplies its font, name and animated HP bar.
class Plate {
    static constexpr auto Type = L"/Game/MadeInAbyss/UI/HUD/WBP_EnemyHPGauge.WBP_EnemyHPGauge_C";
    FWeakObjectPtr widget_{};
    PlayerHealth health_{};
    std::uint64_t site_{};
    std::uint16_t id_{};
    ULONGLONG next_check_{};
    ULONGLONG show_until_{}, next_territory_{};
    bool visible_{}, inside_box_{};
    std::uint8_t visibility_{255};

    /// Both events are Blueprint-defined. Validate their owning class and parameter layout before dispatch.
    static bool set_health(UObject* widget, std::uint16_t id, PlayerHealth hp, bool initialize) {
        auto* event = widget->GetFunctionByNameInChain(initialize ? L"InitializeParameters" : L"SetHealth");
        if (!usable(event) || event->GetOuterPrivate() != widget->GetClassPrivate() ||
            !event->HasAnyFunctionFlags(FUNC_BlueprintEvent) || event->HasAnyFunctionFlags(FUNC_Static) ||
            event->GetNumParms() != (initialize ? 3 : 2) || event->GetParmsSize() > 16) return false;
        const auto size = event->GetParmsSize();
        auto* value = scalar(event, L"Health", L"FloatProperty", sizeof(float), size);
        if (!value) return false;
        alignas(16) std::array<std::byte, 16> frame{};
        *value->ContainerPtrToValuePtr<float>(frame.data()) = hp.current;
        if (initialize) {
            auto* enemy = scalar(event, L"EnemyId", L"IntProperty", sizeof(std::int32_t), size);
            auto* maximum = scalar(event, L"MaxHealth", L"FloatProperty", sizeof(float), size);
            if (!enemy || !maximum) return false;
            *enemy->ContainerPtrToValuePtr<std::int32_t>(frame.data()) = id;
            *maximum->ContainerPtrToValuePtr<float>(frame.data()) = hp.maximum;
        } else {
            auto* animate = scalar(event, L"IsAnimation", L"BoolProperty", 1, size);
            if (!animate) return false;
            static_cast<FBoolProperty*>(animate)->SetPropertyValueInContainer(frame.data(), true);
        }
        widget->ProcessEvent(event, frame.data());
        return true;
    }

    /// Project with the viewer's camera and apply viewport DPI exactly once.
    static bool position(UObject* widget, UObject* controller, const std::array<float, 3>& point, ULONGLONG now) {
        auto* library = find(L"/Script/UMG.Default__WidgetLayoutLibrary");
        auto* project = function(L"/Script/UMG.WidgetLayoutLibrary:ProjectWorldLocationToWidgetPosition", 5, 32, true);
        auto* place = function(L"/Script/UMG.UserWidget:SetPositionInViewport", 2, 16);
        if (!usable(library) || !project || !place || project->GetOuterPrivate() != library->GetClassPrivate()) return false;
        const auto size = project->GetParmsSize();
        auto* player = scalar(project, L"PlayerController", L"ObjectProperty", sizeof(UObject*), size);
        auto* location = scalar(project, L"WorldLocation", L"StructProperty", sizeof(point), size);
        auto* screen = scalar(project, L"ScreenPosition", L"StructProperty", sizeof(float) * 2, size);
        auto* result = scalar(project, L"ReturnValue", L"BoolProperty", 1, size);
        auto* pos = scalar(place, L"Position", L"StructProperty", sizeof(float) * 2, place->GetParmsSize());
        if (!player || !location || !screen || !result || !pos ||
            !scalar(place, L"bRemoveDPIScale", L"BoolProperty", 1, place->GetParmsSize())) return false;
        alignas(16) std::array<std::byte, 32> frame{};
        *player->ContainerPtrToValuePtr<UObject*>(frame.data()) = controller;
        *location->ContainerPtrToValuePtr<std::array<float, 3>>(frame.data()) = point;
        library->ProcessEvent(project, frame.data());
        if (!static_cast<FBoolProperty*>(result)->GetPropertyValueInContainer(frame.data())) return false;
        auto xy = *screen->ContainerPtrToValuePtr<std::array<float, 2>>(frame.data());
        if (!std::isfinite(xy[0]) || !std::isfinite(xy[1])) return false;
        // The stock depth counter is 256 x 100 at top center. Leave room for
        // the 144-wide enemy bar, raised text and a small clear margin. Keep
        // offscreen actors offscreen and share one width read across labels.
        if (xy[1] >= 0.f && xy[1] < 160.f) {
            static thread_local ULONGLONG refresh{};
            static thread_local float middle{};
            if (now >= refresh) {
                middle = menu_ui::viewport_units(controller)[0] * .5f;
                refresh = now + 250;
            }
            const float inset = std::clamp((256.f - std::abs(xy[0]-middle)) / 44.f, 0.f, 1.f);
            xy[1] = std::lerp(xy[1],160.f,inset);
        }
        frame.fill(std::byte{});
        *pos->ContainerPtrToValuePtr<std::array<float, 2>>(frame.data()) = xy;
        widget->ProcessEvent(place, frame.data());
        return true;
    }

public:
    /// Stock show is immediate. Leaving the territory or finishing a hit starts a two-second hold.
    void reveal(ULONGLONG now) { show_until_ = now + 2000; }

    /// Detach only this replica's viewport child before retiring or changing worlds.
    void clear() {
        if (auto* widget = widget_.Get()) menu_ui::no_args(widget, L"/Script/UMG.Widget:RemoveFromParent");
        *this = {};
    }

    /// Update only the screen position every frame. Keep visibility tests and failed loads bounded.
    void update(UObject* controller, AActor* replica, const EnemyPresentation* data, PlayerHealth hp, ULONGLONG now,
                Territories& sites, AActor* player, const Pose& local) {
        if (!data || !data->gauge_id || hp.current <= 0 || !usable(controller) || !usable(replica)) {
            if (id_ || show_until_) clear();
            return;
        }
        // A lottery reroll can keep its network ID while moving to a different encounter.
        if (id_ && (id_ != data->gauge_id || site_ != data->gauge_site)) clear();
        if (now >= next_territory_) {
            next_territory_ = now + 100;
            const auto* battle=story_fight(data->gauge_id);
            // Visitors can see the host's boss before their own quest
            // creates an arena volume. Do not create a second spawner.
            if ((battle && loot_distance_squared(actor_pose(replica),local)<=battle->radius*battle->radius) ||
                sites.contains(player, *data, local, now, inside_box_)) reveal(now);
        }
        if (now >= show_until_) {
            if (id_) clear();
            return;
        }
        auto* widget = widget_.Get();
        if (!widget) {
            if (now < next_check_ || !menu_ui::is_a(controller, L"/Script/Engine.PlayerController")) return;
            widget = menu_ui::create_shell(controller, Type);
            if (!widget || !set_health(widget, data->gauge_id, hp, true) ||
                !menu_ui::set(widget, L"/Script/MadeInAbyss.MIAHUDWidget:ShowPlate", L"bDisplay", L"BoolProperty", true) ||
                !menu_ui::set(widget, L"/Script/UMG.UserWidget:AddToViewport", L"ZOrder", L"IntProperty", std::int32_t{0})) {
                next_check_ = now + 1000;
                return;
            }
            widget_ = widget;
            if (widget_.Get() != widget) {
                menu_ui::no_args(widget, L"/Script/UMG.Widget:RemoveFromParent");
                next_check_ = now + 1000;
                return;
            }
            health_ = hp;
            id_ = data->gauge_id;
            site_ = data->gauge_site;
            visibility_ = 255;
        } else if (!(health_ == hp)) {
            if (!set_health(widget, id_, hp, health_.maximum != hp.maximum)) return clear();
            health_ = hp;
        }
        const auto pose = actor_pose(replica);
        const std::array<float, 3> point{pose.x, pose.y, pose.z + data->gauge_z};
        if (now >= next_check_) {
            next_check_ = now + 100;
            std::array<float, 3> camera{};
            auto* manager = object_field(controller, L"PlayerCameraManager");
            visible_ = manager && menu_ui::is_a(controller, L"/Script/Engine.PlayerController") &&
                components(manager, L"/Script/Engine.PlayerCameraManager:GetCameraLocation", camera) &&
                stock_visibility(static_cast<AActor*>(controller), camera, point, std::array{replica}, {}, true);
        }
        const std::uint8_t desired = visible_ && position(widget, controller, point, now) ? 3 : 2;
        if (visibility_ != desired && menu_ui::set(widget, L"/Script/UMG.Widget:SetVisibility",
            L"InVisibility", L"EnumProperty", desired)) visibility_ = desired; // HitTestInvisible / Hidden
    }
};

} // namespace enemy_labels
