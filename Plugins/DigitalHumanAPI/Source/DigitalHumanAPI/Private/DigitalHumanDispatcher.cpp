// Copyright Epic Games, Inc. All Rights Reserved.

#include "DigitalHumanDispatcher.h"

#include "GameFramework/Actor.h"
#include "Engine/World.h"
#include "Kismet/GameplayStatics.h"

void FDigitalHumanDispatcher::GetDigitalHumanActors(UWorld* World, TArray<AActor*>& OutActors)
{
	OutActors.Reset();
	if (!World)
	{
		return;
	}
	UGameplayStatics::GetAllActorsWithInterface(World, UDigitalHumanAvatarInterface::StaticClass(), OutActors);
}

bool FDigitalHumanDispatcher::HasDigitalHuman(UWorld* World)
{
	TArray<AActor*> Actors;
	GetDigitalHumanActors(World, Actors);
	return Actors.Num() > 0;
}

void FDigitalHumanDispatcher::BroadcastState(UWorld* World, EDigitalHumanState NewState)
{
	TArray<AActor*> Actors;
	GetDigitalHumanActors(World, Actors);
	for (AActor* Actor : Actors)
	{
		IDigitalHumanAvatarInterface::Execute_OnDigitalHumanStateChanged(Actor, NewState);
	}
}

void FDigitalHumanDispatcher::BroadcastChatStarted(UWorld* World, const FString& RequestId, const FString& UserText)
{
	TArray<AActor*> Actors;
	GetDigitalHumanActors(World, Actors);
	for (AActor* Actor : Actors)
	{
		IDigitalHumanAvatarInterface::Execute_OnChatRequestStarted(Actor, RequestId, UserText);
	}
}

void FDigitalHumanDispatcher::BroadcastReplyText(UWorld* World, const FString& RequestId, const FString& Text, const FString& Emotion)
{
	TArray<AActor*> Actors;
	GetDigitalHumanActors(World, Actors);
	for (AActor* Actor : Actors)
	{
		IDigitalHumanAvatarInterface::Execute_OnReplyTextReady(Actor, RequestId, Text, Emotion);
	}
}

void FDigitalHumanDispatcher::BroadcastSpeech(UWorld* World, const FDigitalHumanSpeech& Speech)
{
	TArray<AActor*> Actors;
	GetDigitalHumanActors(World, Actors);
	for (AActor* Actor : Actors)
	{
		IDigitalHumanAvatarInterface::Execute_OnSpeechStarted(Actor, Speech);
	}
}

void FDigitalHumanDispatcher::BroadcastFinished(UWorld* World, const FString& RequestId)
{
	TArray<AActor*> Actors;
	GetDigitalHumanActors(World, Actors);
	for (AActor* Actor : Actors)
	{
		IDigitalHumanAvatarInterface::Execute_OnSpeechFinished(Actor, RequestId);
	}
}

void FDigitalHumanDispatcher::BroadcastInterrupted(UWorld* World, const FString& RequestId)
{
	TArray<AActor*> Actors;
	GetDigitalHumanActors(World, Actors);
	for (AActor* Actor : Actors)
	{
		IDigitalHumanAvatarInterface::Execute_OnSpeechInterrupted(Actor, RequestId);
	}
}

void FDigitalHumanDispatcher::BroadcastFailed(UWorld* World, const FString& RequestId, const FString& Error)
{
	TArray<AActor*> Actors;
	GetDigitalHumanActors(World, Actors);
	for (AActor* Actor : Actors)
	{
		IDigitalHumanAvatarInterface::Execute_OnChatFailed(Actor, RequestId, Error);
	}
}

void FDigitalHumanDispatcher::BroadcastUserEmotion(UWorld* World, const FString& Emotion, float Confidence)
{
	TArray<AActor*> Actors;
	GetDigitalHumanActors(World, Actors);
	for (AActor* Actor : Actors)
	{
		IDigitalHumanAvatarInterface::Execute_OnUserEmotionObserved(Actor, Emotion, Confidence);
	}
}

void FDigitalHumanDispatcher::BroadcastAvatarAsset(UWorld* World, const FDigitalHumanAsset& Asset)
{
	TArray<AActor*> Actors;
	GetDigitalHumanActors(World, Actors);
	for (AActor* Actor : Actors)
	{
		IDigitalHumanAvatarInterface::Execute_OnAvatarAssetDownloaded(Actor, Asset);
	}
}
