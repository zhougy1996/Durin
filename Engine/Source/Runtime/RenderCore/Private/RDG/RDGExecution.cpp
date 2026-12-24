#include "RenderTracing.h"
#include "RDGBuilderInternal.h"
#include "Containers/InlineAllocator.h"
#include "RHITransition.h"
#include "RHITextureReference.h"
#include "RDGTextureView.h"
#include "Experimental/RHITransientAliasing.h"
#include "RHICommandList.h"
#include "Misc/Time.h"
#include "Profiling/Profiling.h"
#include "DynamicRHI.h"
#include "RHIGlobals.h"
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"

namespace Durin::RDGPrivate
{
	auto GetOrCreateShaderTextureView(FRHICommandListBase& Commands, FRHITextureViewCache& Cache, FRHITexture* Texture,
		const FRHITextureSubresourceRange& Range, ERHITextureViewUsage Usage) -> TRefCountPtr<FRHIView>
	{
		if (Texture && Texture->GetResourceType() == ERHIResourceType::TextureReference)
			Texture = static_cast<FRHITextureReference*>(Texture)->GetReferencedTexture_RenderThread();
		if (!Texture) return {};
		const bool Storage = Usage == ERHITextureViewUsage::Storage;
		auto Request = Storage ? FRHIViewDesc::CreateTextureUAV() : FRHIViewDesc::CreateTextureSRV();
		auto Dimension = MakeDefaultTextureViewDesc(*Texture, Usage).Dimension;
		if (Range.NumArrayLayers == 1 && (Storage || Texture->GetDimension() == ETextureDimension::TextureCube
			|| Texture->GetDimension() == ETextureDimension::TextureCubeArray)
			&& Texture->GetDimension() != ETextureDimension::Texture3D)
			Dimension = ERHITextureViewDimension::Texture2D;
		const uint32 Scale = Dimension == ERHITextureViewDimension::TextureCube
			|| Dimension == ERHITextureViewDimension::TextureCubeArray ? TextureCubeFaceCount : 1;
		if (Range.FirstArrayLayer % Scale || Range.NumArrayLayers % Scale) return {};
		Request.SetDimension(Dimension).SetPlane(Range.Aspects).SetMipRange(Range.FirstMip, Range.NumMips)
			.SetArrayRange(Range.FirstArrayLayer / Scale, Range.NumArrayLayers / Scale);
		return Cache.GetOrCreateShaderView(Commands, Texture, Request);
	}

	namespace
	{
		auto ResolveTransition(const FRDGBufferTransition& Transition, const FRDGResourceBacking& Backing) -> FRHITransitionInfo
		{
			return {Backing.Buffer.GetReference(), Transition.Offset, Transition.Size, Transition.ExpectedBefore,
				Transition.RequiredAfter, Transition.bDiscardContents};
		}

		auto ResolveTransition(const FRDGTextureTransition& Transition, const FRDGResourceBacking& Backing) -> FRHITransitionInfo
		{
			return {Backing.Texture.GetReference(), Transition.Range, Transition.ExpectedBefore,
				Transition.RequiredAfter, Transition.bDiscardContents};
		}

		auto TextureBackingIsCompatible(const FRHITextureDesc& Actual,
			const FRHITextureDesc& Required) -> bool
		{
			FRHITextureDesc NormalizedActual = Actual;
			NormalizedActual.Flags = Required.Flags;
			return EnumHasAllFlags(Actual.Flags, Required.Flags)
				&& TextureDescriptionsEqual(NormalizedActual, Required);
		}

		auto BufferBackingIsCompatible(const FRHIBufferDesc& Actual,
			const FRHIBufferDesc& Required) -> bool
		{
			FRHIBufferDesc NormalizedActual = Actual;
			NormalizedActual.Usage = Required.Usage;
			return EnumHasAllFlags(Actual.Usage, Required.Usage)
				&& BufferDescriptionsEqual(NormalizedActual, Required);
		}

		}

}

namespace Durin
{
	using namespace RDGPrivate;

	auto FGraphUniformBuffer::CreateRHI(FRHICommandListBase& Commands, const FRDGPassResources& Resources) -> void
	{
		FRHIUniformBufferLayout UniformLayout;
		UniformLayout.StaticSlot = Type.StaticSlot;
		FByteView Constants;
		std::vector<FRHIResource*> References;
		for (const auto& Member : Type.Members)
		{
			if (!Member.bShaderBinding) continue;
			require(Member.ArraySize == 1);
			const auto* Address = Parameters + Member.Offset;
			if (Member.Kind == ERDGParameterMemberKind::Opaque && Member.ShaderBindingType == ERHIBindingType::Sampler)
			{
				require(Member.ElementSize == sizeof(FRHISampler*));
				References.push_back(*reinterpret_cast<FRHISampler* const*>(Address));
			}
			else if (Member.Kind == ERDGParameterMemberKind::Opaque)
			{
				// One inline constant block shares the uniform buffer with its resource table.
				require(Member.ShaderBindingType == ERHIBindingType::UniformBufferDynamic && Constants.empty());
				UniformLayout.ConstantBufferSize = Member.ElementSize;
				Constants = FByteView(Address, Member.ElementSize);
				continue;
			}
			else if (Member.Kind == ERDGParameterMemberKind::TextureSRV)
			{
				require(Member.ShaderBindingType == ERHIBindingType::Texture);
				const auto View = *reinterpret_cast<const FRDGTextureSRVRef*>(Address);
				auto* Texture = View ? Resources.GetDeclaredTextureView(View) : nullptr;
				require(!View || Texture);
				References.push_back(Texture);
			}
			else
			{
				require(Member.Kind == ERDGParameterMemberKind::BufferSRV && Member.ShaderBindingType == ERHIBindingType::BufferSRV);
				const auto View = *reinterpret_cast<const FRDGBufferSRVRef*>(Address);
				auto* StorageView = View ? Resources.GetDeclaredBufferView(View) : nullptr;
				require(!View || StorageView);
				References.push_back(StorageView);
			}
			UniformLayout.Resources.push_back({Member.ShaderBindingType,
				Type.StaticSlot == ERHIUniformBufferStaticSlot::Count ? "" : Member.ShaderBindingName});
		}
		Native = Commands.CreateUniformBuffer(UniformLayout, ERHIBufferLifetimeUsage::SingleFrame, Constants, References);
		require(Native);
	}

