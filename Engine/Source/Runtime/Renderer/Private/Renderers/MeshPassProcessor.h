#pragma once

#include "CoreMinimal.h"
#include "Containers/InlineAllocator.h"
#include "Tasks/Task.h"
#include "Renderers/MeshPassShaderBindings.h"
#include "CoreGlobals.h"
#include "Materials/MaterialInterface.h"
#include "PipelineStateCache.h"
#include "Misc/Build.h"
#include "Misc/EnumClassFlags.h"
#include "Renderers/MeshDrawCommandSubmission.h"
#include "Renderers/MeshDrawCommandStats.h"
#include "PSOPrecacheMaterial.h"
#include "Renderers/GPUSceneRendering.h"
#include "Renderers/MeshPipelineDescription.h"
#include "Renderers/MeshRenderPreparationCommon.h"
#include "Renderers/MeshDrawCommandPassSet.h"
#include "RenderResourceCreation.h"
#include "RendererAPI.h"
#include "Shader/MaterialShader.h"
#include "VertexFactory.h"
#include "Renderers/SurfaceMaterial.h"

#ifndef MESH_DRAW_COMMAND_DEBUG_DATA
#define MESH_DRAW_COMMAND_DEBUG_DATA (!DURIN_BUILD_SHIPPING)
#endif

namespace Durin
{
	struct FStaticMeshBatchList;
	class FPrimitiveSceneInfo;
	struct FStaticMeshBatchRelevance;
	class FInstanceCullingContext;
	struct FInstanceCullingAdmissionDiagnostics;
	class FShaderType;
}

namespace Durin::RendererPrivate
{
	struct FFrameMeshCommandBuildContext;
	struct FStaticMeshCommandBuildContext;
	class FMeshVertexFactoryImplementation;
	struct FMeshPassFragmentShader
	{
		FShaderType* Type = nullptr;
		uint32 PermutationId = 0;
	};
	// Pass selection and PSO collection share these inputs. Geometry stays in the mesh batch.
	struct FMeshPassProcessorBatch
	{
		const FMaterialStaticProperties& Material;
		const FMeshVertexFactoryImplementation& Factory;
		FMeshPipelineState PipelineState;
		FGraphicsPipelineStateInitializer::EPrimitiveTopology Topology;
		FPrimitiveRenderParticipation Participation;
		bool bSupportsGBuffer = true;

	};
	// Submission-scoped resources, never inserted into a retained command.
	struct FMeshDrawCommandOverrideArgs
	{
		uint64 InstanceIdByteOffset = 0;
		FRHIBuffer* IndirectArgsBuffer = nullptr;
		uint64 IndirectArgsByteOffset = 0;
		uint64 IndirectArgsByteSize = 0;
		const FInstanceCullingDrawParams* PassParameters = nullptr;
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
	};
#if MESH_DRAW_COMMAND_DEBUG_DATA
	struct FMeshDrawCommandDebugData
	{
		const FVertexFactoryType* VertexFactoryType = nullptr;
		int32 PSOCollectorIndex = INDEX_NONE;
	};
#endif

	// Commands retain native pipeline state. Geometry and parameter resources belong to the sources.
	struct FMeshDrawCommand
	{
		RENDERER_API auto SetDrawParameters(const FVertexFactoryInputBinding& Binding, const FMeshBatchElementView& Geometry) -> void;
		RENDERER_API auto SubmitVisible(FRHICommandList& Commands,
			const std::array<float, 3>& Bias, FMeshDrawCommandStateCache* Cache, const FMeshDrawCommandSceneArgs& SceneArgs) const -> bool;
		RENDERER_API auto MatchesForDynamicInstancing(const FMeshDrawCommand& Other) const -> bool;
		RENDERER_API auto GetDynamicInstancingHash() const -> uint32;
		using FVertexStream = FMeshDrawVertexStream;
		std::vector<FVertexStream> VertexStreams;
		FRHIBuffer* IndexBuffer = nullptr;
		uint32 IndexBufferOffset = 0;
		std::variant<FRHIDrawArguments, FRHIDrawIndexedArguments> DrawParameters;
		FRHIBuffer* IndirectArgs = nullptr;
		uint64 IndirectArgsOffset = 0;
		std::array<float, 3> DepthBias{};
		bool bFinalized = false;
		bool bCached = false;
		FGraphicsMinimalPipelineStateId CachedPipelineId;
		FMeshDrawShaderBindings VertexBindings, FragmentBindings;
#if MESH_DRAW_COMMAND_DEBUG_DATA
		FMeshDrawCommandDebugData DebugData;
#endif
	};
	// A pass appends one instance input per selected element in submission order.
	struct FMeshDrawInstance
	{
		FGPUScenePrimitiveData SceneData;
		uint32 InstanceCount = 1;
		EMeshBasePass BasePass = EMeshBasePass::Opaque;
		bool bSpline = false;
		bool bSupportsGBuffer = false;
		bool bSupportsDynamicInstancing = false;
		bool bSupportsInstanceCulling = false;
		bool bForceCulling = false;
		double SortDepth = 0;
		uint64 PrimitiveId = 0;
		uint64 SectionId = 0;
		int32 StateBucket = INDEX_NONE;
	};

