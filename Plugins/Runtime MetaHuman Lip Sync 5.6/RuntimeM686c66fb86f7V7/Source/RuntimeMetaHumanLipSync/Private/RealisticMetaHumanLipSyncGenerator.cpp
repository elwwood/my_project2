// Georgy Treshchev 2025.

#include "RealisticMetaHumanLipSyncGenerator.h"

#include "RealisticMetaHumanLipSyncModel.h"
#include "RealisticMetaHumanLipSyncMoodModel.h"
#include "RuntimeMetaHumanLipSyncModule.h"
#include "SampleBuffer.h"
#include "DSP/AudioFFT.h"
#include "Engine/AssetManager.h"
#include "Tasks/Pipe.h"
#include "AssetRegistry/AssetData.h"
#include "Async/Async.h"

TSharedPtr<FLipSyncModelCache::FCachedModelData> FLipSyncModelCache::GetOrLoadModel(const FString& ModelKey, TFunction<bool(TSharedPtr<FCachedModelData>&)> LoadFunction)
{
	FScopeLock Lock(&CacheMutex);

	// Check if model is already cached
	if (TSharedPtr<FCachedModelData>* ExistingModel = CachedModels.Find(ModelKey))
	{
		if (ExistingModel->IsValid() && (*ExistingModel)->bIsValid)
		{
			(*ExistingModel)->ReferenceCount++;
			UE_LOG(LogRuntimeMetaHumanLipSync, Log, TEXT("Reusing cached model: %s (RefCount: %d)"), *ModelKey, (*ExistingModel)->ReferenceCount);
			return *ExistingModel;
		}
	}

	// Create new model data
	TSharedPtr<FCachedModelData> NewModelData = MakeShared<FCachedModelData>();
	NewModelData->ModelKey = ModelKey;

	// Load the model
	if (LoadFunction(NewModelData))
	{
		NewModelData->bIsValid = true;
		NewModelData->ReferenceCount = 1;
		CachedModels.Add(ModelKey, NewModelData);
		UE_LOG(LogRuntimeMetaHumanLipSync, Log, TEXT("Loaded and cached new model: %s"), *ModelKey);
		return NewModelData;
	}

	UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Failed to load model: %s"), *ModelKey);
	return nullptr;
}

void FLipSyncModelCache::ReleaseModel(const FString& ModelKey)
{
	FScopeLock Lock(&CacheMutex);

	if (TSharedPtr<FCachedModelData>* ExistingModel = CachedModels.Find(ModelKey))
	{
		if (ExistingModel->IsValid())
		{
			(*ExistingModel)->ReferenceCount--;
			UE_LOG(LogRuntimeMetaHumanLipSync, Log, TEXT("Released model reference: %s (RefCount: %d)"), *ModelKey, (*ExistingModel)->ReferenceCount);

			// Remove from cache when no more references
			if ((*ExistingModel)->ReferenceCount <= 0)
			{
				UE_LOG(LogRuntimeMetaHumanLipSync, Log, TEXT("Removing model from cache: %s"), *ModelKey);
				CachedModels.Remove(ModelKey);
			}
		}
	}
}

void FLipSyncModelCache::ClearCache()
{
	FScopeLock Lock(&CacheMutex);
	CachedModels.Empty();
}

TSharedPtr<FLipSyncModelCache> URealisticMetaHumanLipSyncGenerator::ModelCache = nullptr;

URealisticMetaHumanLipSyncGenerator::URealisticMetaHumanLipSyncGenerator()
	: DataGuard(MakeShared<FCriticalSection>())
{
	// Initialize static model cache if needed
	if (!ModelCache.IsValid())
	{
		ModelCache = MakeShared<FLipSyncModelCache>();
	}
    
	AudioTaskPipe = MakeUnique<UE::Tasks::FPipe>(*FString::Printf(TEXT("AudioTaskPipe_%s"), *GetName()));
	ensureMsgf(AudioTaskPipe, TEXT("AudioTaskPipe is not initialized. This will cause issues with audio data appending"));

	// Initialize buffers
	AudioBuffer.SetNumZeroed(16000);
	CurveValues.SetNumZeroed(81);
	KalmanBuffer.SetNumZeroed(81 * 81);
	Step.SetNumZeroed(1);
    
	// Initialize mood-specific buffers
	InputBuffer.Reset();
	FrameBuffer.SetNumUninitialized(320);
}

URealisticMetaHumanLipSyncGenerator::~URealisticMetaHumanLipSyncGenerator()
{
#if PLATFORM_WINDOWS || PLATFORM_MAC || PLATFORM_LINUX || PLATFORM_IOS
	OrtSession.Reset();

	// Release model from cache instead of freeing directly
	if (!CurrentModelKey.IsEmpty() && ModelCache.IsValid())
	{
		ModelCache->ReleaseModel(CurrentModelKey);
	}
    
	// Legacy cleanup for models loaded before caching system
	if (ModelDataPtr)
	{
		FMemory::Free(ModelDataPtr);
		ModelDataPtr = nullptr;
	}
#endif
}

URealisticMetaHumanLipSyncGenerator* URealisticMetaHumanLipSyncGenerator::CreateRealisticMetaHumanLipSyncGenerator(const FRealisticMetaHumanLipSyncConfig& Config)
{
	URealisticMetaHumanLipSyncGenerator* Generator = NewObject<URealisticMetaHumanLipSyncGenerator>();
#if PLATFORM_WINDOWS || PLATFORM_MAC || PLATFORM_LINUX || PLATFORM_IOS
	if (!Generator->OrtEnvironment)
	{
		Generator->OrtEnvironment = MakeShared<Ort::Env>(ORT_LOGGING_LEVEL_WARNING, "MetaHumanLipSyncModel");
		Generator->GeneratorConfig = Config;
        
		// Start async model loading
		Generator->InitializeModelAsync();
	}
#endif
	return Generator;
}

URealisticMetaHumanLipSyncGenerator* URealisticMetaHumanLipSyncGenerator::CreateRealisticMetaHumanLipSyncWithMoodGenerator(const FRealisticMetaHumanLipSyncMoodConfig& Config)
{
	URealisticMetaHumanLipSyncGenerator* Generator = NewObject<URealisticMetaHumanLipSyncGenerator>();
#if PLATFORM_WINDOWS || PLATFORM_MAC || PLATFORM_LINUX || PLATFORM_IOS
	if (!Generator->OrtEnvironment)
	{
		Generator->OrtEnvironment = MakeShared<Ort::Env>(ORT_LOGGING_LEVEL_WARNING, "MetaHumanLipSyncMoodModel");
		Generator->GeneratorConfigWithMood = Config;
        
		// Apply configuration settings
		Generator->CurrentLookaheadMs = Config.LookaheadMs;
		Generator->CurrentOutputType = Config.OutputType;
        
		// Start async model loading
		Generator->InitializeModelAsync();
	}
#endif
	return Generator;
}

