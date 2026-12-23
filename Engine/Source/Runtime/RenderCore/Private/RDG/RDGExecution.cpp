#include "RenderTracing.h"
#include "RDGBuilderInternal.h"
#include "Containers/InlineAllocator.h"
#include "RHITransition.h"
#include "RHITextureReference.h"
#include "RDGTextureView.h"
#include "Backend/RHIValidation.h"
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
		std::shared_ptr<FRDGAllocationRetirement> Retirement;
		struct FBarrierMask
		{
			std::vector<bool> Buffers, Textures;
		};
		std::vector<FBarrierMask> Lowered;
		const FRHIQueueCapabilities* Queues = nullptr;
		bool bExplicitSubmissions = false;
		bool bAsync = false;
		using FTransfers = std::vector<std::shared_ptr<FRHIQueueTransfer>>;
		std::vector<FTransfers> Acquires, Releases;
		using FTransitions = std::vector<std::shared_ptr<FRHITransition>>;
		std::vector<FTransitions> TransitionBegins, TransitionEnds;
		FTransfers InitialReleases;

		// Compilation may select async work that this execution runs on graphics.
		auto Pipeline(std::optional<ERDGQueueAssignment> Queue) const -> ERHIPipeline
		{
			return bAsync && Queue == ERDGQueueAssignment::AsyncCompute
				? ERHIPipeline::AsyncCompute : ERHIPipeline::Graphics;
		}

		auto PhysicalQueue(ERDGQueueAssignment Queue) const -> FRHIQueueId
		{
			return Pipeline(Queue) == ERHIPipeline::AsyncCompute ? Queues->Compute : Queues->Graphics;
		}

		auto UsesSplit(const FRDGExecutionPlan& Plan, const FRDGSplitBarrierBatch& Split) const -> bool
		{
			return Queues && Queues->bSplitBarriers &&
				PhysicalQueue(Plan.Batches[Split.Producer.Index].Queue) == PhysicalQueue(Plan.Batches[Split.Consumer.Index].Queue);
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
			PublishExtractions(Context);
		}
		catch (...)
		{
			// Discard unpublished observations. Return outstanding allocator borrows only after readers exit.
			State->Execution.DrainDispatchTasks();
			State->Execution.DispatchCompletions.clear();
			for (const auto& Request : Compiled->AllocationRequests)
			{
				const auto& Backing = State->Execution.Backings[Request.ResourceId];
				if (Backing.Texture || Backing.Buffer) ReleaseResource(Context, Request.ResourceId);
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
			return Compiled->AllocationRequests[Compiled->AllocationRequestIndices[ResourceId]];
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
		const auto& Name = Compiled->Resources[Id].Name;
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
		// Detach before calling the allocator so an exception cannot return the same borrow twice.
		auto Backing = std::exchange(State->Execution.Backings[Id], {});
		if (auto& Texture = State->Resources[Id].GraphTexture) Texture->Native = nullptr;
		if (auto& Buffer = State->Resources[Id].GraphBuffer) Buffer->Native = nullptr;
		Context.Allocator->Release(Compiled->AllocationRequests[Compiled->AllocationRequestIndices[Id]], Backing);
	}

	auto FRDGBuilder::PrepareExecution(FExecutionContext& Context, Durin::FRDGResourceAllocator* Allocator) -> void
	{
		Context.Allocator = Allocator;
		requiref(Compiled->AllocationRequests.empty() || Allocator, "RDG transient resources require an allocator.");
		auto& Backings = State->Execution.Backings;
		Backings.resize(Compiled->Resources.size());
		Context.Queues = GDynamicRHI ? &GDynamicRHI->RHIGetQueueCapabilities() : nullptr;
		Context.bExplicitSubmissions = Context.Queues && !Context.Queues->Queues.empty();
		Context.bAsync = State->Options.bEnableAsyncCompute && Context.bExplicitSubmissions
			&& Context.Queues->HasIndependentComputeQueue()
			&& (Compiled->AllocationRequests.empty() || (Allocator && Allocator->SupportsAsyncCompute()));
		if (Context.bExplicitSubmissions) State->Execution.GraphicsQueue = Context.PhysicalQueue(ERDGQueueAssignment::Graphics);
		if (Context.bAsync) State->Execution.IndependentComputeQueue = Context.PhysicalQueue(ERDGQueueAssignment::AsyncCompute);
		if (Context.bAsync && !Compiled->AllocationRequests.empty())
			Context.Retirement = std::make_shared<FRDGAllocationRetirement>();
		for (const auto& [Physical, Index] : State->ExternalResources)
		{
			if (auto& Texture = State->Resources[Index].GraphTexture) Texture->Native = Compiled->Resources[Index].Texture.GetReference();
			if (auto& Buffer = State->Resources[Index].GraphBuffer) Buffer->Native = Compiled->Resources[Index].Buffer.GetReference();
			Backings[Index].Texture = Compiled->Resources[Index].Texture;
			Backings[Index].Buffer = Compiled->Resources[Index].Buffer;
			if (Backings[Index].Texture)
			{
				const auto& Cache = State->Resources[Index].ExternalViewCache;
				Backings[Index].TextureViews = Cache ? Cache : std::make_shared<FRHITextureViewCache>();
			}
		}
		// Adjacent recording tasks can span submissions. Freeze barrier ownership before launching
		// workers, but create native handoffs only when their producer resources are live.
		const auto& Plan = Compiled->ExecutionPlan;
		Context.Lowered.resize(Compiled->Passes.size() + 1);
		auto Lower = [&](const FRDGResourceHandoff& Handoff) {
			const bool bEpilogue = Plan.Batches[Handoff.Consumer.Index].Type == ERDGSubmissionBatchType::Epilogue;
			const auto& Barriers = bEpilogue ? Compiled->FinalBarriers : Compiled->Passes[Handoff.ConsumerPass].Barriers;
			auto& Mask = Context.Lowered[bEpilogue ? Compiled->Passes.size() : Handoff.ConsumerPass];
			auto& Bits = Handoff.bTexture ? Mask.Textures : Mask.Buffers;
			if (Bits.empty()) Bits.resize(Handoff.bTexture ? Barriers.GetTextureTransitions().size() : Barriers.GetBufferTransitions().size());
			Bits[Handoff.TransitionIndex] = true;
		};
		if (Context.bAsync)
			for (const auto& Handoff : Plan.Handoffs)
				if (Handoff.SourceQueue != Plan.Batches[Handoff.Consumer.Index].Queue) Lower(Handoff);
		for (const auto& Split : Plan.SplitBarriers)
			if (Context.UsesSplit(Plan, Split))
				for (uint32 Index : Split.HandoffIndices) Lower(Plan.Handoffs[Index]);
		Context.Acquires.resize(Compiled->ExecutionPlan.Batches.size());
		Context.Releases.resize(Context.Acquires.size());
		Context.TransitionBegins.resize(Context.Acquires.size());
		Context.TransitionEnds.resize(Context.Acquires.size());
		if (Context.bExplicitSubmissions)
			State->Execution.SubmissionSyncPoints.resize(Compiled->ExecutionPlan.Batches.size());
	}

	auto FRDGBuilder::PrepareHandoffs(FExecutionContext& Context, const FRDGSubmissionBatch* Producer) -> void
	{
		const auto& Plan = Compiled->ExecutionPlan;
		auto Resolve = [&](const FRDGResourceHandoff& Handoff, auto& Destination) {
			AcquireResource(Context, Handoff.ResourceId);
			const auto& Resource = State->Execution.Backings[Handoff.ResourceId];
			const bool bEpilogue = Plan.Batches[Handoff.Consumer.Index].Type == ERDGSubmissionBatchType::Epilogue;
			const auto& Barriers = bEpilogue ? Compiled->FinalBarriers : Compiled->Passes[Handoff.ConsumerPass].Barriers;
			if (Handoff.bTexture) Destination.push_back(ResolveTransition(Barriers.GetTextureTransitions()[Handoff.TransitionIndex], Resource));
			else Destination.push_back(ResolveTransition(Barriers.GetBufferTransitions()[Handoff.TransitionIndex], Resource));
		};
		if (Context.bAsync)
		{
			const auto& Transfers = Producer ? Producer->TransferHandoffIndices : Plan.InitialTransferHandoffIndices;
			for (uint32 Index : Transfers)
			{
				const auto& Handoff = Plan.Handoffs[Index];
				const auto& Consumer = Plan.Batches[Handoff.Consumer.Index];
				FRHIQueueTransferDesc Desc{.Source = Context.PhysicalQueue(Handoff.SourceQueue),
					.Destination = Context.PhysicalQueue(Consumer.Queue)};
				Resolve(Handoff, Handoff.bTexture ? Desc.Textures : Desc.Buffers);
				auto Transfer = GDynamicRHI->RHICreateQueueTransfer(Desc);
				requiref(Transfer, "RDG queue transfer creation failed.");
				Context.Acquires[Consumer.Id.Index].push_back(Transfer);
				auto& Releases = Producer ? Context.Releases[Producer->Id.Index] : Context.InitialReleases;
				Releases.push_back(std::move(Transfer));
			}
		}
		if (!Producer) return;
		for (uint32 Index : Producer->SplitBarrierIndices)
		{
			const auto& Split = Plan.SplitBarriers[Index];
			if (!Context.UsesSplit(Plan, Split)) continue;
			FRHITransitionDesc Desc{
				.SrcPipelines = Context.Pipeline(Producer->Queue),
				.DstPipelines = Context.Pipeline(Plan.Batches[Split.Consumer.Index].Queue)};
			for (uint32 Handoff : Split.HandoffIndices) Resolve(Plan.Handoffs[Handoff], Desc.Infos);
			auto Transition = GDynamicRHI->RHICreateTransition(std::move(Desc));
			requiref(Transition, "RDG transition creation failed.");
			Context.TransitionBegins[Split.Producer.Index].push_back(Transition);
			Context.TransitionEnds[Split.Consumer.Index].push_back(std::move(Transition));
		}
	}

	auto FRDGBuilder::ResolveRasterPassInfo(uint32 Index) -> FRHIRenderPassInfo
	{
		const auto& Declaration = Compiled->RuntimePasses[Index].Declaration;
		FRHIRenderPassInfo Info;
		auto& Layout = Info.RenderTargetLayout;
		std::ranges::copy(Declaration.Raster->ColorClearValues, Info.ColorClearValues);
		Info.DepthStencilClearValue = Declaration.Raster->DepthStencilClearValue;
		for (const auto& Attachment : GetRasterAttachments(Declaration))
		{
			const auto& Backing = State->Execution.Backings[Attachment.ResourceIndex];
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

	auto FRDGBuilder::BeginRasterPass(FRHICommandList& Commands, uint32 Index) -> void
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
			for (uint32 Id : Compiled->ExecutionPlan.PassResourceEvents[Index].Acquire) AcquireResource(Context, Id);
			for (const auto* View : Compiled->RuntimePasses[Index].Declaration.TextureViews)
			{
				if (View->bPrepared) continue;
				const auto& Backing = State->Execution.Backings[View->Texture->Index];
				View->Native = GetOrCreateShaderTextureView(CommandList, *Backing.TextureViews, Backing.Texture, View->Range, View->Usage).GetReference();
				View->bPrepared = true;
				++State->Execution.AllocationStatistics.TextureViewsPrepared;
			}
			for (const auto* View : Compiled->RuntimePasses[Index].Declaration.BufferViews)
			{
				if (View->Native) continue;
				auto* Buffer = View->Buffer->Native;
				auto& Views = State->Execution.Backings[View->Buffer->Index].BufferViews;
				const bool Read = View->ViewKind == ERDGParameterMemberKind::BufferSRV;
				const auto Type = View->Format == EPixelFormat::Unknown
					? (Read ? ERHIBindingType::BufferSRV : ERHIBindingType::BufferUAV)
					: (Read ? ERHIBindingType::TexelBufferSRV : ERHIBindingType::TexelBufferUAV);
				auto Native = CreateShaderBufferView(CommandList, Buffer, Type, View->Offset, View->Size, View->Format);
				require(Native);
				View->Native = Views.emplace_back(std::move(Native)).GetReference();
			}
			for (auto* Uniform : Compiled->RuntimePasses[Index].Declaration.UniformBuffers)
			{
				if (Uniform->Native) continue;
				Uniform->CreateRHI(CommandList, FRDGPassResources(*this, Index));
				++State->Execution.AllocationStatistics.UniformBuffersCreated;
			}
		};
		auto ReleasePass = [&](uint32 Index) {
			for (uint32 Id : Compiled->ExecutionPlan.PassResourceEvents[Index].Release) ReleaseResource(Context, Id);
		};
		auto RecordBarriers = [&](FRHIComputeCommandList& Commands, uint32 Index) {
			const bool Epilogue = Index == Compiled->Passes.size();
			const auto& Logical = Epilogue ? Compiled->FinalBarriers : Compiled->Passes[Index].Barriers;
			const auto& Mask = Context.Lowered[Index];
			auto Emit = [&](auto Entries, const auto& Lowered) {
				TInlineArray<FRHITransitionInfo, 4> Scratch;
				for (size_t I = 0; I < Entries.size(); ++I)
					if (Lowered.empty() || !Lowered[I])
						Scratch.Push(ResolveTransition(Entries[I], State->Execution.Backings[Entries[I].ResourceId]));
				const auto Batch = Scratch.View();
				if (Batch.empty()) return;
				Commands.TransitionInternal(Batch);
				DURIN_RENDER_TRACE(RDGPasses, if (Batch.front().Texture && IsCaptureEnabled())
					RenderTracing::TextureBatch(Graph, Index, Commands, Batch.size()));
			};
			Emit(Logical.GetBufferTransitions(), Mask.Buffers);
			Emit(Logical.GetTextureTransitions(), Mask.Textures);
		};
		auto RecordAliases = [&](FRHIComputeCommandList& Commands, uint32 Index) {
			auto Physical = [](const FRDGResourceBacking& Resource) -> FRHIResource* {
				if (Resource.Texture) return Resource.Texture.GetReference();
				return Resource.Buffer.GetReference();
			};
			for (uint32 Id : Compiled->RuntimePasses[Index].AliasBarrierResources)
			{
				const auto& After = State->Execution.Backings[Id];
				if (After.bAliasRoot) Commands.AliasingBarrier({nullptr, Physical(After)});
				if (After.AliasSourceId != UINT32_MAX)
					Commands.AliasingBarrier({Physical(State->Execution.Backings[After.AliasSourceId]), Physical(After)});
			}
		};
		auto RecordOwnedPassCommands = [this, &Context, RecordBarriers
#if !DURIN_BUILD_SHIPPING
			, Graph
#endif
		](uint32 PassIndex, FRHICommandList& PassCommands) {
			const auto& Pass = Compiled->Passes[PassIndex];
			DURIN_RENDER_TRACE(RDGPasses, RenderTracing::BeginPass(Graph, PassIndex, PassCommands, Pass.Name));
			const auto& Body = Compiled->RuntimePasses[PassIndex].Declaration;
			const FRDGPassResources Resources(*this, PassIndex);
			const FRDGRecordingScope Scope(PassCommands, Resources, Body.GetParameters(), Pass.Name, Pass.Type);
			if (Pass.Type == ERDGPassType::Compute)
				PassCommands.SwitchPipeline(Context.Pipeline(Compiled->ScheduledQueues[Pass.DeclarationIndex]));
			else if (Pass.Type == ERDGPassType::Copy) PassCommands.SwitchPipeline(ERHIPipeline::Graphics);
			if (Pass.bRaster)
			{
				PassCommands.SwitchPipeline(ERHIPipeline::Graphics);
				RecordBarriers(PassCommands, PassIndex);
				BeginRasterPass(PassCommands, PassIndex);
			}
			Body.Execute(PassCommands);
			if (Pass.bRaster) PassCommands.EndRenderPass();
			DURIN_RENDER_TRACE(RDGPasses, RenderTracing::EndPass(Graph, PassIndex));
		};
		struct FParallelPassSet
		{
			uint32 First, End;
			FRHICommandList::FOwner Owner;
			Tasks::FTask Recording;
			void Wait() const { if (Recording.IsValid()) require(Recording.Wait()); }
			~FParallelPassSet() { Wait(); }
		};
		// Bound live writers and prepared resources while allowing adjacent submissions to overlap.
		std::array<FParallelPassSet, 8> Sets;
		uint32 Count = 0, NextSet = 0;
		auto RetirePassSets = [&] {
			if (!Count) return;
			DURIN_PROFILE_CPU_ZONE_NAMED("RDG.WaitForParallelPassSets");
			for (uint32 I = 0; I < Count; ++I) Sets[I].Wait();
			for (uint32 Index = Sets[0].First; Index < Sets[Count - 1].End; ++Index) ReleasePass(Index);
			Count = NextSet = 0;
		};
		struct FCloseRaster final
		{
			FRHICommandListImmediate& Commands;
			bool bOpen = false;
			~FCloseRaster() { if (bOpen) Commands.EndRenderPass(); }
		};
		// A whole-view timing query must keep its commands on the opening list.
		const bool bRecordInline = !CommandList.CanDispatchToRHIThread();
		auto DispatchPassSets = [&](uint32 First) {
			if (bRecordInline || First >= Compiled->RuntimePasses.size() || !Compiled->RuntimePasses[First].ParallelPassSetEnd
				|| !IsTaskSchedulerRunning()) return;
			DURIN_PROFILE_CPU_ZONE_NAMED("RDG.DispatchParallelPassSets");
			require(!Count);
			uint32 End = First;
			while (Count < Sets.size() && End < Compiled->RuntimePasses.size())
			{
				const uint32 Limit = Compiled->RuntimePasses[End].ParallelPassSetEnd;
				if (!Limit) break;
				auto& Set = Sets[Count++];
				Set.First = End;
				Set.End = End = Limit;
			}
			if (End == First + 1)
			{
				Count = 0;
				return;
			}
			// Freeze shared views and uniform buffers before launching any writer.
			for (uint32 Index = First; Index < End; ++Index) AcquirePass(Index);
			for (uint32 I = 0; I < Count; ++I)
			{
				auto& Set = Sets[I];
				auto [Owner, Writer] = FRHICommandList::CreateRecording();
				Set.Owner = std::move(Owner);
				Set.Recording = Tasks::Launch("RDG.RecordPassSet",
					[this, RecordOwnedPassCommands, Index = Set.First, Limit = Set.End, Writer = std::move(Writer)]() mutable noexcept {
						try
						{
							auto& List = Writer.Get();
							for (; Index < Limit; ++Index) RecordOwnedPassCommands(Index, List);
							List.FinishRecording();
						}
						catch (const std::exception& Error)
						{
							requiref(false, "RDG parallel pass recording failed in {}: {}", Compiled->Passes[std::min(Index, Limit - 1)].Name, Error.what());
							std::terminate();
						}
					});
			}
		};
		auto FinishPass = [&](uint32 Index) {
			ReleasePass(Index);
			DispatchPassSets(Index + 1);
		};
		DispatchPassSets(0);
		PrepareHandoffs(Context, nullptr);
		FRHIGPUSyncPointRef InitialSignal;
		if (!Context.InitialReleases.empty())
		{
			InitialSignal = CommandList.BeginGPUSubmission({.Queue = Context.Queues->Graphics});
			for (const auto& Transfer : Context.InitialReleases) CommandList.ReleaseQueueOwnership(Transfer);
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
			const auto& Batches = Compiled->ExecutionPlan.Batches;
			// Publish owned lists before recording the next workload. A trailing
			// epilogue alone offers no overlap unless it must first retire pass sets.
			const bool bFinal = Next == Batches.size();
			const bool bEarly = bQueuedLists && !bFinal &&
				(Batches[Next].Type != ERDGSubmissionBatchType::Epilogue || Count != 0);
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
		for (const auto& Batch : Compiled->ExecutionPlan.Batches)
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("RDG.RecordBatch");
			if (Batch.Type != ERDGSubmissionBatchType::Ordinary || NextSet == Count) RetirePassSets();
			PrepareHandoffs(Context, &Batch);
			if (Context.bExplicitSubmissions)
			{
				FRHIGPUSubmissionDesc Desc{.Queue = Context.PhysicalQueue(Batch.Queue)};
				if (Context.bAsync && Batch.bWaitForInitialTransfer) Desc.Waits.push_back(InitialSignal);
				for (const auto Input : Batch.Predecessors)
					Desc.Waits.push_back(State->Execution.SubmissionSyncPoints[Input.Index]);
				State->Execution.SubmissionSyncPoints[Batch.Id.Index] = CommandList.BeginGPUSubmission(Desc);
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
			for (const auto& Transfer : Context.Acquires[Batch.Id.Index]) CommandList.AcquireQueueOwnership(Transfer);
			for (const auto& Transition : Context.TransitionEnds[Batch.Id.Index]) CommandList.EndTransition(Transition);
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
					const auto& Body = Compiled->RuntimePasses[UploadIndex].Declaration;
					const auto& Pass = Compiled->Passes[UploadIndex];
					DURIN_PROFILE_CPU_ZONE_NAMED("RDG.RecordPass");
					DURIN_PROFILE_CPU_ZONE_TEXT(std::string_view(Pass.Name).substr(0, 128));
					// Keep barriers between uploads, including overlapping writes.
					AcquirePass(UploadIndex);
					RecordAliases(Uploads, UploadIndex);
					RecordBarriers(Uploads, UploadIndex);
					const FRDGPassResources Resources(*this, UploadIndex);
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
				DispatchPassSets(End);
				break;
			}
			case ERDGSubmissionBatchType::Ordinary:
				for (uint32 Index = Batch.FirstPass; Index < Batch.FirstPass + Batch.NumPasses; ++Index)
				{
					if (NextSet == Count)
					{
						RetirePassSets();
						DispatchPassSets(Index);
						if (!Count) AcquirePass(Index);
					}
					DURIN_PROFILE_CPU_ZONE_NAMED("RDG.RecordPass");
					const auto& Pass = Compiled->Passes[Index];
					DURIN_PROFILE_CPU_ZONE_TEXT(std::string_view(Pass.Name).substr(0, 128));
					const auto& Declaration = Compiled->RuntimePasses[Index].Declaration;
					RecordAliases(CommandList, Index);
					if (!Pass.bRaster || !Declaration.RecordsOwnedList()) RecordBarriers(CommandList, Index);
					if (Count)
					{
						auto& Set = Sets[NextSet++];
						require(Set.First == Index && Set.End <= Batch.FirstPass + Batch.NumPasses);
						CommandList.QueueCommandList(std::move(Set.Owner));
						Index = Set.End - 1;
						bQueuedLists = true;
						continue;
					}
					if (Declaration.RecordsOwnedList())
					{
						if (bRecordInline)
						{
							RecordOwnedPassCommands(Index, CommandList);
							FinishPass(Index);
							continue;
						}
						FRHICommandList List;
						RecordOwnedPassCommands(Index, List);
						List.FinishRecording();
						CommandList.QueueCommandList(std::move(List));
						bQueuedLists = true;
						FinishPass(Index);
						continue;
					}
					if (Declaration.IsSentinel())
					{
						// The export has no callback, but its barriers and releases are real.
						FinishPass(Index);
						continue;
					}
					DURIN_RENDER_TRACE(RDGPasses, RenderTracing::BeginPass(Graph, Index, CommandList, Pass.Name));
					const auto& Body = Declaration;
					const FRDGPassResources Resources(*this, Index);
					FRDGRecordingScope Scope(CommandList, Resources, Body.GetParameters(), Pass.Name, Pass.Type);
					if (Body.Mode == FRDGPass::EMode::ParallelRaster)
					{
						require(Pass.bRasterBegin && Pass.bRasterEnd && !Raster.bOpen);
						CommandList.SwitchPipeline(ERHIPipeline::Graphics);
						Scope.DispatchTasks = &State->Execution.DispatchTasks;
						Body.Execute(CommandList,
							std::make_shared<FRHIParallelRenderPassInfo>(ResolveRasterPassInfo(Index), FName(Pass.Name)));
						bQueuedLists = true;
						DURIN_RENDER_TRACE(RDGPasses, RenderTracing::EndPass(Graph, Index));
						FinishPass(Index);
						continue;
					}
					require(Body.Mode == FRDGPass::EMode::Immediate);
					if (Pass.bRasterBegin)
					{
						BeginRasterPass(CommandList, Index);
						Raster.bOpen = true;
					}
					Body.Execute(CommandList);
					DURIN_RENDER_TRACE(RDGPasses, RenderTracing::EndPass(Graph, Index));
					if (Pass.bRasterEnd)
					{
						CommandList.EndRenderPass();
						Raster.bOpen = false;
					}
					FinishPass(Index);
				}
				break;
			}
			for (const auto& Transition : Context.TransitionBegins[Batch.Id.Index]) CommandList.BeginTransition(Transition);
			for (const auto& Transfer : Context.Releases[Batch.Id.Index]) CommandList.ReleaseQueueOwnership(Transfer);
			CloseSubmission.Close();
			DispatchCompletedBatch(Batch);
		}
		RetirePassSets();
		WaitForDispatchPasses();
		// The recorded command takes references before the allocator can drop them.
		std::vector<FRHITrackedAccessInfo> FinalAccess;
		for (uint32 Id = 0; Id < Compiled->Resources.size(); ++Id)
		{
			const auto Access = Compiled->Resources[Id].EpilogueAccess;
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
		for (uint32 Id : Compiled->ExecutionPlan.EpilogueReleases) ReleaseResource(Context, Id);
	}

	auto FRDGBuilder::PublishExtractions(FExecutionContext& Context) -> void
	{
		if (Context.Retirement)
		{
			require(!State->Execution.SubmissionSyncPoints.empty());
			Context.Retirement->Completion = State->Execution.SubmissionSyncPoints.back();
		}
		if (!Compiled->ExportPass.AccessCount) return;
		struct FPendingPublication
		{
			const FGraphExtraction& Extraction;
			FTextureRHIRef Texture;
			FBufferRHIRef Buffer;
		};
		std::vector<FPendingPublication> Pending;
		Pending.reserve(Compiled->ExportPass.AccessCount);
		for (uint32 Index = 0; Index < Compiled->Resources.size(); ++Index)
		{
			const auto& Resource = Compiled->Resources[Index];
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
		require(Source.Buffer && Source.Buffer->Owner == Graph.State->Owner);
		const auto& Pass = Graph.Compiled->RuntimePasses[PassIndex].Declaration;
		bool bDeclared = false;
		const auto& Parameters = Pass.GetParameters();
		Parameters.EnumerateBuffers([&](const FRDGParameter& Parameter) {
			FLoweredParameter Use;
			if (!Parameters.LowerParameter(Parameter, Use)) return;
			bDeclared |= Use.ResourceIndex == Source.Buffer->Index && Use.Access == ERHIAccess::TransferRead
				&& Use.Use == ERDGUse::Read && Source.Offset >= Use.BufferOffset && Source.Size <= Use.BufferSize
				&& Source.Offset - Use.BufferOffset <= Use.BufferSize - Source.Size;
		});
		requiref(bDeclared, "RDG pass '{}' readback exceeds its declared transfer read.", Pass.Name);
	}

	template<ERDGResourceKind Kind>
	auto FRDGPassResources::GetDeclaredResource(const TRDGResource<Kind>* Resource) const -> typename TRDGResource<Kind>::FNative*
	{
		requiref(Resource && Resource->Owner == Graph.State->Owner, "RDG resource belongs to a different graph.");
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
		require(Texture->Owner == Graph.State->Owner);
		const auto& Parameters = Pass.GetParameters();
		bool bDeclared = false;
		Parameters.EnumerateRenderTargets([&](const FRDGParameter& Parameter) {
			FLoweredParameter Use;
			if (Parameters.LowerParameter(Parameter, Use))
				bDeclared |= Use.bGraphAttachment && Use.ResourceIndex == Texture->Index && Use.TextureRange == Range
					&& Use.Access == Access && Use.LoadAction == Load && Use.bStore == (Store == ERHIRenderTargetStoreAction::Store);
		});
		requiref(bDeclared, "Render graph pass '{}' accessed an undeclared attachment range or action.", Pass.Name);
		const auto& Backing = Graph.State->Execution.Backings[Texture->Index];
		require(Backing.Texture);
		return {Backing.Texture.GetReference(), Range, Load, Store, Access};
	}

	auto FRDGPassResources::GetTextureViewCache(FRDGTextureRef Handle) const -> FRHITextureViewCache&
	{
		GetTexture(Handle);
		return *Graph.State->Execution.Backings[Handle->Index].TextureViews;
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
