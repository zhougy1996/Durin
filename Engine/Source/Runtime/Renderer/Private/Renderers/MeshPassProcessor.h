#pragma once

#include "CoreMinimal.h"
#include "Containers/InlineAllocator.h"
#include "Renderers/GraphicsMinimalPipelineState.h"
#include "Renderers/MeshDrawCommand.h"
#include "Renderers/CachedMeshDrawCommandInfo.h"
#include "Renderers/MeshDrawCommandMetadata.h"
#include "Tasks/Task.h"
#include "CoreGlobals.h"
#include "Materials/MaterialInterface.h"
#include "PipelineStateCache.h"
#include "Misc/Build.h"
#include "Misc/EnumClassFlags.h"
#include "Renderers/MeshDrawCommandSubmission.h"
#include "Renderers/MeshDrawCommandStats.h"
#include "PSOPrecacheMaterial.h"
#include "Renderers/GPUSceneRendering.h"
#include "Renderers/InstanceCullingContext.h"
#include "Renderers/MeshPassTypes.h"
#include "Renderers/MeshRenderPreparationCommon.h"
#include "Renderers/MeshDrawCommandPassSet.h"
#include "RendererAPI.h"
#include "Shader/MaterialShader.h"
#include "VertexFactory.h"
#include "Renderers/SurfaceMaterial.h"

namespace Durin
{
	class FPrimitiveSceneInfo;
}

namespace Durin::RendererPrivate
{
	struct FStaticMeshCommandBuildContext;
	// Submission-scoped resources, never inserted into a retained command.
	struct FMeshDrawCommandOverrideArgs
	{
		uint64 InstanceIdByteOffset = 0;
		FRHIBuffer* IndirectArgsBuffer = nullptr;
		uint64 IndirectArgsByteOffset = 0;
		uint64 IndirectArgsByteSize = 0;
		const FInstanceCullingDrawParams* PassParameters = nullptr;
		std::span<const FRHIUniformBufferRange> SourceUniforms;
	};
	struct FMeshDrawCommandSceneArgs
	{
		FRHIBuffer* IndirectArgsBuffer = nullptr;
		uint32 PrimitiveIdOffset = INDEX_NONE_U32;
		uint64 InstanceIdByteOffset = 0;
		uint64 IndirectArgsByteOffset = 0;
		uint32 NumInstances = 0; // Zero preserves the source count.
		FByteView VertexPushConstants{};
		TRDGUniformBufferRef<FInstanceIdShaderParameters> InstanceIdUniform;
		const FRHIUniformBufferRange* DrawUniform = nullptr;
	};
	// A pass appends one instance input per selected element in submission order.
	struct FMeshDrawInstance
	{
		FGPUScenePrimitiveData SceneData;
		FMeshDrawCommandMetadata Metadata;
		double SortDepth = 0;
		uint64 PrimitiveId = 0;
		uint64 SectionId = 0;

		RENDERER_API auto SetTranslucentSortDepth(const FSceneView& View, FVector3 WorldCenter,
			const FMatrix& LocalToWorld, const std::optional<FVector3>& LocalCenter) -> bool;
	};

	// Offset indexes the view-local IDs for direct draws or the argument array for indirect draws.
	struct FMeshDrawCommandInfo
	{
		enum EMode : uint8 { Direct, UnCulled, Indirect };
		EMode Mode = Direct;
		uint32 Offset = INDEX_NONE_U32;
		auto UsesGeneratedIds() const -> bool { return Mode != Direct; }
		auto UsesIndirectArgs() const -> bool { return Mode == Indirect; }
	};
	static_assert(sizeof(FMeshDrawCommandInfo) == 2 * sizeof(uint32));

