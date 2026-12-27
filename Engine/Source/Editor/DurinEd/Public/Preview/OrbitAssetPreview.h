#pragma once

#include "CoreMinimal.h"

#include "DurinEdAPI.h"
#include "Math/Box.h"
#include "Preview/AssetPreviewHost.h"

namespace Durin
{
	// Deterministic camera state shared by previews that orbit an asset's bounds.
	class FOrbitAssetPreviewController final
	{
	public:
		DURINED_API auto FrameBounds(const FBox& Bounds) -> bool;
		DURINED_API auto FrameSphere(const FVector3& Center, double Radius, double ScreenFraction) -> bool;
		// Zoom factors are relative to the last fitted view.
		DURINED_API auto SetZoomRange(double Minimum, double Maximum) -> void;
		DURINED_API auto Orbit(float DeltaX, float DeltaY) -> void;
		DURINED_API auto Pan(float DeltaX, float DeltaY) -> void;
		DURINED_API auto Zoom(float WheelDelta) -> void;
		DURINED_API auto Reset() -> void;
		DURINED_API auto ApplyInput(const FAssetPreviewViewportInput& Input) -> void;

		auto GetTarget() const -> const FVector3& { return Target; }
		auto GetDistance() const -> double { return Distance; }
		DURINED_API auto GetViewDistance(double Aspect) const -> double;
		auto GetYawDegrees() const -> double { return YawDegrees; }
		auto GetPitchDegrees() const -> double { return PitchDegrees; }

	private:
		auto SetFrame(const FVector3& Center, double Radius, double FitDistance) -> bool;
		FVector3 FramedTarget{0.0};
		double FramedDistance = 4.0;
		double FramedRadius = 0.0;
		double MinZoom = 0.0;
		double MaxZoom = std::numeric_limits<double>::infinity();
		FVector3 Target{0.0};
		double Distance = 4.0;
		double YawDegrees = -45.0;
		double PitchDegrees = 25.0;
	};

	// Standard reversed-Z perspective viewport for orbiting bounded assets.
	class FOrbitAssetPreviewViewportClient final : public FAssetPreviewViewportClient
	{
	public:
		DURINED_API auto CalcSceneViewInitOptions(uint32 Width, uint32 Height, FSceneViewInitOptions& OutView) const -> bool override;
		auto GetController() -> FOrbitAssetPreviewController& { return Controller; }
		auto GetController() const -> const FOrbitAssetPreviewController& { return Controller; }

		DURINED_API auto SetWireframe(bool bWireframe) -> void;
		DURINED_API auto IsWireframe() const -> bool;
		DURINED_API auto SetLit(bool bLit) -> void;
		DURINED_API auto IsLit() const -> bool;

	private:
		FOrbitAssetPreviewController Controller;
	};
}
