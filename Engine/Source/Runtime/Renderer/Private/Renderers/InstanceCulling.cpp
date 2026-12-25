#include "Renderers/InstanceCulling.h"
#include "Renderers/MeshRenderPreparationCommon.h"
#include "Renderers/SceneRendererProfiling.h"
#include "Renderers/ComputePass.h"
#include "Math/Operations.h"
#include "RDG/RDGShaderParameterStruct.h"
#include "RHICommandList.h"
#include "DynamicRHI.h"
#include "RHICapabilities.h"
#include "Renderers/MeshRendererShared.h"
#include "Shader/GlobalShader.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/MeshDrawCommandPassSet.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Renderers/ViewRenderTelemetry.h"
#include "SceneView.h"

namespace Durin::RendererPrivate
{
	static auto GroupMeshDrawCommands(FMeshCommandOneFrameArray& Visible, std::span<const FMeshDrawInstance> Sources,
		bool bMerge, std::vector<FMeshDrawCommandRun>* DrawRuns, uint32 InstanceCount) -> void
	{
		const auto CanGroup = [&](const FVisibleMeshDrawCommand& Item) {
			if (!Item.Command || Item.FirstInstanceInput >= Sources.size()) return false;
			const auto& Source = Sources[Item.FirstInstanceInput];
			if (!Source.SceneData.FitsInstanceCount(InstanceCount)) return false;
			return Source.Metadata.bSupportsDynamicInstancing || (DrawRuns && Source.Metadata.SupportsInstanceCulling());
		};
		uint32 Output = 0;
		for (uint32 First = 0; First < Visible.size();)
		{
			if (!CanGroup(Visible[First]))
			{
				Visible[Output++] = Visible[First++];
				continue;
			}
			uint32 End = First + 1;
			// Unbucketed draws still need their own culling argument, including native ISM ranges.
			const auto& LeaderDraw = Visible[First];
			const bool bCull = DrawRuns && Sources[LeaderDraw.FirstInstanceInput].Metadata.SupportsInstanceCulling();
			// A native range owns its argument even when another source shares the command.
			if (bMerge && LeaderDraw.StateBucketId != INDEX_NONE
				&& Sources[LeaderDraw.FirstInstanceInput].Metadata.Culling != EMeshInstanceCulling::Required)
			{
				for (; End < Visible.size(); ++End)
				{
					const auto& Next = Visible[End];
					if (Next.StateBucketId != LeaderDraw.StateBucketId || Next.BasePass != LeaderDraw.BasePass
						|| Next.DepthBias != LeaderDraw.DepthBias || !CanGroup(Next)
						|| Sources[Next.FirstInstanceInput].Metadata.Culling == EMeshInstanceCulling::Required
						|| (DrawRuns && Sources[Next.FirstInstanceInput].Metadata.SupportsInstanceCulling() != bCull)) break;
				}
			}

			const uint32 RunStart = Output;
			while (First < End)
			{
				auto Leader = Visible[First];
				uint32 Next = First + 1;
				if (bMerge && Sources[Leader.FirstInstanceInput].Metadata.bSupportsDynamicInstancing)
					while (Next < End && Sources[Visible[Next].FirstInstanceInput].Metadata.bSupportsDynamicInstancing)
						++Next;
				if (Next - First > 1) Leader.NumInstances = Leader.NumSourceDraws = Next - First;
				Visible[Output++] = Leader;
				First = Next;
			}
			if (bCull)
				DrawRuns->push_back({RunStart, Output - RunStart});
		}
		Visible.resize(Output);
	}

	static auto AppendDirectIds(FVisibleMeshDrawCommand& Item, std::span<const FMeshDrawInstance> Sources,
		std::vector<uint32>& Ids) -> bool
	{
		const auto Group = Sources.subspan(Item.FirstInstanceInput, Item.NumSourceDraws);
		const auto& Source = Group.front();
		const auto& Data = Source.SceneData;
		if (!Data.HasInstanceId()) return false;
		const uint32 Override = Data.GetInstanceCountOverride();
		const auto Count = Item.NumSourceDraws > 1 ? Item.NumSourceDraws
			: Override ? Override : std::max(1u, Source.Metadata.InstanceCount);
		if (Ids.size() + uint64(Count) > UINT32_MAX / sizeof(uint32)) return false;
		Item.PrimitiveIdBufferOffset = static_cast<uint32>(Ids.size());
		if (Item.NumSourceDraws > 1)
			for (const auto& Member : Group) Ids.push_back(Member.SceneData.InstanceId);
		else if (!Override) Ids.insert(Ids.end(), Count, Data.InstanceId);
		else
		{
			Ids.resize(Ids.size() + Count);
			auto Out = Ids.end() - Count;
			Data.ForEachInstanceRange([&](uint32 First, uint32 Length) {
				std::iota(Out, Out + Length, First);
				Out += Length;
			});
		}
		return true;
	}
}

namespace Durin
{
	struct alignas(16) FInstanceCullingView final
	{
		std::array<FVector4f, 6> Planes{};
		FVector4f WorldOriginAndRelativeTolerance{};
		FVector4f ViewOriginLow{}; // w stores the first unculled output slot.
		uint32 FirstBatch = 0;
		uint32 PlaneCount = 0;
		uint32 FirstArgument = 0;
		uint32 FirstVisibleInstance = 0;
	};
	static_assert(sizeof(FInstanceCullingView) == 144);