void URealisticMetaHumanLipSyncGenerator::ProcessAudioData(TArray<float> PCMData, int32 SampleRate, int32 NumOfChannels)
{
	// Check if model is ready before processing
	if (ModelLoadState != ELipSyncModelLoadState::Loaded)
	{
		if (ModelLoadState == ELipSyncModelLoadState::Loading)
		{
			// Model is still loading, queue the audio or skip
			UE_LOG(LogRuntimeMetaHumanLipSync, Warning, TEXT("Model still loading, skipping audio frame"));
		}
		else if (ModelLoadState == ELipSyncModelLoadState::Failed)
		{
			UE_LOG(LogRuntimeMetaHumanLipSync, Warning, TEXT("Cannot process audio: model failed to load"));
		}
		return;
	}

	if (SampleRate <= 0)
	{
		UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Unable to process audio data because the sample rate is invalid (%d)"), SampleRate);
		return;
	}

	if (NumOfChannels <= 0)
	{
		UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Unable to process audio data because the number of channels is invalid (%d)"), NumOfChannels);
		return;
	}

	bool bNeedsRemixing = NumOfChannels > 1;
	bool bNeedsResampling = SampleRate != 16000;

	// Convert to mono if needed
	TArray<float> MonoData;
	if (bNeedsRemixing)
	{
		Audio::FAlignedFloatBuffer PCMData_AlignedFloatBuffer = Audio::FAlignedFloatBuffer(MoveTemp(PCMData));
		if (!MixChannelsRAWData(PCMData_AlignedFloatBuffer, SampleRate, NumOfChannels, 1, PCMData_AlignedFloatBuffer))
		{
			UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Failed to mix audio data from %d to %d channels"), NumOfChannels, 1);
			return;
		}
		MonoData = MoveTemp(PCMData_AlignedFloatBuffer);
	}
	else
	{
		MonoData = MoveTemp(PCMData);
	}

	// Resample to 16kHz if needed
	TArray<float> ProcessedData;
	if (bNeedsResampling)
	{
		Audio::FAlignedFloatBuffer ProcessedData_AlignedFloatBuffer;
		Audio::FAlignedFloatBuffer MonoData_AlignedFloatBuffer = Audio::FAlignedFloatBuffer(MoveTemp(MonoData));
		if (!ResampleAudioData(MonoData_AlignedFloatBuffer, 1, SampleRate, 16000, ProcessedData_AlignedFloatBuffer))
		{
			UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Failed to resample audio data from %d Hz to 16000 Hz"), SampleRate);
			return;
		}
		ProcessedData = MoveTemp(ProcessedData_AlignedFloatBuffer);
	}
	else
	{
		ProcessedData = MoveTemp(MonoData);
	}

	if (IsInGameThread())
	{
		AudioTaskPipe->Launch(AudioTaskPipe->GetDebugName(), [WeakThis = MakeWeakObjectPtr(this), ProcessedData = MoveTemp(ProcessedData)]() mutable
		{
			if (WeakThis.IsValid())
			{
				WeakThis->ProcessAudioData(MoveTemp(ProcessedData), 16000, 1);
			}
			else
			{
				UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Unable to process audio data because the generator object has been destroyed"));
			}
		}, UE::Tasks::ETaskPriority::BackgroundHigh);
		return;
	}

#if PLATFORM_WINDOWS || PLATFORM_MAC || PLATFORM_LINUX || PLATFORM_IOS
	// Always accumulate the incoming audio data (thread-safe)
	{
		FScopeLock Lock(&*DataGuard);
		AccumulatedAudioBuffer.Append(ProcessedData);

		// Prevent unbounded memory growth - remove oldest data if buffer gets too large
		if (AccumulatedAudioBuffer.Num() > MaxAccumulatedBufferSize)
		{
			const int32 ExcessSamples = AccumulatedAudioBuffer.Num() - MaxAccumulatedBufferSize;
#if UE_VERSION_OLDER_THAN(5, 5, 0)
			AccumulatedAudioBuffer.RemoveAt(0, ExcessSamples, false);
#else
			AccumulatedAudioBuffer.RemoveAt(0, ExcessSamples, EAllowShrinking::No);
#endif
			UE_LOG(LogRuntimeMetaHumanLipSync, Warning, TEXT("Audio buffer overflow: discarded %d samples to prevent memory issues"), ExcessSamples);
		}
	}

	// Only schedule processing if the pipe is not already busy and we have enough data
	// For mood models, we need 320 samples (20ms) per processing step
	const int32 RequiredSamples = IsMoodModelEnabled() ? 320 : ProcessingChunkSize;
	
	if (!bIsPipeProcessing.Load() && AccumulatedAudioBuffer.Num() >= RequiredSamples)
	{
		bIsPipeProcessing.Store(true);
		
		AudioTaskPipe->Launch(AudioTaskPipe->GetDebugName(), [WeakThis = MakeWeakObjectPtr(this)]()
		{
			if (WeakThis.IsValid())
			{
				WeakThis->ProcessAccumulatedAudio();
			}
			else
			{
				UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Unable to process accumulated audio because the generator object has been destroyed"));
			}
		}, UE::Tasks::ETaskPriority::BackgroundHigh);
	}
#endif
}

void URealisticMetaHumanLipSyncGenerator::ProcessAccumulatedAudio()
{
#if PLATFORM_WINDOWS || PLATFORM_MAC || PLATFORM_LINUX || PLATFORM_IOS
	if (!OrtSession.IsValid())
	{
		UE_LOG(LogRuntimeMetaHumanLipSync, Warning, TEXT("ONNX model not available, skipping audio processing"));
		bIsPipeProcessing.Store(false);
		return;
	}

	TArray<float> DataToProcess;

	if (IsMoodModelEnabled())
	{
		// For mood models, we process all available data through the streaming interface
		{
			FScopeLock Lock(&*DataGuard);
			if (AccumulatedAudioBuffer.Num() > 0)
			{
				DataToProcess = AccumulatedAudioBuffer;
				AccumulatedAudioBuffer.Reset();
			}
		}

		// Process the extracted data through the mood model
		if (DataToProcess.Num() > 0)
		{
			if (!ProcessFrameWithOnnxMood(DataToProcess))
			{
				UE_LOG(LogRuntimeMetaHumanLipSync, Warning, TEXT("Failed to process audio with ONNX mood model"));
			}
		}
	}
	else
	{
		// Non-mood model processing (original logic)
		{
			FScopeLock Lock(&*DataGuard);

			if (AccumulatedAudioBuffer.Num() >= ProcessingChunkSize)
			{
				// Take the largest chunk we can process efficiently
				const int32 ChunkSize = FMath::Min(AccumulatedAudioBuffer.Num(), ProcessingChunkSize * 4);
				DataToProcess.SetNumUninitialized(ChunkSize);
				FMemory::Memcpy(DataToProcess.GetData(), AccumulatedAudioBuffer.GetData(), ChunkSize * sizeof(float));

				// Remove processed data from the buffer
#if UE_VERSION_OLDER_THAN(5, 5, 0)
				AccumulatedAudioBuffer.RemoveAt(0, ChunkSize, false);
#else
				AccumulatedAudioBuffer.RemoveAt(0, ChunkSize, EAllowShrinking::No);
#endif
			}
		}

		// Process the extracted data
		if (DataToProcess.Num() > 0)
		{
			// Process in chunks
			int32 ProcessedSamples = 0;
			while (ProcessedSamples + ProcessingChunkSize <= DataToProcess.Num())
			{
				TArray<float> ChunkToProcess;
				ChunkToProcess.SetNumUninitialized(ProcessingChunkSize);
				FMemory::Memcpy(ChunkToProcess.GetData(), DataToProcess.GetData() + ProcessedSamples, ProcessingChunkSize * sizeof(float));

				if (!ProcessFrameWithOnnx(ChunkToProcess))
				{
					UE_LOG(LogRuntimeMetaHumanLipSync, Warning, TEXT("Failed to process audio chunk with ONNX"));
					break;
				}

				ProcessedSamples += ProcessingChunkSize;
			}

			// If there are remaining samples that don't form a complete chunk, put them back
			if (ProcessedSamples < DataToProcess.Num())
			{
				const int32 RemainingSamples = DataToProcess.Num() - ProcessedSamples;
				TArray<float> RemainingData;
				RemainingData.SetNumUninitialized(RemainingSamples);
				FMemory::Memcpy(RemainingData.GetData(), DataToProcess.GetData() + ProcessedSamples, RemainingSamples * sizeof(float));

				// Put remaining data back at the beginning of the buffer
				FScopeLock Lock(&*DataGuard);
				AccumulatedAudioBuffer.Insert(RemainingData, 0);
			}
		}
	}

	// Mark processing as complete
	bIsPipeProcessing.Store(false);

	// Check if we need to schedule another processing task
	bool bNeedsMoreProcessing;
	{
		FScopeLock Lock(&*DataGuard);
		if (IsMoodModelEnabled())
		{
			// For mood models, process any remaining data
			bNeedsMoreProcessing = AccumulatedAudioBuffer.Num() > 0;
		}
		else
		{
			// For non-mood models, check if we have enough for a chunk
			bNeedsMoreProcessing = AccumulatedAudioBuffer.Num() >= ProcessingChunkSize;
		}
	}

	// If there's more data to process and we're not already processing, schedule another task
	if (bNeedsMoreProcessing && !bIsPipeProcessing.Exchange(true))
	{
		AudioTaskPipe->Launch(AudioTaskPipe->GetDebugName(), [WeakThis = MakeWeakObjectPtr(this)]()
		{
			if (WeakThis.IsValid())
			{
				WeakThis->ProcessAccumulatedAudio();
			}
			else
			{
				UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Unable to process accumulated audio because the generator object has been destroyed"));
			}
		}, UE::Tasks::ETaskPriority::BackgroundHigh);
	}
#endif
}