	// Physical preparation lives only for this execution. The compiled plan stays logical.
	struct FRDGBuilder::FExecutionContext final
	{
		Durin::FRDGResourceAllocator* Allocator = nullptr;
		// Exception cleanup must not return a pool slot twice, even if Release threw.
		std::vector<bool> Returned;
		std::shared_ptr<FRDGAllocationRetirement> Retirement;
		const FRHIQueueCapabilities* Queues = nullptr;
		bool bExplicitSubmissions = false;
		bool bAsync = false;
		using FTransitions = std::vector<std::shared_ptr<FRHITransition>>;
		FTransitions Begins;
		std::vector<FTransitions> Ends;

		// Compilation may select async work that this execution runs on graphics.
		static auto ResolvePipeline(std::optional<ERDGQueueAssignment> Queue, bool bAllowAsync) -> ERHIPipeline
		{
			const auto Requested = Queue == ERDGQueueAssignment::AsyncCompute
				? ERHIPipeline::AsyncCompute : ERHIPipeline::Graphics;
			return ResolveRHIPipelines(Requested, bAllowAsync);
		}

		auto Pipeline(std::optional<ERDGQueueAssignment> Queue) const -> ERHIPipeline
		{
			return ResolvePipeline(Queue, bAsync);
		}

		auto PhysicalQueue(ERDGQueueAssignment Queue) const -> FRHIQueueId
		{
			return Pipeline(Queue) == ERHIPipeline::AsyncCompute ? Queues->Compute : Queues->Graphics;
		}

		bool UsesResourceEdge(const FRDGExecutionPlan& Plan, const FRDGResourceHandoff& Handoff) const
		{
			if (Pipeline(Handoff.SourceQueue) != Pipeline(Plan.Batches[Handoff.Consumer.Index].Queue)) return true;
			return Queues && Queues->bSplitBarriers && Handoff.ProducerCount == 1
				&& Plan.Batches[Handoff.ProducerStorage.front().Index].Queue == Handoff.SourceQueue;
		}
	};

