// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "UObject/Interface.h"
#include "DigitalHumanAvatarInterface.generated.h"

/**
 * 数字人当前处于哪个对话状态,供动画 / 表情 / 待机逻辑切换。
 *
 * Listening 只有在前端调用 NotifyUserSpeechStarted() 后才会出现(语音输入/眼动等);
 * 文字输入不会经过 Listening。
 *
 * 注意:Interrupted 这个状态 EmotionAI 客户端**不会**广播 —— 打断时只发
 * OnSpeechInterrupted 事件,紧接着广播 Idle。需要"被打断"的表现就在事件里做。
 */
UENUM(BlueprintType)
enum class EDigitalHumanState : uint8
{
	Idle        UMETA(DisplayName = "Idle"),
	Listening   UMETA(DisplayName = "Listening"),
	Thinking    UMETA(DisplayName = "Thinking"),
	Speaking    UMETA(DisplayName = "Speaking"),
	Interrupted UMETA(DisplayName = "Interrupted")
};

/**
 * 一轮回复交给数字人的完整数据。
 * AudioBase64 为不带 data: 前缀的 MP3 Base64;若音频由客户端播放,数字人可以不用它。
 */
USTRUCT(BlueprintType)
struct FDigitalHumanSpeech
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "DigitalHuman")
	FString RequestId;

	UPROPERTY(BlueprintReadOnly, Category = "DigitalHuman")
	FString Text;

	/** 文本情感标签:anxious/sad/happy/angry/fearful/lonely/gentle/neutral */
	UPROPERTY(BlueprintReadOnly, Category = "DigitalHuman")
	FString Emotion;

	/** 后端综合表情后的最终情绪。 */
	UPROPERTY(BlueprintReadOnly, Category = "DigitalHuman")
	FString FinalEmotion;

	/** 仅作参考,不能做精确口型对齐。 */
	UPROPERTY(BlueprintReadOnly, Category = "DigitalHuman")
	float AudioDurationEstimate = 0.f;

	UPROPERTY(BlueprintReadOnly, Category = "DigitalHuman")
	bool bHasAudio = false;

	/**
	 * true:客户端会自己播放这段音频(默认配置),数字人不要再播,只做动作/表情。
	 * false:音频归数字人播放;播完调用 EmotionAIClientSubsystem::ReportPlayback(RequestId, "PLAYED", "") ,
	 *        子系统会补发 OnSpeechFinished 并把状态恢复成 Idle。
	 */
	UPROPERTY(BlueprintReadOnly, Category = "DigitalHuman")
	bool bAudioPlayedBySubsystem = false;

	UPROPERTY(BlueprintReadOnly, Category = "DigitalHuman")
	FString AudioFormat;

	UPROPERTY(BlueprintReadOnly, Category = "DigitalHuman")
	FString AudioBase64;
};

/** 已鉴权下载到本地的 3D 资产。Kind = Model / Mtl / Texture。 */
USTRUCT(BlueprintType)
struct FDigitalHumanAsset
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "DigitalHuman")
	FString Kind;

	UPROPERTY(BlueprintReadOnly, Category = "DigitalHuman")
	FString Format;

	UPROPERTY(BlueprintReadOnly, Category = "DigitalHuman")
	FString LocalPath;

	/** 服务端资产目录中的相对路径,便于排错。 */
	UPROPERTY(BlueprintReadOnly, Category = "DigitalHuman")
	FString RemotePath;
};

/**
 * 数字人扩展接口。
 *
 * 接入方式:
 *   1) 让数字人 Actor(蓝图或 C++)实现本接口;
 *   2) 重写下面的事件,驱动口型、动画、表情、气泡文字;
 *   3) 如果需要数字人自己播放音频(例如按音频包络驱动口型),
 *      把 EmotionAIConfig.bAutoPlayReplyAudio 设为 false,Speech.AudioBase64 会原样给你。
 *
 * 客户端每轮都会广播给所有实现者,因此同一个关卡里可以同时存在占位数字人和真实数字人。
 *
 * 重要:只按 Actor 类广播(UGameplayStatics::GetAllActorsWithInterface)。
 * 把接口实现在 UActorComponent 上收不到任何事件,组件方案要由宿主 Actor 转发。
 */
