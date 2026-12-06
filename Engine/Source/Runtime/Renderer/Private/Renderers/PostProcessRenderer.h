#pragma once

#include "CoreMinimal.h"
#include "PipelineStateCache.h"
#include "RDG/RDGDefinitions.h"
#include "Renderers/ScreenPassTypes.h"

#include "Shader/GlobalShader.h"
#include "RHIResources.h"
#include "RHIShaderParameters.h"
#include "Materials/MaterialRenderTypes.h"

namespace Durin
{
	class FFullscreenGeometryResources;
	class FRendererResourceCoordinator;
	class FRHICommandListImmediate;
	class FScene;
	struct FSceneViewRenderOptions;
	struct FSceneView;
	struct FViewInfo;
	class FRDGBuilder;
	struct FMaterialSceneTexturePassParameters;
	struct FMaterialSceneTextureBindings;
	class FRDGParameterResolver;
	struct FRDGTextureParameter;
	struct FSceneColorGraphOutput;
	class FPostProcessVertexShader;
	class FCopySceneColorFragmentShader;
	class FFXAAFragmentShader;
	class FBloomFragmentShader;
	struct FPreparedBloom
	{
		RendererPrivate::TPreparedFullscreenPass<FBloomFragmentShader> Pass;
		FSamplerRHIRef Sampler;
	};

	class FPostProcessMaterialFallbackShader;
	struct FPreparedPostProcessMaterial
	{
		FMaterialRenderData Material;
		TShaderMapRef<FPostProcessMaterialFallbackShader> FallbackShader;
		FGraphicsPipelineStateInitializer FallbackPipeline;
		FShaderRHIRef Fragment;
		FShaderRHIRef Vertex;
		FVertexDeclarationRHIRef PipelineVertexDeclaration;
		FGraphicsPipelineStateInitializer PipelineInitializer;
		std::vector<FRHIShaderParameterResource> Bindings;
		std::vector<TRefCountPtr<FRHIResource>> Resources;
		bool bFailSceneTextureView = false;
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
		std::shared_ptr<const FPreparedPostProcessMaterial> Material;
	};

	// Owns post-process shaders and output pipelines while recording into
	// caller-provided scene targets.
	class FPostProcessRenderer final
	{
	public:
		static constexpr uint64 SceneTargetBytesPerPixel = 12;
		static constexpr uint64 MaximumRetainedSceneTargetBytes =
			96ull * 1024ull * 1024ull;
		static constexpr auto CalculateSceneTargetBytes(
			uint32 Width,
			uint32 Height) -> uint64
		{
			const uint64 Pixels = static_cast<uint64>(Width) * Height;
			return Pixels > std::numeric_limits<uint64>::max()
				/ SceneTargetBytesPerPixel
				? std::numeric_limits<uint64>::max()
				: Pixels * SceneTargetBytesPerPixel;
		}

		FPostProcessRenderer(
			FRendererResourceCoordinator& InCoordinator,
			FFullscreenGeometryResources& InFullscreenGeometry);
		~FPostProcessRenderer();

		FPostProcessRenderer(const FPostProcessRenderer&) = delete;
		auto operator=(const FPostProcessRenderer&)
			-> FPostProcessRenderer& = delete;

		auto AddFamilyClearPass(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
			std::span<const FViewInfo> Views, FRDGTextureRef Color, FRDGTextureRef Depth) -> bool;
		auto Prepare_RenderThread(FRHICommandListImmediate& Commands, const FViewInfo& View, const FScene* Scene,
			const FSceneViewRenderOptions& Options, EPixelFormat OutputFormat, EPostProcessOutputLoad OutputLoad, FPreparedPostProcess& Draw) -> bool;
		auto AddBloomPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
			const std::shared_ptr<const FPreparedBloom>& Draw, const FSceneView& View,
			const FSceneColorGraphOutput& SceneColor)
			-> FRDGTextureSRVRef;
		static auto DescribeSceneTargets(uint32 Width, uint32 Height)
			-> std::array<FRHITextureCreateDesc, 2>;
		auto Draw_RenderThread(
			FRHICommandListImmediate& CommandList,
			FRDGTextureSRVRef SceneColor, FRHITexture* Output,
			const FPreparedPostProcess& Draw, const FClearValueBinding& ClearColor,
			bool bPresentOutput, const FSceneView& View, FRDGTextureSRVRef Bloom) -> void;
		auto DrawMaterial_RenderThread(FRHICommandListImmediate& Commands,
			const FPreparedPostProcessMaterial& MaterialDraw, const FSceneView& View,
			const FMaterialSceneTextureBindings& SceneBindings, const FMaterialSceneTexturePassParameters& SceneInputs, const FRDGParameterResolver& Resolver) -> void;
		auto ReleaseResources_RenderThread() -> void;

	private:
		auto PrepareBloom_RenderThread(const FSceneView& View, FPreparedPostProcess& Draw) -> void;
		auto PrepareMaterial_RenderThread(FRHICommandListImmediate& Commands, const FViewInfo& View, const FScene* Scene)
			-> std::shared_ptr<const FPreparedPostProcessMaterial>;
		struct FState;

		FRendererResourceCoordinator& Coordinator;
		FFullscreenGeometryResources& FullscreenGeometry;
		std::unique_ptr<FState> State;
	};
} // namespace Durin
