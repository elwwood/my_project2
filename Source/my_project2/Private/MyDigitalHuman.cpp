#include "MyDigitalHuman.h"
#include "dr_mp3.h"

#include "Components/SkeletalMeshComponent.h"
#include "Components/AudioComponent.h"
#include "Sound/SoundWaveProcedural.h"
#include "Misc/Base64.h"
#include "Animation/AnimInstance.h"
#include "UObject/StructOnScope.h"
#include "UObject/UnrealType.h"

#include "HttpModule.h"
#include "Interfaces/IHttpRequest.h"
#include "Interfaces/IHttpResponse.h"
#include "Dom/JsonObject.h"
#include "Serialization/JsonWriter.h"
#include "Serialization/JsonSerializer.h"

AMyDigitalHuman::AMyDigitalHuman()
{
	PrimaryActorTick.bCanEverTick = false;

	SceneRoot = CreateDefaultSubobject<USceneComponent>(TEXT("SceneRoot"));
	RootComponent = SceneRoot;

	AvatarMesh = CreateDefaultSubobject<USkeletalMeshComponent>(TEXT("AvatarMesh"));
	AvatarMesh->SetupAttachment(SceneRoot);
}

// ================== 接口事件实现 ==================

void AMyDigitalHuman::OnDigitalHumanStateChanged_Implementation(EDigitalHumanState NewState)
{
	BP_OnStateChanged(NewState);
}

void AMyDigitalHuman::OnChatRequestStarted_Implementation(const FString& RequestId, const FString& UserText)
{
}

void AMyDigitalHuman::OnReplyTextReady_Implementation(const FString& RequestId, const FString& Text, const FString& Emotion)
{
	LastReplyText = Text;
}

void AMyDigitalHuman::OnSpeechStarted_Implementation(const FDigitalHumanSpeech& Speech)
{
	SpeakingRequestId = Speech.RequestId;

	if (Speech.bHasAudio && !Speech.bAudioPlayedBySubsystem)
	{
		StartOwnPlayback(Speech);
	}

	BP_OnSpeak(Speech);
}

void AMyDigitalHuman::OnSpeechFinished_Implementation(const FString& RequestId)
{
	if (RequestId != SpeakingRequestId) { return; }

	SpeakingRequestId.Empty();
	StopOwnPlayback();
	BP_OnStopSpeaking(RequestId);
}

void AMyDigitalHuman::OnSpeechInterrupted_Implementation(const FString& RequestId)
{
	if (RequestId != SpeakingRequestId) { return; }

	const bool bWasPlaying = bOwnPlaying;
	SpeakingRequestId.Empty();
	StopOwnPlayback();
	BP_OnStopSpeaking(RequestId);

	if (bWasPlaying && !bReportedThisRound)
	{
		ReportPlaybackToAPI(RequestId, TEXT("INTERRUPTED"));
		bReportedThisRound = true;
	}
}

void AMyDigitalHuman::OnChatFailed_Implementation(const FString& RequestId, const FString& Error)
{
	UE_LOG(LogTemp, Warning, TEXT("[MyDH] Chat Failed: %s | %s"), *RequestId, *Error);
}

void AMyDigitalHuman::OnUserEmotionObserved_Implementation(const FString& Emotion, float Confidence)
{
}

void AMyDigitalHuman::OnAvatarAssetDownloaded_Implementation(const FDigitalHumanAsset& Asset)
{
}

// ================== 核心逻辑 ==================

void AMyDigitalHuman::TestPlayAudioBase64(const FString& Base64Str)
{
	FDigitalHumanSpeech TestSpeech;
	TestSpeech.RequestId = FGuid::NewGuid().ToString();
	TestSpeech.Text = TEXT("这是一段本地测试语音");
	TestSpeech.Emotion = TEXT("happy");
	TestSpeech.bHasAudio = true;
	TestSpeech.bAudioPlayedBySubsystem = false;
	TestSpeech.AudioBase64 = Base64Str;

	UE_LOG(LogTemp, Error, TEXT("======== [Test] 开始本地 Base64 音频测试，长度: %d ========"), Base64Str.Len());

	OnSpeechStarted_Implementation(TestSpeech);
}