UINTERFACE(Blueprintable, meta = (DisplayName = "Digital Human Avatar"))
class DIGITALHUMANAPI_API UDigitalHumanAvatarInterface : public UInterface
{
	GENERATED_BODY()
};

class DIGITALHUMANAPI_API IDigitalHumanAvatarInterface
{
	GENERATED_BODY()

public:
	UFUNCTION(BlueprintNativeEvent, BlueprintCallable, Category = "DigitalHuman")
	void OnDigitalHumanStateChanged(EDigitalHumanState NewState);
	virtual void OnDigitalHumanStateChanged_Implementation(EDigitalHumanState NewState) {}

	/** 新一轮用户消息已提交给后端。 */
	UFUNCTION(BlueprintNativeEvent, BlueprintCallable, Category = "DigitalHuman")
	void OnChatRequestStarted(const FString& RequestId, const FString& UserText);
	virtual void OnChatRequestStarted_Implementation(const FString& RequestId, const FString& UserText) {}

	/** 回答文本已经生成,可以显示对话气泡/字幕。 */
	UFUNCTION(BlueprintNativeEvent, BlueprintCallable, Category = "DigitalHuman")
	void OnReplyTextReady(const FString& RequestId, const FString& Text, const FString& Emotion);
	virtual void OnReplyTextReady_Implementation(const FString& RequestId, const FString& Text, const FString& Emotion) {}

	/** 回答音频(如果有)开始播放。Speech 内含文本、情绪、音频 Base64。 */
	UFUNCTION(BlueprintNativeEvent, BlueprintCallable, Category = "DigitalHuman")
	void OnSpeechStarted(const FDigitalHumanSpeech& Speech);
	virtual void OnSpeechStarted_Implementation(const FDigitalHumanSpeech& Speech) {}

	/** 音频自然播放完成,或没有音频时文字已完整展示。 */
	UFUNCTION(BlueprintNativeEvent, BlueprintCallable, Category = "DigitalHuman")
	void OnSpeechFinished(const FString& RequestId);
	virtual void OnSpeechFinished_Implementation(const FString& RequestId) {}

	/**
	 * 用户打断:立即停止口型/动作/动画,恢复待机。
	 *
	 * 注意:所有事件都可能乱序或针对旧的 RequestId 补发,
	 * 实现里请先比较 RequestId 与"自己当前正在说的那一轮",不一致就忽略。
	 */
	UFUNCTION(BlueprintNativeEvent, BlueprintCallable, Category = "DigitalHuman")
	void OnSpeechInterrupted(const FString& RequestId);
	virtual void OnSpeechInterrupted_Implementation(const FString& RequestId) {}

	/** 本轮请求失败(网络或后端错误)。 */
	UFUNCTION(BlueprintNativeEvent, BlueprintCallable, Category = "DigitalHuman")
	void OnChatFailed(const FString& RequestId, const FString& Error);
	virtual void OnChatFailed_Implementation(const FString& RequestId, const FString& Error) {}

	/** 客户端观察到的用户情绪(不是数字人自己的表情)。 */
	UFUNCTION(BlueprintNativeEvent, BlueprintCallable, Category = "DigitalHuman")
	void OnUserEmotionObserved(const FString& Emotion, float Confidence);
	virtual void OnUserEmotionObserved_Implementation(const FString& Emotion, float Confidence) {}

	/**
	 * 一个 3D 资产已鉴权下载到本地。
	 * UE 运行时没有内置 GLB/OBJ 导入器,真实数字人需要在这里接入
	 * glTF Runtime / Assimp / 项目自己的网格加载方案。
	 */
	UFUNCTION(BlueprintNativeEvent, BlueprintCallable, Category = "DigitalHuman")
	void OnAvatarAssetDownloaded(const FDigitalHumanAsset& Asset);
	virtual void OnAvatarAssetDownloaded_Implementation(const FDigitalHumanAsset& Asset) {}
};