	struct FVisibleMeshDrawCommand
	{
		const FMeshDrawCommand* Command = nullptr;
		std::array<float, 3> DepthBias{};
		uint32 PrimitiveIdBufferOffset = INDEX_NONE_U32;
		uint32 NumInstances = 0; // Zero preserves the source count.
		uint32 FirstInstanceInput = INDEX_NONE_U32;
		FInstanceCullingDrawParams::EInstanceIdStream InstanceIdStream = FInstanceCullingDrawParams::Direct;
		uint32 NumSourceDraws = 1;
		EMeshBasePass BasePass = EMeshBasePass::Opaque;
		bool bSpline = false;
		RENDERER_API auto MatchesForDynamicInstancing(const FVisibleMeshDrawCommand& Other) const -> bool;
		auto SubmitDraw(FRHICommandList& Commands, FMeshDrawCommandStateCache* Cache = nullptr,
			const FMeshDrawCommandOverrideArgs& Override = {}) const -> bool
		{
			if (!Command) return false;
			// GPU-generated IDs include direct unculled draws and indirect draws.
			const bool bIndirect = Override.IndirectArgsBuffer != nullptr;
			if (bIndirect && (!Override.PassParameters || !Command->IndexBuffer
				|| Override.IndirectArgsByteSize < sizeof(FRHIDrawIndexedIndirectArguments)
				|| Override.IndirectArgsByteOffset > Override.IndirectArgsBuffer->GetSize()
				|| Override.IndirectArgsByteSize > Override.IndirectArgsBuffer->GetSize() - Override.IndirectArgsByteOffset)) return false;
			const uint32 FirstInstance = PrimitiveIdBufferOffset != INDEX_NONE_U32 ? PrimitiveIdBufferOffset
				: std::visit([](const auto& Draw) { return Draw.FirstInstance; }, Command->DrawParameters);
			const uint64 ViewOffset = InstanceIdStream == FInstanceCullingDrawParams::Visible && Override.PassParameters
				? Override.PassParameters->InstanceDataByteOffset : 0;
			return Command->SubmitVisible(Commands, DepthBias, Cache,
				{.IndirectArgsBuffer = Override.IndirectArgsBuffer,
					.PrimitiveIdOffset = bIndirect ? INDEX_NONE_U32 : PrimitiveIdBufferOffset,
					.InstanceIdByteOffset = bIndirect ? Override.InstanceIdByteOffset : ViewOffset + uint64(FirstInstance) * sizeof(uint32),
					.IndirectArgsByteOffset = Override.IndirectArgsByteOffset,
					.NumInstances = bIndirect ? std::max(NumInstances, NumSourceDraws) : NumInstances,
					.InstanceIdUniform = Override.PassParameters
						? Override.PassParameters->InstanceIds[bIndirect ? FInstanceCullingDrawParams::Visible : InstanceIdStream] : TRDGUniformBufferRef<FInstanceIdShaderParameters>{}});
		}
	};
	// Functional submission result; independent of optional feature statistics.
	struct FMeshDrawCommandPassResult
	{
		size_t Attempted = 0, Successful = 0, Rejected = 0, NativeSubmissions = 0, IndirectSubmissions = 0;
		bool bComplete = true, bRenderedGeometry = false;
		RENDERER_API auto Record(uint32 NumSourceDraws, bool bSuccess, uint32 NativeCalls, bool bIndirect) -> void;
	};
	using FMeshCommandOneFrameArray = std::vector<FVisibleMeshDrawCommand>;
	auto GroupMeshDrawCommands(FMeshCommandOneFrameArray& Visible, std::span<const FMeshDrawInstance> Sources,
		bool bMerge, std::vector<FMeshDrawCommandRun>* DrawRuns, uint32 InstanceCount) -> void;
	// Preparation owns publication and in-place compaction. Recording only borrows spans.
	RENDERER_API void DispatchPassSetup(FMeshDrawCommandPassSet& Passes);
	auto DispatchInstanceSetup(FRDGBuilder& Graph, FMeshDrawCommandPassSet& Resolved,
		const FGPUSceneDynamicContext& ExpectedContext, bool bAllowDynamicInstancing, uint32 InstanceCount,
		std::shared_ptr<FInstanceCullingContext> Culling) -> bool;
	auto UploadMeshDrawInstanceIds(FRDGBuilder& Graph, FMeshDrawCommandPassSet& Passes, FGPUSceneDynamicContext* Context) -> bool;
	RENDERER_API auto SetupMeshDrawCommands(FRDGBuilder& Graph,
		FMeshDrawCommandPassSet& Resolved,
		const FGPUSceneDynamicContext& ExpectedContext, bool bAllowDynamicInstancing, uint32 InstanceCount,
		std::shared_ptr<FInstanceCullingContext> Culling = {}, FInstanceCullingAdmissionDiagnostics* Admission = nullptr) -> bool;
	// Append-only frame storage. Each consuming pass retains the allocation once.
	// Appending must preserve pointers already stored in visible commands.
	using FDynamicMeshDrawCommandStorage = std::deque<FMeshDrawCommand>;
	struct FMeshDrawCommandBuildInput;
	// The submission keeps GPUScene ranges alive through recording of this pass.
	struct FParallelMeshDrawCommandPass
	{
		explicit FParallelMeshDrawCommandPass(EMeshPipelinePass InPass = EMeshPipelinePass::Forward) : Pass(InPass) {}
		FParallelMeshDrawCommandPass(const FParallelMeshDrawCommandPass&) = delete;
		auto operator=(const FParallelMeshDrawCommandPass&) -> FParallelMeshDrawCommandPass& = delete;
		auto GetPass() const -> EMeshPipelinePass { return Pass; }
		~FParallelMeshDrawCommandPass() { WaitForSetupTask(); }
		auto GetSetupTask() const -> const Tasks::FTask& { return SetupTask; }
		void WaitForSetupTask() const { if (SetupTask.IsValid() && !SetupTask.IsCompleted()) require(SetupTask.Wait()); }
		auto GetAdmittedDrawCount() const -> uint32 { return MaxNumDraws; }
		auto GetMaxNumDraws() const -> uint32 { return SetupTask.IsValid() ? MaxNumDraws : static_cast<uint32>(VisibleMeshDrawCommands.size()); }
		auto GetMeshDrawCommands() const -> std::span<const FVisibleMeshDrawCommand> { WaitForSetupTask(); return VisibleMeshDrawCommands; }
		auto AddInstance(FMeshDrawInstance Instance) -> uint32
		{
			const auto Index = static_cast<uint32>(Instances.size());
			Instances.push_back(std::move(Instance));
			return Index;
		}
		auto GetInstances() const -> std::span<const FMeshDrawInstance> { WaitForSetupTask(); return Instances; }
		RENDERER_API void DispatchPassSetup();
		void DispatchInstanceSetup(FRDGBuilder& Graph, const FGPUSceneDynamicContext* Context, bool bMerge,
			uint32 InstanceCount, std::shared_ptr<FInstanceCullingContext> Culling);
		auto AppendInstanceIds(std::vector<uint32>& DirectIds) -> bool;
		void ReservePassInputs(size_t Count)
		{
			bSortReceiver = Pass != EMeshPipelinePass::ShadowDepth;
			const auto Size = Instances.size() + Count;
			Instances.reserve(Size);
			ReserveCachedCommands(Size);
		}
		auto ReserveCachedCommands(size_t Count) -> void { require(!SetupTask.IsValid() && !bFinalized); VisibleMeshDrawCommands.reserve(Count); }
		auto GetBasePassRange(EMeshBasePass Bucket) const -> FMeshDrawCommandRun { WaitForSetupTask(); return BasePassRanges[static_cast<uint32>(Bucket)]; }
		RENDERER_API auto AddCachedMeshDrawCommand(const FMeshDrawCommand& Command,
			std::optional<std::array<float, 3>> Bias, uint32 FirstInstanceInput = 0) -> void;
		auto GetInstanceCullingContext() -> FInstanceCullingContext* { return InstanceCullingContext.get(); }
		auto GetInstanceCullingContext() const -> const FInstanceCullingContext* { return InstanceCullingContext.get(); }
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
		friend class FMeshPassProcessor;
		FGraphicsMinimalPipelineStateSet MinimalPipelineStatePassSet;
		friend struct FMeshDrawCommandPassTestAccess;
		Tasks::FTask SetupTask;
		uint32 MaxNumDraws = 0;
		FDynamicMeshDrawCommandStorage MeshDrawCommandStorage;
		uint64 RenderFrame = GRenderFrameCounterRenderThread;
		FMeshCommandOneFrameArray VisibleMeshDrawCommands;
		std::vector<FMeshDrawInstance> Instances;
		std::array<FMeshDrawCommandRun, 3> BasePassRanges{};
		bool bSortReceiver = false;
		bool bFinalized = false;
		EMeshPipelinePass Pass;
		std::shared_ptr<FInstanceCullingContext> InstanceCullingContext;
	};