void AMyDigitalHuman::StartOwnPlayback(const FDigitalHumanSpeech& Speech)
{
	StopOwnPlayback();
	bReportedThisRound = false;

	// 1. Base64 解码为 MP3 字节
	TArray<uint8> Mp3Bytes;
	FBase64::Decode(Speech.AudioBase64, Mp3Bytes);
	if (Mp3Bytes.Num() == 0) { return; }

	// 2. 使用 dr_mp3 解码
	drmp3 mp3;
	if (!drmp3_init_memory(&mp3, Mp3Bytes.GetData(), Mp3Bytes.Num(), nullptr)) { return; }

	const drmp3_uint64 FrameCount = drmp3_get_pcm_frame_count(&mp3);
	const int32 NumChannels = mp3.channels;
	const int32 SampleRate = mp3.sampleRate;

	TArray<float> PcmFloat;
	PcmFloat.SetNumUninitialized((int32)FrameCount * NumChannels);
	drmp3_read_pcm_frames_f32(&mp3, FrameCount, PcmFloat.GetData());
	drmp3_uninit(&mp3);

	if (PcmFloat.Num() == 0 || NumChannels <= 0 || SampleRate <= 0) { return; }

	// =========================================================
	// 3. 提取单声道给口型插件，并准备分帧喂数据
	// =========================================================
	CachedLipSyncPcm.Empty();
	CachedLipSyncPcm.SetNumUninitialized((int32)FrameCount);
	for (int32 i = 0; i < FrameCount; ++i)
	{
		float Sum = 0.f;
		for (int32 c = 0; c < NumChannels; ++c)
		{
			Sum += PcmFloat[i * NumChannels + c];
		}
		CachedLipSyncPcm[i] = Sum / NumChannels;
	}
	CachedSampleRate = SampleRate;
	LipSyncChunkIndex = 0;

	// 启动定时器，每 0.05 秒喂一次口型数据，避开“模型还在加载”的警告
	if (GetWorld())
	{
		GetWorld()->GetTimerManager().SetTimer(LipSyncTimerHandle, this, &AMyDigitalHuman::FeedLipSyncChunk, 0.05f, true);
	}

	// =========================================================
	// 4. 将 float 转换为 int16 给 UE 音频组件播放
	// =========================================================
	TArray<int16> PcmInt16;
	PcmInt16.SetNumUninitialized(PcmFloat.Num());
	for (int32 i = 0; i < PcmFloat.Num(); ++i)
	{
		float Val = FMath::Clamp(PcmFloat[i], -1.0f, 1.0f);
		PcmInt16[i] = static_cast<int16>(Val * 32767.0f);
	}

	// 5. 创建动态声音对象并播放
	OwnSound = NewObject<USoundWaveProcedural>(this);
	OwnSound->SetSampleRate(SampleRate);
	OwnSound->NumChannels = NumChannels;
	OwnSound->Duration = FrameCount / float(SampleRate);
	OwnSound->SoundGroup = SOUNDGROUP_Voice;
	OwnSound->bLooping = false;
	OwnSound->QueueAudio(reinterpret_cast<const uint8*>(PcmInt16.GetData()), PcmInt16.Num() * sizeof(int16));

	// 6. 挂载并播放声音
	OwnAudio = NewObject<UAudioComponent>(this);
	OwnAudio->SetupAttachment(AvatarMesh, NAME_None); // 直接挂载，防止找不到 Socket
	OwnAudio->RegisterComponent();
	OwnAudio->SetSound(OwnSound);
	OwnAudio->bAutoDestroy = false;

	// 绑定播放结束回调
	OwnAudio->OnAudioFinishedNative.AddLambda([this](UAudioComponent* Comp)
		{
			HandleOwnAudioFinished();
		});

	OwnAudio->Play();
	bOwnPlaying = true;

	UE_LOG(LogTemp, Error, TEXT("======== [MyDH] 开始播放音频 | 采样率: %d | 声道: %d ========"), SampleRate, NumChannels);
}