	struct FVisibleMeshDrawCommand
	{
		const FMeshDrawCommand* Command = nullptr;
		std::array<float, 3> DepthBias{};
		int32 StateBucketId = INDEX_NONE; // Only the scene's per-pass bucket map assigns an ID.
		FMeshDrawCommandInfo DrawInfo;
		uint32 NumInstances = 0; // Zero preserves the source count.
		uint32 FirstInstanceInput = INDEX_NONE_U32;
		uint32 NumSourceDraws = 1;
		EMeshBasePass BasePass = EMeshBasePass::Opaque;
		bool bSpline = false;
		auto SubmitDraw(FRHICommandList& Commands, const FGraphicsMinimalPipelineStateSet& Pipelines,
			FMeshDrawCommandStateCache* Cache = nullptr,
			const FMeshDrawCommandOverrideArgs& Override = {}) const -> bool
		{
			if (!Command) return false;
			if (!Override.SourceUniforms.empty() && (NumSourceDraws != 1 || FirstInstanceInput >= Override.SourceUniforms.size())) return false;
			// GPU-generated IDs include direct unculled draws and indirect draws.
			const bool bIndirect = DrawInfo.UsesIndirectArgs();
			if (bIndirect != (Override.IndirectArgsBuffer != nullptr)) return false;
			if (bIndirect && (!Override.PassParameters || !Command->IndexBuffer
				|| Override.IndirectArgsByteSize < sizeof(FRHIDrawIndexedIndirectArguments)
				|| Override.IndirectArgsByteOffset > Override.IndirectArgsBuffer->GetSize()
				|| Override.IndirectArgsByteSize > Override.IndirectArgsBuffer->GetSize() - Override.IndirectArgsByteOffset)) return false;
			const uint32 FirstInstance = DrawInfo.Offset != INDEX_NONE_U32 ? DrawInfo.Offset : Command->GetFirstInstance();
			const uint64 ByteOffset = Override.InstanceIdByteOffset + (bIndirect ? 0 : uint64(FirstInstance) * sizeof(uint32));
			return Command->SubmitVisible(Commands, Pipelines, DepthBias, Cache,
				{.IndirectArgsBuffer = Override.IndirectArgsBuffer,
					.PrimitiveIdOffset = bIndirect || DrawInfo.Offset == INDEX_NONE_U32
						? INDEX_NONE_U32 : static_cast<uint32>(ByteOffset / sizeof(uint32)),
					.InstanceIdByteOffset = ByteOffset,
					.IndirectArgsByteOffset = Override.IndirectArgsByteOffset,
					.NumInstances = bIndirect ? std::max(NumInstances, NumSourceDraws) : NumInstances,
					.InstanceIdUniform = Override.PassParameters
						? Override.PassParameters->GetInstanceIds(DrawInfo.UsesGeneratedIds()) : TRDGUniformBufferRef<FInstanceIdShaderParameters>{},
					.DrawUniform = Override.SourceUniforms.empty() ? nullptr : &Override.SourceUniforms[FirstInstanceInput]});
		}
	};
	static_assert(sizeof(FVisibleMeshDrawCommand) == 48);
	// Functional submission result; independent of optional feature statistics.
	struct FMeshDrawCommandPassResult
	{
		size_t Attempted = 0, Successful = 0, Rejected = 0, NativeSubmissions = 0, IndirectSubmissions = 0;
		bool bComplete = true, bRenderedGeometry = false;
		RENDERER_API auto Record(uint32 NumSourceDraws, bool bSuccess, uint32 NativeCalls, bool bIndirect) -> void;
	};
	// Preparation owns publication and in-place compaction. Recording only borrows spans.
	RENDERER_API void DispatchPassSetup(FMeshDrawCommandPassSet& Passes);
	// Append-only frame storage. Each consuming pass retains the allocation once.
	// Appending must preserve pointers already stored in visible commands.
	using FDynamicMeshDrawCommandStorage = std::deque<FMeshDrawCommand>;
	// The submission keeps GPUScene ranges alive through recording of this pass.
	struct FParallelMeshDrawCommandPass
	{
		RENDERER_API explicit FParallelMeshDrawCommandPass(EMeshPipelinePass InPass = EMeshPipelinePass::Forward);
		FParallelMeshDrawCommandPass(const FParallelMeshDrawCommandPass&) = delete;
		auto operator=(const FParallelMeshDrawCommandPass&) -> FParallelMeshDrawCommandPass& = delete;
		auto GetPass() const -> EMeshPipelinePass { return Pass; }
		// Setup writer only. Local commands and their copies are valid through this pass's recording.
		RENDERER_API auto GetPipelineStateId(const FGraphicsMinimalPipelineStateInitializer& Value) & -> FGraphicsMinimalPipelineStateId;
		auto GetPipelineStateSet() const & -> const FGraphicsMinimalPipelineStateSet& { return MinimalPipelineStatePassSet; }
		RENDERER_API ~FParallelMeshDrawCommandPass();
		auto HasPendingSetup() const -> bool { return SetupTask.IsValid() && !SetupTask.IsCompleted(); }
		void WaitForSetupTask() const { if (HasPendingSetup()) require(SetupTask.Wait()); }
		// Scheduling must never join setup. Completion publishes the compacted command list,
		// while Instances retains every admitted source for logical draw feedback.
		auto GetMaxNumDraws() const -> uint32
		{
			if (HasPendingSetup()) return MaxNumDraws;
			return static_cast<uint32>(VisibleMeshDrawCommands.size());
		}
		auto GetMeshDrawCommands() const -> std::span<const FVisibleMeshDrawCommand> { WaitForSetupTask(); return VisibleMeshDrawCommands; }
		auto AddInstance(FMeshDrawInstance Instance) -> uint32
		{
			const auto Index = static_cast<uint32>(Instances.size());
			Instances.push_back(std::move(Instance));
			return Index;
		}
		auto GetInstances() const -> std::span<const FMeshDrawInstance> { WaitForSetupTask(); return Instances; }
		RENDERER_API void DispatchPassSetup(uint32 NumDynamicElements = 0, TMoveOnlyFunction<void()> Generate = {}, uint64 NumDynamicInstances = 0);
		RENDERER_API auto DispatchInstanceSetup(FRDGBuilder& Graph, FGPUSceneDynamicContext& Submission,
			bool bMerge, uint32 InstanceCount) -> bool;
		RENDERER_API auto DispatchInstanceSetup(FRDGBuilder& Graph, FGPUSceneDynamicContext& Submission,
			bool bMerge, uint32 InstanceCount, FInstanceCullingContext&& Culling) -> bool;
		// Bind graph resources once. RDG resolves generated slices after setup.
		RENDERER_API auto BuildRenderingCommands(FRDGBuilder& Graph, FInstanceCullingDrawParams& Output) -> bool;
		void ReservePassInputs(size_t Count)
		{
			require(!SetupTask.IsValid() && !bFinalized);
			const auto Size = Instances.size() + Count;
			Instances.reserve(Size);
			VisibleMeshDrawCommands.reserve(Size);
		}
		auto GetBasePassRange(EMeshBasePass Bucket) const -> FMeshDrawCommandRun { WaitForSetupTask(); return BasePassRanges[static_cast<uint32>(Bucket)]; }
		RENDERER_API auto AddCachedMeshDrawCommand(const FMeshDrawCommand& Command,
			std::optional<std::array<float, 3>> Bias, uint32 FirstInstanceInput = 0, int32 StateBucketId = INDEX_NONE) -> void;
		auto GetInstanceCullingContext() -> FInstanceCullingContext& { return InstanceCullingContext; }
		auto GetInstanceCullingContext() const -> const FInstanceCullingContext& { return InstanceCullingContext; }
		RENDERER_API auto Draw(FRHICommandList& Commands, const FMeshDrawCommandOverrideArgs& OverrideArgs = {},
			FMeshDrawCommandStateCache* Cache = nullptr, FMeshDrawCommandPassStats* Statistics = nullptr) const -> FMeshDrawCommandPassResult;
		RENDERER_API auto Draw(FRHICommandList& Commands, uint32 StartIndex, uint32 NumMeshDrawCommands,
			const FMeshDrawCommandOverrideArgs& OverrideArgs = {}, FMeshDrawCommandStateCache* Cache = nullptr, FMeshDrawCommandPassStats* Statistics = nullptr) const -> FMeshDrawCommandPassResult;
		// A complete RDG raster pass publishes observations only after its recording tasks finish.
		RENDERER_API auto Dispatch(FParallelCommandListSet& Set, FRHICommandListImmediate& Commands,
			const FMeshDrawCommandOverrideArgs& OverrideArgs, FMeshDrawCommandPassStats* Statistics,
			TMoveOnlyFunction<void(FMeshDrawCommandPassResult)> Publish) const -> void;
		// Explicit ranges index the final list. A null set selects serial recording.
		RENDERER_API auto DispatchDraw(FParallelCommandListSet* ParallelCommandListSet, FRHICommandList& Commands,
			uint32 StartIndex, uint32 NumMeshDrawCommands, const FMeshDrawCommandOverrideArgs& OverrideArgs = {},
			FMeshDrawCommandPassStats* Statistics = nullptr) const -> FMeshDrawCommandPassResult;
	private:
		auto RecordRanges(FParallelCommandListSet& Set, uint32 StartIndex, uint32 NumMeshDrawCommands, uint32 NumTasks,
			const FMeshDrawCommandOverrideArgs& OverrideArgs, FMeshDrawCommandPassStats* Statistics) const;
		friend class FDynamicPassMeshDrawListContext;
		FGraphicsMinimalPipelineStateSet MinimalPipelineStatePassSet;
		friend struct FMeshDrawCommandPassTestAccess;
		Tasks::FTask SetupTask;
		bool bCommandsBuilt = false;
		const FRDGBuilder* SetupGraph = nullptr;
		bool bValidIds = true;
		uint32 MaxNumDraws = 0;
		uint64 MaxInstances = 0;
		FDynamicMeshDrawCommandStorage MeshDrawCommandStorage;
		uint64 RenderFrame = GRenderFrameCounterRenderThread;
		FMeshCommandOneFrameArray VisibleMeshDrawCommands;
		std::vector<FMeshDrawInstance> Instances;
		std::array<FMeshDrawCommandRun, 3> BasePassRanges{};
		bool bFinalized = false;
		EMeshPipelinePass Pass;
		FInstanceCullingContext InstanceCullingContext;
	};

