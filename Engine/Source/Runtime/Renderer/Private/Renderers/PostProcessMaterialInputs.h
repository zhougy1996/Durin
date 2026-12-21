#pragma once

#include "CoreMinimal.h"
#include "Renderers/MaterialSceneTextures.h"
#include "RendererAPI.h"

namespace Durin
{
	enum class EPostProcessMaterialInput : uint32
	{
		SceneColor = 0,
		SeparateTranslucency = 1,
		CombinedBloom = 2,
		PreTonemapHDRColor = 2,
		PostTonemapHDRColor = 3,
		Velocity = 4,
	};

	enum class EPostProcessMaterialInputContext : uint8 { Scene, ReplaceTonemap, AfterTonemap };

	struct FScreenPassRenderTarget : FScreenPassTexture
	{
		ERHIRenderTargetLoadAction LoadAction = ERHIRenderTargetLoadAction::Load;
	};

	struct FPostProcessMaterialInputs
	{
		FMaterialSceneTextureInputs SceneTextures;
		FScreenPassRenderTarget OverrideOutput;
		EPixelFormat OutputFormat = EPixelFormat::Unknown;
		bool bAllowSceneColorInputAsOutput = true;
		EPostProcessMaterialInputContext Context = EPostProcessMaterialInputContext::Scene;

		auto SetInput(EPostProcessMaterialInput Input, FScreenPassTexture Texture) -> void;
		auto GetInput(EPostProcessMaterialInput Input) const -> FScreenPassTexture;
		auto GetSceneColorOutput() const -> FScreenPassTexture { return GetInput(EPostProcessMaterialInput::SceneColor); }
		RENDERER_API auto Validate(FRDGBuilder& Graph) const -> bool;
		RENDERER_API auto ReturnUntouchedSceneColorForPostProcessing(FRDGBuilder& Graph) const -> FScreenPassTexture;
	};

	inline auto FPostProcessMaterialInputs::SetInput(EPostProcessMaterialInput Input, FScreenPassTexture Texture) -> void
	{
		switch (Input)
		{
		case EPostProcessMaterialInput::SceneColor: SceneTextures.PostProcessInput0 = Texture; break;
		case EPostProcessMaterialInput::CombinedBloom: SceneTextures.PostProcessInput2 = Texture; break;
		case EPostProcessMaterialInput::PostTonemapHDRColor: SceneTextures.PostProcessInput3 = Texture; break;
		default: requiref(false, "Unsupported post-process material input");
		}
	}

	inline auto FPostProcessMaterialInputs::GetInput(EPostProcessMaterialInput Input) const -> FScreenPassTexture
	{
		switch (Input)
		{
		case EPostProcessMaterialInput::SceneColor: return SceneTextures.PostProcessInput0.value_or(FScreenPassTexture{});
		case EPostProcessMaterialInput::CombinedBloom: return SceneTextures.PostProcessInput2.value_or(FScreenPassTexture{});
		case EPostProcessMaterialInput::PostTonemapHDRColor: return SceneTextures.PostProcessInput3.value_or(FScreenPassTexture{});
		default: return {};
		}
	}
}
