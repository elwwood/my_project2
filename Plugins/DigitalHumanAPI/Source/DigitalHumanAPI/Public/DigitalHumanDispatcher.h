// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "DigitalHumanAvatarInterface.h"

class AActor;
class UWorld;

/**
 * 数字人事件分发器。
 *
 * 把"找到所有实现了 IDigitalHumanAvatarInterface 的 Actor 并通知"这件事收敛在插件里,
 * 项目侧(Emotion AI 客户端)和自测命令都调用它,避免每个模块各写一遍 Execute_。
 *
 * 用法(项目侧):
 *   FDigitalHumanDispatcher::BroadcastState(World, EDigitalHumanState::Thinking);
 *   FDigitalHumanDispatcher::BroadcastSpeech(World, Speech);
 */
class DIGITALHUMANAPI_API FDigitalHumanDispatcher
{
public:
	/** 收集世界里所有实现接口的 Actor(只按 Actor 类,不含组件)。 */
	static void GetDigitalHumanActors(UWorld* World, TArray<AActor*>& OutActors);

	/** 世界是否至少有一个数字人 Actor(用于占位人生成判断)。 */
	static bool HasDigitalHuman(UWorld* World);

	static void BroadcastState(UWorld* World, EDigitalHumanState NewState);
	static void BroadcastChatStarted(UWorld* World, const FString& RequestId, const FString& UserText);
	static void BroadcastReplyText(UWorld* World, const FString& RequestId, const FString& Text, const FString& Emotion);
	static void BroadcastSpeech(UWorld* World, const FDigitalHumanSpeech& Speech);
	static void BroadcastFinished(UWorld* World, const FString& RequestId);
	static void BroadcastInterrupted(UWorld* World, const FString& RequestId);
	static void BroadcastFailed(UWorld* World, const FString& RequestId, const FString& Error);
	static void BroadcastUserEmotion(UWorld* World, const FString& Emotion, float Confidence);
	static void BroadcastAvatarAsset(UWorld* World, const FDigitalHumanAsset& Asset);
};