	// Contexts own build-scope destinations and remain alive across processor use.
	class FMeshPassDrawListContext
	{
	public:
		virtual ~FMeshPassDrawListContext() = default;
		FMeshPassDrawListContext() = default;
		FMeshPassDrawListContext(const FMeshPassDrawListContext&) = delete;
		auto operator=(const FMeshPassDrawListContext&) -> FMeshPassDrawListContext& = delete;
		// Finalize seals a local command. Only the owner merges sealed cache entries.
		virtual auto AddCommand(FMeshDrawCommand& Initializer,
			const FGraphicsMinimalPipelineStateInitializer& State) -> FMeshDrawCommand& = 0;
		virtual auto FinalizeCommand(FMeshDrawCommand& Command, uint64 SectionId) -> void = 0;
	};
	// Each primitive range owns its inputs and private commands until ordered publication.
	class FCachedPassMeshDrawListContextDeferred final : public FMeshPassDrawListContext
	{
	public:
		using FContexts = std::deque<FCachedPassMeshDrawListContextDeferred>;
		FCachedPassMeshDrawListContextDeferred();
		~FCachedPassMeshDrawListContextDeferred() override;
		static auto Capture(std::span<FPrimitiveSceneInfo* const> Primitives) -> FContexts;
		auto Build(const FScene& Scene, const FSceneRenderPreparationConfig& Config) -> void;
		void DeferredFinalizeMeshDrawCommands();