	namespace
	{
		class FInstanceCullingComputeShader final : public FGlobalShader
		{
		public:
			BEGIN_RDG_SHADER_PARAMETER_STRUCT(FInstanceCullingComputeShader,
				"FInstanceCullingPassParameters", ERDGPassType::Compute)
				RDG_SHADER_STORAGE_BUFFER(ItemBuffer, ERDGUse::Read)
				RDG_SHADER_STORAGE_BUFFER(VisibleInstances, ERDGUse::Write)
				RDG_SHADER_STORAGE_BUFFER(IndirectArguments, ERDGUse::ReadWrite)
				RDG_SHADER_STORAGE_BUFFER(InstanceSceneData, ERDGUse::Read)
				RDG_SHADER_STORAGE_BUFFER(CullingViews, ERDGUse::Read)
				RDG_SHADER_STORAGE_BUFFER(BatchBuffer, ERDGUse::Read)
			END_RDG_SHADER_PARAMETER_STRUCT()
			DURIN_DECLARE_GLOBAL_SHADER(FInstanceCullingComputeShader, FGlobalShader, "/Engine/InstanceCulling",
				EShaderFrequency::Compute, "CullMain");
		};
		DURIN_IMPLEMENT_GLOBAL_SHADER(FInstanceCullingComputeShader);
		const FGlobalShaderSetRegistration GInstanceCullingShaderSet(
			"Renderer", "InstanceCulling", EShaderRequestEligibility::GameAndEditor, {&FInstanceCullingComputeShader::StaticType()}
		);

		using FBalancer = FInstanceCullingLoadBalancer;
		constexpr uint32 InstancesPerCullingGroup = FBalancer::ThreadGroupSize;
		static_assert(FInstanceCullingContext::MaximumCandidates < (1u << (32 - FBalancer::PrefixBits)));

		struct FMergedBatch
		{
			FBalancer::FPackedBatch Batch;
			uint32 ViewIndex;
		};
		static_assert(sizeof(FMergedBatch) == 8);

		struct FCullingBatchSize
		{
			uint64 Instances = 0, Items = 0, Arguments = 0, Groups = 0, Views = 0;

			auto With(uint64 NumInstances, uint64 NumItems, uint64 NumArguments) const -> FCullingBatchSize
			{
				return {Instances + NumInstances, Items + NumItems, Arguments + NumArguments,
					Groups + (NumInstances + InstancesPerCullingGroup - 1) / InstancesPerCullingGroup, Views + 1};
			}

			auto Fits(uint32 MaxBytes, uint32 MaxGroups) const -> bool
			{
				return Instances <= MaxBytes / sizeof(uint32) && Items <= FBalancer::OffsetLimit
					&& Items <= MaxBytes / sizeof(FBalancer::FPackedItem)
					&& Arguments <= MaxBytes / sizeof(FRHIDrawIndexedIndirectArguments)
					&& Groups <= MaxBytes / sizeof(FMergedBatch) && Groups <= MaxGroups
					&& Views <= MaxBytes / sizeof(FInstanceCullingView);
			}

			auto GetGeneratedBytes() const -> size_t
			{
				return Items * sizeof(FBalancer::FPackedItem) + Groups * sizeof(FMergedBatch)
					+ Instances * sizeof(uint32) + Arguments * sizeof(FRHIDrawIndexedIndirectArguments);
			}
		};

		auto MakeInstanceCullingView(const FVector3& ViewLocation, const std::optional<FViewFrustum>& Frustum)
			-> std::shared_ptr<const FInstanceCullingView>
		{
			FInstanceCullingView Uniform;
			const FVector3f OriginHigh(ViewLocation);
			Uniform.WorldOriginAndRelativeTolerance = FVector4f(OriginHigh, PlaneTouchRelativeEpsilon);
			Uniform.ViewOriginLow = FVector4f(FVector3f(ViewLocation - FVector3(OriginHigh)), 0.f);
			if (!Math::IsFinite(Uniform.WorldOriginAndRelativeTolerance) || !Math::IsFinite(Uniform.ViewOriginLow)) return {};
			if (Frustum)
			{
				for (const FVector4& Plane : Frustum->Planes)
				{
					const FVector3 Normal(Plane);
					const FVector4f TranslatedPlane(FVector4(Normal, Plane.w + Math::Dot(Normal, ViewLocation)));
					if (!Math::IsFinite(TranslatedPlane)) return {};
					Uniform.Planes[Uniform.PlaneCount++] = TranslatedPlane;
				}
			}
			return std::make_shared<const FInstanceCullingView>(Uniform);
		}

	} // namespace
	struct FInstanceCullingResources::FState
	{
		TShaderMapRef<FInstanceCullingComputeShader> Shader;
		FComputePipelineStateInitializer PipelineInitializer;
	};
	FInstanceCullingResources::FInstanceCullingResources() = default;
	FInstanceCullingResources::~FInstanceCullingResources() = default;

	auto FInstanceCullingResources::Prepare_RenderThread() -> bool
	{
		if (!State)
		{
			auto Shader = GetGlobalShaderMap().GetShader<FInstanceCullingComputeShader>();
			auto* ComputeRHI = Shader.GetRHIShader(false);
			if (!ComputeRHI) return false;
			FComputePipelineStateInitializer Initializer;
			Initializer.ComputeShader = ComputeRHI;
			Initializer.PipelineLayout = Shader.GetPipelineLayout();
			State = std::make_unique<FState>(FState{std::move(Shader), std::move(Initializer)});
		}
		return true;
	}

	FInstanceCullingManager::FInstanceCullingManager(FRDGBuilder& InGraph, FSceneUniformBuffer& InSceneUniforms, FInstanceCullingResources& InResources)
		: SceneUniforms(InSceneUniforms)
		, Graph(InGraph)
		, Resources(InResources)
	{
		if (const auto* Caps = GDynamicRHI ? GDynamicRHI->RHIGetCapabilities() : nullptr)
		{
			MaxStorageBytes = Caps->MaxStorageBufferRange;
			MaxGroups = Caps->MaxComputeWorkGroupCount[0];
		}
	}

