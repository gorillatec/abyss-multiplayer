    static constexpr auto seq=L"/Game/MadeInAbyss/Maps/Sequence/Common/BP_Player_Seq.BP_Player_Seq_C";
    static constexpr auto health=L"/Script/MadeInAbyss.MIACharacterBase:GetHealth";
    static constexpr auto capsule=L"/Script/Engine.CapsuleComponent:GetScaledCapsuleHalfHeight";
    static constexpr auto get_actor=L"/Script/MadeInAbyss.MIAAIBlackboard:GetBlackboardValueAsActor";
    static constexpr auto get_int=L"/Script/MadeInAbyss.MIAAIBlackboard:GetBlackboardValueAsInt";
    static std::string key(UObject* o){return usable(o)?item_name(o->GetName()):"-";}
    static std::string pos(const Pose& p){
        char b[144];std::snprintf(b,sizeof b,"%.1f,%.1f,%.1f,%.1f",p.x,p.y,p.z,p.yaw);return b;
    }
    static float gap(Pose a,Pose b){return std::hypot(a.x-b.x,a.y-b.y,a.z-b.z);}
    static float hp(AActor* pawn){return usable(pawn)?native_float(pawn,health).value_or(-1.f):-1.f;}
    template<class T>
    static std::optional<T> readKey(UObject* controller,const wchar_t* field){
        constexpr bool actor=std::is_same_v<T,UObject*>;
        const FName name(field,FNAME_Find);
        auto* call=function(actor?get_actor:get_int,2,24);
        if(!usable(controller)||!call||name==FName{}||!controller->IsA(static_cast<UClass*>(call->GetOuterPrivate())))return {};
        auto* in=scalar(call,L"KeyName",L"NameProperty",sizeof(FName),call->GetParmsSize());
        auto* out=scalar(call,L"ReturnValue",actor?L"ObjectProperty":L"IntProperty",sizeof(T),call->GetParmsSize());
        if(!in||!out)return {};
        alignas(16) std::array<std::byte,24> args{};
        *in->ContainerPtrToValuePtr<FName>(args.data())=name;
        controller->ProcessEvent(call,args.data());
        return *out->ContainerPtrToValuePtr<T>(args.data());
    }
    AActor* player(){
        auto* instance=native_server_save.instance();
        auto* controller=usable(instance)?local_player_controller(instance):nullptr;
        auto* actor=static_cast<AActor*>(object_field(controller,L"Pawn"));
        auto* klass=static_cast<UClass*>(find(PlayerClass));
        return usable(actor)&&usable(klass)&&actor->IsA(klass)&&locally_controlled(controller)&&
            object_field(actor,L"Controller")==controller&&usable(actor->GetWorld())&&instance->GetWorld()==actor->GetWorld()?actor:nullptr;
    }
