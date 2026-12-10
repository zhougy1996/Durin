#include "Renderers/InstanceCulling.h"
#include "Renderers/ComputePass.h"
#include "Math/Operations.h"
#include "RDG/RDGShaderParameterStruct.h"
#include "RHICommandList.h"
#include "RendererResourceSlotCache.h"
#include "RenderPipelineCreation.h"
#include "Renderers/MeshRendererShared.h"
#include "Shader/GlobalShader.h"
#include "RenderResourcePreparation.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/StaticMeshRenderPreparation.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Renderers/ViewRenderTelemetry.h"
#include "SceneView.h"

namespace Durin
{
	namespace
	{
		class FInstanceCullingComputeShader final : public FGlobalShader
		{
		public:
			BEGIN_RDG_SHADER_PARAMETER_STRUCT(FInstanceCullingComputeShader,
				"FInstanceCullingPassParameters", ERDGPassType::Compute)
				RDG_SHADER_STORAGE_BUFFER(InstanceRuns, ERDGUse::Read)
				RDG_SHADER_STORAGE_BUFFER(VisibleInstances, ERDGUse::ReadWrite)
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

		struct alignas(16) FInstanceCullingUniform final
		{
			std::array<FVector4f, 6> Planes{};
			FVector4f WorldOriginAndRelativeTolerance{};
			FVector4f ViewOriginLow{};
			uint32 CandidateCount = 0;
			uint32 PlaneCount = 0;
			uint32 FirstArgument = 0;
			uint32 FirstVisibleInstance = 0;
		};
		static_assert(sizeof(FInstanceCullingUniform) == 144);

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

		auto MakeInstanceCullingUniform(const FVector3& ViewLocation, const std::optional<FViewFrustum>& Frustum, uint32 CandidateCount)
			-> std::optional<FInstanceCullingUniform>
		{
			FInstanceCullingUniform Uniform;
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
			Uniform.CandidateCount = CandidateCount;
			return Uniform;
		}

		auto RegisterInstanceSceneData(FRDGBuilder& Graph, const FBufferRHIRef& Resource) -> FRDGBufferSRVRef
		{
			auto Handle = Graph.FindExternalBuffer(Resource);
			if (!Handle)
				Handle = Graph.RegisterExternalBuffer(Resource,
					std::format("GPUScene.Read.{}", reinterpret_cast<uintptr_t>(Resource.GetReference())),
					ERHIAccess::GraphicsShaderRead, ERHIAccess::GraphicsShaderRead);
			return Graph.CreateSRV(Handle, 0, Resource->GetSize());
		}

	} // namespace
	struct FInstanceCullingResources::FState
	{
		TShaderMapRef<FInstanceCullingComputeShader> Shader;
		FComputePipelineStateInitializer PipelineInitializer;
	};
	FInstanceCullingResources::FInstanceCullingResources() = default;
	FInstanceCullingResources::~FInstanceCullingResources() = default;

	auto FInstanceCullingResources::Prepare_RenderThread(EGPUCullingFailure Failure, bool bPrecachePipeline) -> bool
	{
		if (Failure == EGPUCullingFailure::ShaderUnavailable || Failure == EGPUCullingFailure::PipelineUnavailable) return false;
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
		if (!bPrecachePipeline) return true;
		auto Pipeline = PipelineStateCache::PrecacheComputePipelineState(State->PipelineInitializer, "InstanceCullingPipeline");
		if (!Pipeline) return false;
		FRenderPipelinePreparationBatch::Add(Pipeline);
		const auto Status = Pipeline->GetState();
		return Status != ERHIPipelineState::Failed && Status != ERHIPipelineState::Canceled;
	}

	FInstanceCullingManager::FInstanceCullingManager(FSceneUniformBuffer& InSceneUniforms, const FInstanceCullingResources& InResources)
		: SceneUniforms(InSceneUniforms)
		, Resources(InResources)
	{
	}

