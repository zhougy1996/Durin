#include "Renderers/InstanceCulling.h"
#include "Renderers/MeshRenderPreparationCommon.h"
#include "Renderers/SceneRendererProfiling.h"
#include "Renderers/ComputePass.h"
#include "Math/Operations.h"
#include "RDG/RDGShaderParameterStruct.h"
#include "RHICommandList.h"
#include "RenderPipelineCreation.h"
#include "Renderers/MeshRendererShared.h"
#include "Shader/GlobalShader.h"
#include "RenderResourcePreparation.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/MeshDrawCommandPassSet.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Renderers/ViewRenderTelemetry.h"
#include "SceneView.h"

namespace Durin
{
	struct alignas(16) FInstanceCullingView final
	{
		std::array<FVector4f, 6> Planes{};
		FVector4f WorldOriginAndRelativeTolerance{};
		FVector4f ViewOriginLow{}; // w stores the first unculled output slot.
		uint32 NumOutputInstances = 0;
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
				RDG_SHADER_STORAGE_BUFFER(InstanceRuns, ERDGUse::Read)
				RDG_SHADER_STORAGE_BUFFER(VisibleInstances, ERDGUse::Write)
				RDG_SHADER_STORAGE_BUFFER(IndirectArguments, ERDGUse::ReadWrite)
				RDG_SHADER_STORAGE_BUFFER(InstanceSceneData, ERDGUse::Read)
				RDG_SHADER_STORAGE_BUFFER(CullingViews, ERDGUse::Read)
				RDG_SHADER_STORAGE_BUFFER(CullingGroups, ERDGUse::Read)
			END_RDG_SHADER_PARAMETER_STRUCT()
			DURIN_DECLARE_GLOBAL_SHADER(FInstanceCullingComputeShader, FGlobalShader, "/Engine/InstanceCulling",
				EShaderFrequency::Compute, "CullMain");
		};
		DURIN_IMPLEMENT_GLOBAL_SHADER(FInstanceCullingComputeShader);
		const FGlobalShaderSetRegistration GInstanceCullingShaderSet(
			"Renderer", "InstanceCulling", EShaderRequestEligibility::GameAndEditor, {&FInstanceCullingComputeShader::StaticType()}
		);

		constexpr uint32 InstancesPerCullingGroup = 64;
		static_assert(FInstanceCullingContext::MaximumCandidates <= 1u << 16);

		struct FInstanceCullingGroup
		{
			uint32 FirstCandidate;
			uint32 FirstRun;
			uint32 EndRun;
			uint32 ViewIndex;
		};
		static_assert(sizeof(FInstanceCullingGroup) == 16);

		auto MeasureCullingBufferBytes(size_t NumRuns, size_t NumInstances, size_t NumArguments) -> size_t
		{
			const size_t NumGroups = (NumInstances + InstancesPerCullingGroup - 1) / InstancesPerCullingGroup;
			return NumRuns * sizeof(FInstanceCullingRun) + NumGroups * sizeof(FInstanceCullingGroup)
				+ NumInstances * sizeof(uint32) + NumArguments * sizeof(FRHIDrawIndexedIndirectArguments);
		}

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