	struct FMeshDrawCommandBuildInput
	{
		const FVertexFactoryInputBinding* Binding;
		const FMeshBatch& Mesh;
		const FMaterialShaderMap* ShaderMap;
		const FMaterialRenderProxy* Proxy;
		const FMeshPassShaderBindings& ShaderBindings;
		const FMeshMaterialUniforms& Material;
		FRHIUniformBufferRange HitProxy;
		uint32 InstanceIdOffset = INDEX_NONE_U32;
		uint32 FirstInstanceInput = 0;
		uint32 StaticMeshIndex = INDEX_NONE_U32;
		// First element in the current mask window.
		uint32 ElementIndex = 0;
		std::optional<std::array<float, 3>> RasterBias;
	};
	class FCachedMeshDrawCommandStorage final : public FRenderResource
	{
	public:
		struct FStaticMeshLocation
		{
			std::shared_ptr<const FStaticMeshBatchList> List;
			uint32 MeshIndex;
		};
		struct FKey
		{
			FStaticMeshLocation Mesh;
			std::array<uint64, 2> Bindings;
			FMeshDrawPipelineKey Pipeline;
		};
		RENDERER_API static auto MakeKey(FStaticMeshLocation Mesh, const FMaterialRenderProxy* Proxy, const FMeshPassShaderBindings& Pipeline, const FRHIResource* MaterialUniform = nullptr) -> FKey;
		FCachedMeshDrawCommandStorage() = default;
		RENDERER_API auto CacheMeshDrawCommands(FRDGBuilder& Graph, FScene& Scene,
			std::span<FPrimitiveSceneInfo* const> Dirty, const FSceneRenderPreparationConfig& Config,
			std::span<const Tasks::FTask> Prerequisites = {}) -> Tasks::FTask;
		auto WaitForCacheMeshDrawCommandsTask() -> void
		{
			if (!CacheTask.IsValid()) return;
			require(CacheTask.Wait());
			CacheTask = {};
		}
		RENDERER_API auto ReleaseRHI() -> void override;
		RENDERER_API static auto ReleaseRHIForAllResources() -> void;
		static auto SynchronizeCachedMeshDrawCommands(bool bUpdateStaticMeshElements = false) -> void;
		bool bNeedsStaticMeshElementUpdate = false;
		auto GetFriendlyName() const -> std::string override { return "CachedMeshDrawCommands"; }
		RENDERER_API ~FCachedMeshDrawCommandStorage();
		FCachedMeshDrawCommandStorage(const FCachedMeshDrawCommandStorage&) = delete;
		auto operator=(const FCachedMeshDrawCommandStorage&) -> FCachedMeshDrawCommandStorage& = delete;
		RENDERER_API auto Attach(FPrimitiveSceneInfo& Owner) -> void;
		auto BeginPublication(FPrimitiveSceneInfo& Owner, std::vector<FStaticMeshBatchRelevance>&& Relevances) -> void;
		// Borrowed only during the scene read phase, through completion of parallel recording.
		struct FSelectedCommand
		{
			FCachedMeshDrawCommandInfo Source;
			const FMeshDrawCommand* Command = nullptr;
		};
		RENDERER_API auto SelectStaticCommand(const FPrimitiveSceneInfo& Owner, const FStaticMeshBatchList& List,
			uint32 MeshIndex, EMeshPipelinePass Pass, const FVertexFactoryInputBinding* Input = nullptr) const
			-> FSelectedCommand;
		RENDERER_API auto GetCommand(const FCachedMeshDrawCommandInfo& Source) const -> const FMeshDrawCommand*;
		RENDERER_API auto FindCachedCommand(const FKey& Key, const FPrimitiveSceneInfo& Owner,
			const FVertexFactoryInputBinding* Input = nullptr) const
			-> FCachedMeshDrawCommandInfo;
		RENDERER_API auto Publish(const FKey& Key, FMeshDrawCommand Command, FPrimitiveSceneInfo& Owner,
			const FVertexFactoryInputBinding* Input = nullptr, FMeshMaterialUniforms Material = {}) -> FCachedMeshDrawCommandInfo;
		RENDERER_API auto RemovePrimitive(FPrimitiveSceneInfo& Owner) -> void;
		RENDERER_API auto Detach(FPrimitiveSceneInfo& Owner) -> void;
		RENDERER_API auto Reset() -> void;
		auto Num() const -> size_t { return Entries.size() - FreeIndices.size(); }
		auto GetRemovalSerial() const -> uint64 { return RemovalSerial; }
		FRenderResourceGeneration Generation;
	private:
		Tasks::FTask CacheTask;
		uint64 RemovalSerial = 0;
		struct FStoredDraw
		{
			FMeshDrawCommand Command;
			FMeshDrawSelection Selection;
		};
		struct FStateBucket
		{
			FStoredDraw Draw;
			uint32 Hash;
			uint32 Num;
		};
		struct FEntry
		{
			std::unique_ptr<FStoredDraw> DirectDraw;
			FCachedMeshDrawCommandInfo Info;
			std::array<uint64, 2> Bindings;
			const FVertexFactoryInputBinding* Input = nullptr;
			FMeshMaterialUniforms Material;
		};
		auto GetDraw(const FEntry& Entry) const -> const FStoredDraw&;
		auto Validate(const FEntry& Entry, const FVertexFactoryInputBinding* Binding,
			const std::array<uint64, 2>& ExpectedBindings, const FMeshDrawPipelineKey& ExpectedPipeline) const -> FCachedMeshDrawCommandInfo;
		auto FindOrAddStateBucket(FMeshDrawCommand&& Command, const FMeshDrawSelection& Selection) -> int32;
		auto ReleaseStateBucket(int32 Id) -> void;
		auto GetRetainedEntry(const FCachedMeshDrawCommandInfo& Source) const -> const FEntry*;
		auto FindStaticEntry(const FPrimitiveSceneInfo& Owner, const FStaticMeshBatchList* List,
			uint32 MeshIndex, EMeshPipelinePass Pass) const -> const FEntry*;
		auto RemoveEntry(size_t Index) -> void;
		std::vector<std::unique_ptr<FStateBucket>> StateBuckets;
		std::vector<int32> FreeStateBucketIds;
		std::unordered_multimap<uint32, int32> StateBucketLookup;
		std::vector<std::unique_ptr<FEntry>> Entries;
		std::vector<int32> FreeIndices;
		std::unordered_set<FPrimitiveSceneInfo*> Sources;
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
		virtual auto AddCommand(FMeshDrawCommand& Initializer) -> FMeshDrawCommand& = 0;
		virtual auto FinalizeCommand(const FMeshDrawCommandBuildInput& Input, FMeshDrawCommand& Command) -> void = 0;
		virtual auto GetDynamicPass() const -> FParallelMeshDrawCommandPass* { return nullptr; }
	};
	// Each primitive range owns its inputs and private commands until ordered publication.
	class FCachedPassMeshDrawListContextDeferred final : public FMeshPassDrawListContext
	{
	public:
		using FContexts = std::deque<FCachedPassMeshDrawListContextDeferred>;
		RENDERER_API FCachedPassMeshDrawListContextDeferred();
		RENDERER_API ~FCachedPassMeshDrawListContextDeferred() override;
		RENDERER_API static auto Capture(FScene& Scene, std::span<FPrimitiveSceneInfo* const> Primitives,
			const FSceneRenderPreparationConfig& Config, FRenderResourceGeneration Generation) -> FContexts;
		RENDERER_API auto Build() -> size_t;
		RENDERER_API static void DeferredFinalizeMeshDrawCommands(FContexts& Contexts, FCachedMeshDrawCommandStorage& Storage);