TMap<FString, float> URealisticMetaHumanLipSyncGenerator::GetControlValues() const
{
	FScopeLock Lock(&*DataGuard);
	return ControlValues;
}

void URealisticMetaHumanLipSyncGenerator::SetControlValues(TMap<FString, float> InValues)
{
	FScopeLock Lock(&*DataGuard);
	ControlValues = InValues;
}

void URealisticMetaHumanLipSyncGenerator::SetMood(ERealisticMetaHumanLipSyncMood InMood)
{
	FScopeLock Lock(&*DataGuard);
	CurrentMood = InMood;
}

ERealisticMetaHumanLipSyncMood URealisticMetaHumanLipSyncGenerator::GetMood() const
{
	FScopeLock Lock(&*DataGuard);
	return CurrentMood;
}

void URealisticMetaHumanLipSyncGenerator::SetMoodIntensity(float InMoodIntensity)
{
	FScopeLock Lock(&*DataGuard);
	CurrentMoodIntensity = FMath::Clamp(InMoodIntensity, 0.0f, 1.0f);
}

float URealisticMetaHumanLipSyncGenerator::GetMoodIntensity() const
{
	FScopeLock Lock(&*DataGuard);
	return CurrentMoodIntensity;
}

void URealisticMetaHumanLipSyncGenerator::SetLookaheadMs(int32 InLookaheadMs)
{
	FScopeLock Lock(&*DataGuard);
	// Ensure lookahead is divisible by 20ms (frame size)
	CurrentLookaheadMs = FMath::Clamp((InLookaheadMs / 20) * 20, 20, 200);
}

int32 URealisticMetaHumanLipSyncGenerator::GetLookaheadMs() const
{
	FScopeLock Lock(&*DataGuard);
	return CurrentLookaheadMs;
}

void URealisticMetaHumanLipSyncGenerator::SetOutputType(ERealisticMetaHumanLipSyncOutputType InOutputType)
{
    FScopeLock Lock(&*DataGuard);
    CurrentOutputType = InOutputType;
}

ERealisticMetaHumanLipSyncOutputType URealisticMetaHumanLipSyncGenerator::GetOutputType() const
{
    FScopeLock Lock(&*DataGuard);
    return CurrentOutputType;
}

TArray<int32> URealisticMetaHumanLipSyncGenerator::GetMouthOnlyControlIndices()
{
    // Indices of mouth-related controls from the full 81 control set
    static TArray<int32> MouthIndices = {
        20,  // CTRL_C_mouth.tx
        21,  // CTRL_L_mouth_upperLipRaise.ty
        22,  // CTRL_R_mouth_upperLipRaise.ty
        23,  // CTRL_L_mouth_lowerLipDepress.ty
        24,  // CTRL_R_mouth_lowerLipDepress.ty
        25,  // CTRL_L_mouth_cornerPull.ty
        26,  // CTRL_R_mouth_cornerPull.ty
        27,  // CTRL_L_mouth_stretch.ty
        28,  // CTRL_R_mouth_stretch.ty
        29,  // CTRL_L_mouth_dimple.ty
        30,  // CTRL_R_mouth_dimple.ty
        31,  // CTRL_L_mouth_cornerDepress.ty
        32,  // CTRL_R_mouth_cornerDepress.ty
        33,  // CTRL_L_mouth_purseU.ty
        34,  // CTRL_R_mouth_purseU.ty
        35,  // CTRL_L_mouth_purseD.ty
        36,  // CTRL_R_mouth_purseD.ty
        37,  // CTRL_L_mouth_towardsU.ty
        38,  // CTRL_R_mouth_towardsU.ty
        39,  // CTRL_L_mouth_towardsD.ty
        40,  // CTRL_R_mouth_towardsD.ty
        41,  // CTRL_L_mouth_funnelU.ty
        42,  // CTRL_R_mouth_funnelU.ty
        43,  // CTRL_L_mouth_funnelD.ty
        44,  // CTRL_R_mouth_funnelD.ty
        45,  // CTRL_L_mouth_lipsTogetherU.ty
        46,  // CTRL_R_mouth_lipsTogetherU.ty
        47,  // CTRL_L_mouth_lipsTogetherD.ty
        48,  // CTRL_R_mouth_lipsTogetherD.ty
        49,  // CTRL_L_mouth_lipBiteU.ty
        50,  // CTRL_R_mouth_lipBiteU.ty
        51,  // CTRL_L_mouth_lipBiteD.ty
        52,  // CTRL_R_mouth_lipBiteD.ty
        53,  // CTRL_L_mouth_sharpCornerPull.ty
        54,  // CTRL_R_mouth_sharpCornerPull.ty
        55,  // CTRL_L_mouth_pushPullU.ty
        56,  // CTRL_R_mouth_pushPullU.ty
        57,  // CTRL_L_mouth_pushPullD.ty
        58,  // CTRL_R_mouth_pushPullD.ty
        59,  // CTRL_L_mouth_cornerSharpnessU.ty
        60,  // CTRL_R_mouth_cornerSharpnessU.ty
        61,  // CTRL_L_mouth_cornerSharpnessD.ty
        62,  // CTRL_R_mouth_cornerSharpnessD.ty
        63,  // CTRL_L_mouth_lipsRollU.ty
        64,  // CTRL_R_mouth_lipsRollU.ty
        65,  // CTRL_L_mouth_lipsRollD.ty
        66,  // CTRL_R_mouth_lipsRollD.ty
        67,  // CTRL_C_jaw.ty
        68,  // CTRL_C_jaw.tx
        69,  // CTRL_C_jaw_fwdBack.ty
        70,  // CTRL_L_jaw_ChinRaiseD.ty
        71,  // CTRL_R_jaw_ChinRaiseD.ty
        72,  // CTRL_C_tongue_move.ty
        73,  // CTRL_C_tongue_move.tx
        74,  // CTRL_C_tongue_inOut.ty
        75,  // CTRL_C_tongue_tipMove.ty
        76,  // CTRL_C_tongue_tipMove.tx
        77,  // CTRL_C_tongue_wideNarrow.ty
        78,  // CTRL_C_tongue_press.ty
        79,  // CTRL_C_tongue_roll.ty
        80   // CTRL_C_tongue_thickThin.ty
    };
    return MouthIndices;
}

void URealisticMetaHumanLipSyncGenerator::FilterControlValues()
{
    if (!IsMoodModelEnabled() || CurrentOutputType == ERealisticMetaHumanLipSyncOutputType::FullFace)
    {
        return; // No filtering needed
    }

    // Filter to mouth-only controls
    TArray<int32> MouthIndices = GetMouthOnlyControlIndices();
    TArray<FString> AllControlNames = GetControlNames();
    TMap<FString, float> FilteredValues;

    for (int32 Index : MouthIndices)
    {
        if (AllControlNames.IsValidIndex(Index) && ControlValues.Contains(AllControlNames[Index]))
        {
            FilteredValues.Add(AllControlNames[Index], ControlValues[AllControlNames[Index]]);
        }
    }

    ControlValues = FilteredValues;
}

