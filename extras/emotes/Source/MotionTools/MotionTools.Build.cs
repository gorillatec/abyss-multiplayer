using UnrealBuildTool;
public class MotionTools : ModuleRules {
    public MotionTools(ReadOnlyTargetRules Target) : base(Target) {
        PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
        PublicDependencyModuleNames.AddRange(new string[] { "Core", "CoreUObject", "Engine", "AssetRegistry", "UnrealEd" });
    }
}
