/// Inert, locally simulated cosmetics. Only the host's seasonal bit crosses the network.
class FestiveHats {
    using V = festive::Vec;
    struct Hat {
        EffectIdentity wearer;
        FWeakObjectPtr actor, cloth;
        festive::Drape drape;
        festive::Fold drawn{};
        ULONGLONG next{}, renew_at{};
        ULONGLONG next_alpha{};
        bool cel_hidden{};
        bool seen{}, hidden{}, npc{};
        float scale{1.f};
    };
    std::vector<Hat> hats_;
    bool warned_{};

    // Player and companion replicas come directly from the party roster. Only native
    // town characters and supporters need discovery. Enemy actors can share their rigs.
    std::vector<FWeakObjectPtr> characters_;
    ULONGLONG scan_at_{};

    static bool rendered(AActor* actor) {
        static auto* fn=function(L"/Script/Engine.Actor:WasRecentlyRendered",2,8);
        if (!fn) return true;
        static auto* seconds=scalar(fn,L"Tolerance",L"FloatProperty",4,fn->GetParmsSize());
        static auto* result=scalar(fn,L"ReturnValue",L"BoolProperty",1,fn->GetParmsSize());
        if (!seconds || !result) return true;
        alignas(8) std::array<std::byte,8> args{};
        *seconds->ContainerPtrToValuePtr<float>(args.data())=.8f;
        actor->ProcessEvent(fn,args.data());
        return static_cast<FBoolProperty*>(result)->GetPropertyValueInContainer(args.data());
    }

    void discover(AActor* player,ULONGLONG now) {
        if (now<scan_at_) return;
        scan_at_=now+500;
        characters_.clear();
        static const FName head(L"base-Head",FNAME_Add);
        const auto collect = [&](AActor* actor) {
            if (actor == player || enemy_flag(actor,L"bHidden").value_or(false) || !rendered(actor)) return;
            auto* mesh = object_field(actor,L"Mesh");
            auto* asset = object_field(mesh,L"SkeletalMesh");
            if (!asset || !visible_part(mesh) || !has_item_socket(mesh,head) ||
                !asset->GetPathName().starts_with(L"/Game/MadeInAbyss/Characters/")) return;
            const auto id = enemy_identity(actor);
            if (id.Get() == actor) characters_.push_back(id);
        };
        for (auto* type : {L"/Script/MadeInAbyss.MIAAISupporterBase", L"/Script/MadeInAbyss.MIANPCBase",
                           L"/Script/MadeInAbyss.MIASupporterBase"})
            for_each_stock_actor(player, player->GetWorld(), type, collect);
    }

    // UE 4.25 has no reflected AddComponentByClass. The native slice helper
    // registers the output on the same owner, even for an empty source.
    static UObject* make_cloth(AActor* owner) {
        auto* type = menu_ui::class_at(L"/Script/ProceduralMeshComponent.ProceduralMeshComponent");
        auto* lib = find(L"/Script/ProceduralMeshComponent.Default__KismetProceduralMeshLibrary");
        auto* call = function(L"/Script/ProceduralMeshComponent.KismetProceduralMeshLibrary:SliceProceduralMesh",7,64,true);
        if (!type || !usable(lib) || !call || call->GetOuterPrivate()!=lib->GetClassPrivate()) return nullptr;
        const auto n = call->GetParmsSize();
        auto* in = scalar(call,L"InProcMesh",L"ObjectProperty",sizeof(UObject*),n);
        auto* out = scalar(call,L"OutOtherHalfProcMesh",L"ObjectProperty",sizeof(UObject*),n);
        auto* normal = scalar(call,L"PlaneNormal",L"StructProperty",sizeof(V),n);
        auto* make = scalar(call,L"bCreateOtherHalf",L"BoolProperty",1,n);
        if (!in || !out || !normal || !make) return nullptr;
        FStaticConstructObjectParameters params(type,owner);
        params.SetFlags = RF_Transient;
        auto* source = UObjectGlobals::StaticConstructObject(params);
        if (!usable(source) || source->GetOuterPrivate()!=owner) return nullptr;
        alignas(16) std::array<std::byte,64> args{};
        *in->ContainerPtrToValuePtr<UObject*>(args.data()) = source;
        *normal->ContainerPtrToValuePtr<V>(args.data()) = {1,0,0};
        static_cast<FBoolProperty*>(make)->SetPropertyValueInContainer(args.data(),true);
        lib->ProcessEvent(call,args.data());
        auto* cloth = *out->ContainerPtrToValuePtr<UObject*>(args.data());
        return usable(cloth) && cloth->GetOuterPrivate()==owner && cloth->IsA(type) ? cloth : nullptr;
    }