TArray<FString> URealisticMetaHumanLipSyncGenerator::GetControlNames()
{
	static TArray<FString> ControlNames = {
		"CTRL_L_brow_down.ty", "CTRL_R_brow_down.ty", "CTRL_L_brow_lateral.ty", "CTRL_R_brow_lateral.ty",
		"CTRL_L_brow_raiseIn.ty", "CTRL_R_brow_raiseIn.ty", "CTRL_L_brow_raiseOut.ty", "CTRL_R_brow_raiseOut.ty",
		"CTRL_L_eye_blink.ty", "CTRL_R_eye_blink.ty", "CTRL_L_eye_squintInner.ty", "CTRL_R_eye_squintInner.ty",
		"CTRL_L_eye_cheekRaise.ty", "CTRL_R_eye_cheekRaise.ty", "CTRL_L_nose.ty", "CTRL_R_nose.ty",
		"CTRL_L_nose.tx", "CTRL_R_nose.tx", "CTRL_L_nose_nasolabialDeepen.ty", "CTRL_R_nose_nasolabialDeepen.ty",
		"CTRL_C_mouth.tx", "CTRL_L_mouth_upperLipRaise.ty", "CTRL_R_mouth_upperLipRaise.ty",
		"CTRL_L_mouth_lowerLipDepress.ty", "CTRL_R_mouth_lowerLipDepress.ty", "CTRL_L_mouth_cornerPull.ty",
		"CTRL_R_mouth_cornerPull.ty", "CTRL_L_mouth_stretch.ty", "CTRL_R_mouth_stretch.ty",
		"CTRL_L_mouth_dimple.ty", "CTRL_R_mouth_dimple.ty", "CTRL_L_mouth_cornerDepress.ty",
		"CTRL_R_mouth_cornerDepress.ty", "CTRL_L_mouth_purseU.ty", "CTRL_R_mouth_purseU.ty",
		"CTRL_L_mouth_purseD.ty", "CTRL_R_mouth_purseD.ty", "CTRL_L_mouth_towardsU.ty",
		"CTRL_R_mouth_towardsU.ty", "CTRL_L_mouth_towardsD.ty", "CTRL_R_mouth_towardsD.ty",
		"CTRL_L_mouth_funnelU.ty", "CTRL_R_mouth_funnelU.ty", "CTRL_L_mouth_funnelD.ty",
		"CTRL_R_mouth_funnelD.ty", "CTRL_L_mouth_lipsTogetherU.ty", "CTRL_R_mouth_lipsTogetherU.ty",
		"CTRL_L_mouth_lipsTogetherD.ty", "CTRL_R_mouth_lipsTogetherD.ty", "CTRL_L_mouth_lipBiteU.ty",
		"CTRL_R_mouth_lipBiteU.ty", "CTRL_L_mouth_lipBiteD.ty", "CTRL_R_mouth_lipBiteD.ty",
		"CTRL_L_mouth_sharpCornerPull.ty", "CTRL_R_mouth_sharpCornerPull.ty", "CTRL_L_mouth_pushPullU.ty",
		"CTRL_R_mouth_pushPullU.ty", "CTRL_L_mouth_pushPullD.ty", "CTRL_R_mouth_pushPullD.ty",
		"CTRL_L_mouth_cornerSharpnessU.ty", "CTRL_R_mouth_cornerSharpnessU.ty", "CTRL_L_mouth_cornerSharpnessD.ty",
		"CTRL_R_mouth_cornerSharpnessD.ty", "CTRL_L_mouth_lipsRollU.ty", "CTRL_R_mouth_lipsRollU.ty",
		"CTRL_L_mouth_lipsRollD.ty", "CTRL_R_mouth_lipsRollD.ty", "CTRL_C_jaw.ty", "CTRL_C_jaw.tx",
		"CTRL_C_jaw_fwdBack.ty", "CTRL_L_jaw_ChinRaiseD.ty", "CTRL_R_jaw_ChinRaiseD.ty", "CTRL_C_tongue_move.ty",
		"CTRL_C_tongue_move.tx", "CTRL_C_tongue_inOut.ty", "CTRL_C_tongue_tipMove.ty", "CTRL_C_tongue_tipMove.tx",
		"CTRL_C_tongue_wideNarrow.ty", "CTRL_C_tongue_press.ty", "CTRL_C_tongue_roll.ty", "CTRL_C_tongue_thickThin.ty"
	};

	return ControlNames;
}

bool URealisticMetaHumanLipSyncGenerator::InitializeModel()
{
#if PLATFORM_WINDOWS || PLATFORM_MAC || PLATFORM_LINUX || PLATFORM_IOS
	const FRuntimeMetaHumanLipSyncModule* RuntimeMetaHumanLipSyncModulePtr = static_cast<FRuntimeMetaHumanLipSyncModule*>(FModuleManager::Get().GetModule("RuntimeMetaHumanLipSync"));
	if (!RuntimeMetaHumanLipSyncModulePtr)
	{
		UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Cannot get the RuntimeMetaHumanLipSync module"));
		return false;
	}

	FByteBulkData* SelectedModelData = nullptr;

	if (GeneratorConfig.IsSet())
	{
		FSoftObjectPath LipSyncAssetPath = FSoftObjectPath(RuntimeMetaHumanLipSyncModulePtr->GetModelDataAssetPath());
		UAssetManager& AssetManager = UAssetManager::Get();

		FAssetData LipSyncAssetData;
		TSoftObjectPtr<URealisticMetaHumanLipSyncModel> LipSyncModel;
		if (!AssetManager.GetAssetDataForPath(LipSyncAssetPath, LipSyncAssetData))
		{
			UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Failed to get the lip sync model asset data"));
			return false;
		}
		
		LipSyncModel = TSoftObjectPtr<URealisticMetaHumanLipSyncModel>(FSoftObjectPath(LipSyncAssetPath));
		if (!LipSyncModel.LoadSynchronous())
		{
			UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Failed to get the lip sync model"));
			return false;
		}

		// Get the specific model data based on the selected model type
		SelectedModelData = LipSyncModel->GetModelData(GeneratorConfig->ModelType);
	}
	else if (GeneratorConfigWithMood.IsSet())
	{
		FSoftObjectPath LipSyncAssetPath = FSoftObjectPath(RuntimeMetaHumanLipSyncModulePtr->GetMoodModelDataAssetPath());
		UAssetManager& AssetManager = UAssetManager::Get();

		FAssetData LipSyncAssetData;
		TSoftObjectPtr<URealisticMetaHumanLipSyncMoodModel> LipSyncModel;
		if (!AssetManager.GetAssetDataForPath(LipSyncAssetPath, LipSyncAssetData))
		{
			UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Failed to get the lip sync model asset data"));
			return false;
		}
		
		LipSyncModel = TSoftObjectPtr<URealisticMetaHumanLipSyncMoodModel>(FSoftObjectPath(LipSyncAssetPath));
		if (!LipSyncModel.LoadSynchronous())
		{
			UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Failed to get the lip sync model"));
			return false;
		}

		// Get the specific model data based on the selected model type
		SelectedModelData = LipSyncModel->GetModelData();
	}

	if (!SelectedModelData)
	{
		UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Failed to get model data for selected model type"));
		return false;
	}

	if (SelectedModelData->GetBulkDataSize() <= 0)
	{
		UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Selected model type has no data available"));
		return false;
	}

	if (ModelDataPtr)
	{
		FMemory::Free(ModelDataPtr);
		ModelDataPtr = nullptr;
	}

	SelectedModelData->GetCopy(&ModelDataPtr, true);
	const int64 ModelBulkDataSize = SelectedModelData->GetBulkDataSize();

	// Create optimized session options
	Ort::SessionOptions SessionOptions;

	// Optimization settings
	SessionOptions.SetGraphOptimizationLevel(ORT_ENABLE_ALL);
	SessionOptions.EnableMemPattern();
	SessionOptions.EnableCpuMemArena();

	// Configure thread settings
	int32 FinalIntraOpThreads = [this]() -> int32
	{
		if (GeneratorConfig.IsSet())
		{
			return GeneratorConfig->IntraOpThreads;
		}
		if (GeneratorConfigWithMood.IsSet())
		{
			return GeneratorConfigWithMood->IntraOpThreads;
		}
		return 0;
	}();
	int32 FinalInterOpThreads = [this]() -> int32
	{
		if (GeneratorConfig.IsSet())
		{
			return GeneratorConfig->InterOpThreads;
		}
		if (GeneratorConfigWithMood.IsSet())
		{
			return GeneratorConfigWithMood->InterOpThreads;
		}
		return 0;
	}();

	if (FinalIntraOpThreads <= 0)
	{
		// Auto-detect: use 1/4 of available cores, max 4
		const int32 NumCores = FPlatformMisc::NumberOfCoresIncludingHyperthreads();
		FinalIntraOpThreads = FMath::Clamp(NumCores / 4, 1, 4);
	}

	if (FinalInterOpThreads <= 0)
	{
		// Auto-detect: use 1/8 of available cores, max 2
		const int32 NumCores = FPlatformMisc::NumberOfCoresIncludingHyperthreads();
		FinalInterOpThreads = FMath::Clamp(NumCores / 8, 1, 2);
	}

	SessionOptions.SetIntraOpNumThreads(FinalIntraOpThreads);
	SessionOptions.SetInterOpNumThreads(FinalInterOpThreads);

	// Create session from decoded model data
	OrtSession = MakeUnique<Ort::Session>(*OrtEnvironment, ModelDataPtr, ModelBulkDataSize, SessionOptions);

	UE_LOG(LogRuntimeMetaHumanLipSync, Log, TEXT("Successfully loaded Epic's lip sync model with %d intra-op threads and %d inter-op threads"), FinalIntraOpThreads, FinalInterOpThreads);

	return true;
#else
	UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Realistic MetaHuman Lip Sync is not supported on your current platform"));
	return false;
#endif
}

