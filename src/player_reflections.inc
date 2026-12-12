/// Extends world captures that already include the local player's character.
/// Full-scene reflections pick up ordinary visible meshes through the renderer.
class PlayerReflections {
    static constexpr auto CaptureClass = L"/Script/Engine.SceneCapture";
    static constexpr auto RoomMirrorClass =
        L"/Game/MadeInAbyss/Maps/90/BP_SceneCapture2D_Mirror.BP_SceneCapture2D_Mirror_C";

    struct Capture {
        FWeakObjectPtr component;
        std::vector<FWeakObjectPtr> added;
        bool room_mirror{};
    };

    std::vector<Capture> captures_;
    ULONGLONG next_scan_{};
    ULONGLONG next_update_{};

    static bool same(const FWeakObjectPtr& left, const FWeakObjectPtr& right) {
        return left.ObjectIndex == right.ObjectIndex &&
               left.ObjectSerialNumber == right.ObjectSerialNumber;
    }

    template<class Entry>
    static FScriptArray* capture_array(UObject* capture, const wchar_t* name, std::wstring_view inner_kind) {
        auto* field = scalar(capture, name, L"ArrayProperty", sizeof(FScriptArray),
                             capture->GetClassPrivate()->GetPropertiesSize());
        auto* inner = field ? static_cast<FArrayProperty*>(field)->GetInner() : nullptr;
        if (!inner || inner->GetClass().GetFName().ToString() != inner_kind || inner->GetElementSize() != sizeof(Entry)) {
            return nullptr;
        }
        auto* list = field->ContainerPtrToValuePtr<FScriptArray>(capture);
        return list->Num() >= 0 && list->Num() <= 4096 && list->Max() >= list->Num() &&
            (!list->Num() || list->GetData()) ? list : nullptr;
    }

    static std::span<FWeakObjectPtr> meshes(FScriptArray& array) {
        return {static_cast<FWeakObjectPtr*>(array.GetData()), static_cast<std::size_t>(array.Num())};
    }

    static FScriptArray* show_only_meshes(UObject* capture) {
        return capture_array<FWeakObjectPtr>(capture, L"ShowOnlyComponents", L"WeakObjectProperty");
    }

    static bool includes_player(UObject* capture, FScriptArray& components, AActor* player) {
        constexpr std::uint8_t UseShowOnlyList = 2; // UE4.25 ESceneCapturePrimitiveRenderMode.
        auto* mode = scalar(capture, L"PrimitiveRenderMode", L"EnumProperty", sizeof(std::uint8_t),
                            capture->GetClassPrivate()->GetPropertiesSize());
        if (!mode || *mode->ContainerPtrToValuePtr<std::uint8_t>(capture) != UseShowOnlyList) return false;

        auto* actors = capture_array<UObject*>(capture, L"ShowOnlyActors", L"ObjectProperty");
        if (actors) {
            const std::span entries(static_cast<UObject**>(actors->GetData()), static_cast<std::size_t>(actors->Num()));
            if (std::ranges::find(entries, player) != entries.end()) return true;
        }
        return std::ranges::any_of(meshes(components), [player](const auto& entry) {
            auto* mesh = entry.Get();
            return usable(mesh) && mesh->GetOuterPrivate() == player;
        });
    }

    static void remove_at(FScriptArray& list, std::size_t index, std::size_t count = 1) {
        list.Remove(static_cast<int32>(index), static_cast<int32>(count),
                    sizeof(FWeakObjectPtr), alignof(FWeakObjectPtr));
    }

    /// Stock My Room overlaps append the same weak entries again. Keep each first occurrence.
    static void deduplicate_room(FScriptArray& list) {
        auto entries = meshes(list);
        std::span<FWeakObjectPtr> unique = entries.first(0);
        for (const auto entry : entries) {
            if (std::ranges::none_of(unique, [&](const auto& seen) { return same(seen, entry); })) {
                entries[unique.size()] = entry;
                unique = entries.first(unique.size() + 1);
            }
        }
        if (unique.size() != entries.size()) remove_at(list, unique.size(), entries.size() - unique.size());
    }