    // No collision, physics bodies, textures or gameplay components.
    static bool section(UObject* cloth, int index, festive::Fold fold, bool create, bool npc) {
        constexpr int sides = festive::Sides;
        const int count = sides*(index==0 ? 15 : 11);
        auto* call = create
            ? function(L"/Script/ProceduralMeshComponent.ProceduralMeshComponent:CreateMeshSection",8,112)
            : function(L"/Script/ProceduralMeshComponent.ProceduralMeshComponent:UpdateMeshSection",6,112);
        if (!call || !cloth->IsA(static_cast<UClass*>(call->GetOuterPrivate()))) return false;
        alignas(16) std::array<std::byte,112> args{};
        auto* id = scalar(call,L"SectionIndex",L"IntProperty",4,call->GetParmsSize());
        if (!id) return false;
        *id->ContainerPtrToValuePtr<int>(args.data()) = index;
        struct Inputs {
            FScriptArray* values[3]{};
            int used{};
            ~Inputs() { while (used) std::destroy_at(values[--used]); }
        } inputs;
        auto array = [&](const wchar_t* name, int size, int length) -> void* {
            auto* field = scalar(call,name,L"ArrayProperty",sizeof(FScriptArray),call->GetParmsSize());
            auto* element = field ? static_cast<FArrayProperty*>(field)->GetInner() : nullptr;
            if (!element || element->GetElementSize()!=size) return nullptr;
            auto* data = ::new (field->ContainerPtrToValuePtr<void*>(args.data())) FScriptArray{};
            inputs.values[inputs.used++] = data;
            data->Add(length,size,alignof(float));
            return data->GetData();
        };
        auto* positions = static_cast<V*>(array(L"Vertices",sizeof(V),count));
        auto* normals = static_cast<V*>(array(L"Normals",sizeof(V),count));
        if (!positions || !normals) return false;
        festive::surface(index,fold,[&](V point,V normal) {
            *positions++ = festive::fit(point,npc);
            *normals++ = normal;
        });
        if (create) {
            auto* triangles = static_cast<int*>(array(L"Triangles",4,6*(count-sides)));
            if (!triangles) return false;
            for (int i=0; i<count-sides; ++i) {
                const int j = (i+1)%sides ? i+1 : i+1-sides;
                for (int k : {i,i+sides,j,j,i+sides,j+sides}) *triangles++ = k;
            }
        }
        cloth->ProcessEvent(call,args.data());
        return true;
    }

    static bool tint(UObject* cloth, int index, UObject* material) {
        auto* set = function(L"/Script/Engine.PrimitiveComponent:SetMaterial",2,16);
        auto* slot = set ? scalar(set,L"ElementIndex",L"IntProperty",4,set->GetParmsSize()) : nullptr;
        auto* value = set ? scalar(set,L"Material",L"ObjectProperty",sizeof(UObject*),set->GetParmsSize()) : nullptr;
        if (!slot || !value) return false;
        alignas(16) std::array<std::byte,16> frame{};
        *slot->ContainerPtrToValuePtr<int>(frame.data()) = index;
        *value->ContainerPtrToValuePtr<UObject*>(frame.data()) = material;
        cloth->ProcessEvent(set,frame.data());
        auto* instance = ReplicaMaterial::instance(cloth,index);
        static const auto color = ReplicaMaterial::parameter(L"/Script/Engine.MaterialInstanceDynamic:SetVectorParameterValue",
                                                             L"StructProperty",16);
        if (!instance || !color.call) return false;
        using Color = std::array<float,4>;
        ReplicaMaterial::set(instance,color,FName(L"Color",FNAME_Add),
            index==0 ? Color{.72f,.012f,.029f,1} : Color{1,.94f,.82f,1});
        return true;
    }