bool URealisticMetaHumanLipSyncGenerator::ProcessFrameWithOnnx(const TArray<float>& AudioData)
{
#if PLATFORM_WINDOWS || PLATFORM_MAC || PLATFORM_LINUX || PLATFORM_IOS
	if (!OrtSession)
	{
		UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("ONNX Session not initialized"));
		return false;
	}

	// Update audio buffer
	if (AudioBuffer.Num() == 16000)
	{
		const int32 NewDataSize = AudioData.Num();
		FMemory::Memmove(AudioBuffer.GetData(), AudioBuffer.GetData() + NewDataSize, (16000 - NewDataSize) * sizeof(float));
		FMemory::Memcpy(AudioBuffer.GetData() + (16000 - NewDataSize), AudioData.GetData(), NewDataSize * sizeof(float));
	}

	// Get allocator for this call
	Ort::AllocatorWithDefaultOptions Allocator;

	// Create input tensors - recreate each time to avoid thread safety issues
	std::vector<Ort::Value> InputTensors;
	std::vector<const char*> InputNames;
	std::vector<Ort::AllocatedStringPtr> InputNamePtrs;

	// Create memory info for this call
	Ort::MemoryInfo MemoryInfo = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);

	// Audio input tensor
	{
		Ort::AllocatedStringPtr InputNamePtr = OrtSession->GetInputNameAllocated(0, Allocator);
		InputNamePtrs.push_back(std::move(InputNamePtr));
		InputNames.push_back(InputNamePtrs.back().get());

		std::vector<int64_t> AudioShape = {16000};
		InputTensors.push_back(Ort::Value::CreateTensor<float>(MemoryInfo, AudioBuffer.GetData(), AudioBuffer.Num(), AudioShape.data(), AudioShape.size()));
	}

	// Curve values input tensor
	{
		Ort::AllocatedStringPtr InputNamePtr = OrtSession->GetInputNameAllocated(1, Allocator);
		InputNamePtrs.push_back(std::move(InputNamePtr));
		InputNames.push_back(InputNamePtrs.back().get());

		std::vector<int64_t> CurveShape = {81};
		InputTensors.push_back(Ort::Value::CreateTensor<float>(MemoryInfo, CurveValues.GetData(), CurveValues.Num(), CurveShape.data(), CurveShape.size()));
	}

	// Kalman buffer input tensor
	{
		Ort::AllocatedStringPtr InputNamePtr = OrtSession->GetInputNameAllocated(2, Allocator);
		InputNamePtrs.push_back(std::move(InputNamePtr));
		InputNames.push_back(InputNamePtrs.back().get());

		std::vector<int64_t> KalmanShape = {81, 81};
		InputTensors.push_back(Ort::Value::CreateTensor<float>(MemoryInfo, KalmanBuffer.GetData(), KalmanBuffer.Num(), KalmanShape.data(), KalmanShape.size()));
	}

	// Get output names
	std::vector<const char*> OutputNames;
	std::vector<Ort::AllocatedStringPtr> OutputNamePtrs;

	size_t NumOutputNodes = OrtSession->GetOutputCount();
	for (size_t i = 0; i < NumOutputNodes; i++)
	{
		Ort::AllocatedStringPtr OutputNamePtr = OrtSession->GetOutputNameAllocated(i, Allocator);
		OutputNamePtrs.push_back(std::move(OutputNamePtr));
		OutputNames.push_back(OutputNamePtrs.back().get());
	}

	auto OutputTensors = OrtSession->Run(Ort::RunOptions{nullptr}, InputNames.data(), InputTensors.data(),
									   InputTensors.size(), OutputNames.data(), OutputNames.size());

	// Process outputs
	if (OutputTensors.size() >= 2)
	{
		// Get curve values output
		float* CurveOutput = OutputTensors[0].GetTensorMutableData<float>();
		size_t CurveOutputCount = OutputTensors[0].GetTensorTypeAndShapeInfo().GetElementCount();

		if (CurveOutputCount == 81)
		{
			// Update curve values
			FMemory::Memcpy(CurveValues.GetData(), CurveOutput, CurveOutputCount * sizeof(float));

			// Update control values map with reduced locking
			FScopeLock Lock(&*DataGuard);
			ControlValues.Empty();

			TArray<FString> ControlNames = GetControlNames();
			check(ControlNames.Num() == CurveValues.Num());

			for (int32 i = 0; i < ControlNames.Num(); ++i)
			{
				ControlValues.Add(ControlNames[i], CurveValues[i]);
			}
		}
		else
		{
			UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Unexpected curve output count: %zu (expected 81)"), CurveOutputCount);
			return false;
		}

		// Get Kalman buffer output
		float* KalmanOutput = OutputTensors[1].GetTensorMutableData<float>();
		size_t KalmanOutputCount = OutputTensors[1].GetTensorTypeAndShapeInfo().GetElementCount();

		if (KalmanOutputCount == 81 * 81)
		{
			FMemory::Memcpy(KalmanBuffer.GetData(), KalmanOutput, KalmanOutputCount * sizeof(float));
		}
		else
		{
			UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Unexpected Kalman output count: %zu (expected 6561)"), KalmanOutputCount);
			return false;
		}

		return true;
	}
	else
	{
		UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Unexpected number of outputs: %zu (expected at least 2)"), OutputTensors.size());
		return false;
	}
#else
	UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Realistic MetaHuman Lip Sync is not supported on your current platform"));
	return false;
#endif
}

