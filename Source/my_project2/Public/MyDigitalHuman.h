#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "DigitalHumanAvatarInterface.h"
#include "Interfaces/IHttpRequest.h"
#include "Interfaces/IHttpResponse.h"
#include "MyDigitalHuman.generated.h"

class USkeletalMeshComponent;
class UAudioComponent;
class USoundWaveProcedural;

// 后端 /api/ue/exchange 返回结构：
// {"code":200,"token":"<JWT>","userId":"1","username":"alice","nickname":"alice"}
USTRUCT(BlueprintType)
struct FUeHandoffResult
{
	GENERATED_BODY()

	/** 后端业务码（200=成功；注意这不是 HTTP 状态码） */
	UPROPERTY(BlueprintReadOnly, Category = "Handoff")
	int32 Code = 0;

	/** 兑换得到的 JWT */
	UPROPERTY(BlueprintReadOnly, Category = "Handoff")
	FString Token;

	/** 用户 ID（后端为字符串） */
	UPROPERTY(BlueprintReadOnly, Category = "Handoff")
	FString UserId;

	/** 用户名 */
	UPROPERTY(BlueprintReadOnly, Category = "Handoff")
	FString Username;

	/** 昵称（数字人问候用） */
	UPROPERTY(BlueprintReadOnly, Category = "Handoff")
	FString Nickname;
};

/** 接入码兑换完成事件（蓝图绑定） */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(FOnUeHandoffComplete, bool, bSuccess, const FUeHandoffResult&, Result);

UCLASS(Blueprintable)
class MY_PROJECT2_API AMyDigitalHuman : public AActor, public IDigitalHumanAvatarInterface
{
	GENERATED_BODY()

public:
	AMyDigitalHuman();

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "DigitalHuman")
	TObjectPtr<USceneComponent> SceneRoot;

	// 你的 MetaHuman 骨骼网格体组件
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "DigitalHuman")
	TObjectPtr<USkeletalMeshComponent> AvatarMesh;

	// ================= 后端连接配置（请在蓝图里赋值） =================
	// 后端地址，例如 http://127.0.0.1:8080
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "DigitalHuman|Backend")
	FString BackendURL = TEXT("http://192.168.101.137");

	// 登录后获取的 Token（需在蓝图里赋值）
	UPROPERTY(BlueprintReadWrite, Category = "DigitalHuman|Backend")
	FString AuthToken;

	// 当前会话 ID（需在蓝图里赋值）
	UPROPERTY(BlueprintReadWrite, Category = "DigitalHuman|Backend")
	FString CurrentSessionId;
	// ===================================================================

	// 当前正在说的轮次 ID
	UPROPERTY(BlueprintReadOnly, Category = "DigitalHuman")
	FString SpeakingRequestId;

	UPROPERTY(BlueprintReadOnly, Category = "DigitalHuman")
	FString LastReplyText;


	// ================= UE 接入码换身份（方案一） =================
	// 兑换接口路径（拼接在 BackendURL 之后，BackendURL 需含端口，如 http://192.168.101.137:8080）
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "DigitalHuman|Backend")
	FString UeExchangePath = TEXT("/api/ue/exchange");

	// 前端经 PS2 DataChannel 发来的原始 JSON 描述符入口（由蓝图 OnInputEvent 调用）
	// 期望格式：{"type":"initAuth","code":"XXXXXXXX"}
	UFUNCTION(BlueprintCallable, Category = "DigitalHuman|Backend")
	void HandleUeHandoffDescriptor(const FString& Descriptor);

	// 直接用 8 位接入码发起兑换（也可由蓝图直接调用）
	UFUNCTION(BlueprintCallable, Category = "DigitalHuman|Backend")
	void ExchangeHandoffCode(const FString& Code);

	// 兑换完成事件（蓝图绑定）
	UPROPERTY(BlueprintAssignable, Category = "DigitalHuman|Backend")
	FOnUeHandoffComplete OnUeHandoffComplete;

	UFUNCTION(BlueprintPure, Category = "DigitalHuman|Backend")
	const FString& GetUeUserId() const { return CachedUeUserId; }

	UFUNCTION(BlueprintPure, Category = "DigitalHuman|Backend")
	const FString& GetUeUsername() const { return CachedUeUsername; }

	UFUNCTION(BlueprintPure, Category = "DigitalHuman|Backend")
	const FString& GetUeNickname() const { return CachedUeNickname; }

	// 缓存的 UE 身份
	UPROPERTY(BlueprintReadOnly, Category = "DigitalHuman|Backend")
	FString CachedUeUserId;

	UPROPERTY(BlueprintReadOnly, Category = "DigitalHuman|Backend")
	FString CachedUeUsername;

	UPROPERTY(BlueprintReadOnly, Category = "DigitalHuman|Backend")
	FString CachedUeNickname;
	// ===================================================================


	// 调试用：在蓝图中直接填入真实 MP3 的 Base64 字符串进行测试
	UFUNCTION(BlueprintCallable, Category = "DigitalHuman|Test")
	void TestPlayAudioBase64(const FString& Base64Str);


	// ---- IDigitalHumanAvatarInterface 接口实现 ----
	virtual void OnDigitalHumanStateChanged_Implementation(EDigitalHumanState NewState) override;
	virtual void OnChatRequestStarted_Implementation(const FString& RequestId, const FString& UserText) override;
	virtual void OnReplyTextReady_Implementation(const FString& RequestId, const FString& Text, const FString& Emotion) override;
	virtual void OnSpeechStarted_Implementation(const FDigitalHumanSpeech& Speech) override;
	virtual void OnSpeechFinished_Implementation(const FString& RequestId) override;
	virtual void OnSpeechInterrupted_Implementation(const FString& RequestId) override;
	virtual void OnChatFailed_Implementation(const FString& RequestId, const FString& Error) override;
	virtual void OnUserEmotionObserved_Implementation(const FString& Emotion, float Confidence) override;
	virtual void OnAvatarAssetDownloaded_Implementation(const FDigitalHumanAsset& Asset) override;

