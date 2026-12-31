#pragma once

#include "CoreMinimal.h"
#include "RHIEventName.h"
#include "RDG/RDGDefinitions.h"
#include "Renderers/ScreenPassTypes.h"
#include "Renderers/PostProcessMaterial.h"

#include "Shader/GlobalShader.h"
#include "RHIResources.h"
#include "RHIShaderParameters.h"
#include "RendererAPI.h"

namespace Durin
{
	class FFullscreenGeometryResources;
	class FRHICommandListImmediate;
	class FScene;
	struct FSceneView;
	struct FSceneViewRect;
	struct FViewInfo;
	class FRDGBuilder;
	class FPostProcessVertexShader;
	class FCopySceneColorFragmentShader;
	class FFXAAFragmentShader;
	class FBloomFragmentShader;

	class FMaterialShaderMap;
	struct FPreparedPostProcessMaterial
	{
		const FShaderParameterBindings* PassBindings = nullptr; // Pinned by ShaderMap.
		FRHIUniformBufferRange View;
		std::shared_ptr<const FMaterialShaderMap> ShaderMap;
		FShaderRHIRef Fragment;
		FShaderRHIRef Vertex;
		std::vector<FRHIShaderParameterResource> GeneratedBindings;
		std::vector<TRefCountPtr<FRHIResource>> Resources;
	};

	enum class EPostProcessOutputLoad { ClearView, ClearFamily, Load };

	struct FPreparedPostProcess
	{
		bool bClearFamilyOutput = false;
		std::variant<RendererPrivate::TGlobalScreenPass<FPostProcessVertexShader, FCopySceneColorFragmentShader>,
			RendererPrivate::TGlobalScreenPass<FPostProcessVertexShader, FFXAAFragmentShader>> Display;
		RendererPrivate::FScreenPassViewInfo Screen;
		ERHIRenderTargetLoadAction LoadAction = ERHIRenderTargetLoadAction::Clear;
		FSamplerRHIRef SceneColorSampler;
		TShaderMapRef<FBloomFragmentShader> Bloom;
		FPostProcessMaterialChain Visualization;
		FPostProcessMaterialChain BeforeBloom;
		std::shared_ptr<const FPreparedPostProcessMaterial> ReplacingTonemapper;
		FPostProcessMaterialChain AfterTonemapping;
		float ExposureScale = 1.f;
		bool bDisplayReferred = false;
		FVector2f DisplayRange{0.f, 1.f};
	};

	struct FPostProcessResources
	{
		FSamplerRHIRef SceneColorSampler;
		std::string MaterialDiagnostic;
	};

	namespace PostProcess
	{
		inline constexpr uint64 SceneTargetBytesPerPixel = 12;
		inline constexpr auto CalculateSceneTargetBytes(
			uint32 Width,
			uint32 Height) -> uint64
		{
			const uint64 Pixels = static_cast<uint64>(Width) * Height;
			return Pixels > std::numeric_limits<uint64>::max()
				/ SceneTargetBytesPerPixel
				? std::numeric_limits<uint64>::max()
				: Pixels * SceneTargetBytesPerPixel;
		}

		auto AddFamilyClearPass(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FFullscreenGeometryResources& FullscreenGeometry,
			std::span<const FViewInfo> Views, FRDGTextureRef Color, FRDGTextureRef Depth) -> bool;
		auto Prepare(FRHICommandListImmediate& Commands, FFullscreenGeometryResources& FullscreenGeometry,
			FPostProcessResources& Resources,
			const FViewInfo& View, const FScene* Scene,
			EPostProcessOutputLoad OutputLoad, FPreparedPostProcess& Draw) -> bool;
		auto ConfigureDisplay(FPreparedPostProcess& Draw, bool FXAA) -> bool;
		auto AddBloomPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
			const FPreparedPostProcess& Prepared, const FSceneView& View,
			FScreenPassTexture SceneColor)
			-> FRDGTextureSRVRef;
		auto DescribeSceneTargets(uint32 Width, uint32 Height)
			-> std::array<FRHITextureCreateDesc, 2>;
		auto AddDisplayPass(FRDGBuilder& Graph, FRHIEventNameView Name, FRHICommandListImmediate& Commands,
			const FPreparedPostProcess& Draw, const FScreenPassRenderTarget& Output, FRDGTextureRef SceneColor,
			FSceneViewRect BloomRect, FRDGTextureSRVRef Bloom) -> FRDGPassHandle;
	} // namespace PostProcess
} // namespace Durin