bool URealisticMetaHumanLipSyncGenerator::ProcessFrameWithOnnxMood(const TArray<float>& AudioData)
{
#if PLATFORM_WINDOWS || PLATFORM_MAC || PLATFORM_LINUX || PLATFORM_IOS
	if (!OrtSession)
	{
		UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("ONNX Session not initialized"));
		return false;
	}

	// Initialize buffers if needed
	if (InputBuffer.Num() == 0)
	{
		InputBuffer.Reset();
		FrameBuffer.SetNumUninitialized(320); // 20ms of audio at 16kHz
	}

	// Append new audio data to input buffer
	InputBuffer.Append(AudioData);

	// Process all complete 320-sample frames
	while (InputBuffer.Num() >= 320)
	{
		// Copy first 320 samples to frame buffer
		FMemory::Memcpy(FrameBuffer.GetData(), InputBuffer.GetData(), 320 * sizeof(float));

		// Remove processed samples from input buffer
		if (InputBuffer.Num() > 320)
		{
			TArray<float> RemainingData(&InputBuffer.GetData()[320], InputBuffer.Num() - 320);
			InputBuffer = MoveTemp(RemainingData);
		}
		else
		{
			InputBuffer.Reset();
		}

		// Ensure we have the required 16000-sample audio buffer
		if (AudioBuffer.Num() == 16000)
		{
			// Shift audio buffer and add new frame
			FMemory::Memmove(AudioBuffer.GetData(), AudioBuffer.GetData() + 320, (16000 - 320) * sizeof(float));
			FMemory::Memcpy(AudioBuffer.GetData() + (16000 - 320), FrameBuffer.GetData(), 320 * sizeof(float));

			// Prepare mood input array (21 moods)
			TArray<float> MoodArray;
			MoodArray.SetNumZeroed(21);
			{
				FScopeLock Lock(&*DataGuard);
				MoodArray[(uint8)CurrentMood] = CurrentMoodIntensity;
			}

			// Prepare lookahead array (in frames, 1 frame = 20ms)
			TArray<int64_t> LookaheadArray;
			LookaheadArray.SetNumZeroed(1);
			{
				FScopeLock Lock(&*DataGuard);
				LookaheadArray[0] = CurrentLookaheadMs / 20; // Convert ms to frames
			}

			// Get allocator and memory info
			Ort::AllocatorWithDefaultOptions Allocator;
			Ort::MemoryInfo MemoryInfo = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);

			// Create input tensors
			std::vector<Ort::Value> InputTensors;
			std::vector<const char*> InputNames;
			std::vector<Ort::AllocatedStringPtr> InputNamePtrs;

			// Audio input (16000 samples)
			{
				Ort::AllocatedStringPtr InputNamePtr = OrtSession->GetInputNameAllocated(0, Allocator);
				InputNamePtrs.push_back(std::move(InputNamePtr));
				InputNames.push_back(InputNamePtrs.back().get());

				std::vector<int64_t> AudioShape = {16000};
				InputTensors.push_back(Ort::Value::CreateTensor<float>(MemoryInfo, AudioBuffer.GetData(), AudioBuffer.Num(), AudioShape.data(), AudioShape.size()));
			}

			// Curve values input (81 values)
			{
				Ort::AllocatedStringPtr InputNamePtr = OrtSession->GetInputNameAllocated(1, Allocator);
				InputNamePtrs.push_back(std::move(InputNamePtr));
				InputNames.push_back(InputNamePtrs.back().get());

				std::vector<int64_t> CurveShape = {81};
				InputTensors.push_back(Ort::Value::CreateTensor<float>(MemoryInfo, CurveValues.GetData(), CurveValues.Num(), CurveShape.data(), CurveShape.size()));
			}

			// Mood array input (21 values)
			{
				Ort::AllocatedStringPtr InputNamePtr = OrtSession->GetInputNameAllocated(2, Allocator);
				InputNamePtrs.push_back(std::move(InputNamePtr));
				InputNames.push_back(InputNamePtrs.back().get());

				std::vector<int64_t> MoodShape = {21};
				InputTensors.push_back(Ort::Value::CreateTensor<float>(MemoryInfo, MoodArray.GetData(), MoodArray.Num(), MoodShape.data(), MoodShape.size()));
			}

			// Lookahead array input (1 value)
			{
				Ort::AllocatedStringPtr InputNamePtr = OrtSession->GetInputNameAllocated(3, Allocator);
				InputNamePtrs.push_back(std::move(InputNamePtr));
				InputNames.push_back(InputNamePtrs.back().get());

				std::vector<int64_t> LookaheadShape = {1};
				InputTensors.push_back(Ort::Value::CreateTensor<int64_t>(MemoryInfo, LookaheadArray.GetData(), LookaheadArray.Num(), LookaheadShape.data(), LookaheadShape.size()));
			}

			// Step counter input (1 value)
			{
				Ort::AllocatedStringPtr InputNamePtr = OrtSession->GetInputNameAllocated(4, Allocator);
				InputNamePtrs.push_back(std::move(InputNamePtr));
				InputNames.push_back(InputNamePtrs.back().get());

				std::vector<int64_t> StepShape = {1};
				InputTensors.push_back(Ort::Value::CreateTensor<int64_t>(MemoryInfo, Step.GetData(), Step.Num(), StepShape.data(), StepShape.size()));
			}

			// Get output names
			std::vector<const char*> OutputNames;
			std::vector<Ort::AllocatedStringPtr> OutputNamePtrs;

			size_t NumOutputNodes = OrtSession->GetOutputCount();
			for (size_t i = 0; i < NumOutputNodes; i++)
			{
				Ort::AllocatedStringPtr OutputNamePtr = OrtSession->GetOutputNameAllocated(i, Allocator);
				OutputNamePtrs.push_back(std::move(OutputNamePtr));
				OutputNames.push_back(OutputNamePtrs.back().get());
			}

			// Run inference
			auto OutputTensors = OrtSession->Run(Ort::RunOptions{nullptr}, InputNames.data(), InputTensors.data(),
			                                     InputTensors.size(), OutputNames.data(), OutputNames.size());

			// Process outputs
			if (OutputTensors.size() >= 2)
			{
				// Get curve values output (81 values)
				float* CurveOutput = OutputTensors[0].GetTensorMutableData<float>();
				size_t CurveOutputCount = OutputTensors[0].GetTensorTypeAndShapeInfo().GetElementCount();

				if (CurveOutputCount == 81)
				{
					// Update curve values
					FMemory::Memcpy(CurveValues.GetData(), CurveOutput, CurveOutputCount * sizeof(float));

					// Update control values map
					{
						FScopeLock Lock(&*DataGuard);
						ControlValues.Empty();

						TArray<FString> ControlNames = GetControlNames();
						check(ControlNames.Num() == CurveValues.Num());

						for (int32 i = 0; i < ControlNames.Num(); ++i)
						{
							ControlValues.Add(ControlNames[i], CurveValues[i]);
						}

						// Apply output filtering if needed
						FilterControlValues();
					}
				}
				else
				{
					UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Unexpected curve output count: %zu (expected 81)"), CurveOutputCount);
					return false;
				}

				// Get step counter output (1 value)
				int64* StepOutput = OutputTensors[1].GetTensorMutableData<int64>();
				size_t StepOutputCount = OutputTensors[1].GetTensorTypeAndShapeInfo().GetElementCount();

				if (StepOutputCount == 1)
				{
					FMemory::Memcpy(Step.GetData(), StepOutput, StepOutputCount * sizeof(int64));
				}
				else
				{
					UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Unexpected step output count: %zu (expected 1)"), StepOutputCount);
					return false;
				}
			}
			else
			{
				UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Unexpected number of outputs: %zu (expected at least 2)"), OutputTensors.size());
				return false;
			}
		}
		else
		{
			// Keep accumulating frames in AudioBuffer until we have 16000 samples
			AudioBuffer.Append(FrameBuffer);

			// Ensure we don't exceed the expected buffer size
			if (AudioBuffer.Num() > 16000)
			{
				// Keep only the last 16000 samples
				TArray<float> TrimmedBuffer(&AudioBuffer.GetData()[AudioBuffer.Num() - 16000], 16000);
				AudioBuffer = MoveTemp(TrimmedBuffer);
			}
		}
	}

	return true;
#else
	UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Realistic MetaHuman Lip Sync is not supported on your current platform"));
	return false;
#endif
}

bool URealisticMetaHumanLipSyncGenerator::ResampleAudioData(Audio::FAlignedFloatBuffer& RAWData, int32 NumOfChannels, int32 SourceSampleRate, int32 DestinationSampleRate, Audio::FAlignedFloatBuffer& ResampledRAWData)
{
	if (NumOfChannels <= 0)
	{
		UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Unable to resample audio data because the number of channels is invalid (%d)"), NumOfChannels);
		return false;
	}
	if (SourceSampleRate <= 0)
	{
		UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Unable to resample audio data because the source sample rate is invalid (%d)"), SourceSampleRate);
		return false;
	}
	if (DestinationSampleRate <= 0)
	{
		UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Unable to resample audio data because the destination sample rate is invalid (%d)"), DestinationSampleRate);
		return false;
	}

	// No need to resample if the sample rates are the same
	if (SourceSampleRate == DestinationSampleRate)
	{
		ResampledRAWData = RAWData;
		return true;
	}

	const Audio::FResamplingParameters ResampleParameters = {
		Audio::EResamplingMethod::BestSinc,
		static_cast<int32>(NumOfChannels),
		static_cast<float>(SourceSampleRate),
		static_cast<float>(DestinationSampleRate),
		RAWData
	};

	ResampledRAWData.AddUninitialized(Audio::GetOutputBufferSize(ResampleParameters));
	Audio::FResamplerResults ResampleResults;
	ResampleResults.OutBuffer = &ResampledRAWData;

	if (!Audio::Resample(ResampleParameters, ResampleResults))
	{
		UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Unable to resample audio data from %d to %d"), SourceSampleRate, DestinationSampleRate);
		return false;
	}

	return true;
}

