// Georgy Treshchev 2025.

#pragma once

#include "CoreMinimal.h"
#include "UObject/Object.h"
#include "Tasks/Pipe.h"
#include "AudioResampler.h"
#include "SampleBuffer.h"
#include "Misc/EngineVersionComparison.h"
#include "Templates/Atomic.h"
#include "Misc/Optional.h"
#if PLATFORM_WINDOWS && !UE_VERSION_OLDER_THAN(5, 6, 0)
#include "NNEOnnxruntime.h"
#elif PLATFORM_WINDOWS || PLATFORM_MAC || PLATFORM_LINUX || PLATFORM_IOS
#include <onnxruntime_cxx_api.h>
#endif
#include "RealisticMetaHumanLipSyncGenerator.generated.h"

/**
 * Global cache system for sharing loaded lip sync models across multiple generator instances
 * Handles reference counting and automatic cleanup when models are no longer needed
 */
class FLipSyncModelCache
{
public:

    /**
     * Container for cached model data with reference counting
     */
    struct FCachedModelData
    {
        void* ModelDataPtr = nullptr;
        int64 ModelDataSize = 0;
        FString ModelKey;
        int32 ReferenceCount = 0;
        bool bIsValid = false;
        
        FCachedModelData() = default;
        
        ~FCachedModelData()
        {
            if (ModelDataPtr)
            {
                FMemory::Free(ModelDataPtr);
                ModelDataPtr = nullptr;
            }
        }
    };

    mutable FCriticalSection CacheMutex;
    TMap<FString, TSharedPtr<FCachedModelData>> CachedModels;

    /**
     * Get existing cached model or load new one using provided load function
     */
    TSharedPtr<FCachedModelData> GetOrLoadModel(const FString& ModelKey, TFunction<bool(TSharedPtr<FCachedModelData>&)> LoadFunction);

    /**
     * Release reference to cached model and cleanup if no more references
     */
    void ReleaseModel(const FString& ModelKey);

    /**
     * Clear all cached models (useful for cleanup)
     */
    void ClearCache();
};

/**
 * Model optimization levels for MetaHuman lip sync
 */
UENUM(BlueprintType, Category = "Runtime MetaHuman Lip Sync")
enum class ERealisticMetaHumanLipSyncModelType : uint8
{
    /** Original model - highest quality, highest CPU usage */
    Original UMETA(DisplayName = "Original (Highest Quality)"),
    
    /** Semi-optimized model - balanced quality and performance */
    SemiOptimized UMETA(DisplayName = "Semi-Optimized (Balanced)"),
    
    /** Highly optimized model - lowest CPU usage, may be less stable with noisy audio */
    HighlyOptimized UMETA(DisplayName = "Highly Optimized (Fastest)")
};

/**
 * Mood types for MetaHuman lip sync with mood support
 * Note: Values must match the model's expected mood indices
 */
UENUM(BlueprintType, Category = "Runtime MetaHuman Lip Sync")
enum class ERealisticMetaHumanLipSyncMood : uint8
{
    Neutral = 0 UMETA(DisplayName = "Neutral"),
    Happiness = 1 UMETA(DisplayName = "Happy"),
    Sadness = 2 UMETA(DisplayName = "Sad"),
    Disgust = 3 UMETA(DisplayName = "Disgust"),
    Anger = 4 UMETA(DisplayName = "Anger"),
    Surprise = 5 UMETA(DisplayName = "Surprise"),
    Fear = 6 UMETA(DisplayName = "Fear"),
    Confidence = 10 UMETA(DisplayName = "Confident"),
    Excitement = 14 UMETA(DisplayName = "Excited"),
    Boredom = 15 UMETA(DisplayName = "Bored"),
    Playfulness = 17 UMETA(DisplayName = "Playful"),
    Confusion = 19 UMETA(DisplayName = "Confused"),
};

/**
 * Output control types for mood-enabled models
 */
UENUM(BlueprintType, Category = "Runtime MetaHuman Lip Sync")
enum class ERealisticMetaHumanLipSyncOutputType : uint8
{
    /** Full face controls (81 controls) */
    FullFace UMETA(DisplayName = "Full Face"),
    
    /** Mouth-only controls (subset of face controls) */
    MouthOnly UMETA(DisplayName = "Mouth Only")
};

/**
 * Configuration structure for MetaHuman lip sync generator
 */
USTRUCT(BlueprintType)
struct FRealisticMetaHumanLipSyncConfig
{
    GENERATED_BODY()

