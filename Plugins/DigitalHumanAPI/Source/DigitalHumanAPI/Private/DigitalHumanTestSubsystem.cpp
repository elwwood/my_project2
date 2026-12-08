// Copyright Epic Games, Inc. All Rights Reserved.

#include "DigitalHumanTestSubsystem.h"

#include "DigitalHumanDispatcher.h"

#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "Misc/Guid.h"
#include "TimerManager.h"

DEFINE_LOG_CATEGORY_STATIC(LogDigitalHumanTest, Log, All);

UWorld* UDigitalHumanTestSubsystem::GetGameWorld() const
{
	const UGameInstance* GameInstance = GetGameInstance();
	return GameInstance ? GameInstance->GetWorld() : nullptr;
}

void UDigitalHumanTestSubsystem::SimulateSpeech(const FString& Text, const FString& Emotion)
{
	UWorld* World = GetGameWorld();
	if (!World)
	{
		UE_LOG(LogDigitalHumanTest, Warning, TEXT("SimulateSpeech: no world."));
		return;
	}

	const FString RequestId = FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphens);
	ActiveRequestId = RequestId;

	FDigitalHumanSpeech Speech;
	Speech.RequestId = RequestId;
	Speech.Text = Text.IsEmpty() ? TEXT("这是数字人自测用的回复,不经过后端。") : Text;
	Speech.Emotion = Emotion.IsEmpty() ? TEXT("gentle") : Emotion;
	Speech.FinalEmotion = Speech.Emotion;
	Speech.AudioDurationEstimate = Speech.Text.Len() * 0.18f;
	Speech.bHasAudio = false;
	Speech.bAudioPlayedBySubsystem = false;

	FDigitalHumanDispatcher::BroadcastChatStarted(World, RequestId, TEXT("(test) 本地测试输入"));
	FDigitalHumanDispatcher::BroadcastState(World, EDigitalHumanState::Thinking);
	FDigitalHumanDispatcher::BroadcastReplyText(World, RequestId, Speech.Text, Speech.Emotion);
	FDigitalHumanDispatcher::BroadcastState(World, EDigitalHumanState::Speaking);
	FDigitalHumanDispatcher::BroadcastSpeech(World, Speech);

	UE_LOG(LogDigitalHumanTest, Log, TEXT("TestSpeech %s: %s"), *RequestId, *Speech.Text.Left(60));

	const TWeakObjectPtr<UDigitalHumanTestSubsystem> WeakThis(this);
	FTimerHandle Handle;
	World->GetTimerManager().SetTimer(Handle, FTimerDelegate::CreateLambda([WeakThis, RequestId]()
	{
		if (UDigitalHumanTestSubsystem* Self = WeakThis.Get())
		{
			Self->FinishSpeech(RequestId);
		}
	}), 2.5f, false);
}

void UDigitalHumanTestSubsystem::FinishSpeech(const FString& RequestId)
{
	UWorld* World = GetGameWorld();
	if (!World)
	{
		return;
	}

	if (ActiveRequestId == RequestId)
	{
		ActiveRequestId.Empty();
	}

	FDigitalHumanDispatcher::BroadcastFinished(World, RequestId);
	FDigitalHumanDispatcher::BroadcastState(World, EDigitalHumanState::Idle);
}

void UDigitalHumanTestSubsystem::SimulateInterrupt()
{
	UWorld* World = GetGameWorld();
	if (!World)
	{
		return;
	}

	if (ActiveRequestId.IsEmpty())
	{
		UE_LOG(LogDigitalHumanTest, Warning,
			TEXT("SimulateInterrupt: no active test speech. Run DigitalHuman.TestSpeech first."));
		return;
	}

	const FString RequestId = ActiveRequestId;
	ActiveRequestId.Empty();

	FDigitalHumanDispatcher::BroadcastInterrupted(World, RequestId);
	FDigitalHumanDispatcher::BroadcastState(World, EDigitalHumanState::Idle);
	UE_LOG(LogDigitalHumanTest, Log, TEXT("TestInterrupt %s"), *RequestId);
}