void AMyDigitalHuman::StopOwnPlayback()
{
	if (GetWorld())
	{
		GetWorld()->GetTimerManager().ClearTimer(LipSyncTimerHandle);
	}

	if (OwnAudio)
	{
		OwnAudio->OnAudioFinishedNative.Clear();
		OwnAudio->Stop();
		OwnAudio->DestroyComponent();
		OwnAudio = nullptr;
	}
	OwnSound = nullptr;
	bOwnPlaying = false;
}

void AMyDigitalHuman::HandleOwnAudioFinished()
{
	bOwnPlaying = false;

	if (!bReportedThisRound && !SpeakingRequestId.IsEmpty())
	{
		ReportPlaybackToAPI(SpeakingRequestId, TEXT("PLAYED"));
		bReportedThisRound = true;
	}
}

bool AMyDigitalHuman::CallLipSyncEvent(const TArray<float>& PCMData, int32 SampleRate, int32 NumChannels)
{
	UAnimInstance* AnimInst = nullptr;

	// 1. 优先从自身组件找（备用）
	if (AvatarMesh && AvatarMesh->GetAnimInstance() != nullptr)
	{
		AnimInst = AvatarMesh->GetAnimInstance();
	}

	// 2. 如果没找到，深入子 Actor (你的 MH_SHO) 里面找脸！
	if (!AnimInst)
	{
		TArray<AActor*> ChildActors;
		GetAttachedActors(ChildActors);

		for (AActor* Child : ChildActors)
		{
			TArray<USkeletalMeshComponent*> ChildMeshComps;
			Child->GetComponents<USkeletalMeshComponent>(ChildMeshComps);

			for (USkeletalMeshComponent* Comp : ChildMeshComps)
			{
				UAnimInstance* ChildAnim = Comp->GetAnimInstance();

				// 寻找挂载了带 "LipSync" 名字的动画蓝图的组件 (比如 LipSync_Fac_C)
				if (ChildAnim != nullptr && ChildAnim->GetClass()->GetName().Contains(TEXT("LipSync")))
				{
					AnimInst = ChildAnim;
					UE_LOG(LogTemp, Error, TEXT("======== [MyDH] 成功在子Actor中找到面部组件: %s ========"), *Comp->GetName());
					break;
				}
			}
			if (AnimInst) break;
		}
	}

	// 3. 彻底找不到，打印错误并退出
	if (!AnimInst)
	{
		UE_LOG(LogTemp, Error, TEXT("======== [MyDH] 错误: 找不到任何挂载了LipSync的组件！请检查MH_SHO的面部AnimBP ========"));
		return false;
	}

	// 4. 不再依赖 AnimBP 里那个被改坏的 FeedLipSyncAudio 事件：直接从 AnimInstance
	//    反射出生成器（LipSyncGenerator / VisemeGenerator），调用它的 ProcessAudioData。
	UClass* AnimClass = AnimInst->GetClass();
	static const FName GenVarNames[] = { FName(TEXT("LipSyncGenerator")), FName(TEXT("VisemeGenerator")) };

	UObject* GenObject = nullptr;
	for (const FName& VarName : GenVarNames)
	{
		FProperty* Prop = AnimClass->FindPropertyByName(VarName);
		if (!Prop) { continue; }

		void* ValuePtr = Prop->ContainerPtrToValuePtr<void>(AnimInst);
		if (FObjectProperty* ObjProp = CastField<FObjectProperty>(Prop))
		{
			GenObject = ObjProp->GetObjectPropertyValue(ValuePtr);
		}
		else if (FObjectPtrProperty* ObjPtrProp = CastField<FObjectPtrProperty>(Prop))
		{
			GenObject = ObjPtrProp->GetObjectPropertyValue(ValuePtr);
		}
		else if (FWeakObjectProperty* WeakProp = CastField<FWeakObjectProperty>(Prop))
		{
			GenObject = WeakProp->GetPropertyValue(ValuePtr).Get();
		}
		if (GenObject) { break; }
	}

	if (!GenObject)
	{
		UE_LOG(LogTemp, Error, TEXT("======== [MyDH] 错误: 找不到 LipSyncGenerator/VisemeGenerator（AnimBP BeginPlay 没创建？） ========"));
		return false;
	}

	UFunction* ProcessFunc = GenObject->FindFunction(TEXT("ProcessAudioData"));
	if (!ProcessFunc)
	{
		UE_LOG(LogTemp, Error, TEXT("======== [MyDH] 错误: 生成器没有 ProcessAudioData 方法 ========"));
		return false;
	}

	// 5. 填充 ProcessAudioData 参数（PCMData / SampleRate / NumOfChannels）
	FStructOnScope FuncParams(ProcessFunc);
	uint8* ParamsBuffer = FuncParams.GetStructMemory();

	for (TFieldIterator<FProperty> It(ProcessFunc); It; ++It)
	{
		FProperty* Prop = *It;
		void* PropAddr = Prop->ContainerPtrToValuePtr<void>(ParamsBuffer);
		const FName PropName = Prop->GetFName();

		if (PropName == FName(TEXT("PCMData")))
		{
			FArrayProperty* ArrayProp = CastField<FArrayProperty>(Prop);
			if (ArrayProp)
			{
				FScriptArrayHelper ArrayHelper(ArrayProp, PropAddr);
				ArrayHelper.EmptyValues();
				for (float Value : PCMData)
				{
					int32 Index = ArrayHelper.AddValue();
					float* ElementPtr = reinterpret_cast<float*>(ArrayHelper.GetRawPtr(Index));
					if (ElementPtr)
					{
						*ElementPtr = Value;
					}
				}
			}
		}
		else if (PropName == FName(TEXT("SampleRate")))
		{
			FIntProperty* IntProp = CastField<FIntProperty>(Prop);
			if (IntProp) { IntProp->SetPropertyValue(PropAddr, SampleRate); }
		}
		else if (PropName == FName(TEXT("NumOfChannels")) || PropName == FName(TEXT("NumChannels")))
		{
			FIntProperty* IntProp = CastField<FIntProperty>(Prop);
			if (IntProp) { IntProp->SetPropertyValue(PropAddr, NumChannels); }
		}
	}

	GenObject->ProcessEvent(ProcessFunc, ParamsBuffer);

	UE_LOG(LogTemp, Error, TEXT("======== [MyDH] 已直接喂给生成器 ProcessAudioData ========"));
	return true;
}