    static void reconcile(Capture& capture, FScriptArray& list, std::span<const FWeakObjectPtr> wanted) {
        const auto contains = [](auto&& entries, const FWeakObjectPtr& key) {
            return std::ranges::any_of(entries, [&](const auto& entry) { return same(entry, key); });
        };
        std::erase_if(capture.added, [&](const auto& key) {
            auto entries = meshes(list);
            const auto found = std::ranges::find_if(entries, [&](const auto& entry) { return same(entry, key); });
            if (found == entries.end()) return true; // A stock script may have cleared the list.
            if (contains(wanted, key)) return false;
            // Remove our exact weak identity even when the peer's component has already been destroyed.
            remove_at(list, static_cast<std::size_t>(found - entries.begin()));
            return true;
        });
        for (const auto& key : wanted) {
            if (contains(meshes(list), key)) continue;
            const auto index = list.Add(1, sizeof(FWeakObjectPtr), alignof(FWeakObjectPtr));
            std::construct_at(static_cast<FWeakObjectPtr*>(list.GetData()) + index, key);
            capture.added.push_back(key);
        }
    }

public:
    void clear() {
        for (auto& capture : captures_) {
            if (auto* component = capture.component.Get(); usable(component) && !capture.added.empty()) {
                if (auto* list = show_only_meshes(component)) reconcile(capture, *list, {});
            }
        }
        captures_.clear();
        next_scan_ = next_update_ = 0;
    }

    /// Updates only captures that already render the local character.
    void update(AActor* player, UWorld* world, const std::unordered_map<PeerId, Proxy>& proxies,
                const CompanionDisplay& companions, ULONGLONG now) {
        if (proxies.empty() && companions.empty()) {
            if (next_scan_) clear();
            return;
        }
        if (now < next_update_) return;
        next_update_ = now + 250;
        std::erase_if(captures_, [](const auto& capture) { return !usable(capture.component.Get()); });

        if (now >= next_scan_) {
            next_scan_ = now + 2000; // Covers stream-in and late spawns without walking the world each frame.
            for_each_stock_actor(player, world, CaptureClass, [&](AActor* actor) {
                auto* component = object_field(actor, L"CaptureComponent2D");
                if (!component) component = object_field(actor, L"CaptureComponentCube");
                if (!component) component = object_field(actor, L"PlanarReflectionComponent");
                if (!component || std::ranges::any_of(captures_, [&](const auto& known) {
                    return known.component.Get() == component;
                })) return;
                // Only a newly discovered capture needs classifying. Most maps never load the room mirror.
                auto* type = actor->GetClassPrivate();
                while (type && type->GetPathName() != RoomMirrorClass) type = type->GetSuperClass();
                captures_.push_back({FWeakObjectPtr(component), {}, type != nullptr});
            }, pickup_world);
        }

        std::optional<std::vector<FWeakObjectPtr>> wanted;
        for (auto& capture : captures_) {
            auto* component = capture.component.Get();
            auto* list = usable(component) ? show_only_meshes(component) : nullptr;
            if (!list) continue;
            if (!includes_player(component, *list, player)) {
                reconcile(capture, *list, {});
                continue;
            }
            if (capture.room_mirror) deduplicate_room(*list);
            if (!wanted) {
                wanted.emplace();
                const auto add_mesh = [&](const FWeakObjectPtr& owner, const wchar_t* property) {
                    auto* actor = static_cast<AActor*>(owner.Get());
                    if (usable(actor) && actor->GetWorld() == world) {
                        if (auto* mesh = object_field(actor, property)) {
                            const FWeakObjectPtr entry(mesh);
                            if (entry.Get() == mesh) wanted->push_back(entry);
                        }
                    }
                };
                for (const auto& [peer, proxy] : proxies) {
                    add_mesh(proxy.actor, L"SkeletalMeshComponent");
                    for (const auto& part : proxy.parts) add_mesh(part, L"SkeletalMeshComponent");
                    add_mesh(proxy.held_actor, proxy.held_item && proxy.held_item->skeletal ?
                             L"SkeletalMeshComponent" : L"StaticMeshComponent");
                }
                companions.visit_mesh_actors(add_mesh);
            }
            reconcile(capture, *list, *wanted);
        }
    }
};