	FInstanceCullingManager::FInstanceCullingManager(FRDGBuilder& InGraph, FSceneUniformBuffer& InSceneUniforms, const FInstanceCullingResources& InResources)
		: SceneUniforms(InSceneUniforms)
		, Graph(InGraph)
		, Resources(InResources)
	{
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
	auto FInstanceCullingContext::SetupDrawCommands(RendererPrivate::FMeshCommandOneFrameArray& VisibleMeshDrawCommands,
		std::span<const RendererPrivate::FMeshDrawInstance> Sources,
		const FGPUSceneDynamicContext* Submission, FInstanceCullingAdmissionDiagnostics* OutDiagnostics, bool bMerge, size_t MaximumGeneratedBytes) -> bool
	{
		require(!bBuilt);
		Runs.clear(); NumOutputInstances = 0; Arguments.clear();
		const auto* Instances = Scene ? Scene->GPUSceneInstanceSceneData : nullptr;
		const uint32 InstanceCount = Instances ? std::min<uint32>(Scene->GPUSceneNumAllocatedInstances,
			static_cast<uint32>(Instances->Size / sizeof(FInstanceSceneShaderData))) : 0;
		std::vector<RendererPrivate::FMeshDrawCommandRun> DrawRuns;
		RendererPrivate::GroupMeshDrawCommands(VisibleMeshDrawCommands, Sources, bMerge, &DrawRuns, InstanceCount);
		ArgumentIndices.assign(VisibleMeshDrawCommands.size(), InvalidArgument);
		bDispatched = false;
		SceneCapacityBytes = StandaloneSceneCapacityBytes = 0;
		FInstanceCullingAdmissionDiagnostics Diagnostics;
		const bool bMatchesScene = Submission && Manager.SceneUniforms.IsFor(Submission->GetGPUScene());
		bool bHasAdmittedDraws = false;

		const auto GetInstanceCount = [](std::span<const RendererPrivate::FMeshDrawInstance> DrawSources) {
			size_t Count = 0;
			for (const auto& Source : DrawSources) Count += std::max(1u, Source.SceneData.GetRunInstanceCount());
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
			const size_t NumSourceInstances = GetInstanceCount(DrawSources);
			const bool bCull = DrawSources.front().bSupportsInstanceCulling;
			if (!Command || (bCull && (!Command->IndexBuffer || !std::holds_alternative<FRHIDrawIndexedArguments>(Command->DrawParameters)))
				|| std::ranges::any_of(DrawSources, [this, bCull](const auto& Source) {
					return !(bCull ? Source.bSupportsInstanceCulling : Source.bSupportsDynamicInstancing)
						|| (Pass == RendererPrivate::EMeshPipelinePass::GBuffer && !Source.bSupportsGBuffer);
				}))
			{ Diagnostics.IncompatibleCandidates += NumSourceInstances; continue; }
			// Opaque shadow depth has no fragment material layout.
			const bool bOpaqueShadow = Pass == RendererPrivate::EMeshPipelinePass::ShadowDepth && Visible.BasePass == EMeshBasePass::Opaque;
			if (!Submission || !Instances || !View || !Command->CachedPipelineId || (!bOpaqueShadow && !Command->FragmentBindings)
				|| std::ranges::any_of(DrawSources, [InstanceCount](const auto& Payload) {
					return !Payload.SceneData.FitsInstanceCount(InstanceCount);
				}))
			{ Diagnostics.PreparationUnavailableCandidates += NumSourceInstances; continue; }
			if (!bMatchesScene)
			{ Diagnostics.IncompatibleCandidates += NumSourceInstances; continue; }
			bHasAdmittedDraws = true;
			Admitted[Index] = true;
		}
		if (bHasAdmittedDraws)
		{
			auto& Bytes = Submission->IsUsingPersistentGPUScene() ? SceneCapacityBytes : StandaloneSceneCapacityBytes;
			for (const auto* SRV : {Scene->GPUScenePrimitiveSceneData, Instances, Scene->GPUSceneInstancePayloadData})
				if (SRV) Bytes += SRV->Size;
		}
		const auto Budget = std::min(MaximumGeneratedBytes, FInstanceCullingContext::MaximumGeneratedBytes);
		const auto AppendRange = [&](uint32 FirstInstance, uint32 NumInstances, uint32 ArgumentIndex) {
			if (Runs.empty() || Runs.back().GetArgumentIndex() != ArgumentIndex
				|| uint64(Runs.back().FirstInstance) + NumOutputInstances - Runs.back().GetFirstCandidate() != FirstInstance)
				Runs.push_back({FirstInstance, (ArgumentIndex << 16) | NumOutputInstances});
			NumOutputInstances += NumInstances;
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
			if (NumInstances > MaximumCandidates - NumOutputInstances)
			{ Diagnostics.OverflowCandidates += NumInstances; continue; }

			const uint32 ArgumentIndex = static_cast<uint32>(Arguments.size());
			const uint32 FirstCandidate = NumOutputInstances;
			const size_t FirstRun = Runs.size();
			for (const auto Item : Group)
			{
				const auto& Visible = VisibleMeshDrawCommands[Item];
				for (const auto& Source : Sources.subspan(Visible.FirstInstanceInput, Visible.NumSourceDraws))
				{
					const auto& Data = Source.SceneData;
					if (!Data.Runs) AppendRange(Data.InstanceId, 1, ArgumentIndex);
					else
						for (const auto& Range : Data.Runs->Runs)
							AppendRange(Data.InstanceId + Range.FirstRelativeInstance, Range.NumInstances, ArgumentIndex);
				}
			}
			if (MeasureCullingBufferBytes(Runs.size(), NumOutputInstances, Arguments.size() + 1) > Budget)
			{
				Runs.resize(FirstRun);
				NumOutputInstances = FirstCandidate;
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
		CandidateCount = bCullInstances ? NumOutputInstances : 0;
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
			else if (bAdmitted && !Sources[Leader.FirstInstanceInput].bSupportsInstanceCulling)
			{
				const auto Count = Leader.NumSourceDraws;
				if (Count > MaximumCandidates - NumOutputInstances
					|| MeasureCullingBufferBytes(Runs.size() + Count, NumOutputInstances + Count, Arguments.size()) > Budget)
					Diagnostics.OverflowCandidates += Count;
				else
				{
					Leader.PrimitiveIdBufferOffset = NumOutputInstances;
					Leader.InstanceIdStream = FInstanceCullingDrawParams::Visible;
					for (const auto& Source : Sources.subspan(Leader.FirstInstanceInput, Count))
						AppendRange(Source.SceneData.InstanceId, 1, static_cast<uint32>(Arguments.size()));
				}
			}
			VisibleMeshDrawCommands[Output] = Leader;
			ArgumentIndices[Output++] = Argument;
		}
		VisibleMeshDrawCommands.resize(Output);
		ArgumentIndices.resize(Output);
		Admission = Diagnostics;
		if (OutDiagnostics) *OutDiagnostics = Diagnostics;
		return NumOutputInstances != 0;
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
			MakeRDGIndirectArgumentMetadata<P, decltype(DrawIndirectArgsBuffer)>("DrawIndirectArgsBuffer", offsetof(P, DrawIndirectArgsBuffer)),
			MakeRDGOpaqueMemberMetadata<P, decltype(InstanceDataByteOffset)>("InstanceDataByteOffset", offsetof(P, InstanceDataByteOffset)),
			MakeRDGOpaqueMemberMetadata<P, decltype(IndirectArgsByteOffset)>("IndirectArgsByteOffset", offsetof(P, IndirectArgsByteOffset))};
		static const auto Metadata = MakeInlineRDGParametersMetadata<P>("FInstanceCullingDrawParams", Members);
		return &Metadata;
	}
	auto GetMeshDrawCommandOverrideArgs(const FInstanceCullingDrawParams& P) -> RendererPrivate::FMeshDrawCommandOverrideArgs
	{
		RendererPrivate::FMeshDrawCommandOverrideArgs Args{.PassParameters = &P};
		Args.InstanceIdByteOffset = P.InstanceDataByteOffset;
		if (const auto& Arguments = P.DrawIndirectArgsBuffer; Arguments.Buffer)
		{
			require(P.IndirectArgsByteOffset <= Arguments.Size);
			Args.IndirectArgsBuffer = Arguments.Buffer->GetRHI();
			Args.IndirectArgsByteOffset = Arguments.Offset + P.IndirectArgsByteOffset;
			Args.IndirectArgsByteSize = Arguments.Size - P.IndirectArgsByteOffset;
		}
		return Args;
	}

	auto FInstanceCullingContext::GetCullingBufferBytes() const -> size_t
	{
		return MeasureCullingBufferBytes(Runs.size(), NumOutputInstances, Arguments.size());
	}

	auto FInstanceCullingContext::RecordBuild(FInstanceCullingTelemetry& Telemetry, bool bAsyncCompute) -> void
	{
		require(!bBuilt);
		bBuilt = true;
		Telemetry.GPUCullingSceneCapacityBytes += SceneCapacityBytes;
		Telemetry.GPUCullingStandaloneSceneCapacityBytes += StandaloneSceneCapacityBytes;
		if (!NumOutputInstances) return;
		Telemetry.GPUCullingCandidates += CandidateCount;
		Telemetry.GPUCullingGroups += Arguments.size();
		Telemetry.GPUCullingCommands += Arguments.size();
		Telemetry.GPUCullingBufferBytes += GetCullingBufferBytes();
		Telemetry.GPUCullingAsyncComputeEligibleViews += bAsyncCompute ? 1u : 0u;
	}

	auto FInstanceCullingManager::AddBatch(FMeshDrawCommandPassSet& Passes, RendererPrivate::EMeshPipelinePass Pass, FInstanceCullingTelemetry& Telemetry,
		FInstanceCullingDrawParams& Output, bool bAsyncCompute, bool bObserveVisibility) -> void
	{
		const auto& Entry = Passes.Entries[static_cast<size_t>(Pass)];
		if (!Entry) return;
		auto* Context = Entry->GetInstanceCullingContext();
		require(!Context || &Context->Manager == this);
		DeferredBatches.push_back({Context, &Telemetry, &Output, bAsyncCompute, bObserveVisibility, &Passes, Pass});
	}

	auto FInstanceCullingManager::BuildRenderingCommands(FMeshDrawCommandPassSet& Passes) -> bool
	{
		auto Required = std::ranges::find(DeferredBatches, &Passes, &FDeferredBatch::Passes);
		if (Required == DeferredBatches.end()) return true; // Empty or already emitted in a shared dispatch.
		// Only the consumer's own ID stream is a prerequisite. Coalesce compatible
		// culling work that is already complete without blocking on another view.
		std::vector<FDeferredBatch> Ready{*Required};
		DeferredBatches.erase(Required);
		const auto* Context = Ready.front().Context;
		if (Context)
		{
			std::erase_if(DeferredBatches, [&](const FDeferredBatch& Other) {
				if (!Other.Context || Other.Context->GetPass() != Context->GetPass()
					|| Other.bAsyncCompute != Ready.front().bAsyncCompute) return false;
				if (!Other.Passes->Get(Other.Pass).GetSetupTask().IsCompleted()) return false;
				Ready.push_back(Other);
				return true;
			});
		}
		for (auto& Batch : Ready)
		{
			if (!Batch.Passes->UploadInstanceIds(Graph, {Batch.Pass}, *Batch.Output)) return false;
			if (!Batch.Context) continue;
			const auto& Admission = Batch.Context->GetAdmission();
			auto& Stats = *Batch.Telemetry;
			Stats.GPUCullingIncompatibleCandidates += Admission.IncompatibleCandidates;
			Stats.GPUCullingPreparationUnavailableCandidates += Admission.PreparationUnavailableCandidates;
			Stats.GPUCullingOverflowCandidates += Admission.OverflowCandidates;
			if (Batch.Context->GetRuns().empty()) ++Stats.GPUCullingNoEligibleGroupViews;
		}
		std::erase_if(Ready, [](const auto& Batch) { return !Batch.Context || Batch.Context->GetRuns().empty(); });
		auto Batches = std::span(Ready);
		while (!Batches.empty())
		{
			const auto& First = Batches.front();
			size_t NumOutputInstances = First.Context->NumOutputInstances;
			size_t Count = 1;
			if (NumOutputInstances)
			{
				for (; Count < Batches.size(); ++Count)
				{
					const auto& Next = Batches[Count];
					const auto NextCount = Next.Context->NumOutputInstances;
					if (!NextCount
						|| Next.bAsyncCompute != First.bAsyncCompute
						|| NextCount > FInstanceCullingContext::MaximumCandidates - NumOutputInstances)
						break;
					NumOutputInstances += NextCount;
				}
			}

			if (NumOutputInstances)
				BuildDeferredBatch(Batches.first(Count));
			else
				First.Context->RecordBuild(*First.Telemetry, First.bAsyncCompute);
			Batches = Batches.subspan(Count);
		}
		return true;
	}

	auto FInstanceCullingManager::BuildDeferredBatch(std::span<const FDeferredBatch> Batches) -> void
	{
		const auto* ShaderState = Resources.State.get();
		const bool bShared = Batches.size() > 1;
		std::vector<FInstanceCullingView> ViewParameters;
		ViewParameters.reserve(Batches.size());
		uint32 NumOutputInstances = 0;
		uint32 ArgumentCount = 0;
		size_t RunCount = 0;
		for (const auto& Entry : Batches)
		{
			const auto& Context = *Entry.Context;
			ViewParameters.push_back(*Context.View);
			ViewParameters.back().NumOutputInstances = Context.NumOutputInstances;
			ViewParameters.back().ViewOriginLow.w = static_cast<float>(Context.CandidateCount);
			ViewParameters.back().FirstArgument = ArgumentCount;
			ViewParameters.back().FirstVisibleInstance = NumOutputInstances;
			NumOutputInstances += Context.NumOutputInstances;
			ArgumentCount += static_cast<uint32>(Context.Arguments.size());
			RunCount += Context.Runs.size();
		}

		std::vector<FInstanceCullingRun> Runs;
		std::vector<FRHIDrawIndexedIndirectArguments> Arguments;
		std::vector<FInstanceCullingGroup> Groups;
		Runs.reserve(RunCount);
		Arguments.reserve(ArgumentCount);
		for (uint32 ViewIndex = 0; ViewIndex < Batches.size(); ++ViewIndex)
		{
			const auto& Context = *Batches[ViewIndex].Context;
			const uint32 RunBase = static_cast<uint32>(Runs.size());
			uint32 FirstRun = 0;
			for (uint32 FirstCandidate = 0; FirstCandidate < Context.NumOutputInstances; FirstCandidate += InstancesPerCullingGroup)
			{
				while (FirstRun + 1 < Context.Runs.size() && Context.Runs[FirstRun + 1].GetFirstCandidate() <= FirstCandidate)
					++FirstRun;
				uint32 EndRun = FirstRun + 1;
				while (EndRun < Context.Runs.size() && Context.Runs[EndRun].GetFirstCandidate() < FirstCandidate + InstancesPerCullingGroup)
					++EndRun;
				Groups.push_back({FirstCandidate, RunBase + FirstRun, RunBase + EndRun, ViewIndex});
			}
			Runs.insert(Runs.end(), Context.Runs.begin(), Context.Runs.end());
			Arguments.insert(Arguments.end(), Context.Arguments.begin(), Context.Arguments.end());
		}

		const auto Upload = [&]<typename T>(const std::vector<T>& Data, const char* Name, uint32 ObservationTag = 0) {
			const auto Bytes = std::as_bytes(std::span(Data));
			const auto Buffer = Graph.CreateBuffer({
				.Buffer = FRHIBufferDesc(static_cast<uint32>(Bytes.size()), sizeof(T),
					EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::DestinationCopy),
				.ObservationTag = ObservationTag}, Name);
			Graph.QueueBufferUpload(Buffer, 0, Bytes);
			return Graph.CreateSRV(Buffer, 0, static_cast<uint32>(Bytes.size()));
		};

		const uint32 VisibleBytes = NumOutputInstances * sizeof(uint32);
		// The shared shader binds a UAV even when every lane is unculled.
		if (Arguments.empty()) Arguments.emplace_back();
		const uint32 ArgumentBytes = static_cast<uint32>(Arguments.size() * sizeof(FRHIDrawIndexedIndirectArguments));
		const bool bObserveVisibility = std::ranges::any_of(Batches, &FDeferredBatch::bObserveVisibility);
		const auto Visible = Graph.CreateBuffer({
			.Buffer = FRHIBufferDesc(VisibleBytes, sizeof(uint32),
				EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::UnorderedAccess),
			.ObservationTag = static_cast<uint32>(ERDGAllocationObservation::GPUCullingVisible)}, "Scene.InstanceCulling.VisibleInstances");
		const auto Indirect = Graph.CreateBuffer({
			.Buffer = FRHIBufferDesc(ArgumentBytes, sizeof(uint32),
				EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::DrawIndirect | EBufferUsageFlags::DestinationCopy
					| (bObserveVisibility ? EBufferUsageFlags::SourceCopy : EBufferUsageFlags::None)),
			.ObservationTag = static_cast<uint32>(ERDGAllocationObservation::GPUCullingArguments)}, "Scene.InstanceCulling.IndirectArguments");
		Graph.QueueBufferUpload(Indirect, 0, std::as_bytes(std::span(Arguments)));

		using FParameters = FInstanceCullingComputeShader::FParameters;
		auto Parameters = Graph.AllocParameters<FParameters>();
		Parameters->InstanceRuns = Upload(Runs, "Scene.InstanceCulling.Runs",
			static_cast<uint32>(ERDGAllocationObservation::GPUCullingCandidates));
		Parameters->VisibleInstances = Graph.CreateUAV(Visible, 0, VisibleBytes);
		Parameters->IndirectArguments = Graph.CreateUAV(Indirect, 0, ArgumentBytes);
		Parameters->InstanceSceneData = SceneUniforms.GetBuffer(Graph)->GPUSceneInstanceSceneData;
		Parameters->CullingViews = Upload(ViewParameters, "Scene.InstanceCulling.Views");
		Parameters->CullingGroups = Upload(Groups, "Scene.InstanceCulling.Groups");

		struct FDispatchResult
		{
			std::shared_ptr<FInstanceCullingContext> Context;
			FInstanceCullingTelemetry* Telemetry;
		};
		std::vector<FDispatchResult> Results;
		Results.reserve(Batches.size());
		for (const auto& Entry : Batches)
			Results.push_back({Entry.Context->shared_from_this(), Entry.Telemetry});
		const auto GroupCount = static_cast<uint32>(Groups.size());
		static constexpr std::array PassNames{"Forward", "SortedTranslucency", "ShadowDepth", "GBuffer", "HitProxy",
			"SingleLayerWater", "SingleLayerWaterDepth", "Sky", "HybridSky"};
		static_assert(PassNames.size() == RendererPrivate::MeshPassSlotCount);
		const std::string PassName = bShared ? "Scene.InstanceCulling.Deferred"
			: std::format("Scene.{}.GPUCulling", PassNames[static_cast<size_t>(Batches.front().Context->Pass)]);
		const auto Pass = Graph.AddPass(PassName, ERDGPassType::Compute, Parameters,
			[ShaderState, GroupCount, Results = std::move(Results)](
				FRHICommandListImmediate& Commands, const FParameters& P) {
				if (!ShaderState)
				{
					for (const auto& Entry : Results) ++Entry.Telemetry->GPUCullingDispatchFailureViews;
					return;
				}
				TScopedRendererGPUTimingQuery Timing(Commands, RendererSamples::GPUCulling.Get());
				RendererPrivate::DispatchComputeShader(Commands, ShaderState->PipelineInitializer, ShaderState->Shader,
					P, {GroupCount, 1, 1}, "InstanceCullingPipeline");
				Timing.Commit();
				for (const auto& Entry : Results)
				{
					Entry.Context->bDispatched = true;
					++Entry.Telemetry->GPUCullingDispatchedViews;
				}
			});

		const bool bAsyncCompute = Batches.front().bAsyncCompute;
		if (bAsyncCompute) Graph.SetPassAsyncComputeEligible(Pass);
		const auto VisibleIds = Graph.CreateUniformBuffer(FInstanceIdShaderParameters{Graph.CreateSRV(Visible, 0, VisibleBytes)});
		for (size_t Index = 0; Index < Batches.size(); ++Index)
		{
			const auto& Entry = Batches[Index];
			const auto& View = ViewParameters[Index];
			Entry.Context->RecordBuild(*Entry.Telemetry, bAsyncCompute);
			Entry.Output->InstanceIds[FInstanceCullingDrawParams::Visible] = VisibleIds;
			Entry.Output->InstanceDataByteOffset = View.FirstVisibleInstance * sizeof(uint32);
			if (Entry.Context->Arguments.empty()) continue;
			Entry.Output->DrawIndirectArgsBuffer = FRDGBufferParameter{Indirect,
				static_cast<uint32>(View.FirstArgument * sizeof(FRHIDrawIndexedIndirectArguments)),
				static_cast<uint32>(Entry.Context->Arguments.size() * sizeof(FRHIDrawIndexedIndirectArguments))};
		}
	}

	auto FInstanceCullingContext::BuildRenderingCommands(FInstanceCullingTelemetry& Telemetry,
		bool bAsyncCompute, bool bObserveVisibility) -> FInstanceCullingDrawParams
	{
		FInstanceCullingDrawParams Output;
		if (!NumOutputInstances)
			RecordBuild(Telemetry, bAsyncCompute);
		else
		{
			const FInstanceCullingManager::FDeferredBatch Batch{this, &Telemetry, &Output, bAsyncCompute, bObserveVisibility};
			Manager.BuildDeferredBatch(std::span(&Batch, 1));
		}
		return Output;
	}

	auto FInstanceCullingContext::SubmitDrawCommands(std::span<const RendererPrivate::FVisibleMeshDrawCommand> VisibleMeshDrawCommands,
		const RendererPrivate::FMeshDrawCommandOverrideArgs& OverrideArgs, uint32 StartIndex, uint32 NumMeshDrawCommands,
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
				if (Index == InvalidArgument) return Visible.SubmitDraw(Commands, &Cache, {.PassParameters = OverrideArgs.PassParameters});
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
				return Visible.SubmitDraw(Commands, &Cache, DrawArgs);
			};
			const bool Submitted = Submit();
			Result.Record(Visible.NumSourceDraws, Submitted, Cache.DrawCalls - Before, Index != InvalidArgument);
			if (Statistics) Statistics->Record(Visible.bSpline, Visible.NumSourceDraws, Submitted, Cache.DrawCalls - Before, Index != InvalidArgument);
		}
		return Result;
	}
}