	FInstanceCullingContext::FInstanceCullingContext(std::shared_ptr<const FInstanceCullingView> InView, RendererPrivate::EMeshPipelinePass InPass, FInstanceCullingManager& InManager)
		: Manager(InManager)
		, Scene(InManager.SceneUniforms.GetBuffer(InManager.Graph).operator->())
		, View(std::move(InView))
		, Pass(InPass)
	{}
	auto FInstanceCullingManager::RegisterView(const FSceneView& View, std::optional<FViewFrustum> Frustum) -> uint32
	{
		require(Views.size() < UINT32_MAX);
		Views.push_back(MakeInstanceCullingView(View.ViewLocation, Frustum));
		return static_cast<uint32>(Views.size() - 1);
	}
	auto FInstanceCullingManager::CreateContext(uint32 ViewId, RendererPrivate::EMeshPipelinePass Pass, bool bCullInstances) -> std::shared_ptr<FInstanceCullingContext>
	{
		require(ViewId < Views.size());
		auto Context = std::make_shared<FInstanceCullingContext>(Views[ViewId], Pass, *this);
		Context->bCullInstances = bCullInstances;
		return Context;
	}
	auto FInstanceCullingSetup::SetupPass(FMeshDrawCommandPassSet& Draws, RendererPrivate::EMeshPipelinePass Pass,
		uint32 ViewId, FInstanceCullingDrawParams& Output, FInstanceCullingTelemetry& Stats, bool bObserveVisibility) const -> bool
	{
		const auto Buffer = Manager.SceneUniforms.GetBuffer(Manager.Graph);
		const auto Count = Buffer.operator->() ? Buffer->GPUSceneNumAllocatedInstances : 0;
		const bool Cull = Pass == RendererPrivate::EMeshPipelinePass::GBuffer && Options.bEnableGPUCulling;
		std::shared_ptr<FInstanceCullingContext> Context;
		if (std::as_const(Draws).Get(Pass).GetMaxNumDraws() || Pass == RendererPrivate::EMeshPipelinePass::GBuffer)
		{
			if (Cull) ++Stats.GPUCullingRequestedViews;
			else ++Stats.GPUCullingPolicyDisabledViews;
			if (Options.bEnableIndirectDraws)
			{
				const auto* Caps = GDynamicRHI ? GDynamicRHI->RHIGetCapabilities() : nullptr;
				if (!Caps || !Caps->bSupportsIndirectDraw || !Manager.MaxGroups || !Manager.MaxStorageBytes)
					++Stats.GPUCullingUnsupportedViews;
				else if (!Manager.Resources.Prepare_RenderThread()) ++Stats.GPUCullingResourcesUnavailableViews;
				else Context = Manager.CreateContext(ViewId, Pass, Cull);
			}
		}
		if (!RendererPrivate::DispatchInstanceSetup(Manager.Graph, Draws, Submission, Options.bEnableDynamicInstancing, Count, Context))
			return false;
		Manager.AddBatch(Draws, Pass, Stats, Output, Options.bEnableAsyncCompute, Cull && bObserveVisibility);
		return true;
	}

	auto FInstanceCullingContext::PrepareSubmission(RendererPrivate::FParallelMeshDrawCommandPass& Draws,
		const FGPUSceneDynamicContext* Submission, bool bMerge, uint32 InstanceCount) -> bool
	{
		using namespace RendererPrivate;
		auto* GPU = Draws.InstanceCullingContext.get();
		auto& Visible = Draws.VisibleMeshDrawCommands;
		auto& Sources = Draws.Instances;
		if (!Submission) return !GPU;
		if (GPU)
		{
			if (!GPU->IsCullingEnabled())
				for (auto& Source : Sources)
					if (Source.Metadata.Culling == EMeshInstanceCulling::Optional)
						Source.Metadata.Culling = EMeshInstanceCulling::None;
			GPU->SetupDrawCommands(Visible, Sources, Submission, nullptr, bMerge);
		}
		else GroupMeshDrawCommands(Visible, Sources, bMerge, nullptr, InstanceCount);

		// Preserve pass order for direct-only backends and individual admission failures.
		for (auto& Item : Visible)
			if (Item.InstanceIdStream == FInstanceCullingDrawParams::Direct && !AppendDirectIds(Item, Sources, Draws.DirectIds))
				return false;
		return true;
	}