// ================== 上报回执 (HTTP) ==================

void AMyDigitalHuman::ReportPlaybackToAPI(const FString& RequestId, const FString& Status)
{
	FString BaseUrl = BackendURL;
	if (BaseUrl.EndsWith(TEXT("/"))) { BaseUrl = BaseUrl.LeftChop(1); }
	FString FullUrl = FString::Printf(TEXT("%s/api/chat/playback"), *BaseUrl);

	TSharedRef<IHttpRequest, ESPMode::ThreadSafe> Request = FHttpModule::Get().CreateRequest();
	Request->SetURL(FullUrl);
	Request->SetVerb(TEXT("POST"));
	Request->SetHeader(TEXT("Content-Type"), TEXT("application/json"));

	if (!AuthToken.IsEmpty())
	{
		Request->SetHeader(TEXT("Authorization"), FString::Printf(TEXT("Bearer %s"), *AuthToken));
	}

	TSharedPtr<FJsonObject> JsonObj = MakeShareable(new FJsonObject);
	JsonObj->SetStringField(TEXT("sessionId"), CurrentSessionId);
	JsonObj->SetStringField(TEXT("requestId"), RequestId);
	JsonObj->SetStringField(TEXT("status"), Status);
	JsonObj->SetStringField(TEXT("heardText"), TEXT(""));

	FString OutputString;
	TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&OutputString);
	FJsonSerializer::Serialize(JsonObj.ToSharedRef(), Writer);
	Request->SetContentAsString(OutputString);

	Request->OnProcessRequestComplete() = FHttpRequestCompleteDelegate::CreateLambda(
		[this](FHttpRequestPtr Req, FHttpResponsePtr Res, bool bSuccess)
		{
			if (bSuccess && Res.IsValid())
			{
				int32 Code = Res->GetResponseCode();
				UE_LOG(LogTemp, Log, TEXT("[MyDH] 回执上报状态码: %d"), Code);
			}
		}
	);

	Request->ProcessRequest();
	UE_LOG(LogTemp, Log, TEXT("[MyDH] 发送 HTTP 回执: %s | Status: %s"), *RequestId, *Status);
}