    /**
     * Model type to use for lip sync generation
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Model Configuration")
    ERealisticMetaHumanLipSyncModelType ModelType = ERealisticMetaHumanLipSyncModelType::HighlyOptimized;

    /**
     * Number of threads for intra-op parallelism. 
     * Set to 0 to use automatic detection (1/4 of available cores, max 4).
     * Higher values may improve performance on multi-core systems but use more CPU.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Performance", meta = (ClampMin = "0", ClampMax = "16"))
    int32 IntraOpThreads = 0;

    /**
     * Number of threads for inter-op parallelism.
     * Set to 0 to use automatic detection (1/8 of available cores, max 2).
     * Usually kept low for real-time processing.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Performance", meta = (ClampMin = "0", ClampMax = "8"))
    int32 InterOpThreads = 0;

    FRealisticMetaHumanLipSyncConfig()
    {
        ModelType = ERealisticMetaHumanLipSyncModelType::HighlyOptimized;
        IntraOpThreads = 0;
        InterOpThreads = 0;
    }
};

/**
 * Configuration structure for MetaHuman lip sync generator (with mood)
 */
USTRUCT(BlueprintType)
struct FRealisticMetaHumanLipSyncMoodConfig
{
    GENERATED_BODY()

    /**
     * Number of threads for intra-op parallelism. 
     * Set to 0 to use automatic detection (1/4 of available cores, max 4).
     * Higher values may improve performance on multi-core systems but use more CPU.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Performance", meta = (ClampMin = "0", ClampMax = "16"))
    int32 IntraOpThreads = 0;

    /**
     * Number of threads for inter-op parallelism.
     * Set to 0 to use automatic detection (1/8 of available cores, max 2).
     * Usually kept low for real-time processing.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Performance", meta = (ClampMin = "0", ClampMax = "8"))
    int32 InterOpThreads = 0;

    /**
     * Lookahead in milliseconds for improved lip sync accuracy.
     * Higher values provide better synchronization but increase latency.
     * Must be divisible by 20 (frame size).
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Model Configuration", meta = (ClampMin = "20", ClampMax = "200"))
    int32 LookaheadMs = 80;

    /**
     * Output control type - full face or mouth only
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Model Configuration")
    ERealisticMetaHumanLipSyncOutputType OutputType = ERealisticMetaHumanLipSyncOutputType::FullFace;

    FRealisticMetaHumanLipSyncMoodConfig()
    {
        IntraOpThreads = 0;
        InterOpThreads = 0;
        LookaheadMs = 80;
        OutputType = ERealisticMetaHumanLipSyncOutputType::FullFace;
    }
};

/**
 * Loading state for lip sync models
 */
UENUM(BlueprintType, Category = "Runtime MetaHuman Lip Sync")
enum class ELipSyncModelLoadState : uint8
{
    NotLoaded,
    Loading,
    Loaded,
    Failed
};

/**
 * Delegate for model loading completion
 */
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnLipSyncModelLoaded, bool, bSuccess);

/**
 * Dedicated realistic (but slow) lip sync generator for MetaHuman characters
 */
UCLASS(BlueprintType)
class RUNTIMEMETAHUMANLIPSYNC_API URealisticMetaHumanLipSyncGenerator : public UObject
{
    GENERATED_BODY()
    
public:
    URealisticMetaHumanLipSyncGenerator();
    virtual ~URealisticMetaHumanLipSyncGenerator() override;

    /**
     * Create a new instance of the MetaHuman lip sync generator
     *
     * @param Config Configuration settings for the generator (optional)
     * @return Created MetaHuman lip sync generator
     */
    UFUNCTION(BlueprintCallable, meta = (AutoCreateRefTerm = "Config"), Category = "MetaHuman Lip Sync Generator")
    static URealisticMetaHumanLipSyncGenerator* CreateRealisticMetaHumanLipSyncGenerator(UPARAM(DisplayName = "Configuration") const FRealisticMetaHumanLipSyncConfig& Config);

    /**
     * Create a new instance of the MetaHuman lip sync generator with mood support
     *
     * @param Config Configuration settings for the generator (optional)
     * @return Created MetaHuman lip sync generator
     */
    UFUNCTION(BlueprintCallable, meta = (AutoCreateRefTerm = "Config"), Category = "MetaHuman Lip Sync Generator")
    static URealisticMetaHumanLipSyncGenerator* CreateRealisticMetaHumanLipSyncWithMoodGenerator(UPARAM(DisplayName = "Configuration") const FRealisticMetaHumanLipSyncMoodConfig& Config);

    /**
     * Processes raw PCM audio data to generate MetaHuman control values
     *
     * @param PCMData The raw PCM audio data to process
     * @param SampleRate The sample rate of the audio data
     * @param NumOfChannels The number of channels in the audio data
     */
    UFUNCTION(BlueprintCallable, Category = "MetaHuman Lip Sync Generator")
    void ProcessAudioData(TArray<float> PCMData, int32 SampleRate, int32 NumOfChannels);