	auto FRDGBuilder::Execute(FRHICommandListImmediate& CommandList,
		Durin::FRDGResourceAllocator* Allocator) noexcept -> void try
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("RDG.Execute");
		RequireBuilding();
		State->Lifecycle = ERDGBuilderState::Compiling;
		const auto CompiledGraph = Compile();
		WaitForParallelSetupTasks(ERDGSetupTaskWaitPoint::Execute);
		requiref(CompiledGraph, "RDG compilation failed: {}", CompiledGraph.error());
		State->Lifecycle = ERDGBuilderState::Preparing;
		Record(CommandList, Allocator);
		State->Lifecycle = ERDGBuilderState::Recorded;
	}
	catch (const std::exception& Error)
	{
		requiref(false, "RDG execution threw: {}", Error.what());
	}

	auto FRDGBuilder::Record(
		FRHICommandListImmediate& CommandList, Durin::FRDGResourceAllocator* Allocator) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("RDG.Record");
		std::optional<FScopedMicrosecondTimer> ExecuteTimer;
		if (Diagnostics || State->Options.bMeasureTime) ExecuteTimer.emplace(State->Execution.Microseconds);
		FExecutionContext Context;
		PrepareExecution(Context, Allocator);
		State->Lifecycle = ERDGBuilderState::Recording;
		try
		{
			RecordPasses(CommandList, Context);
			auto& Execution = State->Execution;
			std::erase_if(Execution.Recordings, [&](FRDGPassRecording& Recording) {
				const auto& Pass = *State->Passes[Recording.DeclarationIndex];
				if (Pass.Raster && Pass.Raster->bAsyncRecording) return false;
				Recording.Publish();
				return true;
			});
			PublishExtractions(Context);
			if (Execution.Recordings.empty()) Execution.Backings.clear();
			else FinishAsyncRecording();
		}
		catch (...)
		{
			// Discard unpublished observations. Return outstanding allocator borrows only after readers exit.
			State->Execution.Recordings.clear();
			for (const auto& Request : State->Compiled->AllocationRequests)
			{
				const auto& Backing = State->Execution.Backings[Request.ResourceId];
				if (!Context.Returned[Request.ResourceId] && (Backing.Texture || Backing.Buffer))
					ReleaseResource(Context, Request.ResourceId);
			}
			throw;
		}
	}

	auto FRDGBuilder::AcquireResource(FExecutionContext& Context, uint32 Id) -> void
	{
		auto HasBacking = [&](uint32 Index) {
			const auto& Backing = State->Execution.Backings[Index];
			return Backing.Texture || Backing.Buffer;
		};
		if (HasBacking(Id)) return;
		// A graphics preamble can touch an alias before its predecessor's first pass.
		std::vector<uint32> Ancestors;
		auto RequestFor = [&](uint32 ResourceId) -> const FRDGAllocationRequest& {
			return State->Compiled->AllocationRequests[State->Compiled->AllocationRequestIndices[ResourceId]];
		};
		uint32 Source = RequestFor(Id).AliasSourceId;
		while (Source != UINT32_MAX && !HasBacking(Source))
		{
			Ancestors.push_back(Source);
			Source = RequestFor(Source).AliasSourceId;
		}
		for (auto It = Ancestors.rbegin(); It != Ancestors.rend(); ++It) AcquireBacking(Context, RequestFor(*It));
		AcquireBacking(Context, RequestFor(Id));
	}

	auto FRDGBuilder::AcquireBacking(FExecutionContext& Context, const FRDGAllocationRequest& Request) -> void
	{
		const auto Id = Request.ResourceId;
		auto& Resource = State->Execution.Backings[Id];
		const auto* Source = Request.AliasSourceId == UINT32_MAX ? nullptr : &State->Execution.Backings[Request.AliasSourceId];
		Context.Allocator->Acquire(Request, Source, Context.Retirement, Resource, State->Execution.AllocationStatistics);
		if (Resource.AllocationDisposition.empty()) Resource.AllocationDisposition = "allocated";
		const auto& Name = State->Compiled->Resources[Id].Name;
		if (Resource.AliasSourceId != UINT32_MAX)
			requiref(Source && Resource.AliasSourceId == Request.AliasSourceId && Source->PhysicalAllocationId
				&& Source->PhysicalAllocationId == Resource.PhysicalAllocationId
				&& !(Resource.Texture && Source->Texture == Resource.Texture)
				&& !(Resource.Buffer && Source->Buffer == Resource.Buffer), "Invalid RDG alias backing for {}.", Name);
		if (Request.Kind == ERDGResourceKind::Texture)
		{
			requiref(Resource.Texture, "Missing RDG backing for {}.", Name);
			requiref(TextureBackingIsCompatible(DescribeTexture(*Resource.Texture), Request.TextureDesc),
				"Incompatible RDG texture backing for {}.", Name);
			State->Resources[Id].GraphTexture->Native = Resource.Texture.GetReference();
			if (!Resource.TextureViews) Resource.TextureViews = std::make_shared<FRHITextureViewCache>();
		}
		else
		{
			requiref(Resource.Buffer, "Missing RDG backing for {}.", Name);
			requiref(BufferBackingIsCompatible(Resource.Buffer->GetDesc(), Request.BufferDesc),
				"Incompatible RDG buffer backing for {}.", Name);
			State->Resources[Id].GraphBuffer->Native = Resource.Buffer.GetReference();
		}
		if (Diagnostics)
		{
			auto& Capture = Diagnostics->Resources[Id];
			Capture.AllocationDisposition = Resource.AllocationDisposition;
			Capture.PhysicalAllocationId = Resource.PhysicalAllocationId;
			Capture.AliasSourceId = Resource.AliasSourceId;
		}
	}

	auto FRDGBuilder::ReleaseResource(FExecutionContext& Context, uint32 Id) -> void
	{
		// The compiled last use orders pool reuse on the GPU timeline. CPU writers
		// may still resolve the original immutable backing through their pass scope.
		require(!Context.Returned[Id]);
		Context.Returned[Id] = true;
		Context.Allocator->Release(State->Compiled->AllocationRequests[State->Compiled->AllocationRequestIndices[Id]], State->Execution.Backings[Id]);
	}

	auto FRDGBuilder::PrepareExecution(FExecutionContext& Context, Durin::FRDGResourceAllocator* Allocator) -> void
	{
		Context.Allocator = Allocator;
		requiref(State->Compiled->AllocationRequests.empty() || Allocator, "RDG transient resources require an allocator.");
		auto& Backings = State->Execution.Backings;
		Backings.resize(State->Compiled->Resources.size());
		Context.Returned.resize(Backings.size());
		Context.Queues = GDynamicRHI ? &GDynamicRHI->RHIGetQueueCapabilities() : nullptr;
		Context.bExplicitSubmissions = Context.Queues && !Context.Queues->Queues.empty();
		Context.bAsync = State->Options.bEnableAsyncCompute && Context.bExplicitSubmissions
			&& Context.Queues->HasIndependentComputeQueue()
			&& Context.Queues->bExecutionTransitions && Context.Queues->bResourceHandoffs
			&& (State->Compiled->AllocationRequests.empty() || (Allocator && Allocator->SupportsAsyncCompute()));
		if (Context.bExplicitSubmissions) State->Execution.GraphicsQueue = Context.PhysicalQueue(ERDGQueueAssignment::Graphics);
		if (Context.bAsync) State->Execution.IndependentComputeQueue = Context.PhysicalQueue(ERDGQueueAssignment::AsyncCompute);
		if (Context.bAsync && !State->Compiled->AllocationRequests.empty())
			Context.Retirement = std::make_shared<FRDGAllocationRetirement>();
		for (const auto& [Physical, Index] : State->ExternalResources)
		{
			if (auto& Texture = State->Resources[Index].GraphTexture) Texture->Native = State->Compiled->Resources[Index].Texture.GetReference();
			if (auto& Buffer = State->Resources[Index].GraphBuffer) Buffer->Native = State->Compiled->Resources[Index].Buffer.GetReference();
			Backings[Index].Texture = State->Compiled->Resources[Index].Texture;
			Backings[Index].Buffer = State->Compiled->Resources[Index].Buffer;
			if (Backings[Index].Texture)
			{
				const auto& Cache = State->Resources[Index].ExternalViewCache;
				Backings[Index].TextureViews = Cache ? Cache : std::make_shared<FRHITextureViewCache>();
			}
		}
		// Adjacent recording tasks can span submissions. Freeze barrier ownership before launching
		// workers, but create native handoffs only when their producer resources are live.
		const auto& Plan = State->Compiled->ExecutionPlan;
		State->Execution.Lowered.resize(State->Compiled->Passes.size() + 1);
		auto Lower = [&](const FRDGResourceHandoff& Handoff) {
			const bool bEpilogue = Plan.Batches[Handoff.Consumer.Index].Type == ERDGSubmissionBatchType::Epilogue;
			const auto& Barriers = bEpilogue ? State->Compiled->FinalBarriers : State->Compiled->Passes[Handoff.ConsumerPass].Barriers;
			auto& Mask = State->Execution.Lowered[bEpilogue ? State->Compiled->Passes.size() : Handoff.ConsumerPass];
			auto& Bits = Handoff.bTexture ? Mask.Textures : Mask.Buffers;
			if (Bits.empty()) Bits.resize(Handoff.bTexture ? Barriers.GetTextureTransitions().size() : Barriers.GetBufferTransitions().size());
			Bits[Handoff.TransitionIndex] = true;
		};
		for (const auto& Handoff : Plan.Handoffs)
			if (Context.UsesResourceEdge(Plan, Handoff)) Lower(Handoff);
		Context.Ends.resize(Plan.Batches.size());
		if (Context.bExplicitSubmissions) State->Execution.SubmissionSyncPoints.resize(Plan.Batches.size());
	}

	auto FRDGBuilder::PrepareHandoffs(FExecutionContext& Context, const FRDGSubmissionBatch* Producer) -> void
	{
		const auto& Plan = State->Compiled->ExecutionPlan;
		Context.Begins.clear();
		if (!Producer && !Context.bAsync) return;
		const auto Source = Producer ? Producer->Queue : ERDGQueueAssignment::Graphics;
		for (const auto& Edge : Producer ? Producer->Transitions : Plan.InitialTransitions)
		{
			const auto& Consumer = Plan.Batches[Edge.Consumer.Index];
			FRHITransitionDesc Desc{Context.Pipeline(Source), Context.Pipeline(Consumer.Queue)};
			Desc.Infos.reserve(Edge.HandoffIndices.size());
			for (uint32 Index : Edge.HandoffIndices)
			{
				const auto& Handoff = Plan.Handoffs[Index];
				if (!Context.UsesResourceEdge(Plan, Handoff)) continue;
				AcquireResource(Context, Handoff.ResourceId);
				const auto& Backing = State->Execution.Backings[Handoff.ResourceId];
				const auto& Barriers = Consumer.Type == ERDGSubmissionBatchType::Epilogue
					? State->Compiled->FinalBarriers : State->Compiled->Passes[Handoff.ConsumerPass].Barriers;
				Desc.Infos.push_back(Handoff.bTexture
					? ResolveTransition(Barriers.GetTextureTransitions()[Handoff.TransitionIndex], Backing)
					: ResolveTransition(Barriers.GetBufferTransitions()[Handoff.TransitionIndex], Backing));
			}
			if (Desc.Infos.empty())
			{
				// A local resource fallback stays in its original prologue. A
				// pure logical dependency still needs execution ordering on graphics.
				if (Source == Consumer.Queue || !Edge.HandoffIndices.empty()
					|| !Context.Queues || !Context.Queues->bExecutionTransitions) continue;
				// Only a pure execution edge can use the compiler's coverage proof.
				// Collapsed queues still need the local execution barrier.
				if (Context.bAsync && Edge.CoveredBy) continue;
				Desc.SrcPipelines = FExecutionContext::ResolvePipeline(Source, true);
				Desc.DstPipelines = FExecutionContext::ResolvePipeline(Consumer.Queue, true);
				Desc.bAllowAsyncCompute = Context.bAsync;
			}
			auto Transition = GDynamicRHI->RHICreateTransition(std::move(Desc));
			requiref(Transition, "RDG transition creation failed for consumer batch {}.", Edge.Consumer.Index);
			Context.Ends[Edge.Consumer.Index].push_back(Transition);
			Context.Begins.push_back(std::move(Transition));
		}
	}

	auto FRDGBuilder::GetRenderPassInfo(FRHICommandListImmediate& Commands)
		-> std::shared_ptr<const FRHIParallelRenderPassInfo>
	{
		const auto& Scope = FRDGRecordingScope::ForCommandList(Commands);
		const auto& Graph = Scope.Resources.Graph;
		const auto Index = Scope.Resources.PassIndex;
		const auto& Pass = Graph.Compiled->RuntimePasses[Index].Declaration;
		require(Pass.Raster && Pass.Raster->bManualRenderPass);
		return std::make_shared<FRHIParallelRenderPassInfo>(Graph.ResolveRasterPassInfo(Index), FName(Pass.Name));
	}

	auto FRDGBuilder::FState::ResolveRasterPassInfo(uint32 Index) const -> FRHIRenderPassInfo
	{
		const auto& Declaration = Compiled->RuntimePasses[Index].Declaration;
		FRHIRenderPassInfo Info;
		auto& Layout = Info.RenderTargetLayout;
		std::ranges::copy(Declaration.Raster->ColorClearValues, Info.ColorClearValues);
		Info.DepthStencilClearValue = Declaration.Raster->DepthStencilClearValue;
		for (const auto& Attachment : GetRasterAttachments(Declaration))
		{
			const auto& Backing = Execution.Backings[Attachment.ResourceIndex];
			const auto Binding = MakeRDGNativeAttachmentBinding({
				.Texture = Backing.Texture.GetReference(), .Range = Attachment.TextureRange,
				.LoadAction = Attachment.LoadAction, .StoreAction = Attachment.bStore ? ERHIRenderTargetStoreAction::Store : ERHIRenderTargetStoreAction::DontCare,
				.Access = Attachment.Access});
			if (Attachment.Access == ERHIAccess::ColorAttachmentReadWrite)
			{
				Layout.NumColorRenderTargets = Attachment.ColorSlot + 1;
				Layout.ColorAttachments[Attachment.ColorSlot].RenderTarget = Binding.Layout;
				Binding.BindColor(Info, Attachment.ColorSlot);
			}
			else
			{
				Layout.bHasDepthStencil = true;
				Layout.DepthStencilAttachment = Binding.Layout;
				Layout.DepthStencilAccess = Binding.Access;
				Binding.BindDepthStencil(Info);
			}
		}
		return Info;
	}

	auto FRDGBuilder::FState::BeginRasterPass(FRHICommandList& Commands, uint32 Index) const -> void
	{
		Commands.BeginRenderPass(ResolveRasterPassInfo(Index), FName(Compiled->Passes[Index].Name));
	}

	auto FRDGBuilder::RecordPasses(FRHICommandListImmediate& CommandList,
		FExecutionContext& Context) -> void
	{
#if !DURIN_BUILD_SHIPPING
		uint64 Graph = 0;
		DURIN_RENDER_TRACE(RDGPasses, Graph = RenderTracing::NewId(); RenderTracing::BeginGraph(Graph));
#endif
		// An immediate list can be borrowed from a caller (including an enclosing RDG pass).
		struct FRestoreStaticSlots
		{
			FRHICommandListImmediate& Commands;
			std::array<FRHIStaticUniformBufferBinding, static_cast<size_t>(ERHIUniformBufferStaticSlot::Count)> Saved;
			explicit FRestoreStaticSlots(FRHICommandListImmediate& InCommands) : Commands(InCommands)
			{
				for (size_t I = 0; I < Saved.size(); ++I)
					Saved[I] = Commands.GetStaticUniformBuffer(static_cast<ERHIUniformBufferStaticSlot>(I));
			}
			~FRestoreStaticSlots()
			{
				for (size_t I = 0; I < Saved.size(); ++I)
				{
					const auto Slot = static_cast<ERHIUniformBufferStaticSlot>(I);
					const auto& Binding = Saved[I];
					if (Binding.NativeView) Commands.SetStaticUniformBufferNativeView(Slot, Binding.NativeView);
					else
					{
						Commands.SetStaticUniformBuffer(Slot, Binding.Uniform.GetReference());
						if (Binding.ByteOffset) Commands.SetUniformBufferDynamicOffset(Slot, Binding.ByteOffset);
					}
				}
			}
		} RestoreStaticSlots(CommandList);
		auto AcquirePass = [&](uint32 Index) {
			DURIN_PROFILE_CPU_ZONE_NAMED("RDG.PreparePassResources");
			for (uint32 Id : State->Compiled->ExecutionPlan.PassResourceEvents[Index].Acquire) AcquireResource(Context, Id);
			for (const auto* View : State->Compiled->RuntimePasses[Index].Declaration.TextureViews)
			{
				if (View->bPrepared) continue;
				const auto& Backing = State->Execution.Backings[View->Texture->Index];
				View->Native = GetOrCreateShaderTextureView(CommandList, *Backing.TextureViews, Backing.Texture, View->Range, View->Usage).GetReference();
				View->bPrepared = true;
				++State->Execution.AllocationStatistics.TextureViewsPrepared;
			}
			for (const auto* View : State->Compiled->RuntimePasses[Index].Declaration.BufferViews)
			{
				if (View->Native) continue;
				auto* Buffer = View->GetBuffer()->Native;
				auto& Views = State->Execution.Backings[View->GetBuffer()->Index].BufferViews;
				const bool Read = View->ViewKind == ERDGParameterMemberKind::BufferSRV;
				const auto Type = View->Format == EPixelFormat::Unknown
					? (Read ? ERHIBindingType::BufferSRV : ERHIBindingType::BufferUAV)
					: (Read ? ERHIBindingType::TexelBufferSRV : ERHIBindingType::TexelBufferUAV);
				const auto Range = View->GetRange();
				auto Native = CreateShaderBufferView(CommandList, Buffer, Type,
					static_cast<uint32>(Range.Offset), static_cast<uint32>(Range.Size), View->Format);
				require(Native);
				View->Native = Views.emplace_back(std::move(Native)).GetReference();
			}
			for (auto* Uniform : State->Compiled->RuntimePasses[Index].Declaration.UniformBuffers)
			{
				if (Uniform->Native) continue;
				Uniform->CreateRHI(CommandList, FRDGPassResources(*State, Index));
				++State->Execution.AllocationStatistics.UniformBuffersCreated;
			}
		};
		auto Physical = [](const FRDGResourceBacking& Resource) -> FRHIResource* {
			if (Resource.Texture) return Resource.Texture.GetReference();
			return Resource.Buffer.GetReference();
		};
		auto Release = [&](uint32 Id) {
			const auto& Backing = State->Execution.Backings[Id];
#if ENABLE_RHI_VALIDATION
			if (Backing.bPooled) CommandList.ValidatePoolEvent(Physical(Backing), RHIValidation::EPoolEvent::Return);
#endif
			if (Backing.AliasSourceId != UINT32_MAX
				&& !State->Compiled->AllocationRequests[State->Compiled->AllocationRequestIndices[Id]].bHasAliasSuccessor)
				CommandList.AliasingBarrier({Physical(Backing), nullptr});
			ReleaseResource(Context, Id);
		};
		auto ReleasePass = [&](uint32 Index) {
			for (uint32 Id : State->Compiled->ExecutionPlan.PassResourceEvents[Index].Release) Release(Id);
		};
		auto RecordBarriers = [Storage = State.get()
#if !DURIN_BUILD_SHIPPING
			, Graph, bCapture = IsCaptureEnabled()
#endif
		](FRHIComputeCommandList& Commands, uint32 Index) {
			const bool Epilogue = Index == Storage->Compiled->Passes.size();
			const auto& Logical = Epilogue ? Storage->Compiled->FinalBarriers : Storage->Compiled->Passes[Index].Barriers;
			const auto& Mask = Storage->Execution.Lowered[Index];
			auto Emit = [&](auto Entries, const auto& Lowered) {
				TInlineArray<FRHITransitionInfo, 4> Scratch;
				for (size_t I = 0; I < Entries.size(); ++I)
					if (Lowered.empty() || !Lowered[I])
						Scratch.Push(ResolveTransition(Entries[I], Storage->Execution.Backings[Entries[I].ResourceId]));
				const auto Batch = Scratch.View();
				if (Batch.empty()) return;
				Commands.TransitionInternal(Batch);
				DURIN_RENDER_TRACE(RDGPasses, if (Batch.front().Texture && bCapture)
					RenderTracing::TextureBatch(Graph, Index, Commands, Batch.size()));
			};
			Emit(Logical.GetBufferTransitions(), Mask.Buffers);
			Emit(Logical.GetTextureTransitions(), Mask.Textures);
		};
		std::unordered_set<uint32> PreambleAcquires;
		auto RecordAcquire = [&](FRHIComputeCommandList& Commands, uint32 Id) {
			const auto& After = State->Execution.Backings[Id];
#if ENABLE_RHI_VALIDATION
			if (After.bPooled)
			{
				const auto& Request = State->Compiled->AllocationRequests[State->Compiled->AllocationRequestIndices[Id]];
				Commands.ValidatePoolEvent(Physical(After), Request.bExtracted
					? RHIValidation::EPoolEvent::Export : RHIValidation::EPoolEvent::Acquire);
			}
#endif
			if (After.bAliasRoot) Commands.AliasingBarrier({nullptr, Physical(After)});
			if (After.AliasSourceId != UINT32_MAX)
				Commands.AliasingBarrier({Physical(State->Execution.Backings[After.AliasSourceId]), Physical(After)});
		};
		auto RecordAcquires = [&](FRHIComputeCommandList& Commands, uint32 Index) {
			for (uint32 Id : State->Compiled->ExecutionPlan.PassResourceEvents[Index].Acquire)
				if (!PreambleAcquires.contains(Id)) RecordAcquire(Commands, Id);
		};
		auto RecordOwnedPassCommands = [Storage = State.get(), bAsync = Context.bAsync, RecordBarriers
#if !DURIN_BUILD_SHIPPING
			, Graph
#endif
		](uint32 PassIndex, FRHICommandList& PassCommands) {
			const auto& Pass = Storage->Compiled->Passes[PassIndex];
			DURIN_RENDER_TRACE(RDGPasses, RenderTracing::BeginPass(Graph, PassIndex, PassCommands, Pass.Name));
			const auto& Body = Storage->Compiled->RuntimePasses[PassIndex].Declaration;
			const FRDGPassResources Resources(*Storage, PassIndex);
			const FRDGRecordingScope Scope(PassCommands, Resources, Body.GetParameters(), Pass.Name, Pass.Type);
			if (Pass.Type == ERDGPassType::Compute)
				PassCommands.SwitchPipeline(FExecutionContext::ResolvePipeline(
					Storage->Compiled->ScheduledQueues[Pass.DeclarationIndex], bAsync));
			else if (Pass.Type == ERDGPassType::Copy) PassCommands.SwitchPipeline(ERHIPipeline::Graphics);
			if (Pass.bRaster)
			{
				PassCommands.SwitchPipeline(ERHIPipeline::Graphics);
				RecordBarriers(PassCommands, PassIndex);
				Storage->BeginRasterPass(PassCommands, PassIndex);
			}
			Body.Execute(PassCommands);
			if (Pass.bRaster) PassCommands.EndRenderPass();
			DURIN_RENDER_TRACE(RDGPasses, RenderTracing::EndPass(Graph, PassIndex));
		};
		struct FCloseRaster final
		{
			FRHICommandListImmediate& Commands;
			bool bOpen = false;
			~FCloseRaster() { if (bOpen) Commands.EndRenderPass(); }
		};
		// A whole-view timing query must keep its commands on the opening list.
		const bool bRecordInline = !CommandList.CanDispatchToRHIThread();
		// When writers saturate the pool the producer records the next list itself.
		// Never park the producer behind an unrelated recording to reuse a slot.
		const auto MaxWriters = IsTaskSchedulerRunning() ? GetTaskSchedulerWorkerCount() : 0u;
		State->bParallelExecute = !bRecordInline && MaxWriters != 0;
		std::deque<FRHICommandList::FOwner> Queued;
		FRDGPassRecording Owned;
		std::vector<Tasks::FTask> AsyncWriters;
		uint32 ScheduledEnd = 0;
		auto DispatchOwned = [&](uint32 First, uint32 End) {
			auto [Owner, Writer] = FRHICommandList::CreateRecording();
			const auto& Pass = State->Compiled->RuntimePasses[First].Declaration;
			const bool Async = Pass.Raster && Pass.Raster->bAsyncRecording;
			auto& Group = Async ? State->Execution.Recordings.emplace_back() : Owned;
			if (Async)
			{
				require(End == First + 1);
				Group.DeclarationIndex = State->Compiled->Passes[First].DeclarationIndex;
			}
			auto& Slot = Group.Readers.emplace_back();
			Slot = Tasks::Launch("RDG.RecordPassSet",
				[RecordOwnedPassCommands, First, End, Writer = std::move(Writer)]() mutable {
					auto& List = Writer.Get();
					for (uint32 Index = First; Index < End; ++Index) RecordOwnedPassCommands(Index, List);
					List.FinishRecording();
				});
			if (Async)
			{
				AsyncWriters.push_back(Slot);
			}
			Queued.push_back(std::move(Owner));
		};
		// Prime adjacent lists before split-transition creation, then refill as readers retire.
		auto LaunchReady = [&](uint32 Index) {
			if (!State->bParallelExecute) return;
			if (Owned.Readers.size() + AsyncWriters.size() == MaxWriters)
			{
				const auto Completed = [](const auto& Writer) { return Writer.IsCompleted(); };
				std::erase_if(Owned.Readers, Completed);
				std::erase_if(AsyncWriters, Completed);
			}
			ScheduledEnd = std::max(Index, ScheduledEnd);
			while (ScheduledEnd < State->Compiled->RuntimePasses.size() && Owned.Readers.size() + AsyncWriters.size() < MaxWriters
				&& Queued.size() < MaxWriters)
			{
				const auto End = State->Compiled->RuntimePasses[ScheduledEnd].ParallelPassSetEnd;
				if (!End) break;
				for (uint32 Next = ScheduledEnd; Next < End; ++Next) AcquirePass(Next);
				DispatchOwned(ScheduledEnd, End);
				ScheduledEnd = End;
			}
		};
		PrepareHandoffs(Context, nullptr);
		if (!Context.Begins.empty())
		{
			CommandList.SwitchPipeline(ERHIPipeline::Graphics);
			CommandList.BeginGPUSubmission({.Queue = Context.Queues->Graphics});
			const auto& Plan = State->Compiled->ExecutionPlan;
			for (const auto& Edge : Plan.InitialTransitions)
				for (uint32 Index : Edge.HandoffIndices)
				{
					const uint32 Id = Plan.Handoffs[Index].ResourceId;
					if (PreambleAcquires.insert(Id).second) RecordAcquire(CommandList, Id);
				}
			for (const auto& Transition : Context.Begins) CommandList.BeginTransition(Transition);
			CommandList.EndGPUSubmission();
		}
		const bool bDispatchWhileRecording = Context.bExplicitSubmissions && CommandList.IsRHIThreadEnabled();
		constexpr uint32 MaxBatchesPerDispatch = 8;
		uint32 BatchesSinceDispatch = 0;
		bool bDispatchedFirstBatch = false;
		bool bHintPending = false;
		bool bQueuedLists = false;
		auto DispatchCompletedBatch = [&](const auto& Batch) {
			if (!bDispatchWhileRecording) return;
			++BatchesSinceDispatch;
			bHintPending |= Batch.bDispatchAfter;
			const auto Next = Batch.Id.Index + 1;
			const auto& Batches = State->Compiled->ExecutionPlan.Batches;
			// Publish owned lists before recording the next workload. A trailing
			// epilogue alone offers no overlap unless it must first retire pass sets.
			const bool bFinal = Next == Batches.size();
			const bool bEarly = bQueuedLists && !bFinal &&
				(Batches[Next].Type != ERDGSubmissionBatchType::Epilogue || !Owned.Readers.empty() || !State->Execution.Recordings.empty());
			const char* Reason = bHintPending ? "hint" : !bDispatchedFirstBatch ? "first" :
				bFinal ? "final" : bEarly ? "lists" : BatchesSinceDispatch >= MaxBatchesPerDispatch ? "limit" : nullptr;
			if (!Reason || !CommandList.CanDispatchToRHIThread()) return;
			DURIN_PROFILE_CPU_ZONE_NAMED("RDG.DispatchRecordedBatches");
			DURIN_PROFILE_CPU_ZONE_TEXT(std::format("reason={} batch={} batches={} final={}",
				Reason, Batch.Id.Index, BatchesSinceDispatch, bFinal));
			CommandList.DispatchToRHIThread();
			BatchesSinceDispatch = 0;
			bDispatchedFirstBatch = true;
			bHintPending = false;
			bQueuedLists = false;
		};
		for (const auto& Batch : State->Compiled->ExecutionPlan.Batches)
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("RDG.RecordBatch");
			if (Batch.Type == ERDGSubmissionBatchType::Ordinary) LaunchReady(Batch.FirstPass);
			PrepareHandoffs(Context, &Batch);
			if (Context.bExplicitSubmissions)
			{
				State->Execution.SubmissionSyncPoints[Batch.Id.Index] =
					CommandList.BeginGPUSubmission({.Queue = Context.PhysicalQueue(Batch.Queue)});
			}
			struct FCloseSubmission
			{
				FRHICommandListImmediate& Commands;
				bool bEnabled;
				auto Close() -> void
				{
					if (!bEnabled) return;
					Commands.EndGPUSubmission();
					bEnabled = false;
				}
				~FCloseSubmission() { Close(); }
			} CloseSubmission{CommandList, Context.bExplicitSubmissions};
			// Ownership and split ends stay ahead of ordinary pass prologues.
			CommandList.SwitchPipeline(Context.Pipeline(Batch.Queue));
			FCloseRaster Raster{CommandList};
			for (auto& Transition : Context.Ends[Batch.Id.Index]) CommandList.EndTransition(std::move(Transition));
			switch (Batch.Type)
			{
			case ERDGSubmissionBatchType::Epilogue:
				RecordBarriers(CommandList, Batch.FirstPass);
				break;
			case ERDGSubmissionBatchType::Upload:
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("RDG.RecordUploadBatch");
				std::optional<FRHICommandList> OwnedUploads;
				FRHICommandList& Uploads = bRecordInline ? static_cast<FRHICommandList&>(CommandList) : OwnedUploads.emplace();
				Uploads.SwitchPipeline(ERHIPipeline::Graphics);
				const uint32 End = Batch.FirstPass + Batch.NumPasses;
				for (uint32 UploadIndex = Batch.FirstPass; UploadIndex < End; ++UploadIndex)
				{
					const auto& Body = State->Compiled->RuntimePasses[UploadIndex].Declaration;
					const auto& Pass = State->Compiled->Passes[UploadIndex];
					DURIN_PROFILE_CPU_ZONE_NAMED("RDG.RecordPass");
					DURIN_PROFILE_CPU_ZONE_TEXT(std::string_view(Pass.Name).substr(0, 128));
					// Keep barriers between uploads, including overlapping writes.
					AcquirePass(UploadIndex);
					RecordAcquires(Uploads, UploadIndex);
					RecordBarriers(Uploads, UploadIndex);
					const FRDGPassResources Resources(*State, UploadIndex);
					const FRDGRecordingScope Scope(Uploads, Resources, Body.GetParameters(), Pass.Name, Pass.Type);
					DURIN_RENDER_TRACE(RDGPasses, RenderTracing::BeginPass(Graph, UploadIndex, Uploads, Pass.Name));
					Body.Execute(Uploads);
					DURIN_RENDER_TRACE(RDGPasses, RenderTracing::EndPass(Graph, UploadIndex));
				}
				if (OwnedUploads)
				{
					OwnedUploads->FinishRecording();
					CommandList.QueueCommandList(std::move(*OwnedUploads));
					bQueuedLists = true;
				}
				for (uint32 UploadIndex = Batch.FirstPass; UploadIndex < End; ++UploadIndex) ReleasePass(UploadIndex);
				break;
			}
			case ERDGSubmissionBatchType::Ordinary:
				for (uint32 Index = Batch.FirstPass; Index < Batch.FirstPass + Batch.NumPasses; ++Index)
				{
					if (Index != Batch.FirstPass) LaunchReady(Index);
					if (Queued.empty()) AcquirePass(Index);
					DURIN_PROFILE_CPU_ZONE_NAMED("RDG.RecordPass");
					const auto& Pass = State->Compiled->Passes[Index];
					DURIN_PROFILE_CPU_ZONE_TEXT(std::string_view(Pass.Name).substr(0, 128));
					const auto& Declaration = State->Compiled->RuntimePasses[Index].Declaration;
					RecordAcquires(CommandList, Index);
					if (!Pass.bRaster || !Declaration.RecordsOwnedList()) RecordBarriers(CommandList, Index);
					const uint32 Limit = State->Compiled->RuntimePasses[Index].ParallelPassSetEnd;
					if (!Queued.empty())
					{
						require(Limit > Index && Limit <= Batch.FirstPass + Batch.NumPasses);
						for (uint32 Next = Index + 1; Next < Limit; ++Next) RecordAcquires(CommandList, Next);
						CommandList.QueueCommandList(std::move(Queued.front()));
						Queued.pop_front();
						for (; Index < Limit; ++Index) ReleasePass(Index);
						--Index;
						bQueuedLists = true;
						continue;
					}
					if (Declaration.RecordsOwnedList())
					{
						if (bRecordInline)
						{
							RecordOwnedPassCommands(Index, CommandList);
							ReleasePass(Index);
							continue;
						}
						FRHICommandList List;
						RecordOwnedPassCommands(Index, List);
						List.FinishRecording();
						CommandList.QueueCommandList(std::move(List));
						bQueuedLists = true;
						ReleasePass(Index);
						continue;
					}
					if (Declaration.IsSentinel())
					{
						// The export has no callback, but its barriers and releases are real.
						ReleasePass(Index);
						continue;
					}
					DURIN_RENDER_TRACE(RDGPasses, RenderTracing::BeginPass(Graph, Index, CommandList, Pass.Name));
					const auto& Body = Declaration;
					const FRDGPassResources Resources(*State, Index);
					FRDGRecordingScope Scope(CommandList, Resources, Body.GetParameters(), Pass.Name, Pass.Type);
					FRDGPassRecording Recording;
					Recording.DeclarationIndex = Pass.DeclarationIndex;
					Scope.Recording = &Recording;
					const bool Manual = Body.Raster && Body.Raster->bManualRenderPass;
					require(Body.Mode == FRDGPass::EMode::Immediate);
					if (Pass.bRasterBegin && !Manual)
					{
						State->BeginRasterPass(CommandList, Index);
						Raster.bOpen = true;
					}
					Body.Execute(CommandList);
					bQueuedLists |= !Recording.Readers.empty();
					if (!Recording.Readers.empty() || !Recording.Publications.empty())
						State->Execution.Recordings.push_back(std::move(Recording));
					DURIN_RENDER_TRACE(RDGPasses, RenderTracing::EndPass(Graph, Index));
					if (Pass.bRasterEnd && !Manual)
					{
						CommandList.EndRenderPass();
						Raster.bOpen = false;
					}
					ReleasePass(Index);
				}
				break;
			}
			for (const auto& Transition : Context.Begins) CommandList.BeginTransition(Transition);
			CloseSubmission.Close();
			DispatchCompletedBatch(Batch);
		}
		// The recorded command takes references before the allocator can drop them.
		std::vector<FRHITrackedAccessInfo> FinalAccess;
		for (uint32 Id = 0; Id < State->Compiled->Resources.size(); ++Id)
		{
			const auto Access = State->Compiled->Resources[Id].EpilogueAccess;
			if (Access == ERHIAccess::None) continue;
			const auto& Backing = State->Execution.Backings[Id];
			FRHIViewableResource* Resource = Backing.Texture
				? static_cast<FRHIViewableResource*>(Backing.Texture.GetReference()) : Backing.Buffer.GetReference();
			FinalAccess.emplace_back(Resource, Access, FGraphResource::EpiloguePipeline);
		}
		if (!FinalAccess.empty())
		{
			CommandList.SwitchPipeline(FGraphResource::EpiloguePipeline);
			CommandList.SetTrackedAccess(FinalAccess);
		}
		for (uint32 Id : State->Compiled->ExecutionPlan.EpilogueReleases) Release(Id);
	}

	auto FRDGBuilder::PublishExtractions(FExecutionContext& Context) -> void
	{
		if (Context.Retirement)
		{
			require(!State->Execution.SubmissionSyncPoints.empty());
			Context.Retirement->Completion = State->Execution.SubmissionSyncPoints.back();
		}
		if (!State->Compiled->ExportPass.AccessCount) return;
		struct FPendingPublication
		{
			const FGraphExtraction& Extraction;
			FTextureRHIRef Texture;
			FBufferRHIRef Buffer;
		};
		std::vector<FPendingPublication> Pending;
		Pending.reserve(State->Compiled->ExportPass.AccessCount);
		for (uint32 Index = 0; Index < State->Compiled->Resources.size(); ++Index)
		{
			const auto& Resource = State->Compiled->Resources[Index];
			if (!Resource.IsExported()) continue;
			const auto& Backing = State->Execution.Backings[Index];
			Pending.push_back({*Resource.Extraction, Backing.Texture, Backing.Buffer});
			if (!Resource.bExternal) ReleaseResource(Context, Index);
		}
		// Publish only after every allocator release has returned successfully.
		for (auto& Item : Pending)
		{
			if (auto* Slot = Item.Extraction.TextureDestination) *Slot = std::move(Item.Texture);
			else *Item.Extraction.BufferDestination = std::move(Item.Buffer);
		}
	}

	auto FRDGPassResources::ApplyStaticUniformBuffers(FRHIComputeCommandList& Target) const -> void
	{
		const auto& Defaults = Graph.Compiled->RuntimePasses[PassIndex].Declaration.StaticUniformBuffers;
		for (size_t Slot = 0; Slot < Defaults.size(); ++Slot)
			Target.SetStaticUniformBuffer(static_cast<ERHIUniformBufferStaticSlot>(Slot),
				Defaults[Slot] ? Defaults[Slot]->Native.GetReference() : nullptr);
	}

	auto FRDGPassResources::ValidateReadback(const FRDGBufferAccess& Source) const -> void
	{
		const auto SourceRange = Source.Binding.GetRange();
		require(Source.Binding.GetBuffer()->Owner == Graph.Owner);
		const auto& Pass = Graph.Compiled->RuntimePasses[PassIndex].Declaration;
		bool bDeclared = false;
		const auto& Parameters = Pass.GetParameters();
		Parameters.EnumerateBuffers([&](const FRDGParameter& Parameter) {
			FLoweredParameter Use;
			if (!Parameters.LowerParameter(Parameter, Use)) return;
			const auto Range = Use.BufferBinding.GetRange();
			bDeclared |= Use.ResourceIndex == Source.Binding.GetBuffer()->Index && Use.Access == ERHIAccess::TransferRead
				&& Use.Use == ERDGUse::Read && SourceRange.Offset >= Range.Offset && SourceRange.Size <= Range.Size
				&& SourceRange.Offset - Range.Offset <= Range.Size - SourceRange.Size;
		});
		requiref(bDeclared, "RDG pass '{}' readback exceeds its declared transfer read.", Pass.Name);
	}

	template<ERDGResourceKind Kind>
	auto FRDGPassResources::GetDeclaredResource(const TRDGResource<Kind>* Resource) const -> typename TRDGResource<Kind>::FNative*
	{
		requiref(Resource && Resource->Owner == Graph.Owner, "RDG resource belongs to a different graph.");
		const auto& Pass = Graph.Compiled->Passes[PassIndex];
		const auto& Declaration = Graph.Compiled->RuntimePasses[PassIndex].Declaration;
		const bool bDeclared = [&] {
			if constexpr (Kind == ERDGResourceKind::Texture)
				return std::ranges::any_of(Declaration.TextureStates, [&](const auto& State) {
					return State.Texture == Resource && State.bDirectAccess;
				});
			else
				return std::ranges::any_of(Declaration.BufferStates, [&](const auto& State) {
					return State.Buffer == Resource && State.bDirectAccess;
				});
		}();
		requiref(bDeclared,
			"Render graph pass '{}' accessed undeclared {} resource '{}'.", Pass.Name,
			Kind == ERDGResourceKind::Texture ? "texture" : "buffer", Graph.Compiled->Resources[Resource->Index].Name);
		requiref(Resource->Native, "RDG resource has no backing during pass '{}'.", Pass.Name);
		return Resource->Native;
	}

	auto FRDGPassResources::GetDeclaredBufferView(const FRDGBufferView* View) const -> FRHIView*
	{
		const auto& Views = Graph.Compiled->RuntimePasses[PassIndex].Declaration.BufferViews;
		return std::ranges::contains(Views, View) ? View->Native : nullptr;
	}

	auto FRDGPassResources::GetDeclaredTextureView(const FRDGTextureView* View) const -> FRHIView*
	{
		return DeclaresTextureView(View) ? View->Native : nullptr;
	}

	auto FRDGPassResources::DeclaresTextureView(const FRDGTextureView* View) const -> bool
	{
		return std::ranges::contains(Graph.Compiled->RuntimePasses[PassIndex].Declaration.TextureViews, View);
	}

	auto FRDGPassResources::GetDeclaredUniformBuffer(const void* Data) const -> FRHIUniformBuffer*
	{
		for (const auto* Uniform : Graph.Compiled->RuntimePasses[PassIndex].Declaration.UniformBuffers)
			if (Uniform->Parameters == Data) return Uniform->Native.GetReference();
		return nullptr;
	}

	auto FRDGPassResources::GetDeclaredAttachment(FRDGTextureRef Texture, const FRHITextureSubresourceRange& Range,
		ERHIAccess Access, ERHIRenderTargetLoadAction Load, ERHIRenderTargetStoreAction Store) const -> FRDGAttachmentView
	{
		const auto& Pass = Graph.Compiled->RuntimePasses[PassIndex].Declaration;
		require(Texture->Owner == Graph.Owner);
		const auto& Parameters = Pass.GetParameters();
		bool bDeclared = false;
		Parameters.EnumerateRenderTargets([&](const FRDGParameter& Parameter) {
			FLoweredParameter Use;
			if (Parameters.LowerParameter(Parameter, Use))
				bDeclared |= Use.bGraphAttachment && Use.ResourceIndex == Texture->Index && Use.TextureRange == Range
					&& Use.Access == Access && Use.LoadAction == Load && Use.bStore == (Store == ERHIRenderTargetStoreAction::Store);
		});
		requiref(bDeclared, "Render graph pass '{}' accessed an undeclared attachment range or action.", Pass.Name);
		const auto& Backing = Graph.Execution.Backings[Texture->Index];
		require(Backing.Texture);
		return {Backing.Texture.GetReference(), Range, Load, Store, Access};
	}

	auto FRDGPassResources::GetTextureViewCache(FRDGTextureRef Handle) const -> FRHITextureViewCache&
	{
		GetTexture(Handle);
		return *Graph.Execution.Backings[Handle->Index].TextureViews;
	}

	auto FRDGPassResources::GetTexture(FRDGTextureRef Texture) const -> FRHITexture*
	{
		return GetDeclaredResource(Texture);
	}

	auto FRDGPassResources::GetBuffer(FRDGBufferRef Buffer) const -> FRHIBuffer*
	{
		return GetDeclaredResource(Buffer);
	}

}