		auto AddCommand(FMeshDrawCommand& Initializer) -> FMeshDrawCommand& override { Initializer.bFinalized = false; return Initializer; }
		RENDERER_API void FinalizeCommand(const FMeshDrawCommandBuildInput& Input, FMeshDrawCommand& Command) override;
	private:
		std::unique_ptr<FStaticMeshCommandBuildContext> Context;
	};
	class FDynamicPassMeshDrawListContext : public FMeshPassDrawListContext
	{
	public:
		explicit FDynamicPassMeshDrawListContext(FParallelMeshDrawCommandPass& InPass)
			: Pass(InPass) {}
		RENDERER_API auto AddCommand(FMeshDrawCommand& Initializer) -> FMeshDrawCommand& override;
		RENDERER_API auto FinalizeCommand(const FMeshDrawCommandBuildInput& Input, FMeshDrawCommand& Command) -> void override;
		auto GetDynamicPass() const -> FParallelMeshDrawCommandPass* override { return &Pass; }
	private:
		FParallelMeshDrawCommandPass& Pass;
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
		auto AddMeshBatch(FFrameMeshCommandBuildContext& Context, const FMeshBatch& Mesh, uint32 Index, uint64 Mask,
			const FVertexFactoryInputBinding& Binding, const FMeshVertexFactoryImplementation& Factory,
			const FMaterial& Requested, const FMaterialRenderProxy* Proxy, const FMeshDrawInstance& Instance) const -> bool;
		RENDERER_API virtual auto AddMeshBatch(FStaticMeshCommandBuildContext& Context, const FMeshBatch& MeshBatch,
			uint64 BatchElementMask, int32 StaticMeshId) -> void;
		RENDERER_API auto BuildMeshDrawCommands(const FMeshPassProcessorBatch& Batch, const FMeshDrawCommandBuildInput& Input,
			uint64 BatchElementMask = 1) const -> FShaderCompletion;
		auto SelectMaterial(const FMaterial& Requested, const FMaterialRenderProxy*& InOutProxy,
			const FMaterial* Fallback, const FMaterialRenderProxy* FallbackProxy,
			const FMeshVertexFactoryImplementation& Factory, ERHIFeatureLevel FeatureLevel,
			bool bSupportsGBuffer) const -> const FMaterial*;
		// Filter prospective batches before requesting shader or pipeline resources.
		RENDERER_API auto ShouldDrawBatch(const FMaterialStaticProperties& Material, const FMeshVertexFactoryImplementation& Factory,
			const FPrimitiveRenderParticipation& Participation, bool bSupportsGBuffer) const -> bool;
		auto ShouldDrawBatch(const FMeshPassProcessorBatch& Batch) const -> bool
		{
			return ShouldDrawBatch(Batch.Material, Batch.Factory, Batch.Participation, Batch.bSupportsGBuffer);
		}
		RENDERER_API auto PrepareShaders(const FMeshPassProcessorBatch& Batch,
			const std::shared_ptr<const FMaterialShaderMap>& Program, FMeshPassShaders& Out) const -> FShaderOperationResult;
		RENDERER_API auto PreparePipeline(const FMeshPassProcessorBatch& Batch,
			const FMeshPassShaders& Shaders, FRHIVertexDeclaration* Declaration, FMeshPassShaderBindings& Out) const -> FShaderCompletion;
		RENDERER_API auto BuildPSOInitializer(const FMeshPassProcessorBatch& Batch, const FMeshPassShaders& Shaders,
			FRHIVertexDeclaration* Declaration, FGraphicsPipelineStateInitializer& Out) const -> FShaderCompletion;