    static void retire(Hat& hat) {
        if (auto* actor = static_cast<AActor*>(hat.actor.Get()); usable(actor)) actor->K2_DestroyActor();
        hat = {};
    }

    static bool mount(Hat& hat,UObject* wearer,FName head,V position) {
        auto* material = load_typed_asset("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial",
                                         L"/Script/Engine.Material",L"Material");
        auto* type = menu_ui::class_at(L"/Script/Engine.StaticMeshActor");
        if (!material || !type || !has_item_socket(wearer,head)) return false;
        auto* actor = spawn_actor(wearer->GetWorld(),type,{position.x,position.y,position.z},true);
        if (!actor) return false;
        actor->SetActorTickEnabled(false);
        hat.actor = enemy_identity(actor);
        auto* body = object_field(actor,L"StaticMeshComponent");
        if (hat.actor.Get()!=actor || !body || !make_movable(body) || !attach_part(body,wearer,head) || !renew(actor)) {
            hat.actor = FWeakObjectPtr{};
            actor->K2_DestroyActor();
            return false;
        }
        // Match the animated crown height, including character-specific scaling.
        static const FName crown(L"base-HeadNub",FNAME_Add);
        ItemTransform top{};
        if (has_item_socket(wearer,crown) && item_world_transform(wearer,crown,top)) {
            const auto& p=top.Translation;
            const auto size=std::hypot(p.X-position.x,p.Y-position.y,p.Z-position.z);
            if (std::isfinite(size) && size>0.5f) hat.scale=std::clamp(size/24.064f,.08f,24.f);
        }
        if (!set_visual_scale(body,hat.scale)) return false;
        auto* cloth = make_cloth(actor);
        if (!cloth || !attach_part(cloth,body,FName{})) return false;
        hat.cloth = enemy_identity(actor,cloth);
        if (hat.cloth.Get()!=cloth) return false;
        for (int i=0; i<3; ++i)
            if (!section(cloth,i,hat.drawn,true,hat.npc) || !tint(cloth,i,material)) return false;
        return true;
    }

    // Native UCel visibility is a material parameter. bVisible remains true even
    // when the camera has fully faded the body. Missing parameters mean unknown.
    static bool faded(UObject* body) {
        auto* material = ReplicaMaterial::material_at(body, 0);
        if (!material) return false;
        const auto params = animation_rows({material->GetClassPrivate(),material}, L"ScalarParameterValues",
                                            L"/Script/Engine.ScalarParameterValue", 128);
        static const FName alpha(L"EffectAlpha", FNAME_Add);
        for (int i = 0; i < params.count; ++i) {
            const auto row = params.row(i);
            const auto info = menu_ui::struct_storage(row.type, row.data, row.type->GetStructureSize(),
                L"ParameterInfo", L"/Script/Engine.MaterialParameterInfo");
            if (info.type && animation_field<FName>({info.type,info.data},L"Name",L"NameProperty") == alpha)
                return animation_field<float>(row,L"ParameterValue",L"FloatProperty").value_or(1.f) < .5f;
        }
        return false;
    }

