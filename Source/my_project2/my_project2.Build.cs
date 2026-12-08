using UnrealBuildTool;

public class my_project2 : ModuleRules
{
    public my_project2(ReadOnlyTargetRules Target) : base(Target)
    {
        PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

        PublicDependencyModuleNames.AddRange(new string[]
        {
            "Core",
            "CoreUObject",
            "Engine",

            // Backend communication (HTTP + JSON)
            "HTTP",
            "Json",

            // Digital human interface layer
            "DigitalHumanAPI"
        });
    }
}