	auto FInstanceCullingContext::SetupDrawCommands(RendererPrivate::FMeshCommandOneFrameArray& VisibleMeshDrawCommands,
		std::span<const RendererPrivate::FMeshDrawInstance> Sources,
		const FGPUSceneDynamicContext* Submission, FInstanceCullingAdmissionDiagnostics* OutDiagnostics, bool bMerge, size_t MaximumGeneratedBytes) -> bool
	{
		require(!bBuilt);
		LoadBalancer.Reset(); Arguments.clear();
		const auto* Instances = Scene ? Scene->GPUSceneInstanceSceneData : nullptr;
		const uint32 InstanceCount = Instances ? std::min<uint32>(Scene->GPUSceneNumAllocatedInstances,
			static_cast<uint32>(Instances->GetRange().Size / sizeof(FInstanceSceneShaderData))) : 0;
		std::vector<RendererPrivate::FMeshDrawCommandRun> DrawRuns;
		RendererPrivate::GroupMeshDrawCommands(VisibleMeshDrawCommands, Sources, bMerge, &DrawRuns, InstanceCount);
		ArgumentIndices.assign(VisibleMeshDrawCommands.size(), InvalidArgument);
		bDispatched = false;
		SceneCapacityBytes = StandaloneSceneCapacityBytes = 0;
		FInstanceCullingAdmissionDiagnostics Diagnostics;
		const bool bMatchesScene = Submission && Manager.SceneUniforms.IsFor(Submission->GetGPUScene());
		bool bHasAdmittedDraws = false;
		size_t SparseRuns = 0, AdmittedInstances = 0;

		const auto GetInstanceCount = [](std::span<const RendererPrivate::FMeshDrawInstance> DrawSources) {
			size_t Count = 0;
			for (const auto& Source : DrawSources) Count += std::max(1u, Source.SceneData.GetInstanceCountOverride());
			return Count;
		};
		std::vector<bool> Admitted(VisibleMeshDrawCommands.size());
		for (uint32 Index = 0; Index < VisibleMeshDrawCommands.size(); ++Index)
		{
			const auto& Visible = VisibleMeshDrawCommands[Index];
			const size_t NumSourceDraws = Visible.NumSourceDraws;
			const auto* Command = Visible.Command;
			if (!NumSourceDraws || Visible.FirstInstanceInput > Sources.size() || NumSourceDraws > Sources.size() - Visible.FirstInstanceInput)
			{ Diagnostics.PreparationUnavailableCandidates += NumSourceDraws; continue; }
			const auto DrawSources = Sources.subspan(Visible.FirstInstanceInput, NumSourceDraws);
			const bool bCull = DrawSources.front().Metadata.SupportsInstanceCulling();
			if (!Command || (bCull && (!Command->IndexBuffer || !std::holds_alternative<FRHIDrawIndexedArguments>(Command->DrawParameters)))
				|| std::ranges::any_of(DrawSources, [this, bCull](const auto& Source) {
					return !(bCull ? Source.Metadata.SupportsInstanceCulling() : Source.Metadata.bSupportsDynamicInstancing)
						|| (Pass == RendererPrivate::EMeshPipelinePass::GBuffer && !Source.Metadata.bSupportsGBuffer);
				}))
			{ Diagnostics.IncompatibleCandidates += GetInstanceCount(DrawSources); continue; }
			// A masked depth shader can read its mask entirely from scene data.
			// Its compiled material layout may be empty just like opaque depth.
			if (!Submission || !Instances || !View || !Command->CachedPipelineId
				|| (Pass != RendererPrivate::EMeshPipelinePass::ShadowDepth && !Command->FragmentBindings)
				|| std::ranges::any_of(DrawSources, [InstanceCount](const auto& Payload) {
					return !Payload.SceneData.FitsInstanceCount(std::min(InstanceCount, FBalancer::OffsetLimit));
				}))
			{ Diagnostics.PreparationUnavailableCandidates += GetInstanceCount(DrawSources); continue; }
			if (!bMatchesScene)
			{ Diagnostics.IncompatibleCandidates += GetInstanceCount(DrawSources); continue; }
			bHasAdmittedDraws = true;
			if (bCull)
			{
				for (const auto& Source : DrawSources)
				{
					AdmittedInstances += std::max(1u, Source.SceneData.GetInstanceCountOverride());
					if (Source.SceneData.Runs) SparseRuns += Source.SceneData.Runs->NumRuns;
				}
			}
			else AdmittedInstances += NumSourceDraws;
			Admitted[Index] = true;
		}
		if (bHasAdmittedDraws)
		{
			auto& Bytes = Submission->IsUsingPersistentGPUScene() ? SceneCapacityBytes : StandaloneSceneCapacityBytes;
			for (const auto* SRV : {Scene->GPUScenePrimitiveSceneData, Instances, Scene->GPUSceneInstancePayloadData})
				if (SRV) Bytes += SRV->GetRange().Size;
		}
		const auto Budget = std::min(MaximumGeneratedBytes, FInstanceCullingContext::MaximumGeneratedBytes);
		// A dense range contributes one item per batch. Sparse ranges can
		// cross boundaries, but there is at most one item per instance.
		const size_t Slots = std::min(AdmittedInstances, MaximumCandidates);
		const size_t Groups = (Slots + InstancesPerCullingGroup - 1) / InstancesPerCullingGroup;
		const size_t InputBudget = std::min<size_t>(Budget, Manager.MaxStorageBytes);
		LoadBalancer.ReserveStorage(std::min({Groups, size_t(Manager.MaxGroups), InputBudget / sizeof(FMergedBatch)}),
			std::min({Slots, SparseRuns + Groups, InputBudget / sizeof(FBalancer::FPackedItem)}));
		const auto FitsBudget = [&](size_t NumItems, size_t NumInstances, size_t NumArguments) {
			const auto Size = FCullingBatchSize{}.With(NumInstances, NumItems, NumArguments);
			return Size.GetGeneratedBytes() <= Budget && Size.Fits(Manager.MaxStorageBytes, Manager.MaxGroups);
		};
		for (const auto& Run : DrawRuns)
		{
			const auto Group = Run.GetDrawIndices();
			size_t NumInstances = 0;
			if (std::ranges::any_of(Group, [&](uint32 Index) { return !Admitted[Index]; })) continue;
			for (uint32 Index : Group)
			{
				const auto& Item = VisibleMeshDrawCommands[Index];
				NumInstances += GetInstanceCount(Sources.subspan(Item.FirstInstanceInput, Item.NumSourceDraws));
			}
			if (NumInstances > MaximumCandidates - LoadBalancer.GetTotalNumInstances())
			{ Diagnostics.OverflowCandidates += NumInstances; continue; }

			const uint32 ArgumentIndex = static_cast<uint32>(Arguments.size());
			const uint32 FirstCandidate = LoadBalancer.GetTotalNumInstances();
			const auto Checkpoint = LoadBalancer.Checkpoint();
			for (const auto Item : Group)
			{
				const auto& Visible = VisibleMeshDrawCommands[Item];
				for (const auto& Source : Sources.subspan(Visible.FirstInstanceInput, Visible.NumSourceDraws))
				{
					Source.SceneData.ForEachInstanceRange([&](uint32 First, uint32 Count) {
						LoadBalancer.Add(First, Count, ArgumentIndex);
					});
				}
			}
			if (!FitsBudget(LoadBalancer.GetItems().size(), LoadBalancer.GetTotalNumInstances(), Arguments.size() + 1))
			{
				LoadBalancer.Restore(Checkpoint);
				Diagnostics.OverflowCandidates += NumInstances;
				continue;
			}

			ArgumentIndices[Run.FirstCommand] = ArgumentIndex;
			VisibleMeshDrawCommands[Run.FirstCommand].InstanceIdStream = FInstanceCullingDrawParams::Visible;
			VisibleMeshDrawCommands[Run.FirstCommand].NumInstances = static_cast<uint32>(NumInstances);
			const auto Direct = std::get<FRHIDrawIndexedArguments>(VisibleMeshDrawCommands[Group.front()].Command->DrawParameters);
			Arguments.push_back({.IndexCount = Direct.IndexCount, .InstanceCount = bCullInstances ? 0u : static_cast<uint32>(NumInstances), .FirstIndex = Direct.FirstIndex,
				.VertexOffset = Direct.VertexOffset, .FirstInstance = FirstCandidate});
		}
		// Keep indirect argument ranges contiguous for visibility readback. Direct
		// commands write ordered IDs into the tail of the same per-view output.
		// Without visibility tests, every lane writes in order and indirect counts are already final.
		CandidateCount = bCullInstances ? LoadBalancer.GetTotalNumInstances() : 0;
		size_t Output = 0, RunIndex = 0;
		for (uint32 First = 0; First < VisibleMeshDrawCommands.size();)
		{
			while (RunIndex < DrawRuns.size() && DrawRuns[RunIndex].FirstCommand < First) ++RunIndex;
			const uint32 Argument = ArgumentIndices[First];
			const bool bAdmitted = Admitted[First];
			auto Leader = VisibleMeshDrawCommands[First++];
			if (Argument != InvalidArgument)
			{
				const auto& Run = DrawRuns[RunIndex];
				while (First < Run.FirstCommand + Run.NumCommands)
				{
					const auto& Item = VisibleMeshDrawCommands[First++];
					Leader.NumSourceDraws += Item.NumSourceDraws;
				}
			}
			else if (bAdmitted && !Sources[Leader.FirstInstanceInput].Metadata.SupportsInstanceCulling())
			{
				const auto Count = Leader.NumSourceDraws;
				if (Count > MaximumCandidates - LoadBalancer.GetTotalNumInstances()
					|| !FitsBudget(LoadBalancer.GetItems().size() + Count, LoadBalancer.GetTotalNumInstances() + Count, Arguments.size()))
					Diagnostics.OverflowCandidates += Count;
				else
				{
					Leader.PrimitiveIdBufferOffset = LoadBalancer.GetTotalNumInstances();
					Leader.InstanceIdStream = FInstanceCullingDrawParams::Visible;
					for (const auto& Source : Sources.subspan(Leader.FirstInstanceInput, Count))
						LoadBalancer.Add(Source.SceneData.InstanceId, 1, static_cast<uint32>(Arguments.size()));
				}
			}
			VisibleMeshDrawCommands[Output] = Leader;
			ArgumentIndices[Output++] = Argument;
		}
		VisibleMeshDrawCommands.resize(Output);
		ArgumentIndices.resize(Output);
		Admission = Diagnostics;
		if (OutDiagnostics) *OutDiagnostics = Diagnostics;
		return LoadBalancer.GetTotalNumInstances() != 0;
	}