    /**
     * Retrieves the current MetaHuman control values
     *
     * @return A map of control names to values
     */
    UFUNCTION(BlueprintCallable, Category = "MetaHuman Lip Sync Generator")
    TMap<FString, float> GetControlValues() const;

    void SetControlValues(TMap<FString, float> InValues);

    /**
     * Retrieves the names of the MetaHuman controls supported by the system
     *
     * @return An array of strings containing the names of the controls
     */
    UFUNCTION(BlueprintCallable, Category = "MetaHuman Lip Sync Generator")
    static TArray<FString> GetControlNames();

    /**
     * Sets the mood for generators that support mood (mood-enabled generators only)
     *
     * @param InMood The mood to set
     */
    UFUNCTION(BlueprintCallable, Category = "MetaHuman Lip Sync Generator")
    void SetMood(ERealisticMetaHumanLipSyncMood InMood);

    /**
     * Gets the current mood (mood-enabled generators only)
     *
     * @return The current mood
     */
    UFUNCTION(BlueprintCallable, Category = "MetaHuman Lip Sync Generator")
    ERealisticMetaHumanLipSyncMood GetMood() const;

    /**
     * Sets the mood intensity for generators that support mood (mood-enabled generators only)
     *
     * @param InMoodIntensity The mood intensity to set (0.0 to 1.0)
     */
    UFUNCTION(BlueprintCallable, Category = "MetaHuman Lip Sync Generator", meta = (ClampMin = "0.0", ClampMax = "1.0"))
    void SetMoodIntensity(float InMoodIntensity);

    /**
     * Gets the current mood intensity (mood-enabled generators only)
     *
     * @return The current mood intensity (0.0 to 1.0)
     */
    UFUNCTION(BlueprintCallable, Category = "MetaHuman Lip Sync Generator")
    float GetMoodIntensity() const;

    /**
     * Sets the lookahead in milliseconds for mood-enabled generators
     *
     * @param InLookaheadMs Lookahead in milliseconds (must be divisible by 20)
     */
    UFUNCTION(BlueprintCallable, Category = "MetaHuman Lip Sync Generator", meta = (ClampMin = "20", ClampMax = "200"))
    void SetLookaheadMs(int32 InLookaheadMs);

    /**
     * Gets the current lookahead in milliseconds for mood-enabled generators
     *
     * @return The current lookahead in milliseconds
     */
    UFUNCTION(BlueprintCallable, Category = "MetaHuman Lip Sync Generator")
    int32 GetLookaheadMs() const;

    /**
     * Sets the output type for mood-enabled generators
     *
     * @param InOutputType The output type to set
     */
    UFUNCTION(BlueprintCallable, Category = "MetaHuman Lip Sync Generator")
    void SetOutputType(ERealisticMetaHumanLipSyncOutputType InOutputType);

    /**
     * Gets the current output type for mood-enabled generators
     *
     * @return The current output type
     */
    UFUNCTION(BlueprintCallable, Category = "MetaHuman Lip Sync Generator")
    ERealisticMetaHumanLipSyncOutputType GetOutputType() const;

protected:
    /**
     * Configuration for this generator instance
     */
    TOptional<FRealisticMetaHumanLipSyncConfig> GeneratorConfig;

  /** Callback for when model loading completes */
    UPROPERTY(BlueprintAssignable)
    FOnLipSyncModelLoaded OnModelLoaded;
    
    /**
     * Configuration for this generator instance (with mood)
     */
    TOptional<FRealisticMetaHumanLipSyncMoodConfig> GeneratorConfigWithMood;

public:

    /**
     * Size of audio chunks processed in each inference step (in samples).
     * Default is 160 samples (10ms at 16kHz).
     * Smaller values provide more frequent updates but higher CPU usage.
     * Larger values reduce CPU load but may decrease lip sync responsiveness.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "MetaHuman Lip Sync Generator", meta = (ClampMin = "80", ClampMax = "1600"))
    int32 ProcessingChunkSize = 160;

    /**
     * Maximum size of the accumulated audio buffer in samples.
     * This prevents unbounded memory growth if processing can't keep up.
     * When exceeded, oldest audio data is discarded.
     */
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "MetaHuman Lip Sync Generator", meta = (ClampMin = "1600", ClampMax = "48000"))
    int32 MaxAccumulatedBufferSize = 16000; // 1 second at 16kHz

private:
#if PLATFORM_WINDOWS || PLATFORM_MAC || PLATFORM_LINUX || PLATFORM_IOS
    /** ONNX Runtime environment */
    TSharedPtr<Ort::Env> OrtEnvironment;
    
