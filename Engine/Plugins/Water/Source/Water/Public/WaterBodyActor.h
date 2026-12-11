#pragma once

#include "CoreMinimal.h"
#include "Engine/Actor.h"
#include "WaterAPI.h"
#include "WaterBodyComponent.h"
#include "WaterBodyActor.gen.h"

namespace Durin
{
	DCLASS(DisplayName = "Ocean")
	class AOceanActor final : public AActor
	{
		GENERATED_BODY()
	public:
		WATER_API explicit AOceanActor(const FObjectInitializer& Initializer);
		auto GetWaterBody() const -> DOceanBodyComponent* { return Body.Get(); }
	private:
		DPROPERTY()
		TObjectPtr<DOceanBodyComponent> Body;
	};

	DCLASS(DisplayName = "Lake")
	class ALakeActor final : public AActor
	{
		GENERATED_BODY()
	public:
		WATER_API explicit ALakeActor(const FObjectInitializer& Initializer);
		auto GetWaterBody() const -> DLakeBodyComponent* { return Body.Get(); }
	private:
		DPROPERTY()
		TObjectPtr<DLakeBodyComponent> Body;
	};

	DCLASS(DisplayName = "River")
	class ARiverActor final : public AActor
	{
		GENERATED_BODY()
	public:
		WATER_API explicit ARiverActor(const FObjectInitializer& Initializer);
		auto GetWaterBody() const -> DRiverBodyComponent* { return Body.Get(); }
	private:
		DPROPERTY()
		TObjectPtr<DRiverBodyComponent> Body;
	};
}
