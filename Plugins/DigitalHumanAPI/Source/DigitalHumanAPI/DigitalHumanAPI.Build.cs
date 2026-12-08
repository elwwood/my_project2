// Copyright Epic Games, Inc. All Rights Reserved.

using UnrealBuildTool;

public class DigitalHumanAPI : ModuleRules
{
	public DigitalHumanAPI(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(new string[] { "Core", "CoreUObject", "Engine" });

		// 插件自己的 Public 目录(UHT 会自动加,这里显式写上便于别处引用)
		PublicIncludePaths.Add(ModuleDirectory + "/Public");
	}
}
