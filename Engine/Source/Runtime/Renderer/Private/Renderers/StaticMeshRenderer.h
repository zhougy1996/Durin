#pragma once

#include "CoreMinimal.h"
#include "Renderers/MeshPassProcessor.h"

#include "Renderers/SceneRendererProfiling.h"

#include "Misc/CoreTypes.h"
#include "RendererAPI.h"
#include "Renderers/MeshRenderPreparationCommon.h"

namespace Durin
{
	class FGPUSceneDynamicContext;
	class FInstanceCullingContext;
	class FScene;
	namespace RendererPrivate { class FSurfaceMaterialResources; }
	class FRHICommandListImmediate;
	class FRHICommandList;
	struct FStaticMeshRenderObservations;
	struct FPreparedStaticMeshView;
	struct FInstanceCullingDrawParams;
	struct FResolvedStaticMeshView;
	namespace RendererPrivate { struct FMeshPassShaderBindings; class FMeshPassProcessor; }
	struct FPreparedStaticMeshDraw;
	struct FPreparedStaticMeshPrimitive;
	struct FMaterialRenderData;
	enum class ERasterMode : uint8;
	enum class ERenderMode : uint8;
	struct FRHIUniformBufferRange;
	struct FSceneView;
	enum class EMeshBasePass : uint8;

	// Selects scene commands and prepares frame-local draws for uncached passes.
	class FStaticMeshRenderer final
	{
	public:
		explicit FStaticMeshRenderer(RendererPrivate::FSurfaceMaterialResources& InSurfaceMaterials)
			: SurfaceMaterials(InSurfaceMaterials) {}
		// Pure recording over prepared immutable resources; counters belong to the caller.
		static auto RecordShadow(FRHICommandList& CommandList, FResolvedStaticMeshView& ResolvedView,
			const FInstanceCullingDrawParams& PassParameters) -> void;

		FStaticMeshRenderer(const FStaticMeshRenderer&) = delete;
		auto operator=(const FStaticMeshRenderer&)
			-> FStaticMeshRenderer& = delete;

		auto ExecutePass_RenderThread(FRHICommandListImmediate& CommandList, FResolvedStaticMeshView& ResolvedView,
			RendererPrivate::EMeshPipelinePass Pass, EMeshBasePass Bucket, const FSceneView& View, const FInstanceCullingDrawParams* PassParameters = nullptr) -> void;
		auto ExecutePreparedDraw_RenderThread(
			FRHICommandListImmediate& CommandList, const FPreparedStaticMeshDraw& Draw, FResolvedStaticMeshView& ResolvedView, RendererPrivate::EMeshPipelinePass Pass, FMeshDrawCommandStateCache* BindingGroup = nullptr, const FInstanceCullingDrawParams* PassParameters = nullptr
		) -> void;
		auto FinalizeExecution_RenderThread(FResolvedStaticMeshView& ResolvedView)
			-> void;
		auto ExecuteGBuffer_RenderThread(
			FRHICommandListImmediate& CommandList,
			FResolvedStaticMeshView& ResolvedView,
			const FSceneView& View,
			FRHIParallelRenderPassRef CompletePass,
			const RendererPrivate::FMeshDrawCommandOverrideArgs& OverrideArgs = {}
		) -> void;

		enum class EUniformPreparation : uint8 { Complete, Partial, Failed };
		struct FCommandPreparationResult
		{
			EUniformPreparation Uniforms;
			bool bBindingsReady;
			auto IsComplete() const -> bool { return Uniforms == EUniformPreparation::Complete && bBindingsReady; }
		};
		enum class EViewPasses : uint8 { Receiver, ReceiverWithGBuffer, Shadow };
		auto PrepareDrawCommands_RenderThread(FRHICommandListImmediate& Commands, FScene* Scene,
			const FPreparedStaticMeshView& Prepared, FResolvedStaticMeshView& Resolved, const FGPUSceneDynamicContext& ExpectedContext, EViewPasses Passes)
			-> FCommandPreparationResult;

	private:
		enum class EMaterialGroup : uint8 { Unused, Requested, Failed };
		auto PrepareUniforms_RenderThread(FScene* Scene, const FPreparedStaticMeshView& PreparedView,
			FResolvedStaticMeshView& ResolvedView, std::span<EMaterialGroup> Groups) -> EUniformPreparation;
		auto BindDrawPasses_RenderThread(FScene* Scene, const FPreparedStaticMeshView& PreparedView,
			FResolvedStaticMeshView& ResolvedView, std::span<const EMaterialGroup> Groups) -> bool;

		RendererPrivate::FSurfaceMaterialResources& SurfaceMaterials;
	};
} // namespace Durin
