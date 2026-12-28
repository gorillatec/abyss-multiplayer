#pragma once

#include "Engine/Texture2D.h"

// One 45-degree sector, pointing up. The lower midpoint is the pivot shared by all eight slices.
// Generate the fill, fine brass rim and divider once at cook time instead of drawing paths every frame.
namespace EmoteWheel {
constexpr int32 Width = 384, Height = 512;

inline FColor Sample(float X, float Y, bool Focus) {
    const float Radius = FMath::Sqrt(X*X + Y*Y);
    const float Side = .38268343f * Y - .92387953f * X; // Signed distance to the nearest radial seam.
    const FColor Ink(18, 29, 27);
    const FColor Gold(222, 198, 139);
    const FColor Trim = Focus ? FColor(255, 248, 187) : FColor(169, 155, 109);
    if (Side < -.7f || Radius > 486.f) return FColor::Transparent;
    if (Radius > 480.f) return FColor(0, 0, 0, uint8(23 * (486 - Radius)));
    if (Radius > 477.f) return Ink;
    if (Radius > 473.f) return Gold;
    if (Radius > 468.f) return FColor(61, 56, 42);
    if (Radius > 466.f) return Trim;

    // The shared center is a recessed octagon. Its shape does not change on hover.
    if (Y < 125.f) return FColor(26, 39, 35, 249);
    if (Y < 128.f) return Gold;
    if (Y < 135.f) return Ink;
    if (Y < 137.f) return Trim;
    if (Side < 1.6f) return Ink;
    if (Side < 3.1f) return Trim;
    if (Side < 5.f) return Ink;

    const FColor Detail = Focus ? FColor(83, 98, 29) : Gold;
    const float Diamond = X + FMath::Abs(Y - 437.f);
    if ((Diamond > 10.f && Diamond < 14.f) || Diamond < 5.f) return Detail;
    if (X > 16.f && FMath::Abs(Radius - 437.f) < 1.5f && Side > 17.f) return Detail;
    if (FMath::Abs(Side - 16.f) + FMath::Abs(Radius - 437.f) < 5.f) return Detail;
    if (X + FMath::Abs(Y - 155.f) < 6.f) return Detail;
    const float T = FMath::Clamp((Radius - 136.f) / 330.f, 0.f, 1.f);
    if (Focus) return FColor(uint8(246 - 39*T), uint8(253 - 8*T), uint8(112 - 76*T), 252);
    return FColor(uint8(27 + 13*T), uint8(42 + 16*T), uint8(37 + 13*T), 235);
}

inline int32 Process(bool Create) {
    for (const bool Focus : {false, true}) {
        const FString Asset = Focus ? TEXT("T_EmoteFocus") : TEXT("T_EmoteSlice");
        const FString Name = FString(TEXT("/Game/AbyssMultiplayer/Emotes/")) + Asset;
        if (!Create) {
            auto* Image = LoadObject<UTexture2D>(nullptr, *(Name + TEXT(".") + Asset));
            if (!Image || Image->Source.GetSizeX() != Width || Image->Source.GetSizeY() != Height ||
                !Image->NeverStream || Image->LODGroup != TEXTUREGROUP_UI) return 21;
            continue;
        }
        TArray<FColor> Pixels;
        Pixels.Reserve(Width * Height);
        for (int32 Y = 0; Y < Height; ++Y) for (int32 X = 0; X < Width; ++X) {
            int32 R = 0, G = 0, B = 0, A = 0;
            for (int32 J = 0; J < 4; ++J) for (int32 I = 0; I < 4; ++I) {
                const auto C = Sample(FMath::Abs(X + (I+.5f)/4 - Width/2), Height - Y - (J+.5f)/4, Focus);
                R += C.R*C.A; G += C.G*C.A; B += C.B*C.A; A += C.A;
            }
            Pixels.Add(A ? FColor(R/A, G/A, B/A, (A+8)/16) : FColor::Transparent);
        }
        auto* Package = CreatePackage(nullptr, *Name);
        auto* Image = NewObject<UTexture2D>(Package, *Asset, RF_Public | RF_Standalone);
        Image->SRGB = true;
        Image->NeverStream = true;
        Image->LODGroup = TEXTUREGROUP_UI;
        Image->CompressionSettings = TC_EditorIcon;
        Image->MipGenSettings = TMGS_NoMipmaps;
        Image->AddressX = Image->AddressY = TA_Clamp;
        Image->Source.Init(Width, Height, 1, 1, TSF_BGRA8, reinterpret_cast<const uint8*>(Pixels.GetData()));
        Image->PostEditChange();
        FAssetRegistryModule::AssetCreated(Image);
        const FString File = FPackageName::LongPackageNameToFilename(Name, FPackageName::GetAssetPackageExtension());
        if (!UPackage::SavePackage(Package, Image, RF_Public | RF_Standalone, *File)) return 22;
    }
    return 0;
}
} // namespace EmoteWheel