	FInstanceCullingContext::FInstanceCullingContext(std::shared_ptr<const FInstanceCullingView> InView, RendererPrivate::FMeshPassKey InPass, FInstanceCullingManager& InManager)
		: Manager(InManager)
		, View(std::move(InView))
		, Pass(InPass)
	{
		require(View);
	}
	auto FInstanceCullingManager::RegisterView(const FSceneView& View, std::optional<FViewFrustum> Frustum) -> uint32
	{
		require(Views.size() < UINT32_MAX);
		Views.push_back(std::make_shared<const FInstanceCullingView>(FInstanceCullingView{View.ViewLocation, std::move(Frustum)}));
		return static_cast<uint32>(Views.size() - 1);
	}
	auto FInstanceCullingManager::CreateContext(uint32 ViewId, RendererPrivate::FMeshPassKey Pass) -> std::shared_ptr<FInstanceCullingContext>
	{
		require(ViewId < Views.size());
		auto Context = std::make_shared<FInstanceCullingContext>(Views[ViewId], Pass, *this);
		return Context;
	}
	auto FInstanceCullingContext::SetupDrawCommands(RendererPrivate::FMeshCommandOneFrameArray& VisibleMeshDrawCommands,
		std::span<const RendererPrivate::FMeshDrawCommandCullingPayload> Sources, size_t* OutOverflowCandidates, size_t MaximumGeneratedBytes,
		FInstanceCullingAdmissionDiagnostics* OutDiagnostics) -> bool
	{
		require(!bBuilt);
		Runs.clear(); CandidateCount = 0; Arguments.clear(); InstanceSceneData = {}; DynamicContexts.clear();
		MeshDrawCommandInfos.assign(VisibleMeshDrawCommands.size(), {});
		FallbackCommands.clear(); bDispatched = false;
		SceneCapacityBytes = StandaloneSceneCapacityBytes = 0;
		if (OutOverflowCandidates) *OutOverflowCandidates = 0;
		FInstanceCullingAdmissionDiagnostics Diagnostics;
		if (OutDiagnostics) *OutDiagnostics = {};

		const auto GetInstanceCount = [](std::span<const RendererPrivate::FMeshDrawCommandCullingPayload> DrawSources) {
			size_t Count = 0;
			for (const auto& Source : DrawSources) Count += std::max(1u, Source.SceneData.RangeInstanceCount);
			return Count;
		};
		std::vector<bool> Admitted(VisibleMeshDrawCommands.size());
		for (uint32 Index = 0; Index < VisibleMeshDrawCommands.size(); ++Index)
		{
			const auto& Visible = VisibleMeshDrawCommands[Index];
			const size_t NumSourceDraws = Visible.NumSourceDraws;
			const auto* Command = Visible.Command;
			if (!NumSourceDraws || Visible.SourceDrawIndex > Sources.size() || NumSourceDraws > Sources.size() - Visible.SourceDrawIndex)
			{ Diagnostics.PreparationUnavailableCandidates += NumSourceDraws; continue; }
			const auto DrawSources = Sources.subspan(Visible.SourceDrawIndex, NumSourceDraws);
			const size_t NumSourceInstances = GetInstanceCount(DrawSources);
			if (!Command || !Command->IndexBuffer || !std::holds_alternative<FRHIDrawIndexedArguments>(Command->DrawParameters)
				|| std::ranges::any_of(DrawSources, [](const auto& Source) { return !Source.bSupportsInstanceCulling; }))
			{ Diagnostics.IncompatibleCandidates += NumSourceInstances; continue; }
			if (!Visible.Pass || !Command->Pipeline || !Command->FragmentBindings
				|| std::ranges::any_of(DrawSources, [](const auto& Payload) {
					const auto& Source = Payload.SceneData;
					const auto Buffer = Source.Buffers ? Source.Buffers->SceneData[1] : FBufferRHIRef{};
					if (!Buffer) return true;
					const uint64 Capacity = Buffer->GetSize() / sizeof(FInstanceSceneShaderData);
					if (Source.InstanceId >= Capacity) return true;
					return std::ranges::any_of(Source.InstanceRanges, [Capacity](const auto& Range) {
						return uint64(Range.FirstInstance) + Range.NumInstances > Capacity;
					});
				}))
			{ Diagnostics.PreparationUnavailableCandidates += NumSourceInstances; continue; }
			const auto& Source = DrawSources.front().SceneData;
			const auto Buffer = Source.Buffers->SceneData[1];
			if ((InstanceSceneData && InstanceSceneData != Buffer)
				|| std::ranges::any_of(DrawSources, [&](const auto& Payload) { return Payload.SceneData.Buffers->SceneData[1] != Buffer; }))
			{ Diagnostics.IncompatibleCandidates += NumSourceInstances; continue; }
			if (!InstanceSceneData)
			{
				InstanceSceneData = Buffer;
				auto& Capacity = Source.Buffers->bStandaloneScene ? StandaloneSceneCapacityBytes : SceneCapacityBytes;
				for (const auto& Resource : Source.Buffers->SceneData) if (Resource) Capacity += Resource->GetSize();
			}
			for (const auto& Payload : DrawSources)
				if (const auto& Owner = Payload.SceneData.Buffers->DynamicContext; Owner
					&& std::ranges::find(DynamicContexts, Owner) == DynamicContexts.end()) DynamicContexts.push_back(Owner);
			Admitted[Index] = true;
		}
		const auto DrawRuns = RendererPrivate::BuildMeshDrawCommandRuns(VisibleMeshDrawCommands, Sources);
		std::vector<uint32> IndirectInstanceCounts;
		const auto AppendRange = [&](uint32 FirstInstance, uint32 NumInstances, uint32 ArgumentIndex) {
			if (Runs.empty() || Runs.back().GetArgumentIndex() != ArgumentIndex
				|| uint64(Runs.back().FirstInstance) + CandidateCount - Runs.back().GetFirstCandidate() != FirstInstance)
				Runs.push_back({FirstInstance, (ArgumentIndex << 16) | CandidateCount});
			CandidateCount += NumInstances;
		};
		for (const auto& Run : DrawRuns)
		{
			const auto Group = Run.GetDrawIndices();
			size_t NumInstances = 0;
			if (std::ranges::any_of(Group, [&](uint32 Index) { return !Admitted[Index]; })) continue;
			for (uint32 Index : Group)
			{
				const auto& Item = VisibleMeshDrawCommands[Index];
				NumInstances += GetInstanceCount(Sources.subspan(Item.SourceDrawIndex, Item.NumSourceDraws));
			}
			if (NumInstances < MinimumGroupCandidates) { Diagnostics.BelowThresholdCandidates += NumInstances; continue; }
			if (NumInstances > MaximumCandidates - CandidateCount)
			{ if (OutOverflowCandidates) *OutOverflowCandidates += NumInstances; continue; }

			const uint32 ArgumentIndex = static_cast<uint32>(Arguments.size());
			const uint32 FirstCandidate = CandidateCount;
			const size_t FirstRun = Runs.size();
			for (const auto Item : Group)
			{
				const auto& Visible = VisibleMeshDrawCommands[Item];
				for (const auto& Source : Sources.subspan(Visible.SourceDrawIndex, Visible.NumSourceDraws))
				{
					const auto& Data = Source.SceneData;
					if (Data.InstanceRanges.empty()) AppendRange(Data.InstanceId, 1, ArgumentIndex);
					else
						for (const auto& Range : Data.InstanceRanges)
							AppendRange(Range.FirstInstance, Range.NumInstances, ArgumentIndex);
				}
			}
			if (MeasureCullingBufferBytes(Runs.size(), CandidateCount, Arguments.size() + 1)
				> std::min(MaximumGeneratedBytes, FInstanceCullingContext::MaximumGeneratedBytes))
			{
				Runs.resize(FirstRun);
				CandidateCount = FirstCandidate;
				if (OutOverflowCandidates) *OutOverflowCandidates += NumInstances;
				continue;
			}

			MeshDrawCommandInfos[Run.FirstCommand].ArgumentIndex = ArgumentIndex;
			IndirectInstanceCounts.push_back(static_cast<uint32>(NumInstances));
			const auto Direct = std::get<FRHIDrawIndexedArguments>(VisibleMeshDrawCommands[Group.front()].Command->DrawParameters);
			Arguments.push_back({.IndexCount = Direct.IndexCount, .InstanceCount = 0, .FirstIndex = Direct.FirstIndex,
				.VertexOffset = Direct.VertexOffset, .FirstInstance = FirstCandidate});
		}
		// Compact admitted GPU groups in the visible array. Submission addresses final commands,
		// never group members. Preserve originals solely for failed-dispatch direct fallback.
		size_t Output = 0, RunIndex = 0;
		for (uint32 First = 0; First < VisibleMeshDrawCommands.size();)
		{
			while (RunIndex < DrawRuns.size() && DrawRuns[RunIndex].FirstCommand < First) ++RunIndex;
			const uint32 Count = MeshDrawCommandInfos[First].ArgumentIndex != InvalidArgument
				? DrawRuns[RunIndex].NumCommands : 1;
			auto Info = MeshDrawCommandInfos[First];
			auto Leader = VisibleMeshDrawCommands[First];
			if (Count > 1)
			{
				Info.Fallback = {static_cast<uint32>(FallbackCommands.size()), Count};
				Leader.NumSourceDraws = 0;
				for (uint32 Index = First; Index < First + Count; ++Index)
				{
					FallbackCommands.push_back(VisibleMeshDrawCommands[Index]);
					Leader.NumSourceDraws += VisibleMeshDrawCommands[Index].NumSourceDraws;
					Leader.bSourceReady &= VisibleMeshDrawCommands[Index].bSourceReady;
				}
			}
			if (Info.ArgumentIndex != InvalidArgument && Count > 1)
				Leader.NumInstances = IndirectInstanceCounts[Info.ArgumentIndex];
			VisibleMeshDrawCommands[Output] = Leader;
			MeshDrawCommandInfos[Output++] = Info;
			First += Count;
		}
		VisibleMeshDrawCommands.resize(Output); MeshDrawCommandInfos.resize(Output);
		require(VisibleMeshDrawCommands.size() == MeshDrawCommandInfos.size());
		if (OutDiagnostics) *OutDiagnostics = Diagnostics;
		return CandidateCount != 0;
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
		return MeasureCullingBufferBytes(Runs.size(), CandidateCount, Arguments.size());
	}

