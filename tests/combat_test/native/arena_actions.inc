// Leave the opening to native AI. Feed ordinary movement and weapon inputs on
// the controlling pawn. Never assign aggro, force a hit or bypass cooldowns.
void arena_actions(AActor* pawn, ULONGLONG now) {
    auto& run=encounter_;
    const auto dt=elapsed();
    const auto phase=100*dt/spec.duration_ms;
    if (run.held && (now>=run.release_at || phase>=98)) encounter_input(pawn,false);
    auto* enemy=encounter_subject(arena_focus());
    if (!enemy || enemy->GetWorld()!=pawn->GetWorld() || phase>=98 || !PeerHealthHud::living(pawn)) return;
    const auto focus=actor_pose(enemy);
    const auto here=actor_pose(pawn);
    if (!finite(here) || !finite(focus)) return;
    const auto distance=std::hypot(focus.x-here.x,focus.y-here.y);
    if (distance>900.f) return; // Don't chase a fleeing actor into another test.
    if (phase>=25 && phase<85 && !run.held && distance>145.f && std::abs(focus.z-here.z)<160.f) {
        const auto step=std::min(55.f,distance-120.f)/distance;
        Pose next=here;
        next.x+=(focus.x-here.x)*step;
        next.y+=(focus.y-here.y)*step;
        if (encounter_floor(pawn,pawn,next)) {
            auto* move=function(L"/Script/Engine.Pawn:AddMovementInput",3,32);
            const auto size=move?move->GetParmsSize():0;
            auto* vector=move?scalar(move,L"WorldDirection",L"StructProperty",12,size):nullptr;
            auto* scale=move?scalar(move,L"ScaleValue",L"FloatProperty",4,size):nullptr;
            if (!vector || !scale || !pawn->IsA(static_cast<UClass*>(move->GetOuterPrivate())))
                return reject("arena movement input unavailable");
            alignas(16) std::array<std::byte,32> args{};
            *vector->ContainerPtrToValuePtr<std::array<float,3>>(args.data())=
                {(focus.x-here.x)/distance,(focus.y-here.y)/distance,0};
            *scale->ContainerPtrToValuePtr<float>(args.data())=.65f;
            pawn->ProcessEvent(move,args.data());
        }
    }
    if (run.held || run.swing>=3 || phase<40+run.swing*22) return;
    encounter_orient(pawn,focus);
    encounter_input(pawn,true);
    run.release_at=now+120;
    ++run.swing;
}