    /** ONNX Runtime session */
    TUniquePtr<Ort::Session> OrtSession;
#endif
    
    /** Model buffers */
    TArray<float> AudioBuffer;     // 1.0s of audio (16000 mono samples at 16kHz)
    TArray<float> CurveValues;     // 81 curve values
    TArray<float> KalmanBuffer;    // 81x81 Kalman filter state (for non-mood models)
    TArray<int64_t> Step;            // Step counter (for mood models)
    
    /** The current MetaHuman control values calculated from the audio data */
    TMap<FString, float> ControlValues;

    /** Data guard (mutex) for thread safety */
    mutable TSharedPtr<FCriticalSection> DataGuard;

    /** Task pipe for handling audio processing tasks */
    TUniquePtr<UE::Tasks::FPipe> AudioTaskPipe;

    /** Mood settings for mood-enabled models */
    ERealisticMetaHumanLipSyncMood CurrentMood = ERealisticMetaHumanLipSyncMood::Neutral;
    float CurrentMoodIntensity = 1.0f;
    int32 CurrentLookaheadMs = 80;
    ERealisticMetaHumanLipSyncOutputType CurrentOutputType = ERealisticMetaHumanLipSyncOutputType::FullFace;
    
    /** Initialize the ONNX model */
    bool InitializeModel();
    
    /** Process audio frame with ONNX model */
    bool ProcessFrameWithOnnx(const TArray<float>& AudioData);

    /** Process audio frame with ONNX model (mood version) */
    bool ProcessFrameWithOnnxMood(const TArray<float>& AudioData);
    
    /** Resample and convert audio data */
    static bool ResampleAudioData(Audio::FAlignedFloatBuffer& RAWData, int32 NumOfChannels, int32 SourceSampleRate, int32 DestinationSampleRate, Audio::FAlignedFloatBuffer& ResampledRAWData);

    /** Mixing RAW Data to a different number of channels */
    static bool MixChannelsRAWData(Audio::FAlignedFloatBuffer& RAWData, int32 SampleRate, int32 SourceNumOfChannels, int32 DestinationNumOfChannels, Audio::FAlignedFloatBuffer& RemixedRAWData);

    void* ModelDataPtr = nullptr;

    /** Accumulated audio buffer for processing - protected by DataGuard */
    TArray<float> AccumulatedAudioBuffer;

    /** Input buffer for mood models - protected by DataGuard */
    TArray<float> InputBuffer;

    /** Frame buffer for mood models (320 samples = 20ms at 16kHz) */
    TArray<float> FrameBuffer;

    /** Flag to track if the pipe is currently processing */
    TAtomic<bool> bIsPipeProcessing{false};

    /** Process accumulated audio data in the pipe */
    void ProcessAccumulatedAudio();

    /** Check if this generator is using mood-enabled model */
    bool IsMoodModelEnabled() const { return GeneratorConfigWithMood.IsSet(); }

    /** Get mouth-only control indices for filtering */
    static TArray<int32> GetMouthOnlyControlIndices();

    /** Filter control values based on output type */
    void FilterControlValues();

private:
    /** Async model loading state */
    ELipSyncModelLoadState ModelLoadState = ELipSyncModelLoadState::NotLoaded;
    
  
    /** Shared model cache instance */
    static TSharedPtr<FLipSyncModelCache> ModelCache;
    
    /** Current model cache key */
    FString CurrentModelKey;
    
    /** Flag to track if we're waiting for model load */
    TAtomic<bool> bWaitingForModelLoad{false};
    
    /** Initialize model asynchronously */
    void InitializeModelAsync(TFunction<void(bool)> OnComplete = nullptr);

    /** Load model binary data from already loaded asset into cache structure */
    bool LoadModelDataFromLoadedAsset(TSharedPtr<FLipSyncModelCache::FCachedModelData>& ModelData);
    
    /** Get cache key for current configuration */
    FString GetModelCacheKey() const;
    
    /** Initialize from cached model data */
    bool InitializeOnnxSessionFromCache(TSharedPtr<FLipSyncModelCache::FCachedModelData> CachedModel);

    /** Load model data into cache */
    bool LoadModelDataToCache(TSharedPtr<FLipSyncModelCache::FCachedModelData>& ModelData);

public:
    /**
     * Get the current model loading state
     */
    UFUNCTION(BlueprintCallable, Category = "MetaHuman Lip Sync Generator")
    ELipSyncModelLoadState GetModelLoadState() const { return ModelLoadState; }
    
    /**
     * Check if the model is ready for processing
     */
    UFUNCTION(BlueprintCallable, Category = "MetaHuman Lip Sync Generator")
    bool IsModelReady() const { return ModelLoadState == ELipSyncModelLoadState::Loaded; }
};