		auto AddCommand(FMeshDrawCommand& Initializer,
			const FGraphicsMinimalPipelineStateInitializer& State) -> FMeshDrawCommand& override;
		void FinalizeCommand(FMeshDrawCommand& Command, uint64 SectionId) override;
	private:
		std::unique_ptr<FStaticMeshCommandBuildContext> Context;
	};
	class FDynamicPassMeshDrawListContext final : public FMeshPassDrawListContext
	{
	public:
		auto NumCommands() const -> size_t { return Pass.VisibleMeshDrawCommands.size(); }
		explicit FDynamicPassMeshDrawListContext(FParallelMeshDrawCommandPass& InPass, const FMeshDrawInstance& InInstance,
			std::optional<std::array<float, 3>> InBias = {})
			: Pass(InPass), Instance(InInstance), RasterBias(InBias) {}
		RENDERER_API auto AddCommand(FMeshDrawCommand& Initializer,
			const FGraphicsMinimalPipelineStateInitializer& State) -> FMeshDrawCommand& override;
		RENDERER_API auto FinalizeCommand(FMeshDrawCommand& Command, uint64 SectionId) -> void override;
	private:
		FParallelMeshDrawCommandPass& Pass;
		const FMeshDrawInstance& Instance;
		std::optional<std::array<float, 3>> RasterBias;
	};


