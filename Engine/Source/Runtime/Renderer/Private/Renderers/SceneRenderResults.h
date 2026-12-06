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