bool URealisticMetaHumanLipSyncGenerator::MixChannelsRAWData(Audio::FAlignedFloatBuffer& RAWData, int32 SampleRate, int32 SourceNumOfChannels, int32 DestinationNumOfChannels, Audio::FAlignedFloatBuffer& RemixedRAWData)
{
	if (SampleRate <= 0)
	{
		UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Unable to mix audio data because the sample rate is invalid (%d)"), SampleRate);
		return false;
	}
	if (SourceNumOfChannels <= 0)
	{
		UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Unable to mix audio data because the source number of channels is invalid (%d)"), SourceNumOfChannels);
		return false;
	}
	if (DestinationNumOfChannels <= 0)
	{
		UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Unable to mix audio data because the destination number of channels is invalid (%d)"), DestinationNumOfChannels);
		return false;
	}

	// No need to mix if the number of channels are the same
	if (SourceNumOfChannels == DestinationNumOfChannels)
	{
		RemixedRAWData = MoveTemp(RAWData);
		return true;
	}

	Audio::TSampleBuffer<float> PCMSampleBuffer(RAWData, SourceNumOfChannels, SampleRate);
	{
		PCMSampleBuffer.MixBufferToChannels(DestinationNumOfChannels);
	}
	RemixedRAWData = Audio::FAlignedFloatBuffer(PCMSampleBuffer.GetData(), PCMSampleBuffer.GetNumSamples());
	return true;
}

void URealisticMetaHumanLipSyncGenerator::InitializeModelAsync(TFunction<void(bool)> OnComplete)
{
    if (ModelLoadState != ELipSyncModelLoadState::NotLoaded)
    {
        if (OnComplete)
        {
            OnComplete(ModelLoadState == ELipSyncModelLoadState::Loaded);
        }
        return;
    }
    
    ModelLoadState = ELipSyncModelLoadState::Loading;
    CurrentModelKey = GetModelCacheKey();
    
    // Check if model is already cached first
    if (ModelCache.IsValid())
    {
        FScopeLock Lock(&ModelCache->CacheMutex);
        if (TSharedPtr<FLipSyncModelCache::FCachedModelData>* ExistingModel = ModelCache->CachedModels.Find(CurrentModelKey))
        {
            if (ExistingModel->IsValid() && (*ExistingModel)->bIsValid)
            {
                (*ExistingModel)->ReferenceCount++;
                bool bInitSuccess = InitializeOnnxSessionFromCache(*ExistingModel);
                ModelLoadState = bInitSuccess ? ELipSyncModelLoadState::Loaded : ELipSyncModelLoadState::Failed;
                
                OnModelLoaded.Broadcast(bInitSuccess);
                if (OnComplete)
                {
                    OnComplete(bInitSuccess);
                }
                return;
            }
        }
    }
    
    // Get the asset path for async loading
    const FRuntimeMetaHumanLipSyncModule* RuntimeMetaHumanLipSyncModulePtr = static_cast<FRuntimeMetaHumanLipSyncModule*>(FModuleManager::Get().GetModule("RuntimeMetaHumanLipSync"));
    if (!RuntimeMetaHumanLipSyncModulePtr)
    {
        UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Cannot get the RuntimeMetaHumanLipSync module"));
        ModelLoadState = ELipSyncModelLoadState::Failed;
        OnModelLoaded.Broadcast(false);
        if (OnComplete) OnComplete(false);
        return;
    }

    FSoftObjectPath AssetPath;
    if (GeneratorConfig.IsSet())
    {
        AssetPath = FSoftObjectPath(RuntimeMetaHumanLipSyncModulePtr->GetModelDataAssetPath());
    }
    else if (GeneratorConfigWithMood.IsSet())
    {
        AssetPath = FSoftObjectPath(RuntimeMetaHumanLipSyncModulePtr->GetMoodModelDataAssetPath());
    }
    else
    {
        UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("No valid generator configuration found"));
        ModelLoadState = ELipSyncModelLoadState::Failed;
        OnModelLoaded.Broadcast(false);
        if (OnComplete) OnComplete(false);
        return;
    }

    // Use StreamableManager for async asset loading
    TWeakObjectPtr<URealisticMetaHumanLipSyncGenerator> WeakThis(this);
    UAssetManager::GetStreamableManager().RequestAsyncLoad(
        AssetPath,
        [WeakThis, OnComplete]()
        {
            URealisticMetaHumanLipSyncGenerator* Generator = WeakThis.Get();
            if (!Generator)
            {
                return;
            }

            // Asset is now loaded, extract model data on background thread
            AsyncTask(ENamedThreads::AnyBackgroundThreadNormalTask, [WeakThis, OnComplete]()
            {
                URealisticMetaHumanLipSyncGenerator* Generator = WeakThis.Get();
                if (!Generator)
                {
                    return;
                }

                bool bSuccess = false;
                
                if (Generator->ModelCache.IsValid())
                {
                    auto CachedModel = Generator->ModelCache->GetOrLoadModel(Generator->CurrentModelKey, 
                        [WeakThis](TSharedPtr<FLipSyncModelCache::FCachedModelData>& ModelData) -> bool
                        {
                            URealisticMetaHumanLipSyncGenerator* Generator = WeakThis.Get();
                            if (!Generator)
                            {
                                return false;
                            }
                            return Generator->LoadModelDataFromLoadedAsset(ModelData);
                        });
                    
                    if (CachedModel.IsValid() && CachedModel->bIsValid)
                    {
                        // Initialize ONNX session from cached data back on game thread
                        AsyncTask(ENamedThreads::GameThread, [WeakThis, CachedModel, OnComplete]()
                        {
                            URealisticMetaHumanLipSyncGenerator* Generator = WeakThis.Get();
                            if (Generator)
                            {
                                bool bInitSuccess = Generator->InitializeOnnxSessionFromCache(CachedModel);
                                Generator->ModelLoadState = bInitSuccess ? ELipSyncModelLoadState::Loaded : ELipSyncModelLoadState::Failed;
                                
                                if (bInitSuccess)
                                {
                                    UE_LOG(LogRuntimeMetaHumanLipSync, Log, TEXT("Successfully loaded lip sync model asynchronously"));
                                }
                                
                                Generator->OnModelLoaded.Broadcast(bInitSuccess);
                                
                                if (OnComplete)
                                {
                                    OnComplete(bInitSuccess);
                                }
                            }
                        });
                        return;
                    }
                }
                
                // Failed to load
                AsyncTask(ENamedThreads::GameThread, [WeakThis, OnComplete]()
                {
                    URealisticMetaHumanLipSyncGenerator* Generator = WeakThis.Get();
                    if (Generator)
                    {
                        Generator->ModelLoadState = ELipSyncModelLoadState::Failed;
                        Generator->OnModelLoaded.Broadcast(false);
                        
                        if (OnComplete)
                        {
                            OnComplete(false);
                        }
                    }
                });
            });
        },
        FStreamableManager::DefaultAsyncLoadPriority);
}