protected:

	// 分帧喂口型数据用
	TArray<float> CachedLipSyncPcm;
	int32 CachedSampleRate = 0;
	int32 LipSyncChunkIndex = 0;
	FTimerHandle LipSyncTimerHandle;

	void FeedLipSyncChunk();

	// ---- 供蓝图子类扩展的事件 ----
	UFUNCTION(BlueprintImplementableEvent, Category = "DigitalHuman")
	void BP_OnStateChanged(EDigitalHumanState NewState);

	UFUNCTION(BlueprintImplementableEvent, Category = "DigitalHuman")
	void BP_OnSpeak(const FDigitalHumanSpeech& Speech);

	UFUNCTION(BlueprintImplementableEvent, Category = "DigitalHuman")
	void BP_OnStopSpeaking(const FString& RequestId);

	// ---- 模式 2 音频播放与口型 ----
	void StartOwnPlayback(const FDigitalHumanSpeech& Speech);
	void StopOwnPlayback();

	UFUNCTION()
	void HandleOwnAudioFinished();

	// 调用 AnimBP 中的 FeedLipSyncAudio 事件，喂入 PCM 给 Runtime Lip Sync
	bool CallLipSyncEvent(const TArray<float>& PCMData, int32 SampleRate, int32 NumChannels);

	// 发送 HTTP 回执给后端
	void ReportPlaybackToAPI(const FString& RequestId, const FString& Status);

	// 接入码兑换请求的 HTTP 回调
	void OnUeExchangeResponse(FHttpRequestPtr Request, FHttpResponsePtr Response, bool bConnectedSuccessfully);

protected:
	UPROPERTY()
	TObjectPtr<UAudioComponent> OwnAudio;

	UPROPERTY()
	TObjectPtr<USoundWaveProcedural> OwnSound;

	bool bOwnPlaying = false;
	bool bReportedThisRound = false;
};