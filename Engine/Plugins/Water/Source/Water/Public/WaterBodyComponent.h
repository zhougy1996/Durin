#pragma once

#include "CoreMinimal.h"
#include "Components/SceneComponent.h"
#include "DObject/WeakObjectPtr.h"
#include "WaterAPI.h"
#include "WaterWaves.h"
#include "WaterBodyComponent.gen.h"

namespace Durin
{
	class DWaterBodyComponent;
	class DWaterSubsystem;
	struct FRiverShadingPatch;

	struct FWaterBodySample
	{
		const DWaterBodyComponent* Body = nullptr;
		FVector3 BasePosition{0};
		FVector3 BaseNormal{0, 0, 1};
		FVector3 SurfacePosition{0};
		FVector3 SurfaceNormal{0, 0, 1};
		FVector3 FlowVelocity{0};
	};

	DSTRUCT(ScriptType)
	struct FWaterBoundary
	{
		GENERATED_BODY()
		DPROPERTY(Edit, ScriptReadWrite)
		std::vector<FVector2> Vertices;
	};

	DSTRUCT(ScriptType)
	struct FWaterRiverPoint
	{
		GENERATED_BODY()
		DPROPERTY(Edit, ScriptReadWrite)
		FVector3 Position{0};
		DPROPERTY(Edit, ScriptReadWrite)
		double Width = 4;
		DPROPERTY(Edit, ScriptReadWrite)
		double Speed = 1;
	};

	DCLASS(Abstract)
	class DWaterBodyComponent : public DSceneComponent
	{
		GENERATED_BODY()
	public:
		WATER_API explicit DWaterBodyComponent(const FObjectInitializer& Initializer);
		auto GetPriority() const -> int32 { return Priority; }
		WATER_API auto SetPriority(int32 Value) -> void;
		WATER_API auto QueryBase(FVector2 WorldXY) const -> std::optional<FWaterBodySample>;
		WATER_API auto GetCoverageEdges() const -> std::vector<std::pair<FVector2, FVector2>>;
		virtual auto GetWaveSpectrum() const -> std::optional<FWaterWaveSpectrum> { return FWaterWaveSpectrum{}; }
		// Queries along world Z. The supplied time can also be used for a render snapshot.
		WATER_API auto QueryWater(FVector3 WorldPoint, double Seconds) const -> std::optional<FWaterBodySample>;
		WATER_API auto OnRegister() -> void override;
		WATER_API auto OnUnregister() -> void override;
		WATER_API auto PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void override;
	protected:
		virtual auto SampleBase(FVector2 LocalXY) const -> std::optional<FWaterBodySample> = 0;
		virtual auto GatherLocalEdges(std::vector<std::pair<FVector2, FVector2>>& Edges) const -> void = 0;
		WATER_API auto OnUpdateTransform() -> void override;
		auto InvalidateZone() const -> void;
	private:
		DPROPERTY(Edit)
		int32 Priority = 0;
		TWeakObjectPtr<DWaterSubsystem> RegisteredSubsystem;
	};

	DCLASS(Abstract)
	class DLevelWaterBodyComponent : public DWaterBodyComponent
	{
		GENERATED_BODY()
	public:
		WATER_API explicit DLevelWaterBodyComponent(const FObjectInitializer& Initializer);
		WATER_API auto SetWaveAsset(DWaterWaves* Value) -> void;
		WATER_API auto GetWaveSpectrum() const -> std::optional<FWaterWaveSpectrum> override;
		WATER_API auto OnRegister() -> void override;
		WATER_API auto OnUnregister() -> void override;
		WATER_API auto PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void override;
	private:
		auto BindWaveSource() -> void;
		auto UnbindWaveSource() -> void;
		TWeakObjectPtr<DWaterWaves> RegisteredWaveSource;
		FDelegateHandle WavesChanged;
		DPROPERTY(Edit)
		TObjectPtr<DWaterWaves> WaveSource;
	};

	DCLASS(DisplayName = "Ocean Body")
	class DOceanBodyComponent final : public DLevelWaterBodyComponent
	{
		GENERATED_BODY()
	public:
		WATER_API explicit DOceanBodyComponent(const FObjectInitializer& Initializer);
		WATER_API auto SetCoverage(FVector2 InExtent, std::vector<FWaterBoundary> InExclusions = {}) -> bool;
	private:
		auto SampleBase(FVector2 LocalXY) const -> std::optional<FWaterBodySample> override;
		auto GatherLocalEdges(std::vector<std::pair<FVector2, FVector2>>& Edges) const -> void override;
		DPROPERTY(Edit)
		FVector2 Extent{1024, 1024};
		DPROPERTY(Edit)
		std::vector<FWaterBoundary> Exclusions;
	};

	DCLASS(DisplayName = "Lake Body")
	class DLakeBodyComponent final : public DLevelWaterBodyComponent
	{
		GENERATED_BODY()
	public:
		WATER_API explicit DLakeBodyComponent(const FObjectInitializer& Initializer);
		WATER_API auto SetBoundary(FWaterBoundary Value) -> bool;
	private:
		auto SampleBase(FVector2 LocalXY) const -> std::optional<FWaterBodySample> override;
		auto GatherLocalEdges(std::vector<std::pair<FVector2, FVector2>>& Edges) const -> void override;
		DPROPERTY(Edit)
		FWaterBoundary Boundary;
	};

	DCLASS(DisplayName = "River Body")
	class DRiverBodyComponent final : public DWaterBodyComponent
	{
		GENERATED_BODY()
	public:
		WATER_API explicit DRiverBodyComponent(const FObjectInitializer& Initializer);
		WATER_API auto SetPoints(std::vector<FWaterRiverPoint> Value) -> bool;
		auto GetMouthBlendWidth() const -> double { return MouthBlendWidth; }
		auto GetBankEdges() const -> std::vector<std::pair<FVector2, FVector2>>;
		WATER_API auto PostLoad() -> void override;
		WATER_API auto PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void override;
		WATER_API auto PostEditUndo() -> void override;
		auto GetShadingPatch(FVector2 WorldXY, FRiverShadingPatch& Patch) const -> bool;
	private:
		struct FRiverTriangle
		{
			std::array<FVector3, 3> Positions;
			std::array<FVector3, 3> DistanceTimeSpeed;
			std::array<FVector2, 3> ShadingDirections;
			FVector3 FlowDirection;
		};

		auto GetRiverTriangles() const -> const std::vector<FRiverTriangle>&;
		auto FindRiverTriangle(FVector2 LocalXY, FVector3& Weights) const -> const FRiverTriangle*;
		auto SampleBase(FVector2 LocalXY) const -> std::optional<FWaterBodySample> override;
		auto GatherLocalEdges(std::vector<std::pair<FVector2, FVector2>>& Edges) const -> void override;
		// Open piecewise-linear spline. Width and downstream speed interpolate along each segment.
		DPROPERTY(Edit)
		std::vector<FWaterRiverPoint> Points;
		// World-space distance over which an ocean-contact edge feathers into the river.
		DPROPERTY(Edit)
		double MouthBlendWidth = 0;
		// Owner-thread, local-space geometry. An empty result also stays cached.
		mutable std::optional<std::vector<FRiverTriangle>> RiverTriangles;
	};
}
