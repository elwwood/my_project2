// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "DigitalHumanTestSubsystem.generated.h"

/**
 * 不依赖后端的数字人自测器。
 *
 * 在任意工程里装上本插件后,控制台执行:
 *   DigitalHuman.TestSpeech 你好        -> 模拟一轮完整回复(Thinking → Speaking → Idle)
 *   DigitalHuman.TestInterrupt          -> 模拟打断
 *   DigitalHuman.TestEmotion sad 0.9    -> 模拟用户情绪上报
 *   DigitalHuman.TestFailure            -> 模拟后端失败
 *
 * 也可以从蓝图调用这里的几个 UFUNCTION。
 */
UCLASS()
class DIGITALHUMANAPI_API UDigitalHumanTestSubsystem : public UGameInstanceSubsystem
{
	GENERATED_BODY()

public:
	/** 模拟一轮完整回复。没有音频,2.5 秒后自动 OnSpeechFinished + Idle。 */
	UFUNCTION(BlueprintCallable, Category = "DigitalHuman|Test")
	void SimulateSpeech(const FString& Text, const FString& Emotion = TEXT("gentle"));

	/** 模拟打断当前测试语音。 */
	UFUNCTION(BlueprintCallable, Category = "DigitalHuman|Test")
	void SimulateInterrupt();

	/** 模拟用户情绪上报。 */
	UFUNCTION(BlueprintCallable, Category = "DigitalHuman|Test")
	void SimulateUserEmotion(const FString& Emotion = TEXT("sad"), float Confidence = 0.9f);

	/** 模拟一轮失败。 */
	UFUNCTION(BlueprintCallable, Category = "DigitalHuman|Test")
	void SimulateFailure(const FString& Error = TEXT("测试失败"));

private:
	UWorld* GetGameWorld() const;
	void FinishSpeech(const FString& RequestId);

	FString ActiveRequestId;
};