	auto FInstanceIdShaderParameters::GetRDGParametersMetadata() -> const FRDGParametersMetadata*
	{
		using P = FInstanceIdShaderParameters;
		static constexpr std::array Members{
#define INSTANCE_CULLING_DRAW_OFFSET(Name)
#define INSTANCE_CULLING_ID_SRV(Name) MakeMeshShaderBufferReadMetadata<P, decltype(P::Name)>(#Name, offsetof(P, Name)),
#include "Material/InstanceCullingStaticSlot.inl"
#undef INSTANCE_CULLING_ID_SRV
#undef INSTANCE_CULLING_DRAW_OFFSET
		};
		static const auto Metadata = MakeInlineRDGParametersMetadata<P>("FInstanceIdShaderParameters", Members, true,
			ERHIUniformBufferStaticSlot::InstanceCulling);
		return &Metadata;
	}
	auto FInstanceCullingDrawParams::GetRDGParametersMetadata() -> const FRDGParametersMetadata*
	{
		using P = FInstanceCullingDrawParams;
		static const std::array Members{
			MakeRDGUniformBufferMetadata<FGPUSceneResourceParameters>("Scene", offsetof(P, Scene)),
			MakeRDGUniformBufferMetadata<FInstanceIdShaderParameters, P::StreamCount>("InstanceIds", offsetof(P, InstanceIds)),
			MakeRDGIndirectArgumentMetadata<P, decltype(DrawIndirectArgsBuffer)>("DrawIndirectArgsBuffer", offsetof(P, DrawIndirectArgsBuffer))};
		static const auto Metadata = MakeInlineRDGParametersMetadata<P>("FInstanceCullingDrawParams", Members);
		return &Metadata;
	}
	auto GetMeshDrawCommandOverrideArgs(const FInstanceCullingDrawParams& P) -> RendererPrivate::FMeshDrawCommandOverrideArgs
	{
		RendererPrivate::FMeshDrawCommandOverrideArgs Args{.PassParameters = &P};
		if (const auto& Arguments = P.DrawIndirectArgsBuffer; Arguments.GetBuffer())
		{
			const auto Range = Arguments.GetRange();
			Args.IndirectArgsBuffer = Arguments.GetBuffer()->GetRHI();
			Args.IndirectArgsByteOffset = Range.Offset;
			Args.IndirectArgsByteSize = Range.Size;
		}
		return Args;
	}