		virtual auto IsMaterialRelevant(const FMaterialStaticProperties&, bool) const -> bool { return true; }
		virtual auto IsEnabled(const FSceneRenderPreparationConfig& Config) const -> bool = 0;
		RENDERER_API auto IsMeshRelevant(const FMaterialStaticProperties& Material,
			const FPrimitiveRenderParticipation& Participation = {}, bool bSupportsGBuffer = true) const -> bool;
		RENDERER_API auto SupportsVertexFactory(const FMeshVertexFactoryImplementation& Factory) const -> bool;
		virtual auto GetVertexFactoryPass() const -> uint32 = 0;
		virtual auto GetFragmentShader(EMaterialBlendMode BlendMode) const -> FMeshPassFragmentShader = 0;
		virtual auto DescribeMeshDraw(const FMeshPipelineState& State,
			FGraphicsPipelineStateInitializer::EPrimitiveTopology Topology,
			EMaterialBlendMode BlendMode = EMaterialBlendMode::Opaque) const -> FMeshPipelineDescription = 0;
		virtual auto GetPSOPrecacheVariants(const FSceneRenderPreparationConfig& Config,
			const FPSOPrecacheParams& Params) const -> std::vector<FMeshPSOPrecacheVariant> = 0;

		RENDERER_API auto CollectPSOInitializers(const FMaterialPSOPrecacheParams& Params,
			FPSOPrecacheDataArray& Out) -> FPSOCollectorResult override;