bool URealisticMetaHumanLipSyncGenerator::LoadModelDataFromLoadedAsset(TSharedPtr<FLipSyncModelCache::FCachedModelData>& ModelData)
{
    const FRuntimeMetaHumanLipSyncModule* RuntimeMetaHumanLipSyncModulePtr = static_cast<FRuntimeMetaHumanLipSyncModule*>(FModuleManager::Get().GetModule("RuntimeMetaHumanLipSync"));
    if (!RuntimeMetaHumanLipSyncModulePtr)
    {
        UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Cannot get the RuntimeMetaHumanLipSync module"));
        return false;
    }

    FByteBulkData* SelectedModelData = nullptr;

    if (GeneratorConfig.IsSet())
    {
        FSoftObjectPath LipSyncAssetPath = FSoftObjectPath(RuntimeMetaHumanLipSyncModulePtr->GetModelDataAssetPath());
        
        // Asset should already be loaded by StreamableManager
        TSoftObjectPtr<URealisticMetaHumanLipSyncModel> LipSyncModel(LipSyncAssetPath);
        URealisticMetaHumanLipSyncModel* LoadedModel = LipSyncModel.Get();
        
        if (!LoadedModel)
        {
            UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Failed to get the already loaded lip sync model"));
            return false;
        }

        SelectedModelData = LoadedModel->GetModelData(GeneratorConfig->ModelType);
    }
    else if (GeneratorConfigWithMood.IsSet())
    {
        FSoftObjectPath LipSyncAssetPath = FSoftObjectPath(RuntimeMetaHumanLipSyncModulePtr->GetMoodModelDataAssetPath());
        
        // Asset should already be loaded by StreamableManager
        TSoftObjectPtr<URealisticMetaHumanLipSyncMoodModel> LipSyncModel(LipSyncAssetPath);
        URealisticMetaHumanLipSyncMoodModel* LoadedModel = LipSyncModel.Get();
        
        if (!LoadedModel)
        {
            UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Failed to get the already loaded lip sync mood model"));
            return false;
        }

        SelectedModelData = LoadedModel->GetModelData();
    }

    if (!SelectedModelData || SelectedModelData->GetBulkDataSize() <= 0)
    {
        UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Failed to get model data"));
        return false;
    }

    // Copy data to cache
    ModelData->ModelDataSize = SelectedModelData->GetBulkDataSize();
    ModelData->ModelDataPtr = FMemory::Malloc(ModelData->ModelDataSize);
    SelectedModelData->GetCopy(&ModelData->ModelDataPtr, true);

    return true;
}

FString URealisticMetaHumanLipSyncGenerator::GetModelCacheKey() const
{
    FString CacheKey;
    
    if (GeneratorConfig.IsSet())
    {
        CacheKey = FString::Printf(TEXT("Standard_%d_%d_%d"), 
            (int32)GeneratorConfig->ModelType,
            GeneratorConfig->IntraOpThreads,
            GeneratorConfig->InterOpThreads);
    }
    else if (GeneratorConfigWithMood.IsSet())
    {
        CacheKey = FString::Printf(TEXT("Mood_%d_%d_%d_%d"), 
            GeneratorConfigWithMood->IntraOpThreads,
            GeneratorConfigWithMood->InterOpThreads,
            GeneratorConfigWithMood->LookaheadMs,
            (int32)GeneratorConfigWithMood->OutputType);
    }
    
    return CacheKey;
}

bool URealisticMetaHumanLipSyncGenerator::LoadModelDataToCache(TSharedPtr<FLipSyncModelCache::FCachedModelData>& ModelData)
{
    const FRuntimeMetaHumanLipSyncModule* RuntimeMetaHumanLipSyncModulePtr = static_cast<FRuntimeMetaHumanLipSyncModule*>(FModuleManager::Get().GetModule("RuntimeMetaHumanLipSync"));
    if (!RuntimeMetaHumanLipSyncModulePtr)
    {
        UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Cannot get the RuntimeMetaHumanLipSync module"));
        return false;
    }

    FByteBulkData* SelectedModelData = nullptr;

    if (GeneratorConfig.IsSet())
    {
        FSoftObjectPath LipSyncAssetPath = FSoftObjectPath(RuntimeMetaHumanLipSyncModulePtr->GetModelDataAssetPath());
        UAssetManager& AssetManager = UAssetManager::Get();

        FAssetData LipSyncAssetData;
        TSoftObjectPtr<URealisticMetaHumanLipSyncModel> LipSyncModel;
        if (!AssetManager.GetAssetDataForPath(LipSyncAssetPath, LipSyncAssetData))
        {
            UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Failed to get the lip sync model asset data"));
            return false;
        }
        
        LipSyncModel = TSoftObjectPtr<URealisticMetaHumanLipSyncModel>(FSoftObjectPath(LipSyncAssetPath));
        if (!LipSyncModel.LoadSynchronous())
        {
            UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Failed to get the lip sync model"));
            return false;
        }

        SelectedModelData = LipSyncModel->GetModelData(GeneratorConfig->ModelType);
    }
    else if (GeneratorConfigWithMood.IsSet())
    {
        FSoftObjectPath LipSyncAssetPath = FSoftObjectPath(RuntimeMetaHumanLipSyncModulePtr->GetMoodModelDataAssetPath());
        UAssetManager& AssetManager = UAssetManager::Get();

        FAssetData LipSyncAssetData;
        TSoftObjectPtr<URealisticMetaHumanLipSyncMoodModel> LipSyncModel;
        if (!AssetManager.GetAssetDataForPath(LipSyncAssetPath, LipSyncAssetData))
        {
            UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Failed to get the lip sync model asset data"));
            return false;
        }
        
        LipSyncModel = TSoftObjectPtr<URealisticMetaHumanLipSyncMoodModel>(FSoftObjectPath(LipSyncAssetPath));
        if (!LipSyncModel.LoadSynchronous())
        {
            UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Failed to get the lip sync model"));
            return false;
        }

        SelectedModelData = LipSyncModel->GetModelData();
    }

    if (!SelectedModelData || SelectedModelData->GetBulkDataSize() <= 0)
    {
        UE_LOG(LogRuntimeMetaHumanLipSync, Error, TEXT("Failed to get model data"));
        return false;
    }

    // Copy data to cache
    ModelData->ModelDataSize = SelectedModelData->GetBulkDataSize();
    ModelData->ModelDataPtr = FMemory::Malloc(ModelData->ModelDataSize);
    SelectedModelData->GetCopy(&ModelData->ModelDataPtr, true);

    return true;
}

bool URealisticMetaHumanLipSyncGenerator::InitializeOnnxSessionFromCache(TSharedPtr<FLipSyncModelCache::FCachedModelData> CachedModel)
{
#if PLATFORM_WINDOWS || PLATFORM_MAC || PLATFORM_LINUX || PLATFORM_IOS
    if (!CachedModel.IsValid() || !CachedModel->bIsValid)
    {
        return false;
    }

    // Create optimized session options
    Ort::SessionOptions SessionOptions;
    SessionOptions.SetGraphOptimizationLevel(ORT_ENABLE_ALL);
    SessionOptions.EnableMemPattern();
    SessionOptions.EnableCpuMemArena();

    // Configure thread settings (same logic as before)
    int32 FinalIntraOpThreads = [this]() -> int32
    {
        if (GeneratorConfig.IsSet()) return GeneratorConfig->IntraOpThreads;
        if (GeneratorConfigWithMood.IsSet()) return GeneratorConfigWithMood->IntraOpThreads;
        return 0;
    }();
    
    int32 FinalInterOpThreads = [this]() -> int32
    {
        if (GeneratorConfig.IsSet()) return GeneratorConfig->InterOpThreads;
        if (GeneratorConfigWithMood.IsSet()) return GeneratorConfigWithMood->InterOpThreads;
        return 0;
    }();

    if (FinalIntraOpThreads <= 0)
    {
        const int32 NumCores = FPlatformMisc::NumberOfCoresIncludingHyperthreads();
        FinalIntraOpThreads = FMath::Clamp(NumCores / 4, 1, 4);
    }

    if (FinalInterOpThreads <= 0)
    {
        const int32 NumCores = FPlatformMisc::NumberOfCoresIncludingHyperthreads();
        FinalInterOpThreads = FMath::Clamp(NumCores / 8, 1, 2);
    }

    SessionOptions.SetIntraOpNumThreads(FinalIntraOpThreads);
    SessionOptions.SetInterOpNumThreads(FinalInterOpThreads);

    // Create session from cached model data
    OrtSession = MakeUnique<Ort::Session>(*OrtEnvironment, CachedModel->ModelDataPtr, CachedModel->ModelDataSize, SessionOptions);

    return true;
#else
    return false;
#endif
}