	auto FInstanceCullingContext::GetCullingBufferBytes() const -> size_t
	{
		return FCullingBatchSize{}.With(LoadBalancer.GetTotalNumInstances(), LoadBalancer.GetItems().size(), Arguments.size()).GetGeneratedBytes();
	}

	auto FInstanceCullingContext::RecordBuild(FInstanceCullingTelemetry& Telemetry, bool bAsyncCompute) -> void
	{
		require(!bBuilt);
		bBuilt = true;
		Telemetry.GPUCullingSceneCapacityBytes += SceneCapacityBytes;
		Telemetry.GPUCullingStandaloneSceneCapacityBytes += StandaloneSceneCapacityBytes;
		Telemetry.GPUCullingIncompatibleCandidates += Admission.IncompatibleCandidates;
		Telemetry.GPUCullingPreparationUnavailableCandidates += Admission.PreparationUnavailableCandidates;
		Telemetry.GPUCullingOverflowCandidates += Admission.OverflowCandidates;
		if (!LoadBalancer.GetTotalNumInstances())
		{
			++Telemetry.GPUCullingNoEligibleGroupViews;
			return;
		}
		Telemetry.GPUCullingCandidates += CandidateCount;
		Telemetry.GPUCullingGroups += Arguments.size();
		Telemetry.GPUCullingCommands += Arguments.size();
		Telemetry.GPUCullingBufferBytes += GetCullingBufferBytes();
		Telemetry.GPUCullingAsyncComputeEligibleViews += bAsyncCompute ? 1u : 0u;
	}

	// Each context keeps its local payloads. Only the table bases and dispatch
	// dimensions are global to a merged submission.
	struct FInstanceCullingMergedContext
	{
		struct FBatch
		{
			std::shared_ptr<FInstanceCullingContext> Context;
			FInstanceCullingTelemetry* Telemetry;
			FInstanceCullingDrawParams* Output;
			FInstanceCullingView View;
		};

		std::vector<FBatch> Batches;
		FCullingBatchSize Size;
		bool bAsyncCompute = false;
		bool bObserveVisibility = false;
		FByteBuffer Items, Groups, Views, Arguments;