// ================== UE 接入码换身份（方案一） ==================

void AMyDigitalHuman::HandleUeHandoffDescriptor(const FString& Descriptor)
{
	// 1. 解析前端发来的 JSON：{"type":"initAuth","code":"XXXXXXXX"}
	TSharedPtr<FJsonObject> JsonObject;
	const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Descriptor);
	if (!FJsonSerializer::Deserialize(Reader, JsonObject) || !JsonObject.IsValid())
	{
		UE_LOG(LogTemp, Warning, TEXT("[MyDH] 前端消息 JSON 解析失败：%s"), *Descriptor);
		OnUeHandoffComplete.Broadcast(false, FUeHandoffResult());
		return;
	}

	// 2. 校验类型（仅处理 initAuth）
	FString Type;
	JsonObject->TryGetStringField(TEXT("type"), Type);
	if (!Type.Equals(TEXT("initAuth"), ESearchCase::IgnoreCase))
	{
		return; // 非目标消息，忽略
	}

	// 3. 提取 8 位接入码
	FString Code;
	JsonObject->TryGetStringField(TEXT("code"), Code);
	Code = Code.TrimStartAndEnd();
	if (Code.IsEmpty())
	{
		UE_LOG(LogTemp, Warning, TEXT("[MyDH] initAuth 缺少 code 字段"));
		OnUeHandoffComplete.Broadcast(false, FUeHandoffResult());
		return;
	}

	UE_LOG(LogTemp, Log, TEXT("[MyDH] 收到接入码，开始兑换身份"));

	// 4. 调后端换身份
	ExchangeHandoffCode(Code);
}

void AMyDigitalHuman::ExchangeHandoffCode(const FString& Code)
{
	// 1. 拼接 URL
	FString BaseUrl = BackendURL;
	if (BaseUrl.EndsWith(TEXT("/"))) { BaseUrl = BaseUrl.LeftChop(1); }
	const FString FullUrl = FString::Printf(TEXT("%s%s"), *BaseUrl, *UeExchangePath);

	// 2. 构造 JSON 请求体 {"code":"XXXXXXXX"}
	TSharedPtr<FJsonObject> JsonBody = MakeShareable(new FJsonObject);
	JsonBody->SetStringField(TEXT("code"), Code);

	FString BodyString;
	const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&BodyString);
	FJsonSerializer::Serialize(JsonBody.ToSharedRef(), Writer);

	// 3. 发起 POST（Content-Type 必须是 application/json，不是 form）
	TSharedRef<IHttpRequest, ESPMode::ThreadSafe> Request = FHttpModule::Get().CreateRequest();
	Request->SetURL(FullUrl);
	Request->SetVerb(TEXT("POST"));
	Request->SetHeader(TEXT("Content-Type"), TEXT("application/json"));
	Request->SetContentAsString(BodyString);
	Request->SetTimeout(15.0f);
	Request->OnProcessRequestComplete().BindUObject(this, &AMyDigitalHuman::OnUeExchangeResponse);
	Request->ProcessRequest();

	UE_LOG(LogTemp, Log, TEXT("[MyDH] 发起接入码兑换：%s"), *FullUrl);
}