    void update_one(Hat& hat, UObject* wearer, ULONGLONG now, bool hidden, unsigned slot) {
        static const FName head(L"base-Head",FNAME_Add);
        ItemTransform pose{};
        if (!item_world_transform(wearer,head,pose)) return;
        const V position{pose.Translation.X,pose.Translation.Y,pose.Translation.Z};
        if (!std::isfinite(position.dot(position))) return;
        const auto& q=pose.Rotation;
        const V axis{q.X,q.Y,q.Z};
        if (!(std::abs(axis.dot(axis)+q.W*q.W-1.f)<.01f)) return;
        const auto rotate = [&](V v,float w) { return v+axis.cross(axis.cross(v)+v*w)*2.f; };
        const bool fresh=!hat.actor.Get();
        const auto fold=hat.drape.step(position,rotate({1,0,0},q.W),rotate({0,1,0},q.W),
                                       rotate({0,0,1},q.W),slot,now);
        if (fresh) hat.drawn=fold;
        if (!hat.actor.Get() && !mount(hat,wearer,head,position)) return;
        auto* actor = static_cast<AActor*>(hat.actor.Get());
        auto* cloth = hat.cloth.Get();
        if (!usable(actor) || !usable(cloth) || cloth->GetOuterPrivate()!=actor) return;
        if (now>=hat.renew_at) {
            if (!renew(actor)) return;
            hat.renew_at = now+3000;
        }
        if (hidden!=hat.hidden) actor->SetActorHiddenInGame(hat.hidden=hidden);
        hat.seen = true;
        if (hidden || now<hat.next) return;
        hat.next=now+33; // Socket attachment and visibility still update every frame.
        if (fresh || fold.change(hat.drawn)<.001f) return;
        if (section(cloth,0,fold,false,hat.npc) && section(cloth,2,fold,false,hat.npc)) hat.drawn=fold;
    }

public:
    void clear() {
        for (auto& hat:hats_) retire(hat);
        hats_.clear();
        characters_.clear();
        scan_at_=0;
    }

    void update(AActor* player,PeerId local,const std::unordered_map<PeerId,Proxy>& peers,
                std::initializer_list<const CompanionDisplay*> parties,ULONGLONG now,GameBridge::Log log) {
        for (auto& hat:hats_) hat.seen=false;
        discover(player,now);
        bool made=false;
        const auto show = [&](PeerId id,AActor* body,const wchar_t* field,bool hidden,unsigned slot) {
            if (!usable(body) || body->GetWorld()!=player->GetWorld()) return;
            auto* mesh=object_field(body,field);
            if (!mesh || mesh->GetOuterPrivate()!=body) return;
            // Deep players can drive a visible modular outfit from a hidden master mesh.
            hidden = hidden || enemy_flag(body,L"bHidden").value_or(false) ||
                     (body!=player && !visible_part(mesh));
            auto it=std::ranges::find_if(hats_,[&](const Hat& h){return h.wearer.matches(mesh);});
            if (it!=hats_.end() && it->seen) return;
            if (it==hats_.end()) {
                if (hidden || made) return;
                made=true; // At most one new mesh per frame on a crowded join.
                it=hats_.emplace(hats_.end());
                it->wearer=EffectIdentity(mesh);
            }
            if (!it->actor.Get() && now<it->next) { it->seen=true; return; }
            if (id) {
                slot=local<id;
                for (const auto& entry:peers) slot+=entry.first<id;
            }
            it->npc = !id && body != player;
            // The corrected face supplies the attachment socket and the drape's animated basis.
            auto peer = id && id != local ? peers.find(id) : peers.end();
            auto* anchor = peer != peers.end() ? peer->second.head_mesh.Get() : nullptr;
            if (body == player || !id) {
                if (now >= it->next_alpha) {
                    it->next_alpha = now + 33;
                    it->cel_hidden = faded(mesh);
                }
                hidden |= it->cel_hidden;
            }
            update_one(*it,usable(anchor) ? anchor : mesh,now,hidden,slot);
            if (!it->seen) {
                retire(*it);
                it->wearer=EffectIdentity(mesh);
                it->seen=true;
                it->next=now+3000;
                if (!warned_ && log) log("Festive hat mesh or head socket unavailable. Retrying.");
                warned_=true;
            }
        };
        show(local,player,L"Mesh",false,0);
        for (const auto& [id,proxy]:peers)
            show(id,static_cast<AActor*>(proxy.actor.Get()),L"SkeletalMeshComponent",proxy.fade.alpha<.5f,0);
        for (auto* party : parties) party->visit_bodies([&](AActor* body,float alpha) {
            show(0,body,L"SkeletalMeshComponent",alpha<.5f,static_cast<unsigned>(body->GetInternalIndex()));
        });
        for (const auto& entry : characters_)
            if (auto* npc=static_cast<AActor*>(entry.Get()); usable(npc))
                show(0,npc,L"Mesh",false,static_cast<unsigned>(npc->GetInternalIndex()));
        std::erase_if(hats_,[](Hat& h){ if (h.seen) return false; retire(h); return true; });
    }
};