		auto MergeBatches() -> void
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.InstanceCulling.MergeBatches");
			const auto Append = []<typename T>(FByteBuffer& Out, std::span<const T> Values) {
				const auto Bytes = std::as_bytes(Values);
				Out.insert(Out.end(), Bytes.begin(), Bytes.end());
			};
			Items.reserve(Size.Items * sizeof(FBalancer::FPackedItem));
			Groups.reserve(Size.Groups * sizeof(FMergedBatch));
			Views.reserve(Size.Views * sizeof(FInstanceCullingView));
			Arguments.reserve(Size.Arguments * sizeof(FRHIDrawIndexedIndirectArguments));
			uint32 NextInstance = 0;
			for (uint32 Index = 0; Index < Batches.size(); ++Index)
			{
				auto& Batch = Batches[Index];
				const auto& Context = *Batch.Context;
				auto& View = Batch.View;
				View = *Context.View;
				View.FirstBatch = static_cast<uint32>(Groups.size() / sizeof(FMergedBatch));
				View.ViewOriginLow.w = static_cast<float>(Context.CandidateCount);
				View.FirstArgument = static_cast<uint32>(Arguments.size() / sizeof(FRHIDrawIndexedIndirectArguments));
				View.FirstVisibleInstance = NextInstance;
				NextInstance += Context.LoadBalancer.GetTotalNumInstances();
				// Setup has already assigned every lane. Rebase batch headers
				// only, then append the packed item stream unchanged.
				const uint32 ItemBase = static_cast<uint32>(Items.size() / sizeof(FBalancer::FPackedItem));
				for (const auto LocalBatch : Context.LoadBalancer.GetBatches())
				{
					const FMergedBatch Group{{LocalBatch.FirstAndCount + (ItemBase << FBalancer::CountBits)}, Index};
					Append(Groups, std::span(&Group, 1));
				}
				Append(Views, std::span(&std::as_const(View), 1));
				Append(Items, Context.LoadBalancer.GetItems());
				Append(Arguments, Context.GetArguments());
			}
			check(NextInstance == Size.Instances && Groups.size() == Size.Groups * sizeof(FMergedBatch));
			// A nonempty unculled dispatch still binds the shader's RWByteAddressBuffer.
			if (Arguments.empty()) Arguments.resize(sizeof(FRHIDrawIndexedIndirectArguments));
		}
	};

	auto FInstanceCullingManager::AddBatch(FMeshDrawCommandPassSet& Passes, RendererPrivate::EMeshPipelinePass Pass, FInstanceCullingTelemetry& Telemetry,
		FInstanceCullingDrawParams& Output, bool bAsyncCompute, bool bObserveVisibility) -> void
	{
		const auto& Entry = Passes.Entries[static_cast<size_t>(Pass)];
		if (!Entry) return;
		DeferredBatches[static_cast<size_t>(Pass)].push_back({&Telemetry, &Output, bAsyncCompute, bObserveVisibility, &Passes});
	}

	auto FInstanceCullingManager::BuildRenderingCommands(RendererPrivate::EMeshPipelinePass Pass) -> bool
	{
		auto Batches = std::move(DeferredBatches[static_cast<size_t>(Pass)]);
		FInstanceCullingMergedContext* Merged = nullptr;
		for (const auto& Batch : Batches)
		{
			// Final stream selection determines which graph resources exist.
			if (!Batch.Passes->UploadInstanceIds(Graph, Pass, *Batch.Output)) return false;
			auto* Plan = Batch.Passes->Get(Pass).GetInstanceCullingContext();
			if (!Plan) continue;
			auto& Context = *Plan;
			require(&Context.Manager == this);
			auto& Stats = *Batch.Telemetry;
			Context.RecordBuild(Stats, Batch.bAsyncCompute);
			if (!Context.LoadBalancer.GetTotalNumInstances()) continue;

			const auto Combined = [&](const FCullingBatchSize& Size) {
				return Size.With(Context.LoadBalancer.GetTotalNumInstances(), Context.LoadBalancer.GetItems().size(), Context.Arguments.size());
			};
			const auto Compatible = [&] {
				const auto& First = *Merged->Batches.front().Context;
				return Batch.bAsyncCompute == Merged->bAsyncCompute && Context.Scene == First.Scene
					&& Context.bCullInstances == First.bCullInstances;
			};
			if (!Merged || !Compatible() || !Combined(Merged->Size).Fits(MaxStorageBytes, MaxGroups))
			{
				if (Merged) DeclareBatch(*Merged);
				Merged = Graph.AllocObject<FInstanceCullingMergedContext>();
				Merged->bAsyncCompute = Batch.bAsyncCompute;
			}
			Merged->Size = Combined(Merged->Size);
			check(Merged->Size.Fits(MaxStorageBytes, MaxGroups));
			Merged->bObserveVisibility |= Batch.bObserveVisibility && Context.CandidateCount != 0;
			Merged->Batches.push_back({Context.shared_from_this(), &Stats, Batch.Output, {}});
		}
		if (Merged) DeclareBatch(*Merged);
		return true;
	}

	auto FInstanceCullingManager::DeclareBatch(FInstanceCullingMergedContext& Merged) -> void
	{
		Graph.AddSetupTask([&Merged] { Merged.MergeBatches(); }, true, ERDGSetupTaskWaitPoint::Resources);
		const auto Upload = [&](FByteBuffer& Data, uint32 Stride, const char* Name, uint32 ObservationTag = 0) {
			const auto Buffer = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(0, Stride,
				EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::DestinationCopy),
				.ObservationTag = ObservationTag}, Name, Stride, [&Data, Stride] { return Data.size() / Stride; });
			Graph.QueueBufferUploadOwned(Buffer, 0, [&Data] { return std::move(Data); });
			return Graph.CreateSRV(Buffer);
		};
		const auto Visible = Graph.CreateBuffer({
			.Buffer = FRHIBufferDesc(0, sizeof(uint32), EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::UnorderedAccess),
			.ObservationTag = static_cast<uint32>(ERDGAllocationObservation::GPUCullingVisible)},
			"Scene.InstanceCulling.VisibleInstances", sizeof(uint32), [&Merged] { return Merged.Size.Instances; });
		const auto Indirect = Graph.CreateBuffer({
			.Buffer = FRHIBufferDesc(0, sizeof(uint32),
				EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::DrawIndirect | EBufferUsageFlags::DestinationCopy
					| (Merged.bObserveVisibility ? EBufferUsageFlags::SourceCopy : EBufferUsageFlags::None)),
			.ObservationTag = static_cast<uint32>(ERDGAllocationObservation::GPUCullingArguments)},
			"Scene.InstanceCulling.IndirectArguments", sizeof(FRHIDrawIndexedIndirectArguments),
			[&Merged] { return Merged.Arguments.size() / sizeof(FRHIDrawIndexedIndirectArguments); });
		Graph.QueueBufferUploadOwned(Indirect, 0, [&Merged] { return std::move(Merged.Arguments); });

		using FParameters = FInstanceCullingComputeShader::FParameters;
		auto Parameters = Graph.AllocParameters<FParameters>();
		Parameters->ItemBuffer = Upload(Merged.Items, sizeof(FBalancer::FPackedItem), "Scene.InstanceCulling.Items",
			static_cast<uint32>(ERDGAllocationObservation::GPUCullingCandidates));
		Parameters->VisibleInstances = Graph.CreateUAV(Visible);
		Parameters->IndirectArguments = Graph.CreateUAV(Indirect);
		const auto& First = *Merged.Batches.front().Context;
		Parameters->InstanceSceneData = First.Scene->GPUSceneInstanceSceneData;
		Parameters->CullingViews = Upload(Merged.Views, sizeof(FInstanceCullingView), "Scene.InstanceCulling.Views");
		Parameters->BatchBuffer = Upload(Merged.Groups, sizeof(FMergedBatch), "Scene.InstanceCulling.Batches");

		static constexpr std::array PassNames{"Forward", "SortedTranslucency", "ShadowDepth", "GBuffer", "HitProxy",
			"SingleLayerWater", "SingleLayerWaterDepth", "Sky", "HybridSky"};
		static_assert(PassNames.size() == RendererPrivate::MeshPassSlotCount);
		const auto PassName = std::format("Scene.{}.GPUCulling", PassNames[static_cast<size_t>(First.Pass)]);
		const auto Pass = Graph.AddPass(PassName, ERDGPassType::Compute, Parameters,
			[ShaderState = Resources.State.get(), &Merged](FRHICommandListImmediate& Commands, const FParameters& P) {
				if (!ShaderState)
				{
					for (const auto& Entry : Merged.Batches) ++Entry.Telemetry->GPUCullingDispatchFailureViews;
					return;
				}
				TScopedRendererGPUTimingQuery Timing(Commands, RendererSamples::GPUCulling.Get());
				RendererPrivate::DispatchComputeShader(Commands, ShaderState->PipelineInitializer, ShaderState->Shader,
					P, {static_cast<uint32>(Merged.Size.Groups), 1, 1}, "InstanceCullingPipeline");
				Timing.Commit();
				for (const auto& Entry : Merged.Batches)
				{
					Entry.Context->bDispatched = true;
					++Entry.Telemetry->GPUCullingDispatchedViews;
				}
			});
		if (Merged.bAsyncCompute) Graph.SetPassAsyncComputeEligible(Pass);
		for (const auto& Entry : Merged.Batches)
		{
			const auto Ids = Graph.CreateBufferRange(Visible, [&Entry] {
				return FRDGBufferInterval{Entry.View.FirstVisibleInstance * sizeof(uint32), Entry.Context->GetLoadBalancer().GetTotalNumInstances() * sizeof(uint32)};
			});
			Entry.Output->InstanceIds[FInstanceCullingDrawParams::Visible] =
				Graph.CreateUniformBuffer(FInstanceIdShaderParameters{Graph.CreateSRV(Ids)});
			if (Entry.Context->Arguments.empty()) continue;
			Entry.Output->DrawIndirectArgsBuffer = Graph.CreateBufferRange(Indirect, [&Entry] {
				return FRDGBufferInterval{Entry.View.FirstArgument * sizeof(FRHIDrawIndexedIndirectArguments),
					Entry.Context->GetArguments().size_bytes()};
			});
		}
	}

	auto FInstanceCullingContext::SubmitDrawCommands(std::span<const RendererPrivate::FVisibleMeshDrawCommand> VisibleMeshDrawCommands,
		const RendererPrivate::FGraphicsMinimalPipelineStateSet& Pipelines, const RendererPrivate::FMeshDrawCommandOverrideArgs& OverrideArgs, uint32 StartIndex, uint32 NumMeshDrawCommands,
		FRHICommandList& Commands, FMeshDrawCommandStateCache* StateCache, RendererPrivate::FMeshDrawCommandPassStats* Statistics) const -> RendererPrivate::FMeshDrawCommandPassResult
	{
		RendererPrivate::FMeshDrawCommandPassResult Result;
		if (StartIndex > VisibleMeshDrawCommands.size() || NumMeshDrawCommands > VisibleMeshDrawCommands.size() - StartIndex
			|| ArgumentIndices.size() != VisibleMeshDrawCommands.size()
			|| OverrideArgs.InstanceIdByteOffset % sizeof(uint32) != 0)
		{ Result.bComplete = false; return Result; }
		FMeshDrawCommandStateCache LocalCache;
		auto& Cache = StateCache ? *StateCache : LocalCache;
		for (uint32 DrawIndex = StartIndex; DrawIndex < StartIndex + NumMeshDrawCommands; ++DrawIndex)
		{
			const auto Index = ArgumentIndices[DrawIndex];
			const auto& Visible = VisibleMeshDrawCommands[DrawIndex];
			const uint32 Before = Cache.DrawCalls;
			auto Submit = [&]() -> bool {
				if (Visible.InstanceIdStream == FInstanceCullingDrawParams::Visible && (!bDispatched || !OverrideArgs.PassParameters)) return false;
				if (Index == InvalidArgument) return Visible.SubmitDraw(Commands, Pipelines, &Cache, {.PassParameters = OverrideArgs.PassParameters});
				if (!bDispatched || !OverrideArgs.IndirectArgsBuffer || !OverrideArgs.PassParameters
					|| !EnumHasAnyFlags(OverrideArgs.IndirectArgsBuffer->GetUsage(), EBufferUsageFlags::DrawIndirect)) return false;
				const uint64 RelativeOffset = uint64(Index) * sizeof(FRHIDrawIndexedIndirectArguments);
				if (RelativeOffset > OverrideArgs.IndirectArgsByteSize
					|| sizeof(FRHIDrawIndexedIndirectArguments) > OverrideArgs.IndirectArgsByteSize - RelativeOffset) return false;
				auto DrawArgs = OverrideArgs;
				const uint64 GroupOffset = uint64(Arguments[Index].FirstInstance) * sizeof(uint32);
				if (GroupOffset > UINT64_MAX - DrawArgs.InstanceIdByteOffset) return false;
				DrawArgs.InstanceIdByteOffset += GroupOffset;
				DrawArgs.IndirectArgsByteOffset += RelativeOffset;
				DrawArgs.IndirectArgsByteSize = sizeof(FRHIDrawIndexedIndirectArguments);
				return Visible.SubmitDraw(Commands, Pipelines, &Cache, DrawArgs);
			};
			const bool Submitted = Submit();
			Result.Record(Visible.NumSourceDraws, Submitted, Cache.DrawCalls - Before, Index != InvalidArgument);
			if (Statistics) Statistics->Record(Visible.bSpline, Visible.NumSourceDraws, Submitted, Cache.DrawCalls - Before, Index != InvalidArgument);
		}
		return Result;
	}
}
