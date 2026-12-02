#pragma once

#include "CoreMinimal.h"
#include "Renderers/MeshPassProcessor.h"

#include "Renderers/SceneRendererProfiling.h"

#include "Misc/CoreTypes.h"
#include "RendererAPI.h"
#include "Renderers/MeshRenderPreparationCommon.h"

namespace Durin
{
	class FStaticMeshSectionResourceContext;
	enum class EStaticMeshSectionResourcePolicy : uint8;
	class FGBufferRenderer;
	enum class EGBufferLayout : uint8;
	class FInstanceCullingContext;
	class FScene;
	class FRendererResourceCoordinator;
	namespace RendererPrivate { class FSurfaceMaterialResources; }
	class FRHICommandListImmediate;
	class FRHICommandList;
	struct FStaticMeshRenderObservations;
	struct FPreparedStaticMeshView;
	struct FResolvedStaticMeshView;
	namespace RendererPrivate { struct FMeshPassPipeline; class FMeshPassProcessor; }
	struct FResolvedMeshDrawRecord;
	struct FPreparedStaticMeshDraw;
	struct FPreparedStaticMeshPrimitive;
	struct FMaterialRenderData;
	enum class ERasterMode : uint8;
	enum class ERenderMode : uint8;
	struct FRHIUniformBufferRange;
	struct FSceneView;
	enum class EMeshBasePass : uint8;

	// Owns StaticMesh shaders, material pipelines, and proxy draw submission.
	class FStaticMeshRenderer final
	{
	public:
		auto SupportsPersistentDraws() const -> bool;
		static auto SelectGBufferLayout(const FPreparedStaticMeshView& View) -> EGBufferLayout;
		auto PrepareGBufferPipelines_RenderThread(FGBufferRenderer& GBuffer, const FPreparedStaticMeshView& PreparedView,
			FResolvedStaticMeshView& ResolvedView, EGBufferLayout Layout) -> bool;
		FStaticMeshRenderer(
			FRendererResourceCoordinator& InCoordinator,
			RendererPrivate::FSurfaceMaterialResources& InSurfaceMaterials
		);
		~FStaticMeshRenderer();
		// Pure recording over prepared immutable resources; counters belong to the caller.
		RENDERER_API static auto RecordShadow(FRHICommandList& CommandList,
			const FPreparedStaticMeshView& PreparedView, const FResolvedStaticMeshView& ResolvedView)
			-> FStaticMeshRenderObservations;

		FStaticMeshRenderer(const FStaticMeshRenderer&) = delete;
		auto operator=(const FStaticMeshRenderer&)
			-> FStaticMeshRenderer& = delete;

		auto PrepareResources_RenderThread(FRHICommandListImmediate& CommandList,
			const FPreparedStaticMeshView& PreparedView, FResolvedStaticMeshView& ResolvedView,
			bool bPrepareLitOpaqueForward, FStaticMeshSectionResourceContext* ResourceContext = nullptr)
			-> FGeometryResolutionResult;
		auto PrepareHybridRetainedResources_RenderThread(
			const FPreparedStaticMeshView& PreparedView,
			FResolvedStaticMeshView& ResolvedView
		) -> bool;
		auto PrepareShadowResources_RenderThread(FRHICommandListImmediate& CommandList,
			const FPreparedStaticMeshView& PreparedView, FResolvedStaticMeshView& ResolvedView,
			FStaticMeshSectionResourceContext* ResourceContext = nullptr) -> FGeometryResolutionResult;
		auto ExecutePass_RenderThread(FRHICommandListImmediate& CommandList, FResolvedStaticMeshView& ResolvedView,
			RendererPrivate::FMeshPassKey Pass, EMeshBasePass Bucket, const FSceneView& View) -> void;
		auto ExecutePreparedDraw_RenderThread(
			FRHICommandListImmediate& CommandList, const FPreparedStaticMeshDraw& Draw, FResolvedStaticMeshView& ResolvedView, RendererPrivate::FMeshPassKey Pass, FMeshDrawCommandStateCache* BindingGroup = nullptr
		) -> void;
		auto FinalizeExecution_RenderThread(FResolvedStaticMeshView& ResolvedView)
			-> void;
		auto ExecuteGBuffer_RenderThread(
			FRHICommandListImmediate& CommandList,
			FResolvedStaticMeshView& ResolvedView,
			const FSceneView& View,
			const RendererPrivate::FMeshDrawCommandOverrideArgs& OverrideArgs = {}
		) -> FGeometryExecutionResult;
		auto ReleaseResources_RenderThread() -> void;

