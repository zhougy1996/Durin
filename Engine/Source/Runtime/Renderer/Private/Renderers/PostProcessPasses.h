#pragma once

#include "CoreMinimal.h"
#include "PipelineStateCache.h"
#include "RDG/RDGDefinitions.h"
#include "Renderers/ScreenPassTypes.h"
#include "Renderers/PostProcessMaterial.h"

#include "Shader/GlobalShader.h"
#include "RHIResources.h"
#include "RHIShaderParameters.h"
#include "RendererAPI.h"

namespace Durin
{
	class FMaterialRenderBinding;
	class FFullscreenGeometryResources;
	class FRHICommandListImmediate;
	class FScene;
	struct FSceneView;
	struct FSceneViewRect;
	struct FViewInfo;
	class FRDGBuilder;
	struct FMaterialSceneTextureBindings;
	struct FRDGTextureParameter;
	class FPostProcessVertexShader;
	class FCopySceneColorFragmentShader;
	class FFXAAFragmentShader;
	class FBloomFragmentShader;
	struct FPreparedBloom
	{
		RendererPrivate::TPreparedFullscreenPass<FBloomFragmentShader> Pass;
		FSamplerRHIRef Sampler;
	};

	class FMaterialShaderMap;
	class FMaterialShaderBindingLayout;
	struct FPreparedPostProcessMaterial
	{
		const FMaterialShaderBindingLayout* Layout = nullptr; // Pinned by ShaderMap.
		std::shared_ptr<const FMaterialShaderMap> ShaderMap;
		FShaderRHIRef Fragment;
		FShaderRHIRef Vertex;
		FVertexDeclarationRHIRef PipelineVertexDeclaration;
		FGraphicsPipelineStateInitializer PipelineInitializer;
		std::vector<FRHIShaderParameterResource> Bindings;
		std::vector<TRefCountPtr<FRHIResource>> Resources;
	};

	enum class EPostProcessOutputLoad { ClearView, ClearFamily, Load };

	struct FPreparedPostProcess
	{
		bool bClearFamilyOutput = false;
		TShaderMapRef<FPostProcessVertexShader> VertexShader;
		TShaderMapRef<FCopySceneColorFragmentShader> CopyFragmentShader;
		TShaderMapRef<FFXAAFragmentShader> FXAAFragmentShader;
		FVertexDeclarationRHIRef VertexDeclaration;
		FGraphicsPipelineStateInitializer PipelineInitializer;
		FSamplerRHIRef SceneColorSampler;
		std::shared_ptr<const FPreparedBloom> Bloom;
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
		RENDERER_API auto PrepareMaterial(FRHICommandListImmediate& Commands, const FFullscreenGeometryResources& Geometry,
			FPostProcessResources& Resources, const FSceneView& View, const FScene* Scene, const FMaterialRenderBinding* Proxy)
			-> std::shared_ptr<const FPreparedPostProcessMaterial>;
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
			EPixelFormat OutputFormat, EPostProcessOutputLoad OutputLoad, FPreparedPostProcess& Draw) -> bool;
		auto ConfigureDisplay(FPreparedPostProcess& Draw, bool FXAA, EPixelFormat Format, ERHIRenderTargetLoadAction Load) -> bool;
		auto AddBloomPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands, FFullscreenGeometryResources& FullscreenGeometry,
			const FPreparedPostProcess& Prepared, const FSceneView& View,
			FRDGTextureRef SceneColor)
			-> FRDGTextureSRVRef;
		auto DescribeSceneTargets(uint32 Width, uint32 Height)
			-> std::array<FRHITextureCreateDesc, 2>;
		auto Draw(FRHICommandListImmediate& CommandList, FFullscreenGeometryResources& FullscreenGeometry,
			FRDGTextureSRVRef SceneColor,
			const FPreparedPostProcess& Draw, const FSceneViewRect& OutputRect,
			const FSceneView& View, FRDGTextureSRVRef Bloom) -> void;
		auto DrawMaterial(FRHICommandListImmediate& Commands, FFullscreenGeometryResources& FullscreenGeometry,
			const FPreparedPostProcessMaterial& MaterialDraw, const FSceneView& View,
			const FMaterialSceneTextureBindings& SceneBindings,
			EPixelFormat Format, ERHIRenderTargetLoadAction Load) -> void;
	} // namespace PostProcess
} // namespace Durin