	auto FInstanceCullingContext::RecordBuild(FInstanceCullingTelemetry& Telemetry, bool bAsyncCompute) -> void
	{
		require(!bBuilt);
		bBuilt = true;
		Telemetry.GPUCullingSceneCapacityBytes += SceneCapacityBytes;
		Telemetry.GPUCullingStandaloneSceneCapacityBytes += StandaloneSceneCapacityBytes;
		if (!CandidateCount) return;
		Telemetry.GPUCullingCandidates += CandidateCount;
		Telemetry.GPUCullingGroups += Arguments.size();
		Telemetry.GPUCullingCommands += Arguments.size();
		Telemetry.GPUCullingBufferBytes += GetCullingBufferBytes();
		Telemetry.GPUCullingAsyncComputeEligibleViews += bAsyncCompute ? 1u : 0u;
	}

	auto FInstanceCullingManager::AddBatch(FInstanceCullingContext& Context, FInstanceCullingTelemetry& Telemetry,
		FInstanceCullingDrawParams& Output, bool bAsyncCompute, bool bObserveVisibility, EGPUCullingFailure Failure) -> void
	{
		require(&Context.Manager == this);
		DeferredBatches.push_back({&Context, &Telemetry, &Output, bAsyncCompute, bObserveVisibility, Failure});
	}