		enum class EUniformPreparation : uint8 { Complete, Partial, Failed };
		struct FCommandPreparation
		{
			bool bProductionDeferred = false;
			bool bGBuffer = false;
			bool bShadow = false;
		};
		struct FCommandPreparationResult
		{
			EUniformPreparation Uniforms;
			bool bBindingsReady;
			auto IsComplete() const -> bool { return Uniforms == EUniformPreparation::Complete && bBindingsReady; }
		};
		auto CheckDrawCommands_RenderThread(FRHICommandListImmediate& Commands, FScene* Scene, const FSceneView& View,
			const FPreparedStaticMeshView& Prepared, FResolvedStaticMeshView& Resolved, const FCommandPreparation& Options)
			-> FCommandPreparationResult;
		auto BindDrawCommands_RenderThread(FRHICommandListImmediate& Commands, FScene* Scene, const FSceneView& View,
			const FPreparedStaticMeshView& Prepared, FResolvedStaticMeshView& Resolved, const FCommandPreparation& Options,
			const FRHIUniformBufferRange& Lighting = {}, FRHIStorageBufferRange LocalLights = {})
			-> FCommandPreparationResult;

	private:
		auto CheckDrawResources_RenderThread(FRHICommandListImmediate& Commands, RendererPrivate::FMeshDrawCommandBindingCache& BindingCache,
			const FPreparedStaticMeshView& PreparedView, FResolvedStaticMeshView& ResolvedView) -> bool;
		auto BindDrawPasses_RenderThread(FRHICommandListImmediate& Commands, RendererPrivate::FMeshDrawCommandBindingCache& BindingCache,
			const FPreparedStaticMeshView& PreparedView, FResolvedStaticMeshView& ResolvedView,
			const FRHIUniformBufferRange& Lighting, FRHIStorageBufferRange LocalLights = {}) -> bool;
		auto PrepareUniforms_RenderThread(FRHICommandListImmediate& CommandList,
			FScene* Scene, const FSceneView& View, const FPreparedStaticMeshView& PreparedView,
			FResolvedStaticMeshView& ResolvedView, RendererPrivate::FMeshDrawCommandBindingCache& BindingCache, const FCommandPreparation& Options) -> EUniformPreparation;

		friend class FPrimitiveSceneInfo;
		friend class RendererPrivate::FMeshPassProcessor;
		auto PrepareSectionResources_RenderThread(const FPreparedStaticMeshPrimitive* Primitive,
			const FPreparedStaticMeshDraw& Draw, FResolvedMeshDrawRecord& Record,
			EStaticMeshSectionResourcePolicy Policy, FStaticMeshSectionResourceContext* ResourceContext) -> bool;
		auto EnsureMaterialSamplers_RenderThread(
			const FMaterialRenderData& Material
		) -> bool;
		auto EnsureSectionResources_RenderThread(
			const FPreparedStaticMeshPrimitive& Primitive,
			const FPreparedStaticMeshDraw& Item,
			std::shared_ptr<const RendererPrivate::FMeshPassPipeline>& OutPipeline,
			const RendererPrivate::FMeshPassProcessor& Processor
		) -> bool;
		struct FState;

		FRendererResourceCoordinator& Coordinator;
		RendererPrivate::FSurfaceMaterialResources& SurfaceMaterials;
		std::unique_ptr<FState> State;
	};
} // namespace Durin