	// One pass owns eligibility, shader selection and pipeline description for both
	// drawing and collection. Geometry visibility and native submission stay outside.
	class FMeshPassProcessor : public IPSOCollector
	{
	public:
		RENDERER_API explicit FMeshPassProcessor(int32 InPSOCollectorIndex = -1);
		RENDERER_API ~FMeshPassProcessor() override;
		// The caller owns the destination for the lifetime of the command build.
		auto SetDrawListContext(FMeshPassDrawListContext* Context) -> void { DrawListContext = Context; }
		virtual auto GetPass() const -> EMeshPipelinePass = 0;
		RENDERER_API auto AddMeshBatch(const FMeshBatch& Mesh, uint64 Mask, const FPrimitiveSceneInfo* StaticOwner = nullptr) const -> void;
		virtual auto IsEnabled(const FSceneRenderPreparationConfig& Config) const -> bool = 0;
		auto CollectPSOInitializers(const FMaterialPSOPrecacheParams&, FPSOPrecacheDataArray&) -> void override {}

	protected:
		struct FMeshDrawingPolicyOverrideSettings
		{
			bool bWireframe = false;
			bool bReverseCulling = false;
			bool bDisableBackFaceCulling = false;
		};
		static auto ComputeMeshOverrideSettings(const FPSOPrecacheParams& Params) -> FMeshDrawingPolicyOverrideSettings
		{
			return {.bReverseCulling = Params.bReverseCulling, .bDisableBackFaceCulling = Params.bDisableBackFaceCulling};
		}
		auto ComputeMeshOverrideSettings(const FMeshBatch& Mesh, const FPrimitiveSceneInfo* StaticOwner) const -> FMeshDrawingPolicyOverrideSettings;
		// Return false only to retry a missing shader permutation on the next material.
		virtual auto TryAddMeshBatch(const FMeshBatch& Mesh, uint64 Mask, const FPrimitiveSceneInfo* StaticOwner,
			const FMaterialRenderProxy& Proxy, const FMaterial& Material) const -> bool = 0;
		auto Process(const FMeshBatch& Mesh, uint64 Mask,
			const FMaterialRenderProxy& Proxy, const FMaterial& Material, const FMeshMaterialShaderType& Fragment,
			const FMeshPassProcessorRenderState& State) const -> bool;
		auto GetFeatureLevel() const -> ERHIFeatureLevel;
		auto TryGetPrecacheShaders(const FMaterialPSOPrecacheParams& Input, const FMaterial& Material,
			const FMeshMaterialShaderType& Fragment, FMaterialShaders& Shaders) const -> bool;
		auto AddGraphicsPipelineStateInitializer(const FMaterialPSOPrecacheParams& Input, const FMaterialShaders& Shaders,
			const FMeshPassProcessorRenderState& RenderState, const FRHIRenderTargetLayout& Targets, FPSOPrecacheDataArray& Out) const -> void;
		static auto TryGetMeshShaders(const FMaterial& Material, const FVertexFactoryType& Factory,
			const FMeshMaterialShaderType& Fragment, FMaterialShaders& Shaders) -> bool;
		static auto GetMeshRasterizerState(const FMaterialStaticProperties& Material,
			const FMeshDrawingPolicyOverrideSettings& Raster, bool DepthBias = false) -> const FRasterizerStateRHIRef&;
	private:
		friend class FPassProcessorManager;
		const FScene* Scene = nullptr;
		bool bWireframe = false;
		auto BuildMeshDrawCommands(const FMeshBatch& Mesh, uint64 BatchElementMask, const FMeshPassProcessorRenderState& RenderState,
			const FMaterialShaders& Shaders, const FRHIUniformBufferRange& Uniform,
			std::span<const FRHIUniformBufferRange> Collections) const -> bool;
		FMeshPassDrawListContext* DrawListContext = nullptr;
	};