	auto FInstanceCullingManager::EndDeferredCulling(FRDGBuilder& Graph) -> void
	{
		auto Batches = std::span(DeferredBatches);
		while (!Batches.empty())
		{
			const auto& First = Batches.front();
			size_t CandidateCount = First.Context->CandidateCount;
			size_t Count = 1;
			if (CandidateCount && First.Failure == EGPUCullingFailure::None)
			{
				for (; Count < Batches.size(); ++Count)
				{
					const auto& Next = Batches[Count];
					const auto NextCount = Next.Context->CandidateCount;
					if (Next.Failure != EGPUCullingFailure::None || !NextCount
						|| Next.Context->InstanceSceneData != First.Context->InstanceSceneData
						|| Next.bAsyncCompute != First.bAsyncCompute
						|| NextCount > FInstanceCullingContext::MaximumCandidates - CandidateCount)
						break;
					CandidateCount += NextCount;
				}
			}

			const auto Batch = Batches.first(Count);
			if (Count == 1 || !BuildDeferredBatch(Graph, Batch))
				for (const auto& Entry : Batch)
					*Entry.Output = Entry.Context->BuildRenderingCommands(
						Graph, *Entry.Telemetry, Entry.bAsyncCompute, Entry.bObserveVisibility, Entry.Failure);
			Batches = Batches.subspan(Count);
		}
		DeferredBatches.clear();
	}

