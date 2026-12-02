#pragma once

#include "CoreMinimal.h"

#include "IRendererModule.h"
#include "Renderers/GBufferRenderer.h"
#include "Renderers/VolumetricCloudSpatialRenderer.h"

namespace Durin
{
	enum class EScenePassStatus : uint8
	{
		NotRequested,
		Complete,
		Failed
	};

	struct FDirectionalShadowPassResult
	{
		EScenePassStatus Status = EScenePassStatus::NotRequested;

		[[nodiscard]] auto IsComplete() const -> bool
		{
			return Status == EScenePassStatus::Complete;
		}
	};

	struct FGBufferPassResult
	{
		EScenePassStatus Status = EScenePassStatus::NotRequested;
		bool bRenderedGeometry = false;

		[[nodiscard]] auto IsComplete() const -> bool
		{
			return Status == EScenePassStatus::Complete;
		}
	};

	struct FGroundTruthAmbientOcclusionPassResult
	{
		EScenePassStatus Status = EScenePassStatus::NotRequested;
		bool bRawDiagnosticUsesScratch = false;

		[[nodiscard]] auto IsComplete() const -> bool
		{
			return Status == EScenePassStatus::Complete;
		}
	};

	struct FContactShadowVisibilityPassResult
	{
		EScenePassStatus Status = EScenePassStatus::NotRequested;
		bool bDebug = false;

		[[nodiscard]] auto IsComplete() const -> bool
		{
			return Status == EScenePassStatus::Complete;
		}
	};

	struct FVolumetricCloudShadowPassResult
	{
		EScenePassStatus Status = EScenePassStatus::NotRequested;

		[[nodiscard]] auto IsComplete() const -> bool
		{
			return Status == EScenePassStatus::Complete;
		}
	};

	struct FIsolatedDeferredPassResult
	{
		bool bOutputValid = false;
	};


	struct FVolumetricCloudSpatialPassResult
	{
		EScenePassStatus Status = EScenePassStatus::NotRequested;
		FVolumetricCloudSpatialRenderer::ERoute Route =
			FVolumetricCloudSpatialRenderer::ERoute::Disabled;
	};

	struct FSceneColorPassResult
	{
		ERenderViewResult Result = ERenderViewResult::RendererResourcesUnavailable;

		[[nodiscard]] auto IsSuccess() const -> bool
		{
			return Result == ERenderViewResult::Success;
		}
	};

} // namespace Durin