void AMyDigitalHuman::OnUeExchangeResponse(FHttpRequestPtr Request, FHttpResponsePtr Response, bool bConnectedSuccessfully)
{
	// 1. 网络层错误
	if (!bConnectedSuccessfully || !Response.IsValid())
	{
		UE_LOG(LogTemp, Error, TEXT("[MyDH] 接入码兑换失败：连接失败或无响应"));
		OnUeHandoffComplete.Broadcast(false, FUeHandoffResult());
		return;
	}

	// 2. HTTP 状态码
	if (Response->GetResponseCode() != EHttpResponseCodes::Ok)
	{
		UE_LOG(LogTemp, Error, TEXT("[MyDH] 接入码兑换失败：HTTP %d，响应=%s"),
			Response->GetResponseCode(), *Response->GetContentAsString());
		OnUeHandoffComplete.Broadcast(false, FUeHandoffResult());
		return;
	}

	// 3. 解析 JSON
	const FString ResponseBody = Response->GetContentAsString();
	TSharedPtr<FJsonObject> JsonObject;
	const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(ResponseBody);
	if (!FJsonSerializer::Deserialize(Reader, JsonObject) || !JsonObject.IsValid())
	{
		UE_LOG(LogTemp, Error, TEXT("[MyDH] 兑换返回 JSON 解析失败：%s"), *ResponseBody);
		OnUeHandoffComplete.Broadcast(false, FUeHandoffResult());
		return;
	}

	// 4. 业务码校验（响应体里的 code 是业务码，和 HTTP 状态码是两回事）
	FUeHandoffResult Result;
	JsonObject->TryGetNumberField(TEXT("code"), Result.Code);
	if (Result.Code != 200)
	{
		FString Message;
		JsonObject->TryGetStringField(TEXT("message"), Message);
		UE_LOG(LogTemp, Error, TEXT("[MyDH] 兑换业务失败：code=%d, message=%s"), Result.Code, *Message);
		OnUeHandoffComplete.Broadcast(false, Result);
		return;
	}

	// 5. 提取身份
	JsonObject->TryGetStringField(TEXT("token"),    Result.Token);
	JsonObject->TryGetStringField(TEXT("userId"),   Result.UserId);
	JsonObject->TryGetStringField(TEXT("username"), Result.Username);
	JsonObject->TryGetStringField(TEXT("nickname"), Result.Nickname);

	if (Result.Token.IsEmpty())
	{
		UE_LOG(LogTemp, Error, TEXT("[MyDH] 兑换返回缺少 token：%s"), *ResponseBody);
		OnUeHandoffComplete.Broadcast(false, Result);
		return;
	}

	// 6. 缓存身份，供后续 /api/sessions、/api/avatar/3d-file 等请求使用
	AuthToken        = Result.Token;      // 复用已有的 AuthToken 字段
	CachedUeUserId   = Result.UserId;
	CachedUeUsername = Result.Username;
	CachedUeNickname = Result.Nickname;

	UE_LOG(LogTemp, Log, TEXT("[MyDH] 身份兑换成功：userId=%s, username=%s, nickname=%s"),
		*Result.UserId, *Result.Username, *Result.Nickname);

	OnUeHandoffComplete.Broadcast(true, Result);
}

void AMyDigitalHuman::FeedLipSyncChunk()
{
	if (!CachedLipSyncPcm.IsValidIndex(LipSyncChunkIndex))
	{
		// 数据喂完了，关掉定时器
		GetWorld()->GetTimerManager().ClearTimer(LipSyncTimerHandle);
		return;
	}

	// 每次喂 2205 个采样点（按 44100Hz 算，刚好是 0.05 秒的数据）
	int32 ChunkSize = CachedSampleRate * 0.05f;
	TArray<float> Chunk;

	int32 EndIndex = FMath::Min(LipSyncChunkIndex + ChunkSize, CachedLipSyncPcm.Num());
	for (int32 i = LipSyncChunkIndex; i < EndIndex; ++i)
	{
		Chunk.Add(CachedLipSyncPcm[i]);
	}
	LipSyncChunkIndex = EndIndex;

	// 把这一小块发给蓝图
	CallLipSyncEvent(Chunk, CachedSampleRate, 1);
}