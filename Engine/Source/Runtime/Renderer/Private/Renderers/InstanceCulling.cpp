#include "Renderers/InstanceCulling.h"
#include "Renderers/MeshRenderPreparationCommon.h"
#include "Renderers/SceneRendererProfiling.h"
#include "Renderers/ComputePass.h"
#include "ComputeShaderUtils.h"
#include "Math/Operations.h"
#include "PipelineStateCache.h"
#include "RDG/RDGShaderParameters.h"
#include "RDG/RDGShaderParameterStruct.h"
#include "RHICommandList.h"
#include "RHIBufferUploadData.h"
#include "DynamicRHI.h"
#include "RHICapabilities.h"
#include "Renderers/MeshRendererShared.h"
#include "Shader/GlobalShader.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Renderers/ViewRenderTelemetry.h"
#include "SceneView.h"

#if defined(_M_X64) || defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace Durin::RendererPrivate
{
	// Native ranges still need indirect counts when visibility testing is disabled.
	static auto NeedsIndirect(const FMeshDrawInstance& Source, bool bVisibility) -> bool
	{
		return Source.Metadata.Culling == EMeshInstanceCulling::Required
			|| (Source.Metadata.Culling == EMeshInstanceCulling::Optional && (bVisibility || Source.SceneData.GetInstanceCountOverride()));
	}

	static auto GroupMeshDrawCommands(FMeshCommandOneFrameArray& Visible, std::span<const FMeshDrawInstance> Sources,
		bool bMerge, std::vector<FMeshDrawCommandRun>* DrawRuns, uint32 InstanceCount, bool bVisibility) -> void
	{
		const auto CanGroup = [&](const FVisibleMeshDrawCommand& Item) {
			if (!Item.Command || Item.FirstInstanceInput >= Sources.size()) return false;
			const auto& Source = Sources[Item.FirstInstanceInput];
			if (!Source.SceneData.FitsInstanceCount(InstanceCount)) return false;
			return Source.Metadata.bSupportsDynamicInstancing || (DrawRuns && NeedsIndirect(Source, bVisibility));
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
			const bool bCull = DrawRuns && NeedsIndirect(Sources[LeaderDraw.FirstInstanceInput], bVisibility);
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
						|| (DrawRuns && NeedsIndirect(Sources[Next.FirstInstanceInput], bVisibility) != bCull)) break;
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
		Item.DrawInfo = {FMeshDrawCommandInfo::Direct, static_cast<uint32>(Ids.size())};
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
		FVector4f ViewOriginLow{}; // w enables visibility testing for this view.
		uint32 FirstBatch = 0;
		uint32 PlaneCount = 0;
		uint32 FirstArgument = 0;
		uint32 FirstVisibleInstance = 0;
	};
	static_assert(sizeof(FInstanceCullingView) == 144);

	namespace
	{
		struct alignas(16) FCullingDispatch
		{
			uint32 NumBatches;
			uint32 Padding[3]{};
		};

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
				RDG_SHADER_UNIFORM_BUFFER_DYNAMIC(Dispatch)
			END_RDG_SHADER_PARAMETER_STRUCT()
			DURIN_DECLARE_GLOBAL_SHADER(FInstanceCullingComputeShader, FGlobalShader, "/Engine/InstanceCulling",
				EShaderFrequency::Compute, "CullMain");
		};
		DURIN_IMPLEMENT_GLOBAL_SHADER(FInstanceCullingComputeShader);
		class FUnCulledInstanceShader final : public FGlobalShader
		{
		public:
			BEGIN_RDG_SHADER_PARAMETER_STRUCT(FUnCulledInstanceShader, "FUnCulledInstanceParameters", ERDGPassType::Compute)
				RDG_SHADER_STORAGE_BUFFER(ItemBuffer, ERDGUse::Read)
				RDG_SHADER_STORAGE_BUFFER(VisibleInstances, ERDGUse::Write)
				RDG_SHADER_STORAGE_BUFFER(BatchBuffer, ERDGUse::Read)
				RDG_SHADER_UNIFORM_BUFFER_DYNAMIC(Dispatch)
			END_RDG_SHADER_PARAMETER_STRUCT()
			DURIN_DECLARE_GLOBAL_SHADER(FUnCulledInstanceShader, FGlobalShader, "/Engine/InstanceCullingUnCulled",
				EShaderFrequency::Compute, "UnCulledMain");
		};
		DURIN_IMPLEMENT_GLOBAL_SHADER(FUnCulledInstanceShader);
		const FGlobalShaderSetRegistration GInstanceCullingShaderSet(
			"Renderer", "InstanceCulling", EShaderRequestEligibility::GameAndEditor, {&FInstanceCullingComputeShader::StaticType()}
		);
		const FGlobalShaderSetRegistration GUnCulledInstanceShaderSet(
			"Renderer", "InstanceCullingUnCulled", EShaderRequestEligibility::GameAndEditor, {&FUnCulledInstanceShader::StaticType()}
		);

		using FBalancer = FInstanceCullingLoadBalancer;
		constexpr uint32 InstancesPerCullingGroup = FBalancer::ThreadGroupSize;

		struct FMergedBatch
		{
			FBalancer::FPackedBatch Batch;
			uint32 ViewOrOutputBase;
		};
		static_assert(sizeof(FMergedBatch) == 8);

		struct FBinSize
		{
			uint64 Items = 0, Groups = 0;

			auto Add(uint64 NumInstances, uint64 NumItems) -> void
			{
				Items += NumItems;
				Groups += (NumInstances + InstancesPerCullingGroup - 1) / InstancesPerCullingGroup;
			}

			auto Fits(uint32 MaxBytes, uint32 MaxGroups) const -> bool
			{
				return Items <= FBalancer::OffsetLimit && Items <= MaxBytes / sizeof(FBalancer::FPackedItem)
					&& Groups <= MaxBytes / sizeof(FMergedBatch) && Groups <= MaxGroups;
			}

			auto Bytes() const -> size_t { return Items * sizeof(FBalancer::FPackedItem) + Groups * sizeof(FMergedBatch); }
		};

		struct FCullingBatchSize
		{
			uint64 Instances = 0, Arguments = 0, Views = 0;
			FBinSize Generic, UnCulled;

			auto With(const FBalancer& Ranges, uint32 Singles, size_t NumArguments) const -> FCullingBatchSize
			{
				auto Size = *this;
				Size.Instances += Ranges.GetTotalNumInstances() + Singles;
				Size.Arguments += NumArguments;
				Size.Views += Ranges.GetTotalNumInstances() != 0;
				Size.Generic.Add(Ranges.GetTotalNumInstances(), Ranges.GetNumItems());
				Size.UnCulled.Add(Singles, Singles);
				return Size;
			}

			auto Fits(uint32 MaxBytes, uint32 MaxGroups) const -> bool
			{
				return Instances <= MaxBytes / sizeof(uint32) && Generic.Fits(MaxBytes, MaxGroups)
					&& UnCulled.Fits(MaxBytes, MaxGroups) && Arguments <= MaxBytes / sizeof(FRHIDrawIndexedIndirectArguments)
					&& Views <= MaxBytes / sizeof(FInstanceCullingView);
			}

			auto GetGeneratedBytes() const -> size_t
			{
				return Generic.Bytes() + UnCulled.Bytes() + Instances * sizeof(uint32)
					+ Arguments * sizeof(FRHIDrawIndexedIndirectArguments);
			}
		};

		auto MakeInstanceCullingView(FRDGBuilder& Graph, const FVector3& ViewLocation, const FViewFrustum* Frustum)
			-> const FInstanceCullingView*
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
			return Graph.AllocObject<FInstanceCullingView>(Uniform);
		}

	} // namespace
	struct FInstanceCullingResources::FState
	{
		template<typename T>
		struct TKernel
		{
			TShaderMapRef<T> Shader = GetGlobalShaderMap().GetShader<T>();
			FComputePipelineStateInitializer Pipeline = RendererPrivate::MakeComputePipelineInitializer(Shader, false);
		};
		TKernel<FInstanceCullingComputeShader> Generic;
		TKernel<FUnCulledInstanceShader> UnCulled;
	};
	FInstanceCullingResources::FInstanceCullingResources() = default;
	FInstanceCullingResources::~FInstanceCullingResources() = default;

	auto FInstanceCullingResources::Prepare_RenderThread() -> bool
	{
		if (!State)
		{
			auto Prepared = std::make_unique<FState>();
			if (!Prepared->Generic.Pipeline.ComputeShader || !Prepared->UnCulled.Pipeline.ComputeShader) return false;
			State = std::move(Prepared);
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
			bSupportsIndirectDraw = Caps->bSupportsIndirectDraw;
			MaxStorageBytes = Caps->MaxStorageBufferRange;
			DispatchLimits = Caps->MaxComputeWorkGroupCount;
			MaxGroups = FComputeShaderUtils::GetMaxGroupCountWrapped(DispatchLimits);
		}
	}

	auto FInstanceCullingManager::PrepareResources(FInstanceCullingTelemetry& Stats) -> bool
	{
		if (!bSupportsIndirectDraw || !MaxGroups || !MaxStorageBytes)
		{
			++Stats.GPUCullingUnsupportedViews;
			return false;
		}
		if (Resources.Prepare_RenderThread()) return true;
		++Stats.GPUCullingResourcesUnavailableViews;
		return false;
	}

	auto FInstanceCullingContext::Initialize(FInstanceCullingManager& Manager, const FSceneView& View,
		const FViewFrustum* Frustum) -> void
	{
		InstanceCullingManager = &Manager;
		CullingView = MakeInstanceCullingView(Manager.Graph, View.ViewLocation, Frustum);
		Scene = Manager.SceneUniforms.GetBuffer(Manager.Graph).operator->();
	}

	auto FInstanceCullingContext::IsForGraph(const FRDGBuilder& Graph) const -> bool
	{
		return !InstanceCullingManager || &InstanceCullingManager->Graph == &Graph;
	}

	FInstanceCullingContext::FInstanceCullingContext(RendererPrivate::EMeshPipelinePass InPass,
		FInstanceCullingManager& Manager, const FSceneView& View, const FSceneViewRenderOptions& Options,
		FInstanceCullingTelemetry& Stats, bool ObserveVisibility, const FViewFrustum* Frustum)
		: Pass(InPass)
	{
		const bool Cull = Pass == RendererPrivate::EMeshPipelinePass::GBuffer && Options.bEnableGPUCulling;
		if (Cull) ++Stats.GPUCullingRequestedViews;
		else ++Stats.GPUCullingPolicyDisabledViews;
		if (!Options.bEnableIndirectDraws || !Manager.PrepareResources(Stats)) return;

		Initialize(Manager, View, Frustum);
		BuildStats = &Stats;
		bCullInstances = Cull;
		bObserveVisibility = ObserveVisibility;
	}

	auto FInstanceCullingContext::SetupDrawCommands(RendererPrivate::FMeshCommandOneFrameArray& Visible,
		std::span<const RendererPrivate::FMeshDrawInstance> Sources, FGPUSceneDynamicContext& Submission,
		bool bMerge, uint32 InstanceCount) -> bool
	{
		using namespace RendererPrivate;
		if (UsesGeneratedIds()) SetupGeneratedCommands(Visible, Sources, Submission, bMerge);
		else GroupMeshDrawCommands(Visible, Sources, bMerge, nullptr, InstanceCount, false);

		// Preserve pass order for direct-only backends and individual admission failures.
		for (auto& Item : Visible)
			if (!Item.DrawInfo.UsesGeneratedIds() && !AppendDirectIds(Item, Sources, DirectIds))
				return false;
		if (!DirectIds.empty())
		{
			DirectSubmission = &Submission;
			const uint32 Generated = NumInstances();
			if (CanShareInstanceIds())
				for (auto& Item : Visible)
					if (!Item.DrawInfo.UsesGeneratedIds()) Item.DrawInfo.Offset += Generated;
		}
		return true;
	}

	auto FInstanceCullingContext::SetupGeneratedCommands(RendererPrivate::FMeshCommandOneFrameArray& VisibleMeshDrawCommands,
		std::span<const RendererPrivate::FMeshDrawInstance> Sources,
		const FGPUSceneDynamicContext& Submission, bool bMerge) -> void
	{
		require(InstanceCullingManager);
		const auto& Manager = *InstanceCullingManager;
		const auto* Instances = Scene ? Scene->GPUSceneInstanceSceneData : nullptr;
		const uint32 InstanceCount = Instances ? std::min<uint32>(Scene->GPUSceneNumAllocatedInstances,
			static_cast<uint32>(Instances->GetRange().Size / sizeof(FInstanceSceneShaderData))) : 0;
		std::vector<RendererPrivate::FMeshDrawCommandRun> DrawRuns;
		RendererPrivate::GroupMeshDrawCommands(VisibleMeshDrawCommands, Sources, bMerge, &DrawRuns, InstanceCount, bCullInstances);
		const bool bMatchesScene = Manager.SceneUniforms.IsFor(Submission.GetGPUScene());
		bool bHasAdmittedDraws = false;
		size_t SparseRuns = 0, AdmittedInstances = 0, AdmittedSingles = 0;

		const auto GetInstanceCount = [](std::span<const RendererPrivate::FMeshDrawInstance> DrawSources) {
			size_t Count = 0;
			for (const auto& Source : DrawSources) Count += std::max(1u, Source.SceneData.GetInstanceCountOverride());
			return Count;
		};
		std::vector<bool> Admitted(VisibleMeshDrawCommands.size());
		for (uint32 Index = 0; Index < VisibleMeshDrawCommands.size(); ++Index)
		{
			auto& Visible = VisibleMeshDrawCommands[Index];
			Visible.DrawInfo = {};
			const size_t NumSourceDraws = Visible.NumSourceDraws;
			const auto* Command = Visible.Command;
			if (!NumSourceDraws || Visible.FirstInstanceInput > Sources.size() || NumSourceDraws > Sources.size() - Visible.FirstInstanceInput)
			{ Admission.PreparationUnavailableCandidates += NumSourceDraws; continue; }
			const auto DrawSources = Sources.subspan(Visible.FirstInstanceInput, NumSourceDraws);
			const bool bCull = RendererPrivate::NeedsIndirect(DrawSources.front(), bCullInstances);
			if (!Command || (bCull && (!Command->IndexBuffer || !std::holds_alternative<FRHIDrawIndexedArguments>(Command->DrawParameters)))
				|| std::ranges::any_of(DrawSources, [this, bCull](const auto& Source) {
					return !(bCull ? RendererPrivate::NeedsIndirect(Source, bCullInstances) : Source.Metadata.bSupportsDynamicInstancing)
						|| (Pass == RendererPrivate::EMeshPipelinePass::GBuffer && !Source.Metadata.bSupportsGBuffer);
				}))
			{ Admission.IncompatibleCandidates += GetInstanceCount(DrawSources); continue; }
			// A masked depth shader can read its mask entirely from scene data.
			// Its compiled material layout may be empty just like opaque depth.
			if (!Instances || !CullingView || !Command->CachedPipelineId
				|| (Pass != RendererPrivate::EMeshPipelinePass::ShadowDepth && !Command->FragmentBindings)
				|| std::ranges::any_of(DrawSources, [InstanceCount](const auto& Payload) {
					return !Payload.SceneData.FitsInstanceCount(std::min(InstanceCount, FBalancer::OffsetLimit));
				}))
			{ Admission.PreparationUnavailableCandidates += GetInstanceCount(DrawSources); continue; }
			if (!bMatchesScene)
			{ Admission.IncompatibleCandidates += GetInstanceCount(DrawSources); continue; }
			bHasAdmittedDraws = true;
			if (bCull)
			{
				for (const auto& Source : DrawSources)
				{
					AdmittedInstances += std::max(1u, Source.SceneData.GetInstanceCountOverride());
					if (Source.SceneData.Runs) SparseRuns += Source.SceneData.Runs->NumRuns;
				}
			}
			else AdmittedSingles += NumSourceDraws;
			Admitted[Index] = true;
		}
		if (bHasAdmittedDraws)
		{
			auto& Bytes = Submission.IsUsingPersistentGPUScene() ? SceneCapacityBytes : StandaloneSceneCapacityBytes;
			for (const auto* SRV : {Scene->GPUScenePrimitiveSceneData, Instances, Scene->GPUSceneInstancePayloadData})
				if (SRV) Bytes += SRV->GetRange().Size;
		}
		// The output is shared. Each kernel has its own packed item table and dispatch.
		const size_t MaxSlots = Manager.MaxStorageBytes / sizeof(uint32);
		const size_t MaxGroups = std::min<size_t>(Manager.MaxGroups, Manager.MaxStorageBytes / sizeof(FMergedBatch));
		const size_t MaxItems = std::min<size_t>(FBalancer::OffsetLimit, Manager.MaxStorageBytes / sizeof(FBalancer::FPackedItem));
		const size_t MaxGeneric = std::min(MaxSlots, MaxGroups * InstancesPerCullingGroup);
		const size_t Slots = std::min(AdmittedInstances, MaxGeneric);
		const size_t Groups = (Slots + InstancesPerCullingGroup - 1) / InstancesPerCullingGroup;
		Generic.ReserveStorage(Groups, std::min({Slots, SparseRuns + Groups, MaxItems}));
		UnCulled.ReserveStorage(std::min({AdmittedSingles, MaxItems, MaxGroups * InstancesPerCullingGroup}));
		const auto FitsDeviceLimits = [&](uint32 NumSingles, size_t NumArguments) {
			const auto Size = FCullingBatchSize{}.With(Generic, NumSingles, NumArguments);
			return Size.Fits(Manager.MaxStorageBytes, Manager.MaxGroups);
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
			if (NumInstances > MaxGeneric - Generic.GetTotalNumInstances()
				|| IndirectArgs.size() >= FBalancer::PayloadLimit)
			{ Admission.OverflowCandidates += NumInstances; continue; }

			const uint32 ArgumentIndex = static_cast<uint32>(IndirectArgs.size());
			const uint32 FirstCandidate = Generic.GetTotalNumInstances();
			const auto Checkpoint = Generic.Checkpoint();
			bool bFits = true;
			for (const auto Item : Group)
			{
				const auto& Visible = VisibleMeshDrawCommands[Item];
				for (const auto& Source : Sources.subspan(Visible.FirstInstanceInput, Visible.NumSourceDraws))
				{
					Source.SceneData.ForEachInstanceRange([&](uint32 First, uint32 Count) {
						if (bFits) bFits = Generic.Add(First, Count, ArgumentIndex, MaxItems);
					});
				}
			}
			if (!bFits || !FitsDeviceLimits(0, IndirectArgs.size() + 1))
			{
				Generic.Restore(Checkpoint);
				Admission.OverflowCandidates += NumInstances;
				continue;
			}

			VisibleMeshDrawCommands[Run.FirstCommand].DrawInfo = {RendererPrivate::FMeshDrawCommandInfo::Indirect, ArgumentIndex};
			VisibleMeshDrawCommands[Run.FirstCommand].NumInstances = static_cast<uint32>(NumInstances);
			const auto Direct = std::get<FRHIDrawIndexedArguments>(VisibleMeshDrawCommands[Group.front()].Command->DrawParameters);
			IndirectArgs.push_back({.IndexCount = Direct.IndexCount, .InstanceCount = bCullInstances ? 0u : static_cast<uint32>(NumInstances), .FirstIndex = Direct.FirstIndex,
				.VertexOffset = Direct.VertexOffset, .FirstInstance = FirstCandidate});
		}
		// Keep indirect argument ranges contiguous for visibility readback. Direct
		// commands write ordered IDs into the tail of the same per-view output.
		// Without visibility tests, every lane writes in order and indirect counts are already final.
		size_t Output = 0, RunIndex = 0;
		for (uint32 First = 0; First < VisibleMeshDrawCommands.size();)
		{
			while (RunIndex < DrawRuns.size() && DrawRuns[RunIndex].FirstCommand < First) ++RunIndex;
			const bool bAdmitted = Admitted[First];
			auto Leader = VisibleMeshDrawCommands[First++];
			if (Leader.DrawInfo.UsesIndirectArgs())
			{
				const auto& Run = DrawRuns[RunIndex];
				while (First < Run.FirstCommand + Run.NumCommands)
				{
					const auto& Item = VisibleMeshDrawCommands[First++];
					Leader.NumSourceDraws += Item.NumSourceDraws;
				}
			}
			else if (bAdmitted && !RendererPrivate::NeedsIndirect(Sources[Leader.FirstInstanceInput], bCullInstances))
			{
				const auto Count = Leader.NumSourceDraws;
				if (Count > MaxSlots - NumInstances()
					|| !FitsDeviceLimits(UnCulled.GetTotalNumInstances() + Count, IndirectArgs.size()))
					Admission.OverflowCandidates += Count;
				else
				{
					Leader.DrawInfo = {RendererPrivate::FMeshDrawCommandInfo::UnCulled, NumInstances()};
					for (const auto& Source : Sources.subspan(Leader.FirstInstanceInput, Count))
						UnCulled.AddSingle(Source.SceneData.InstanceId);
				}
			}
			VisibleMeshDrawCommands[Output++] = Leader;
		}
		VisibleMeshDrawCommands.resize(Output);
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
	void FInstanceCullingDrawParams::SetInstanceIds(FRDGBuilder& Graph, FRDGBufferParameter Buffer)
	{
		InstanceIds[0] = Graph.CreateUniformBuffer(FInstanceIdShaderParameters{Graph.CreateSRV(Buffer)});
	}

	auto FInstanceCullingDrawParams::GetRDGParametersMetadata() -> const FRDGParametersMetadata*
	{
		using P = FInstanceCullingDrawParams;
		static const std::array Members{
			MakeRDGUniformBufferMetadata<FGPUSceneResourceParameters>("Scene", offsetof(P, Scene)),
			MakeRDGUniformBufferMetadata<FInstanceIdShaderParameters, std::tuple_size_v<decltype(InstanceIds)>>("InstanceIds", offsetof(P, InstanceIds)),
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

	auto FInstanceCullingContext::RecordBuild(FInstanceCullingTelemetry& Telemetry, bool bAsyncCompute) -> void
	{
		require(InstanceCullingManager);
		Telemetry.GPUCullingSceneCapacityBytes += SceneCapacityBytes;
		Telemetry.GPUCullingStandaloneSceneCapacityBytes += StandaloneSceneCapacityBytes;
		Telemetry.GPUCullingIncompatibleCandidates += Admission.IncompatibleCandidates;
		Telemetry.GPUCullingPreparationUnavailableCandidates += Admission.PreparationUnavailableCandidates;
		Telemetry.GPUCullingOverflowCandidates += Admission.OverflowCandidates;
		if (!NumInstances())
		{
			++Telemetry.GPUCullingNoEligibleGroupViews;
			return;
		}
		Telemetry.GPUCullingCandidates += GetCandidateCount();
		Telemetry.GPUCullingCommands += IndirectArgs.size();
		Telemetry.GPUCullingBufferBytes += FCullingBatchSize{}.With(Generic,
			UnCulled.GetTotalNumInstances(), IndirectArgs.size()).GetGeneratedBytes();
		Telemetry.GPUCullingAsyncComputeEligibleViews += bAsyncCompute ? 1u : 0u;
	}

	auto FUnCulledInstanceLoadBalancer::FillItems(std::span<const uint32> Source,
		std::span<std::byte> Destination) noexcept -> void
	{
		check(Destination.size() == Source.size() * sizeof(FBalancer::FPackedItem));
		auto* Out = Destination.data();
		size_t I = 0;
#if defined(_M_X64) || defined(__SSE2__)
		// Interleave four offsets and their view-local prefixes. Keep writes
		// sequential and unaligned: a preceding view can end on an odd item.
		auto Prefix = _mm_setr_epi32(0, 1, 2, 3);
		for (; I + 4 <= Source.size(); I += 4)
		{
			const auto Ids = _mm_loadu_si128(reinterpret_cast<const __m128i*>(Source.data() + I));
			const auto Offsets = _mm_or_si128(_mm_slli_epi32(Ids, FBalancer::CountBits), _mm_set1_epi32(1));
			_mm_storeu_si128(reinterpret_cast<__m128i*>(Out), _mm_unpacklo_epi32(Offsets, Prefix));
			_mm_storeu_si128(reinterpret_cast<__m128i*>(Out + 16), _mm_unpackhi_epi32(Offsets, Prefix));
			Prefix = _mm_and_si128(_mm_add_epi32(Prefix, _mm_set1_epi32(4)), _mm_set1_epi32(FBalancer::PrefixMask));
			Out += 4 * sizeof(FBalancer::FPackedItem);
		}
#endif
		for (; I < Source.size(); ++I)
		{
			const FBalancer::FPackedItem Item{(Source[I] << FBalancer::CountBits) | 1u,
				static_cast<uint32>(I) & FBalancer::PrefixMask};
			std::memcpy(Out, &Item, sizeof(Item));
			Out += sizeof(Item);
		}
	}

	// Each context keeps its local payloads. Only the table bases and dispatch
	// dimensions are global to a merged submission.
	struct FInstanceCullingMergedContext
	{
		struct FBatch
		{
			FInstanceCullingContext& Context;
			Tasks::FTask Setup;
			uint32 FirstVisibleInstance = 0;
			uint32 FirstArgument = 0;
		};

		std::vector<FBatch> Batches;
		FRDGPassHandle DirectUpload;
		FRDGBufferRef VisibleInstances = nullptr;
		FRDGBufferRef IndirectArgsBuffer = nullptr;
		const FGPUSceneResourceParameters* Scene = nullptr;
		FCullingBatchSize Size;
		bool bObserveVisibility = false;
		bool bAsyncCompute = false;
		struct FBin
		{
			FByteBuffer Groups;
			uint32 ItemBase = 0;

			auto Reserve(FBinSize Counts) -> void
			{
				Groups.reserve(Counts.Groups * sizeof(FMergedBatch));
			}

			auto Append(FBalancer::FPackedBatch Batch, uint32 ViewOrOutputBase) -> void
			{
				const FMergedBatch Header{{Batch.FirstAndCount + (ItemBase << FBalancer::CountBits)}, ViewOrOutputBase};
				AppendBytes(Groups, std::span(&Header, 1));
			}
		};
		FBin Generic, UnCulled;
		FByteBuffer Views, Arguments;

		template<typename T>
		static auto AppendBytes(FByteBuffer& Out, std::span<const T> Values) -> void
		{
			const auto Bytes = std::as_bytes(Values);
			Out.insert(Out.end(), Bytes.begin(), Bytes.end());
		}

		// Each setup task has finished by the resource wait point. Move the
		// item allocations in the same order used to rebase batch headers.
		auto TakeItems(bool Single) -> std::shared_ptr<const FRHIBufferUploadData>
		{
			if (!(Single ? Size.UnCulled : Size.Generic).Items)
				return FRHIBufferUploadData::Take(FByteBuffer(sizeof(FBalancer::FPackedItem)));
			if (Single)
			{
				std::vector<std::vector<uint32>> Ids;
				Ids.reserve(Batches.size());
				for (auto& Batch : Batches)
					if (Batch.Context.UnCulled.GetTotalNumInstances()) Ids.push_back(Batch.Context.UnCulled.TakeIds());
				return FRHIBufferUploadData::TakeSegments<uint32, FBalancer::FPackedItem, FUnCulledInstanceLoadBalancer::FillItems>(std::move(Ids));
			}
			std::vector<std::vector<FBalancer::FPackedItem>> Items;
			Items.reserve(Batches.size());
			for (auto& Batch : Batches)
				if (Batch.Context.Generic.GetTotalNumInstances()) Items.push_back(Batch.Context.Generic.TakeItems());
			return FRHIBufferUploadData::TakeSegments(std::move(Items));
		}

		auto MergeBatches() -> void
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Renderer.InstanceCulling.MergeBatches");
			// Until now Size was the reservation. Resolve exact prefixes in consumer order.
			Size = {};
			for (auto& Batch : Batches)
			{
				auto& Context = Batch.Context;
				if (Batch.Setup.IsValid())
				{
					require(Batch.Setup.Wait());
					Context.RecordBuild(*Context.BuildStats, bAsyncCompute);
				}
				Batch.FirstVisibleInstance = static_cast<uint32>(Size.Instances);
				Batch.FirstArgument = static_cast<uint32>(Size.Arguments);
				Size = Size.With(Context.Generic, Context.UnCulled.GetTotalNumInstances(), Context.IndirectArgs.size());
				if (!Context.DirectIds.empty())
				{
					Size.Instances += Context.DirectIds.size();
					Context.DirectSubmission->TrackInstanceIdUpload(DirectUpload, static_cast<uint32>(Context.DirectIds.size() * sizeof(uint32)), false);
				}
			}
			Generic.Reserve(Size.Generic);
			UnCulled.Reserve(Size.UnCulled);
			Views.reserve(Size.Views * sizeof(FInstanceCullingView));
			Arguments.reserve(Size.Arguments * sizeof(FRHIDrawIndexedIndirectArguments));
			for (const auto& Batch : Batches)
			{
				const auto& Context = Batch.Context;
				if (Context.Generic.GetTotalNumInstances())
				{
					auto View = *Context.CullingView;
					View.FirstVisibleInstance = Batch.FirstVisibleInstance;
					View.FirstBatch = static_cast<uint32>(Generic.Groups.size() / sizeof(FMergedBatch));
					View.ViewOriginLow.w = Context.bCullInstances ? 1.f : 0.f;
					check(Arguments.size() == Batch.FirstArgument * sizeof(FRHIDrawIndexedIndirectArguments));
					View.FirstArgument = Batch.FirstArgument;
					for (const auto Group : Context.Generic.GetBatches())
						Generic.Append(Group, static_cast<uint32>(Views.size() / sizeof(FInstanceCullingView)));
					Generic.ItemBase += Context.Generic.GetNumItems();
					AppendBytes(Views, std::span(&std::as_const(View), 1));
					AppendBytes(Arguments, std::span(Context.IndirectArgs));
				}
				if (Context.UnCulled.GetTotalNumInstances())
				{
					const uint32 FirstSingle = Batch.FirstVisibleInstance + Context.Generic.GetTotalNumInstances();
					for (uint32 I = 0; I < Context.UnCulled.GetNumBatches(); ++I)
						UnCulled.Append(Context.UnCulled.GetBatch(I), FirstSingle + I * InstancesPerCullingGroup);
					UnCulled.ItemBase += Context.UnCulled.GetTotalNumInstances();
				}
			}
			check(Generic.ItemBase == Size.Generic.Items && UnCulled.ItemBase == Size.UnCulled.Items);
			check(Generic.Groups.size() == Size.Generic.Groups * sizeof(FMergedBatch)
				&& UnCulled.Groups.size() == Size.UnCulled.Groups * sizeof(FMergedBatch));
		}
	};

	auto FInstanceCullingManager::AddBatch(FInstanceCullingContext& Context, FInstanceCullingDrawParams& Output,
		const Tasks::FTask& Setup, uint32 MaxInstances) -> void
	{
		const auto Reserve = [&](FCullingBatchSize Size) {
			if (!Setup.IsValid())
			{
				Size.Instances += Context.DirectIds.size();
				return Size.With(Context.Generic, Context.UnCulled.GetTotalNumInstances(), Context.IndirectArgs.size());
			}
			// Each source instance can contribute at most one item and one argument.
			// Both bins share output storage but have independent dispatch limits.
			Size.Instances += MaxInstances;
			Size.Arguments += MaxInstances;
			++Size.Views;
			Size.Generic.Add(MaxInstances, MaxInstances);
			Size.UnCulled.Add(MaxInstances, MaxInstances);
			return Size;
		};
		const bool Observe = Context.ObservesVisibility();
		auto Size = Reserve(DeferredContext ? DeferredContext->Size : FCullingBatchSize{});
		if (!DeferredContext || (Observe && !DeferredContext->bObserveVisibility) || !Size.Fits(MaxStorageBytes, MaxGroups))
		{
			DeferredContext = Graph.AllocObject<FInstanceCullingMergedContext>();
			DeferredContext->Scene = Context.Scene;
			DeferredContext->bObserveVisibility = Observe;
			DeferredContext->bAsyncCompute = bAsyncCompute;
			DeclareBatch(*DeferredContext, Context.GetPass());
			// A single oversized reservation is isolated. Setup enforces the real device limits.
			Size = Reserve({});
		}

		auto& Merged = *DeferredContext;
		Merged.Size = Size;
		const auto Index = Merged.Batches.size();
		Merged.Batches.push_back({Context, Setup});
		// RDG owns the ranges. Neither callback borrows mutable raster parameters.
		Output.SetInstanceIds(Graph, Graph.CreateBufferRange(Merged.VisibleInstances,
			[&Merged, Index] {
				const auto& Batch = Merged.Batches[Index];
				const size_t Count = Batch.Context.NumInstances() + Batch.Context.DirectIds.size();
				return FRDGBufferInterval{Count ? Batch.FirstVisibleInstance * sizeof(uint32) : 0,
					std::max<size_t>(1, Count) * sizeof(uint32)};
			}));
		Output.DrawIndirectArgsBuffer = Graph.CreateBufferRange(Merged.IndirectArgsBuffer, [&Merged, Index] {
			const auto& Batch = Merged.Batches[Index];
			const auto Bytes = Batch.Context.GetIndirectArgs().size_bytes();
			return FRDGBufferInterval{Bytes ? Batch.FirstArgument * sizeof(FRHIDrawIndexedIndirectArguments) : 0,
				std::max(Bytes, sizeof(FRHIDrawIndexedIndirectArguments))};
		});
	}

	BEGIN_RDG_PARAMETERS(FInstanceIdUploadParameters)
		RDG_PARAMETER_FIELD(Destination, (FRDGBufferAccess), MakeRDGBufferAccessMetadata)
	END_RDG_PARAMETERS();
	DEFINE_RDG_PARAMETERS(FInstanceIdUploadParameters)

	auto FInstanceCullingManager::DeclareBatch(FInstanceCullingMergedContext& Merged, RendererPrivate::EMeshPipelinePass Phase) -> void
	{
		const auto Upload = [&](FByteBuffer& Data, uint32 Stride, const char* Name) {
			const auto Buffer = Graph.CreateBuffer({.Buffer = FRHIBufferDesc(0, Stride,
				EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::DestinationCopy)}, Name,
				Stride, [&Data, Stride] {
					if (Data.empty()) Data.resize(Stride);
					return Data.size() / Stride;
				});
			Graph.QueueBufferUploadOwned(Buffer, 0, [&Data] { return std::move(Data); });
			return Graph.CreateSRV(Buffer);
		};
		// RDG resolves this first size callback before the packed tables and uploads.
		Merged.VisibleInstances = Graph.CreateBuffer({
			.Buffer = FRHIBufferDesc(0, sizeof(uint32),
				EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::DestinationCopy
				| (Merged.bObserveVisibility ? EBufferUsageFlags::SourceCopy : EBufferUsageFlags::None)),
			.ObservationTag = static_cast<uint32>(ERDGAllocationObservation::GPUCullingVisible)},
			"Scene.InstanceCulling.VisibleInstances", sizeof(uint32), [&Merged] {
				Merged.MergeBatches();
				return std::max<uint64>(1, Merged.Size.Instances);
			});
		// One transfer declaration for the batch. Compute writes only the generated
		// prefix of each view, preserving the CPU fallback tail.
		auto UploadIds = Graph.AllocParameters<FInstanceIdUploadParameters>();
		UploadIds->Destination = {Merged.VisibleInstances, ERDGUse::Write, ERHIAccess::TransferWrite, true};
		Merged.DirectUpload = Graph.AddPass("Scene.UploadFallbackInstanceIds", ERDGPassType::Copy, UploadIds,
			[&Merged](FRHICommandList& Commands, const FInstanceIdUploadParameters& P) {
				for (const auto& Batch : Merged.Batches)
				{
					const auto& Context = Batch.Context;
					if (Context.DirectIds.empty()) continue;
					const uint32 First = Batch.FirstVisibleInstance + Context.NumInstances();
					Commands.WriteBuffer(P.Destination.Binding.GetBuffer()->GetRHI(), First * sizeof(uint32),
						std::as_bytes(std::span(Context.DirectIds)));
				}
			});
		static constexpr std::array PassNames{"Forward", "SortedTranslucency", "ShadowDepth", "GBuffer", "HitProxy",
			"SingleLayerWater", "SingleLayerWaterDepth", "Sky", "HybridSky"};
		static_assert(PassNames.size() == RendererPrivate::MeshPassSlotCount);
		const auto PassName = std::format("Scene.{}.GPUCulling", PassNames[static_cast<size_t>(Phase)]);
		using FState = FInstanceCullingResources::FState;
		const auto AddBin = [&]<typename T>(FInstanceCullingMergedContext::FBin& Bin, const FBinSize& Size,
			FState::TKernel<T> FState::* KernelMember, TRDGParametersRef<typename T::FParameters>& Parameters) {
			const bool Single = std::is_same_v<T, FUnCulledInstanceShader>;
			constexpr uint32 ItemStride = sizeof(FBalancer::FPackedItem);
			const auto Items = Graph.CreateBuffer({
				.Buffer = FRHIBufferDesc(0, ItemStride,
					EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::DestinationCopy),
				.ObservationTag = static_cast<uint32>(ERDGAllocationObservation::GPUCullingCandidates)},
				Single ? "Scene.InstanceCulling.UnCulled.Items" : "Scene.InstanceCulling.Items", ItemStride, [&Size] { return std::max<uint64>(1, Size.Items); });
			Graph.QueueBufferUploadPayload(Items, 0, [&Merged, Single] { return Merged.TakeItems(Single); });
			Parameters->ItemBuffer = Graph.CreateSRV(Items);
			Parameters->BatchBuffer = Upload(Bin.Groups, sizeof(FMergedBatch),
				Single ? "Scene.InstanceCulling.UnCulled.Batches" : "Scene.InstanceCulling.Batches");
			Parameters->VisibleInstances = Graph.CreateUAV(Merged.VisibleInstances);
			const auto Pass = Graph.AddPass(Single ? PassName + ".UnCulled" : PassName, ERDGPassType::Compute, Parameters,
				[State = Resources.State.get(), KernelMember, &Merged, &Size, Limits = DispatchLimits, Single]
				(FRHICommandListImmediate& Commands, const typename T::FParameters& P) {
					if (!Size.Groups) return;
					require(State);
					const auto& Kernel = State->*KernelMember;
					const auto Groups = FComputeShaderUtils::GetGroupCountWrapped(Size.Groups, Limits);
					require(Groups.has_value());
					const FCullingDispatch Dispatch{static_cast<uint32>(Size.Groups)};
					const auto Range = Commands.CreateUniformBufferRange(&Dispatch, sizeof(Dispatch));
					TScopedRendererGPUTimingQuery Timing(Commands, RendererSamples::GPUCulling.Get());
					SetComputePipelineState(Commands, Kernel.Pipeline, Single ? "UnCulledInstancePipeline" : "InstanceCullingPipeline");
					SetShaderParameters(Commands, Kernel.Shader, P, {.Dispatch = Range});
					Commands.Dispatch((*Groups)[0], (*Groups)[1], (*Groups)[2]);
					Timing.Commit();
					// Both bins write disjoint intervals of the same UAV. Count a
					// mixed view once, in the last bin that contributes to it.
					for (const auto& Entry : Merged.Batches)
					{
						if (!Entry.Context.NumInstances() || Single != (Entry.Context.UnCulled.GetTotalNumInstances() != 0)) continue;
						Entry.Context.bDispatched = true;
						++Entry.Context.BuildStats->GPUCullingDispatchedViews;
					}
				});
			if (bAsyncCompute) Graph.SetPassAsyncComputeEligible(Pass);
		};

		// Declare both producers before setup chooses the bin for each draw.
		{
			Merged.IndirectArgsBuffer = Graph.CreateBuffer({
				.Buffer = FRHIBufferDesc(0, sizeof(uint32),
					EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::DrawIndirect | EBufferUsageFlags::DestinationCopy
						| (Merged.bObserveVisibility ? EBufferUsageFlags::SourceCopy : EBufferUsageFlags::None)),
				.ObservationTag = static_cast<uint32>(ERDGAllocationObservation::GPUCullingArguments)},
				"Scene.InstanceCulling.IndirectArguments", sizeof(FRHIDrawIndexedIndirectArguments), [&Merged] {
					if (Merged.Arguments.empty()) Merged.Arguments.resize(sizeof(FRHIDrawIndexedIndirectArguments));
					return std::max<uint64>(1, Merged.Size.Arguments);
				});
			Graph.QueueBufferUploadOwned(Merged.IndirectArgsBuffer, 0, [&Merged] { return std::move(Merged.Arguments); });
			auto Parameters = Graph.AllocParameters<FInstanceCullingComputeShader::FParameters>();
			Parameters->IndirectArguments = Graph.CreateUAV(Merged.IndirectArgsBuffer);
			Parameters->InstanceSceneData = Merged.Scene->GPUSceneInstanceSceneData;
			Parameters->CullingViews = Upload(Merged.Views, sizeof(FInstanceCullingView), "Scene.InstanceCulling.Views");
			AddBin(Merged.Generic, Merged.Size.Generic, &FState::Generic, Parameters);
		}
		{
			auto Parameters = Graph.AllocParameters<FUnCulledInstanceShader::FParameters>();
			AddBin(Merged.UnCulled, Merged.Size.UnCulled, &FState::UnCulled, Parameters);
		}
	}

	auto FInstanceCullingContext::CanShareInstanceIds() const -> bool
	{
		return NumInstances() && NumInstances() + DirectIds.size() <= InstanceCullingManager->MaxStorageBytes / sizeof(uint32);
	}

	auto FInstanceCullingContext::CanDefer(uint64 MaxInstances) const -> bool
	{
		return Scene && Scene->GPUSceneInstanceSceneData && MaxInstances
			&& MaxInstances <= InstanceCullingManager->MaxStorageBytes / sizeof(uint32);
	}

	auto FInstanceCullingContext::BuildRenderingCommands(FRDGBuilder& Graph, FInstanceCullingDrawParams& Output,
		const Tasks::FTask& Setup, uint32 MaxInstances) -> bool
	{
		if (!IsForGraph(Graph)) return false;
		if (!Setup.IsValid())
		{
			if (UsesGeneratedIds()) RecordBuild(*BuildStats, InstanceCullingManager->bAsyncCompute);
			if (!CanShareInstanceIds())
			{
				if (DirectIds.empty()) return true;
				const auto Buffer = DirectSubmission->UploadInstanceIds(Graph, DirectIds);
				if (!Buffer) return false;
				DirectIds.clear();
				if (!NumInstances())
				{
					Output.SetInstanceIds(Graph, Buffer);
					return true;
				}
				Output.InstanceIds[1] = Graph.CreateUniformBuffer(FInstanceIdShaderParameters{Graph.CreateSRV(Buffer)});
			}
		}
		InstanceCullingManager->AddBatch(*this, Output, Setup, MaxInstances);
		return true;
	}

	auto FInstanceCullingContext::SubmitDrawCommands(std::span<const RendererPrivate::FVisibleMeshDrawCommand> VisibleMeshDrawCommands,
		const RendererPrivate::FGraphicsMinimalPipelineStateSet& Pipelines, const RendererPrivate::FMeshDrawCommandOverrideArgs& OverrideArgs, uint32 StartIndex, uint32 NumMeshDrawCommands,
		FRHICommandList& Commands, FMeshDrawCommandStateCache* StateCache, RendererPrivate::FMeshDrawCommandPassStats* Statistics) const -> RendererPrivate::FMeshDrawCommandPassResult
	{
		RendererPrivate::FMeshDrawCommandPassResult Result;
		if (StartIndex > VisibleMeshDrawCommands.size() || NumMeshDrawCommands > VisibleMeshDrawCommands.size() - StartIndex
			|| OverrideArgs.InstanceIdByteOffset % sizeof(uint32) != 0)
		{ Result.bComplete = false; return Result; }
		FMeshDrawCommandStateCache LocalCache;
		auto& Cache = StateCache ? *StateCache : LocalCache;
		for (uint32 DrawIndex = StartIndex; DrawIndex < StartIndex + NumMeshDrawCommands; ++DrawIndex)
		{
			const auto& Visible = VisibleMeshDrawCommands[DrawIndex];
			const uint32 Before = Cache.DrawCalls;
			auto Submit = [&]() -> bool {
				if (Visible.DrawInfo.UsesGeneratedIds() && (!IsCullingDispatched() || !OverrideArgs.PassParameters)) return false;
				if (!Visible.DrawInfo.UsesIndirectArgs())
					return Visible.SubmitDraw(Commands, Pipelines, &Cache, {.InstanceIdByteOffset = OverrideArgs.InstanceIdByteOffset,
						.PassParameters = OverrideArgs.PassParameters, .SourceUniforms = OverrideArgs.SourceUniforms});
				const auto Index = Visible.DrawInfo.Offset;
				if (Index >= IndirectArgs.size() || !OverrideArgs.IndirectArgsBuffer
					|| !EnumHasAnyFlags(OverrideArgs.IndirectArgsBuffer->GetUsage(), EBufferUsageFlags::DrawIndirect)) return false;
				const uint64 RelativeOffset = uint64(Index) * sizeof(FRHIDrawIndexedIndirectArguments);
				if (RelativeOffset > OverrideArgs.IndirectArgsByteSize
					|| sizeof(FRHIDrawIndexedIndirectArguments) > OverrideArgs.IndirectArgsByteSize - RelativeOffset) return false;
				auto DrawArgs = OverrideArgs;
				const uint64 GroupOffset = uint64(IndirectArgs[Index].FirstInstance) * sizeof(uint32);
				if (GroupOffset > UINT64_MAX - DrawArgs.InstanceIdByteOffset) return false;
				DrawArgs.InstanceIdByteOffset += GroupOffset;
				DrawArgs.IndirectArgsByteOffset += RelativeOffset;
				DrawArgs.IndirectArgsByteSize = sizeof(FRHIDrawIndexedIndirectArguments);
				return Visible.SubmitDraw(Commands, Pipelines, &Cache, DrawArgs);
			};
			const bool Submitted = Submit();
			Result.Record(Visible.NumSourceDraws, Submitted, Cache.DrawCalls - Before, Visible.DrawInfo.UsesIndirectArgs());
			if (Statistics) Statistics->Record(Visible.bSpline, Visible.NumSourceDraws, Submitted, Cache.DrawCalls - Before, Visible.DrawInfo.UsesIndirectArgs());
		}
		return Result;
	}
}
