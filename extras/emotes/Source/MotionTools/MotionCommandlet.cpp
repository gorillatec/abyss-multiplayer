#include "MotionCommandlet.h"
#include "Animation/AnimSequence.h"
#include "Animation/Skeleton.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "AssetRegistryModule.h"
#include "UObject/Package.h"
#include "Wheel.h"

IMPLEMENT_PRIMARY_GAME_MODULE(FDefaultGameModuleImpl, MotionTools, "MotionTools");

static const TCHAR* SkeletonPath = TEXT("/Game/MadeInAbyss/Characters/SKEL_Human.SKEL_Human");
// Build only original motion tracks. The skeleton is a reference to the installed game asset.
static int ProcessClips(USkeleton* Skeleton, const FString& Root, bool Create) {
    for (const TCHAR* Name : {TEXT("Wave"), TEXT("Yes"), TEXT("Dance"), TEXT("Cheer"),
                              TEXT("No"), TEXT("Laugh"), TEXT("Bow"), TEXT("Shrug")}) {
        const FString Asset = FString(TEXT("A_")) + Name;
        const FString PackageName = TEXT("/Game/AbyssMultiplayer/Emotes/") + Asset;
        TArray<FString> Rows;
        if (!FFileHelper::LoadFileToStringArray(Rows, *(Root / TEXT("tracks") / (Asset + TEXT(".tsv")))) ||
            Rows.Num() < 2) return 10;
        const int32 Frames = FCString::Atoi(*Rows[0]);
        if (Frames < 4 || Frames > 240 || (Rows.Num()-1) % (Frames+1)) return 11;
        const int32 Bones = (Rows.Num()-1) / (Frames+1);
        const float Duration = (Frames - 1) / 24.f;
        UAnimSequence* Clip = nullptr;
        UPackage* Package = nullptr;
        if (Create) {
            Package = CreatePackage(nullptr, *PackageName);
            Clip = NewObject<UAnimSequence>(Package, *Asset, RF_Public | RF_Standalone);
            Clip->SetSkeleton(Skeleton);
            Clip->SetRawNumberOfFrame(Frames);
            Clip->SequenceLength = Duration;
            Clip->RateScale = 1.f;
            Clip->bEnableRootMotion = false;
            Clip->AdditiveAnimType = AAT_None;
        } else {
            Clip = LoadObject<UAnimSequence>(nullptr, *(PackageName + TEXT(".") + Asset));
            if (!Clip || Clip->GetSkeleton() != Skeleton || Clip->GetNumberOfFrames() != Frames ||
                !FMath::IsNearlyEqual(Clip->GetPlayLength(), Duration) || Clip->bEnableRootMotion ||
                Clip->RateScale != 1.f || Clip->AdditiveAnimType != AAT_None || Clip->Notifies.Num() ||
                Clip->GetRawAnimationData().Num() != Bones) return 12;
        }
        float MaxDist = 0.f, MaxAngle = 0.f;
        for (int32 Bone = 0, Line = 1; Bone < Bones; ++Bone) {
            const FName Joint(*Rows[Line++]);
            const int32 JointIndex = Skeleton->GetReferenceSkeleton().FindBoneIndex(Joint);
            if (JointIndex < 0 || (!Bone && JointIndex != 0)) return 13;
            FRawAnimSequenceTrack Track;
            for (int32 Frame = 0; Frame < Frames; ++Frame) {
                TArray<FString> Fields;
                if (Rows[Line++].ParseIntoArrayWS(Fields) != 7) return 14;
                const FVector P(FCString::Atof(*Fields[0]), FCString::Atof(*Fields[1]), FCString::Atof(*Fields[2]));
                const FQuat Q(FCString::Atof(*Fields[3]), FCString::Atof(*Fields[4]),
                              FCString::Atof(*Fields[5]), FCString::Atof(*Fields[6]));
                if (!Q.IsNormalized() || P.ContainsNaN() || Q.ContainsNaN() ||
                    (!Bone && (!P.IsNearlyZero() || !Q.Equals(FQuat::Identity, 0.0001f)))) return 15;
                if (Create) {
                    Track.PosKeys.Add(P);
                    Track.RotKeys.Add(Q);
                } else {
                    FTransform Sample;
                    Clip->GetBoneTransform(Sample, Bone, Frame / 24.f, true);
                    if (Clip->GetAnimationTrackNames()[Bone] != Joint || Sample.ContainsNaN()) return 16;
                    MaxDist = FMath::Max(MaxDist, FVector::Dist(Sample.GetTranslation(), P));
                    MaxAngle = FMath::Max(MaxAngle, FMath::RadiansToDegrees(Q.AngularDistance(Sample.GetRotation())));
                }
            }
            if (Create && Clip->AddNewRawTrack(Joint, &Track) != Bone) return 17;
        }
        if (Create) {
            Clip->PostProcessSequence();
            FAssetRegistryModule::AssetCreated(Clip);
            const FString File = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
            if (!UPackage::SavePackage(Package, Clip, RF_Public | RF_Standalone, *File)) return 18;
        }
        UE_LOG(LogTemp, Display, TEXT("MOTION %s %d frames %d joints %.3fs max %.6fcm %.6fdeg"),
               *Asset, Frames, Bones, Duration, MaxDist, MaxAngle);
        if (MaxDist > .02f || MaxAngle > .25f) return 19;
    }
    return 0;
}

int32 UMotionCommandlet::Main(const FString& Params) {
    FString Mode;
    FParse::Value(*Params, TEXT("Mode="), Mode);
    auto* Skeleton = LoadObject<USkeleton>(nullptr, SkeletonPath);
    if (!Skeleton) return 2;
    const FString Root = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir()/TEXT(".."));
    for (const TCHAR* Field : {TEXT("bShareMaterialShaderCode"), TEXT("bSharedMaterialNativeLibraries")}) {
        bool Enabled = true;
        if (!GConfig->GetBool(TEXT("/Script/UnrealEd.ProjectPackagingSettings"), Field, Enabled, GGameIni) ||
            Enabled) return 3;
    }
    if (Mode == TEXT("Author") || Mode == TEXT("Verify")) {
        const bool Create = Mode == TEXT("Author");
        const int32 Result = ProcessClips(Skeleton, Root, Create);
        return Result ? Result : EmoteWheel::Process(Create);
    }
    return 1;
}