	auto FInstanceCullingManager::BuildDeferredBatch(FRDGBuilder& Graph, std::span<const FDeferredBatch> Batches) -> bool
	{
		const auto* ShaderState = Resources.State.get();
		const bool bShared = Batches.size() > 1;
		bool bCanDispatch = ShaderState != nullptr;
		std::vector<FInstanceCullingUniform> ViewParameters;
		ViewParameters.reserve(Batches.size());
		uint32 CandidateCount = 0;
		uint32 ArgumentCount = 0;
		size_t RunCount = 0;
		for (const auto& Entry : Batches)
		{
			const auto& Context = *Entry.Context;
			auto Uniform = MakeInstanceCullingUniform(Context.View->Location, Context.View->Frustum, Context.CandidateCount);
			bCanDispatch &= Uniform.has_value() && Entry.Failure != EGPUCullingFailure::ShaderUnavailable
				&& Entry.Failure != EGPUCullingFailure::PipelineUnavailable && Entry.Failure != EGPUCullingFailure::CommandAdmission;
			if (bShared && !bCanDispatch) return false;
			ViewParameters.push_back(Uniform.value_or(FInstanceCullingUniform{}));
			ViewParameters.back().FirstArgument = ArgumentCount;
			ViewParameters.back().FirstVisibleInstance = CandidateCount;
			CandidateCount += Context.CandidateCount;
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
			for (uint32 FirstCandidate = 0; FirstCandidate < Context.CandidateCount; FirstCandidate += InstancesPerCullingGroup)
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

		const uint32 VisibleBytes = CandidateCount * sizeof(uint32);
		const uint32 ArgumentBytes = ArgumentCount * sizeof(FRHIDrawIndexedIndirectArguments);
		const bool bObserveVisibility = std::ranges::any_of(Batches, &FDeferredBatch::bObserveVisibility);
		const auto Visible = Graph.CreateBuffer({
			.Buffer = FRHIBufferDesc(VisibleBytes, sizeof(uint32),
				EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::DestinationCopy),
			.ObservationTag = static_cast<uint32>(ERDGAllocationObservation::GPUCullingVisible)}, "Scene.InstanceCulling.VisibleInstances");
		const auto Indirect = Graph.CreateBuffer({
			.Buffer = FRHIBufferDesc(ArgumentBytes, sizeof(uint32),
				EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::DrawIndirect | EBufferUsageFlags::DestinationCopy
					| (bObserveVisibility ? EBufferUsageFlags::SourceCopy : EBufferUsageFlags::None)),
			.ObservationTag = static_cast<uint32>(ERDGAllocationObservation::GPUCullingArguments)}, "Scene.InstanceCulling.IndirectArguments");
		Graph.QueueBufferUploadOwned(Visible, 0, FByteBuffer(VisibleBytes));
		Graph.QueueBufferUpload(Indirect, 0, std::as_bytes(std::span(Arguments)));

		using FParameters = FInstanceCullingComputeShader::FParameters;
		auto Parameters = Graph.AllocParameters<FParameters>();
		Parameters->InstanceRuns = Upload(Runs, "Scene.InstanceCulling.Runs",
			static_cast<uint32>(ERDGAllocationObservation::GPUCullingCandidates));
		Parameters->VisibleInstances = Graph.CreateUAV(Visible, 0, VisibleBytes);
		Parameters->IndirectArguments = Graph.CreateUAV(Indirect, 0, ArgumentBytes);
		Parameters->InstanceSceneData = RegisterInstanceSceneData(Graph, Batches.front().Context->InstanceSceneData);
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
		static constexpr std::array PassNames{"Forward", "SortedTranslucency", "ShadowDepth", "GBuffer", "HitProxy"};
		const std::string PassName = bShared ? "Scene.InstanceCulling.Deferred"
			: std::format("Scene.{}.GPUCulling", PassNames[static_cast<size_t>(Batches.front().Context->Pass.Pass)]);
		const auto Pass = Graph.AddPass(PassName, ERDGPassType::Compute, Parameters,
			[ShaderState, bCanDispatch, GroupCount, Results = std::move(Results)](
				FRHICommandListImmediate& Commands, const FParameters& P) {
				if (!bCanDispatch)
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
			Entry.Telemetry->GPUCullingPass = Pass;
			Entry.Output->InstanceIds[FInstanceCullingDrawParams::Visible] = VisibleIds;
			Entry.Output->InstanceDataByteOffset = View.FirstVisibleInstance * sizeof(uint32);
			Entry.Output->DrawIndirectArgsBuffer = FRDGBufferParameter{Indirect,
				static_cast<uint32>(View.FirstArgument * sizeof(FRHIDrawIndexedIndirectArguments)),
				static_cast<uint32>(Entry.Context->Arguments.size() * sizeof(FRHIDrawIndexedIndirectArguments))};
		}
		return true;
	}

	auto FInstanceCullingContext::BuildRenderingCommands(FRDGBuilder& Graph, FInstanceCullingTelemetry& Telemetry,
		bool bAsyncCompute, bool bObserveVisibility, EGPUCullingFailure Failure) -> FInstanceCullingDrawParams
	{
		FInstanceCullingDrawParams Output;
		if (!CandidateCount)
			RecordBuild(Telemetry, bAsyncCompute);
		else
		{
			const FInstanceCullingManager::FDeferredBatch Batch{this, &Telemetry, &Output, bAsyncCompute, bObserveVisibility, Failure};
			const bool bBuiltBatch = Manager.BuildDeferredBatch(Graph, std::span(&Batch, 1));
			require(bBuiltBatch);
		}
		return Output;
	}

	auto FInstanceCullingContext::SubmitDrawCommands(std::span<const RendererPrivate::FVisibleMeshDrawCommand> VisibleMeshDrawCommands,
		const RendererPrivate::FMeshDrawCommandOverrideArgs& OverrideArgs, uint32 StartIndex, uint32 NumMeshDrawCommands,
		FRHICommandList& Commands, FMeshDrawCommandStateCache* StateCache, RendererPrivate::FMeshDrawCommandPassStats* Statistics) const -> RendererPrivate::FMeshDrawCommandPassResult
	{
		RendererPrivate::FMeshDrawCommandPassResult Result;
		if (StartIndex > VisibleMeshDrawCommands.size() || NumMeshDrawCommands > VisibleMeshDrawCommands.size() - StartIndex
			|| MeshDrawCommandInfos.size() != VisibleMeshDrawCommands.size()
			|| OverrideArgs.InstanceIdByteOffset % sizeof(uint32) != 0)
		{ Result.bComplete = false; return Result; }
		FMeshDrawCommandStateCache LocalCache;
		auto& Cache = StateCache ? *StateCache : LocalCache;
		for (uint32 DrawIndex = StartIndex; DrawIndex < StartIndex + NumMeshDrawCommands; ++DrawIndex)
		{
			const auto Index = GetArgumentIndex(DrawIndex);
			const auto& Visible = VisibleMeshDrawCommands[DrawIndex];
			if (Index == InvalidArgument && MeshDrawCommandInfos[DrawIndex].Fallback.NumCommands)
			{
				for (uint32 Source : MeshDrawCommandInfos[DrawIndex].Fallback.GetDrawIndices())
				{
					const auto& Original = FallbackCommands[Source];
					const uint32 Before = Cache.DrawCalls;
					const bool Submitted = Original.SubmitDraw(Commands, &Cache, {.PassParameters = OverrideArgs.PassParameters});
					Result.Record(Original.NumSourceDraws, Submitted, Cache.DrawCalls - Before, false);
					if (Statistics) Statistics->Record(Original.SourceDrawIndex, Original.NumSourceDraws, Submitted, Cache.DrawCalls - Before, false);
				}
				continue;
			}
			const uint32 Before = Cache.DrawCalls;
			auto Submit = [&]() -> bool {
				for (uint32 Source : MeshDrawCommandInfos[DrawIndex].Fallback.GetDrawIndices())
					if (!FallbackCommands[Source].bSourceReady) return false;
				if (Index == InvalidArgument) return Visible.SubmitDraw(Commands, &Cache, {.PassParameters = OverrideArgs.PassParameters});
				if (!OverrideArgs.IndirectArgsBuffer || !OverrideArgs.PassParameters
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
			if (Statistics) Statistics->Record(Visible.SourceDrawIndex, Visible.NumSourceDraws, Submitted, Cache.DrawCalls - Before, Index != InvalidArgument);
		}
		return Result;
	}
}