void UDigitalHumanTestSubsystem::SimulateUserEmotion(const FString& Emotion, float Confidence)
{
	UWorld* World = GetGameWorld();
	if (!World)
	{
		return;
	}

	FDigitalHumanDispatcher::BroadcastUserEmotion(World, Emotion.IsEmpty() ? TEXT("sad") : Emotion.ToLower(),
		FMath::Clamp(Confidence, 0.f, 1.f));
}

void UDigitalHumanTestSubsystem::SimulateFailure(const FString& Error)
{
	UWorld* World = GetGameWorld();
	if (!World)
	{
		return;
	}

	const FString RequestId = FGuid::NewGuid().ToString(EGuidFormats::DigitsWithHyphens);
	FDigitalHumanDispatcher::BroadcastState(World, EDigitalHumanState::Thinking);
	FDigitalHumanDispatcher::BroadcastFailed(World, RequestId, Error);
	FDigitalHumanDispatcher::BroadcastState(World, EDigitalHumanState::Idle);
}

// ---------------------------------------------------------------------------
// 控制台命令
// ---------------------------------------------------------------------------

namespace
{
	UDigitalHumanTestSubsystem* GetTestSubsystem(UWorld* World)
	{
		if (!World)
		{
			return nullptr;
		}
		UGameInstance* GameInstance = World->GetGameInstance();
		return GameInstance ? GameInstance->GetSubsystem<UDigitalHumanTestSubsystem>() : nullptr;
	}

	FString JoinArgs(const TArray<FString>& Args)
	{
		return Args.Num() > 0 ? FString::Join(Args, TEXT(" ")) : FString();
	}
}

static FAutoConsoleCommandWithWorldAndArgs GDigitalHumanTestSpeechCommand(
	TEXT("DigitalHuman.TestSpeech"),
	TEXT("DigitalHuman.TestSpeech [text]  Broadcast a fake reply to all digital humans (no backend needed)."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda(
		[](const TArray<FString>& Args, UWorld* World)
		{
			if (UDigitalHumanTestSubsystem* Test = GetTestSubsystem(World))
			{
				Test->SimulateSpeech(JoinArgs(Args), TEXT("gentle"));
			}
			else
			{
				UE_LOG(LogDigitalHumanTest, Warning, TEXT("DigitalHuman.TestSpeech: no game instance yet."));
			}
		}));

static FAutoConsoleCommandWithWorld GDigitalHumanTestInterruptCommand(
	TEXT("DigitalHuman.TestInterrupt"),
	TEXT("Interrupt the current test speech."),
	FConsoleCommandWithWorldDelegate::CreateLambda(
		[](UWorld* World)
		{
			if (UDigitalHumanTestSubsystem* Test = GetTestSubsystem(World))
			{
				Test->SimulateInterrupt();
			}
		}));

static FAutoConsoleCommandWithWorldAndArgs GDigitalHumanTestEmotionCommand(
	TEXT("DigitalHuman.TestEmotion"),
	TEXT("DigitalHuman.TestEmotion <emotion> [confidence]  Simulate a user emotion update."),
	FConsoleCommandWithWorldAndArgsDelegate::CreateLambda(
		[](const TArray<FString>& Args, UWorld* World)
		{
			if (UDigitalHumanTestSubsystem* Test = GetTestSubsystem(World))
			{
				const FString Emotion = Args.Num() > 0 ? Args[0] : TEXT("sad");
				const float Confidence = Args.Num() > 1 ? FCString::Atof(*Args[1]) : 0.9f;
				Test->SimulateUserEmotion(Emotion, Confidence);
			}
		}));

static FAutoConsoleCommandWithWorld GDigitalHumanTestFailureCommand(
	TEXT("DigitalHuman.TestFailure"),
	TEXT("Simulate a failed reply."),
	FConsoleCommandWithWorldDelegate::CreateLambda(
		[](UWorld* World)
		{
			if (UDigitalHumanTestSubsystem* Test = GetTestSubsystem(World))
			{
				Test->SimulateFailure(TEXT("测试失败"));
			}
		}));