	using PassProcessorCreateFunction = std::unique_ptr<FMeshPassProcessor> (*)(int32 PSOCollectorIndex);

	// Registration is module-initialization owned; removal requires quiescent users.
	// No concrete pass implementation or creation switch belongs to this manager.
	enum class EMeshPassFlags : uint8 { None = 0, CachedMeshCommands = 1 };

	ENUM_CLASS_FLAGS(EMeshPassFlags)

	class FPassProcessorManager
	{
	public:
		static auto GetCachedPassMask(EShadingPath ShadingPath) -> uint16;
		RENDERER_API static auto GetPassFlags(EShadingPath ShadingPath, EMeshPipelinePass Pass) -> EMeshPassFlags;
		RENDERER_API static auto GetPSOCollectorIndex(EShadingPath ShadingPath, EMeshPipelinePass Pass) -> int32;
		// The caller owns the processor and any draw-list context it borrows.
		RENDERER_API static auto CreateMeshPassProcessor(EShadingPath ShadingPath, EMeshPipelinePass Pass,
			FMeshPassDrawListContext* Context = nullptr, const FScene* Scene = nullptr, bool bWireframe = false)
			-> std::unique_ptr<FMeshPassProcessor>;
	};

	class FRegisterPassProcessorCreateFunction
	{
	public:
		RENDERER_API FRegisterPassProcessorCreateFunction(PassProcessorCreateFunction CreateFunction, EShadingPath ShadingPath, EMeshPipelinePass Pass,
			EMeshPassFlags Flags, int32 PSOCollectorIndex = -1);
		RENDERER_API ~FRegisterPassProcessorCreateFunction();
		FRegisterPassProcessorCreateFunction(const FRegisterPassProcessorCreateFunction&) = delete;
		auto operator=(const FRegisterPassProcessorCreateFunction&) -> FRegisterPassProcessorCreateFunction& = delete;
	private:
		EShadingPath ShadingPath;
		EMeshPipelinePass Pass;
	};

	// The collector gets its slot first. Both creation paths then use the same pass entry.
	template<class Processor, EShadingPath Path = EShadingPath::Deferred>
	class TRegisterMeshPassProcessor
	{
	public:
		explicit TRegisterMeshPassProcessor(EMeshPassFlags Flags = EMeshPassFlags::CachedMeshCommands)
			: Collector(&CreateCollector, Path)
			, Pass(&CreateProcessor, Path, Processor::PassType, Flags, Collector.GetIndex()) {}

	private:
		static auto CreateProcessor(int32 Index) -> std::unique_ptr<FMeshPassProcessor>
		{
			return std::make_unique<Processor>(Index);
		}

		static auto CreateCollector() -> std::unique_ptr<IPSOCollector>
		{
			return FPassProcessorManager::CreateMeshPassProcessor(Path, Processor::PassType);
		}

		FRegisterPSOCollectorCreateFunction Collector;
		FRegisterPassProcessorCreateFunction Pass;
	};
}
