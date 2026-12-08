// Georgy Treshchev 2025.

#pragma once

#include "CoreMinimal.h"
#include "UObject/Object.h"
#include "Serialization/BulkData.h"
#include "RealisticMetaHumanLipSyncMoodModel.generated.h"

enum class ERealisticMetaHumanLipSyncModelType : uint8;

/**
 * Realistic MetaHuman-only lip sync model
 */
UCLASS()
class RUNTIMEMETAHUMANLIPSYNC_API URealisticMetaHumanLipSyncMoodModel : public UObject
{
	GENERATED_BODY()

public:
	/** Original model (best quality, highest CPU usage) */
	FByteBulkData Model;

	FByteBulkData* GetModelData();

	//~ Begin UObject Interface
	virtual void Serialize(FArchive& Ar) override;
	//~ End UObject Interface
};