	protected:
		auto ProcessStaticMeshBatch(FStaticMeshCommandBuildContext& Context, const FMeshBatch& MeshBatch,
			uint64 BatchElementMask, int32 StaticMeshId, EMeshCollectionPurpose Purpose) const -> void;
		RENDERER_API static auto RasterVariants(const FSceneRenderPreparationConfig& Config,
			const FPSOPrecacheParams& Params, uint8 Count, bool bShadow = false, bool bPicking = false)
			-> std::vector<FMeshPSOPrecacheVariant>;
	private:
		FMeshPassDrawListContext* DrawListContext = nullptr;
		struct FPassMaterial
		{
			const FMaterialStaticProperties& Properties;
			const std::shared_ptr<const FMaterialShaderMap>& Map;
			bool Complete;
		};
		auto SelectPassMaterial(const FPassMaterial& Requested, const FPassMaterial* Fallback,
			const FMeshVertexFactoryImplementation& Factory, ERHIFeatureLevel FeatureLevel,
			bool bSupportsGBuffer) const -> const FPassMaterial*;
		struct FSelection
		{
			uint32 MeshPass = 0;
			FMaterialShaderTypes Types;
			FMeshPipelineDescription Description;
		};
		auto SelectMeshPass(const FMeshPassProcessorBatch& Batch, FSelection& Out, std::string& Error) const -> bool;
		auto ResolvePipelineShaders(const FMeshPassProcessorBatch& Batch, const FMeshPassShaders& Shaders,
			FRHIVertexDeclaration* Declaration, FSelection& Selection, FBoundShaders& Bound) const
			-> std::expected<std::shared_ptr<const FPipelineLayoutDesc>, std::string>;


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
		RENDERER_API static auto IsRegistered(EShadingPath ShadingPath, EMeshPipelinePass Pass) -> bool;
		RENDERER_API static auto GetRegisteredPasses(EShadingPath ShadingPath) -> std::vector<EMeshPipelinePass>;
		RENDERER_API static auto GetMeshPassProcessor(EShadingPath ShadingPath, EMeshPipelinePass Pass) -> const FMeshPassProcessor&;
		// Each collection request owns a fresh instance and its asynchronous state.
		RENDERER_API static auto CreateMeshPassProcessor(EShadingPath ShadingPath, EMeshPipelinePass Pass, FMeshPassDrawListContext* Context = nullptr)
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
		auto IsRegistered() const -> bool { return bRegistered; }
	private:
		PassProcessorCreateFunction CreateFunction;
		EShadingPath ShadingPath;
		EMeshPipelinePass Pass;
		bool bRegistered = false;
	};
}
