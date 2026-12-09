#include "RDGBuilderInternal.h"
#include "RDGTextureView.h"
#include "Backend/RHIValidation.h"
#include "Misc/Time.h"
#include "Profiling/Profiling.h"
#include "DynamicRHI.h"
#include "RHIGlobals.h"
#include "Threading/Task.h"

namespace Durin::RDGPrivate
{
	auto GetOrCreateShaderTextureView(FRHITextureViewCache& Cache, FRHITexture* Texture,
		const FRHITextureSubresourceRange& Range, ERHITextureViewUsage Usage) -> FTextureViewRHIRef
	{
		if (Texture && Texture->GetResourceType() == ERHIResourceType::TextureReference)
			Texture = static_cast<FRHITextureReference*>(Texture)->GetReferencedTexture_RenderThread();
		if (!Texture) return {};
		auto Desc = MakeDefaultTextureViewDesc(*Texture, Usage);
		Desc.Range = Range;
		if (Usage == ERHITextureViewUsage::Storage && Texture->GetDimension() == ETextureDimension::TextureCube)
			Desc.Dimension = Range.NumArrayLayers == 1 ? ERHITextureViewDimension::Texture2D : ERHITextureViewDimension::Texture2DArray;
		if (!IsTextureViewDescValid(Texture, Desc)) return {};
		return Cache.GetOrCreate(Texture, Desc);
	}

	namespace
	{
		auto ResolveTransition(const FRDGBufferTransition& Transition, const FRDGResourceBacking& Backing) -> FRHIBufferTransition
		{
			return {Backing.Buffer.GetReference(), Transition.Offset, Transition.Size, Transition.ExpectedBefore,
				Transition.RequiredAfter, Transition.bDiscardContents};
		}

		auto ResolveTransition(const FRDGTextureTransition& Transition, const FRDGResourceBacking& Backing) -> FRHITextureTransition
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
		std::vector<FRHIResource*> References;
		for (const auto& Member : Type.Members)
		{
			if (!Member.bShaderBinding) continue;
			require(Member.Kind == ERDGParameterMemberKind::BufferSRV && Member.ArraySize == 1
				&& Member.ShaderBindingType == ERHIBindingType::StorageBuffer);
			const auto View = *reinterpret_cast<const FRDGBufferSRVRef*>(Parameters + Member.Offset);
			auto* StorageView = View ? Resources.GetDeclaredBufferView(View) : nullptr;
			require(!View || StorageView);
			References.push_back(StorageView);
			UniformLayout.Resources.push_back({Member.ShaderBindingType, INDEX_NONE_U32,
				Type.StaticSlot == ERHIUniformBufferStaticSlot::Count ? "" : Member.ShaderBindingName});
		}
		Native = Commands.CreateUniformBuffer(UniformLayout, ERHIBufferLifetimeUsage::SingleFrame, {}, References);
		require(Native);
	}

	// Physical preparation lives only for this execution. The compiled plan stays logical.
	struct FRDGBuilder::FExecutionContext final
	{
		Durin::FRDGAllocator* Allocator = nullptr;
		std::shared_ptr<FRDGAllocationRetirement> Retirement;
		struct FBarrierMask
		{
			std::vector<bool> Buffers, Textures;
		};
		std::vector<FBarrierMask> Lowered;
		std::vector<FRHIBufferTransition> BufferScratch;
		std::vector<FRHITextureTransition> TextureScratch;
		uint64 AcquireNanoseconds = 0;
		const FRHIQueueCapabilities* Queues = nullptr;
		bool bExplicitSubmissions = false;
		bool bAsync = false;
		using FTransfers = std::vector<std::shared_ptr<FRHIQueueTransfer>>;
		std::vector<FTransfers> Acquires, Releases;
		using FTransitions = std::vector<std::shared_ptr<FRHITransition>>;
		std::vector<FTransitions> TransitionBegins, TransitionEnds;
		FTransfers InitialReleases;

		auto PhysicalQueue(ERDGQueueAssignment Queue) const -> FRHIQueueId
		{
			return bAsync && Queue == ERDGQueueAssignment::AsyncCompute
				? Queues->Compute : Queues->Graphics;
		}
	};

	auto FRDGBuilder::Execute(FRHICommandListImmediate& CommandList,
		Durin::FRDGAllocator* Allocator) noexcept -> void try
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("RDG.Execute");
		RequireBuilding();
		State->Lifecycle = ERDGBuilderState::Compiling;
		const auto CompiledGraph = Compile();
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
		FRHICommandListImmediate& CommandList, Durin::FRDGAllocator* Allocator) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("RDG.Record");
		FScopedMicrosecondTimer ExecuteTimer(State->Execution.Microseconds);
		FExecutionContext Context;
		{
			FScopedMicrosecondTimer PreparationTimer(State->Phases.PreparationMicroseconds);
			PrepareExecution(Context, Allocator);
		}

		FScopedMicrosecondTimer RecordingTimer(State->Phases.RecordingMicroseconds);
		State->Execution.PassDrawCounts.resize(Compiled->Passes.size());
		State->Lifecycle = ERDGBuilderState::Recording;
		RecordPasses(CommandList, Context);
		PublishExtractions(Context);
		RecordingTimer.Stop();
		const auto AcquireTime = Context.AcquireNanoseconds / 1000;
		State->Phases.PreparationMicroseconds += AcquireTime;
		State->Phases.RecordingMicroseconds -= std::min(State->Phases.RecordingMicroseconds, AcquireTime);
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
		const auto Start = FTime::Nanoseconds();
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
		Context.AcquireNanoseconds += FTime::Nanoseconds() - Start;
	}

	auto FRDGBuilder::ReleaseResource(FExecutionContext& Context, uint32 Id) -> void
	{
		auto& Backing = State->Execution.Backings[Id];
		if (auto& Texture = State->Resources[Id].GraphTexture) Texture->Native = nullptr;
		if (auto& Buffer = State->Resources[Id].GraphBuffer) Buffer->Native = nullptr;
		Context.Allocator->Release(Compiled->AllocationRequests[Compiled->AllocationRequestIndices[Id]], Backing);
		Backing.Texture = nullptr;
		Backing.Buffer = nullptr;
		Backing.TextureViews.reset();
		Backing.BufferViews.clear();
	}

	auto FRDGBuilder::PrepareExecution(FExecutionContext& Context, Durin::FRDGAllocator* Allocator) -> void
	{
		Context.Allocator = Allocator;
		requiref(Compiled->AllocationRequests.empty() || Allocator, "RDG transient resources require an allocator.");
		auto& Backings = State->Execution.Backings;
		Backings.resize(Compiled->Resources.size());
		Context.Queues = GDynamicRHI ? &GDynamicRHI->RHIGetQueueCapabilities() : nullptr;
		Context.bExplicitSubmissions = Context.Queues && !Context.Queues->Queues.empty();
		Context.bAsync = State->Options.bEnableAsyncCompute && Context.bExplicitSubmissions
			&& Context.Queues->bIndependentCompute && Context.Queues->Compute != Context.Queues->Graphics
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
		Context.Lowered.resize(Compiled->Passes.size() + 1);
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
		auto Resolve = [&](const FRDGResourceHandoff& Handoff, auto& Desc) {
			AcquireResource(Context, Handoff.ResourceId);
			const auto& Resource = State->Execution.Backings[Handoff.ResourceId];
			const bool bEpilogue = Plan.Batches[Handoff.Consumer.Index].Type == ERDGSubmissionBatchType::Epilogue;
			const auto& Barriers = bEpilogue ? Compiled->FinalBarriers : Compiled->Passes[Handoff.ConsumerPass].Barriers;
			auto& Mask = Context.Lowered[bEpilogue ? Compiled->Passes.size() : Handoff.ConsumerPass];
			auto Add = [&](auto Entries, auto& Destination, auto& Lowered) {
				Destination.push_back(ResolveTransition(Entries[Handoff.TransitionIndex], Resource));
				if (Lowered.empty()) Lowered.resize(Entries.size());
				Lowered[Handoff.TransitionIndex] = true;
			};
			if (Handoff.bTexture) Add(Barriers.GetTextureTransitions(), Desc.Textures, Mask.Textures);
			else Add(Barriers.GetBufferTransitions(), Desc.Buffers, Mask.Buffers);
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
				Resolve(Handoff, Desc);
				auto Transfer = GDynamicRHI->RHICreateQueueTransfer(Desc);
				requiref(Transfer, "RDG queue transfer creation failed.");
				Context.Acquires[Consumer.Id.Index].push_back(Transfer);
				auto& Releases = Producer ? Context.Releases[Producer->Id.Index] : Context.InitialReleases;
				Releases.push_back(std::move(Transfer));
			}
		}
		if (!Producer || !Context.Queues || !Context.Queues->bSplitBarriers) return;
		for (uint32 Index : Producer->SplitBarrierIndices)
		{
			const auto& Split = Plan.SplitBarriers[Index];
			if (Context.PhysicalQueue(Producer->Queue) != Context.PhysicalQueue(Plan.Batches[Split.Consumer.Index].Queue)) continue;
			FRHITransitionDesc Desc;
			for (uint32 Handoff : Split.HandoffIndices) Resolve(Plan.Handoffs[Handoff], Desc);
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
				.Access = Attachment.Access, .bGraphBoundary = true, .ViewCache = Backing.TextureViews.get()});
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
				Binding.BindDepthStencil(Info);
			}
		}
		return Info;
	}

	auto FRDGBuilder::BeginRasterPass(FRHICommandList& Commands, uint32 Index) -> void
	{
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		Commands.BeginRenderPass(ResolveRasterPassInfo(Index), FName(Compiled->Passes[Index].Name));
	}

	auto FRDGBuilder::RecordPasses(FRHICommandListImmediate& CommandList,
		FExecutionContext& Context) -> void
	{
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
					if (Binding.NativeView.Buffer) Commands.SetStaticUniformBufferNativeView(Slot, Binding.NativeView);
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
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("RDG.PrepareBackings");
				for (uint32 Id : Compiled->ExecutionPlan.PassResourceEvents[Index].Acquire) AcquireResource(Context, Id);
			}
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("RDG.PrepareViews");
				for (const auto* View : Compiled->RuntimePasses[Index].Declaration.DeclaredResources.TextureViews)
				{
					if (View->bPrepared) continue;
					const auto& Backing = State->Execution.Backings[View->Texture->Index];
					View->Native = GetOrCreateShaderTextureView(*Backing.TextureViews, Backing.Texture, View->Range, View->Usage).GetReference();
					View->bPrepared = true;
					++State->Execution.AllocationStatistics.TextureViewsPrepared;
				}
				for (const auto* View : Compiled->RuntimePasses[Index].Declaration.DeclaredResources.BufferViews)
				{
					if (View->Native) continue;
					auto* Buffer = View->Buffer->Native;
					auto& Views = State->Execution.Backings[View->Buffer->Index].BufferViews;
					const auto Desc = View->GetNativeDesc();
					FBufferViewRHIRef Native = GDynamicRHI ? GDynamicRHI->RHICreateBufferView(Buffer, Desc)
						: FBufferViewRHIRef(new FRHIBufferView(Buffer, Desc));
					require(Native);
					View->Native = Views.emplace_back(std::move(Native)).GetReference();
				}
			}
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("RDG.PrepareUniformBuffers");
				for (auto* Uniform : Compiled->RuntimePasses[Index].Declaration.DeclaredResources.UniformBuffers)
				{
					{
						DURIN_PROFILE_CPU_ZONE_NAMED("RDG.CheckUniformBufferNative");
						if (Uniform->Native) continue;
						DURIN_PROFILE_CPU_ZONE_TEXT("miss");
					}
					{
						DURIN_PROFILE_CPU_ZONE_NAMED("RDG.CreateUniformBufferRHI");
						Uniform->CreateRHI(CommandList, FRDGPassResources(*this, Index));
					}
					++State->Execution.AllocationStatistics.UniformBuffersCreated;
				}
			}
		};
		auto ReleasePass = [&](uint32 Index) {
			for (uint32 Id : Compiled->ExecutionPlan.PassResourceEvents[Index].Release) ReleaseResource(Context, Id);
		};
		auto RecordBarriers = [&](FRHICommandListBase& Commands, uint32 Index) {
			const bool Epilogue = Index == Compiled->Passes.size();
			const auto& Logical = Epilogue ? Compiled->FinalBarriers : Compiled->Passes[Index].Barriers;
			const auto& Mask = Context.Lowered[Index];
			auto Emit = [&](auto Entries, const auto& Lowered, auto& Scratch, auto Record) {
				Scratch.clear();
				for (size_t I = 0; I < Entries.size(); ++I)
					if (Lowered.empty() || !Lowered[I])
						Scratch.push_back(ResolveTransition(Entries[I], State->Execution.Backings[Entries[I].ResourceId]));
				if (!Scratch.empty()) Record(Scratch);
			};
			Emit(Logical.GetBufferTransitions(), Mask.Buffers, Context.BufferScratch,
				[&](auto& Entries) { Commands.TransitionBuffers(Entries); });
			Emit(Logical.GetTextureTransitions(), Mask.Textures, Context.TextureScratch,
				[&](auto& Entries) { Commands.TransitionTextures(Entries); });
		};
		auto RecordAliases = [&](FRHICommandListBase& Commands, uint32 Index) {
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
		auto RecordOwnedPassCommands = [this](uint32 PassIndex) {
			FRHICommandList PassCommands;
			const auto& Pass = Compiled->Passes[PassIndex];
			const auto& Body = Compiled->RuntimePasses[PassIndex].Declaration;
			const FRDGPassResources Resources(*this, PassIndex);
			const FRDGRecordingScope Scope(PassCommands, Resources, Body.GetParameters(), Pass.Name, Pass.Type);
			if (Pass.bRaster) BeginRasterPass(PassCommands, PassIndex);
			Body.Execute(PassCommands);
			if (Pass.bRaster) PassCommands.EndRenderPass();
			PassCommands.FinishRecording();
			return PassCommands;
		};
		struct FRecordingWave
		{
			std::array<Tasks::TTask<FRHICommandList>, FCompiledState::MaxParallelRecordingPasses> Recordings;
			std::array<uint64, FCompiledState::MaxParallelRecordingPasses> DrawCounts{};
			uint32 First = 0;
			uint32 End = 0;
			void Wait() const
			{
				for (const auto& Task : Recordings) if (Task.IsValid()) require(Task.Wait());
			}
			~FRecordingWave() { Wait(); }
		} Wave;
		auto RetireWave = [&] {
			if (Wave.First == Wave.End) return;
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("RDG.WaitForRecordingWave");
				Wave.Wait();
			}
			for (uint32 Index = Wave.First; Index < Wave.End; ++Index)
			{
				State->Execution.PassDrawCounts[Index] = Wave.DrawCounts[Index - Wave.First];
				ReleasePass(Index);
			}
			Wave.Recordings = {};
			Wave.First = Wave.End;
		};
		struct FCloseRaster final
		{
			FRHICommandListImmediate& Commands;
			bool bOpen = false;
			~FCloseRaster() { if (bOpen) Commands.EndRenderPass(); }
		};
		auto DispatchRecordingWave = [&](uint32 First) {
			if (First == Compiled->RuntimePasses.size()) return;
			const uint32 End = Compiled->RuntimePasses[First].ParallelRecordingEnd;
			if (!End || !IsTaskSchedulerRunning()) return;

			DURIN_PROFILE_CPU_ZONE_NAMED("RDG.DispatchRecordingWave");
			require(Wave.First == Wave.End);
			Wave.First = First;
			Wave.End = End;
			// Prepare every declared resource before workers resolve pass handles.
			for (uint32 Index = First; Index < End; ++Index) AcquirePass(Index);
			for (uint32 Index = First; Index < End; ++Index)
			{
				const uint32 Offset = Index - First;
				const auto Mask = Compiled->RuntimePasses[Index].RecordingPrerequisiteMask;
				std::array<Tasks::FTask, FCompiledState::MaxParallelRecordingPasses> Inputs;
				size_t Count = 0;
				for (uint32 Distance = 1; Distance <= Offset; ++Distance)
					if (Mask & (1u << (Distance - 1))) Inputs[Count++] = Wave.Recordings[Offset - Distance];
				Wave.Recordings[Offset] = Tasks::Launch("RDG.RecordPass",
					[this, RecordOwnedPassCommands, Index, &DrawCount = Wave.DrawCounts[Offset]]() noexcept -> FRHICommandList {
						try
						{
							auto Commands = RecordOwnedPassCommands(Index);
							DrawCount = Commands.GetNumRecordedDrawCommands();
							return Commands;
						}
						catch (const std::exception& Error)
						{
							requiref(false, "RDG parallel pass recording failed in {}: {}", Compiled->Passes[Index].Name, Error.what());
							std::terminate();
						}
					}, std::span(Inputs).first(Count));
			}
		};
		auto FinishPass = [&](uint32 Index) {
			ReleasePass(Index);
			DispatchRecordingWave(Index + 1);
		};
		DispatchRecordingWave(0);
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
		bool bDispatchRequested = false;
		auto DispatchCompletedBatch = [&](bool bFinal, bool bHint = false) {
			if (!bDispatchWhileRecording) return;
			++BatchesSinceDispatch;
			bDispatchRequested |= bHint;
			if ((!bDispatchedFirstBatch || BatchesSinceDispatch >= MaxBatchesPerDispatch || bFinal || bDispatchRequested)
				&& CommandList.CanDispatchToRHIThread())
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("RDG.DispatchRecordedBatches");
				DURIN_PROFILE_CPU_ZONE_TEXT(std::format("batches={} final={}", BatchesSinceDispatch, bFinal));
				CommandList.DispatchToRHIThread();
				BatchesSinceDispatch = 0;
				bDispatchedFirstBatch = true;
				bDispatchRequested = false;
			}
		};
		for (const auto& Batch : Compiled->ExecutionPlan.Batches)
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("RDG.RecordBatch");
			if (Batch.Type != ERDGSubmissionBatchType::Ordinary || Batch.FirstPass >= Wave.End) RetireWave();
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
			FCloseRaster Raster{CommandList};
			for (const auto& Transfer : Context.Acquires[Batch.Id.Index]) CommandList.AcquireQueueOwnership(Transfer);
			for (const auto& Transition : Context.TransitionEnds[Batch.Id.Index]) CommandList.EndTransition(Transition);
			switch (Batch.Type)
			{
			case ERDGSubmissionBatchType::Epilogue:
				RecordBarriers(CommandList, Batch.FirstPass);
				for (uint32 Id : Compiled->ExecutionPlan.EpilogueReleases) ReleaseResource(Context, Id);
				break;
			case ERDGSubmissionBatchType::Upload:
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("RDG.RecordUploadBatch");
				FRHICommandList Uploads;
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
					Body.Execute(Uploads);
				}
				Uploads.FinishRecording();
				CommandList.QueueCommandList(std::move(Uploads));
				for (uint32 UploadIndex = Batch.FirstPass; UploadIndex < End; ++UploadIndex) ReleasePass(UploadIndex);
				DispatchRecordingWave(End);
				break;
			}
			case ERDGSubmissionBatchType::Ordinary:
				for (uint32 Index = Batch.FirstPass; Index < Batch.FirstPass + Batch.NumPasses; ++Index)
				{
					if (Index >= Wave.End)
					{
						RetireWave();
						DispatchRecordingWave(Index);
						if (Index >= Wave.End) AcquirePass(Index);
					}
					DURIN_PROFILE_CPU_ZONE_NAMED("RDG.RecordPass");
					const auto& Pass = Compiled->Passes[Index];
					DURIN_PROFILE_CPU_ZONE_TEXT(std::string_view(Pass.Name).substr(0, 128));
					const auto& Declaration = Compiled->RuntimePasses[Index].Declaration;
					RecordAliases(CommandList, Index);
					RecordBarriers(CommandList, Index);
					if (Declaration.IsSentinel())
					{
						// The export has no callback, but its barriers and releases are real.
						FinishPass(Index);
						continue;
					}
					const auto& Body = Declaration;
					const FRDGPassResources Resources(*this, Index);
					const FRDGRecordingScope Scope(CommandList, Resources, Body.GetParameters(), Pass.Name, Pass.Type);
					if (Body.Mode == FRDGPass::EMode::ParallelRaster)
					{
						require(Pass.bRasterBegin && Pass.bRasterEnd && !Raster.bOpen);
						CommandList.SwitchPipeline(ERHIPipeline::Graphics);
						const auto Before = CommandList.GetNumRecordedDrawCommands();
						Body.Execute(CommandList,
							std::make_shared<FRHIParallelRenderPassInfo>(ResolveRasterPassInfo(Index), FName(Pass.Name)));
						State->Execution.PassDrawCounts[Index] = CommandList.GetNumRecordedDrawCommands() - Before;
						FinishPass(Index);
						continue;
					}
					const bool bImmediate = Body.Mode == FRDGPass::EMode::Immediate;
					if (bImmediate && Pass.bRasterBegin)
					{
						BeginRasterPass(CommandList, Index);
						Raster.bOpen = true;
					}
					{
						DURIN_PROFILE_CPU_ZONE_NAMED("RDG.PassCallback");
						DURIN_PROFILE_CPU_ZONE_TEXT(std::string_view(Pass.Name).substr(0, 128));
						if (Index < Wave.End)
						{
							// Keep a handle for retirement while the executor owns the command list result.
							auto Recording = Wave.Recordings[Index - Wave.First];
							CommandList.QueueAsyncCommandList(std::move(Recording));
						}
						else if (bImmediate)
						{
							const auto Before = CommandList.GetNumRecordedDrawCommands();
							Body.Execute(CommandList);
							State->Execution.PassDrawCounts[Index] = CommandList.GetNumRecordedDrawCommands() - Before;
						}
						else
						{
							auto PassCommands = RecordOwnedPassCommands(Index);
							State->Execution.PassDrawCounts[Index] = PassCommands.GetNumRecordedDrawCommands();
							CommandList.QueueCommandList(std::move(PassCommands));
						}
					}
					if (bImmediate && Pass.bRasterEnd)
					{
						CommandList.EndRenderPass();
						Raster.bOpen = false;
					}
					if (Index >= Wave.End) FinishPass(Index);
				}
				break;
			}
			for (const auto& Transition : Context.TransitionBegins[Batch.Id.Index]) CommandList.BeginTransition(Transition);
			for (const auto& Transfer : Context.Releases[Batch.Id.Index]) CommandList.ReleaseQueueOwnership(Transfer);
			CloseSubmission.Close();
			DispatchCompletedBatch(Batch.Id.Index + 1 == Compiled->ExecutionPlan.Batches.size(), Batch.bDispatchAfter);
		}
		RetireWave();
	}

	auto FRDGBuilder::PublishExtractions(FExecutionContext& Context) -> void
	{
		if (Context.Retirement)
		{
			require(!State->Execution.SubmissionSyncPoints.empty());
			Context.Retirement->Completion = State->Execution.SubmissionSyncPoints.back();
		}
		if (!Compiled->ExportPass.DeclaredResources.AccessCount) return;
		struct FPendingPublication
		{
			const FGraphExtraction& Extraction;
			FTextureRHIRef Texture;
			FBufferRHIRef Buffer;
		};
		std::vector<FPendingPublication> Pending;
		Pending.reserve(Compiled->ExportPass.DeclaredResources.AccessCount);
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

	auto FRDGPassResources::ApplyStaticUniformBuffers(FRHICommandListBase& Target) const -> void
	{
		const auto& Defaults = Graph.Compiled->RuntimePasses[PassIndex].Declaration.DeclaredResources.StaticUniformBuffers;
		for (size_t Slot = 0; Slot < Defaults.size(); ++Slot)
			Target.SetStaticUniformBuffer(static_cast<ERHIUniformBufferStaticSlot>(Slot),
				Defaults[Slot] ? Defaults[Slot]->Native.GetReference() : nullptr);
	}

	auto FRDGPassResources::ValidateReadback(const FRDGBufferAccess& Source) const -> void
	{
		require(Source.Buffer && Source.Buffer->Owner == Graph.GetGraphId());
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
		requiref(Resource && Resource->Owner == Graph.GetGraphId(), "RDG resource belongs to a different graph.");
		const auto& Pass = Graph.Compiled->Passes[PassIndex];
		const auto& Declared = Graph.Compiled->RuntimePasses[PassIndex].Declaration.DeclaredResources;
		const bool bDeclared = [&] {
			if constexpr (Kind == ERDGResourceKind::Texture)
				return std::ranges::any_of(Declared.TextureStates, [&](const auto& State) {
					return State.Texture == Resource && State.bDirectAccess;
				});
			else
				return std::ranges::any_of(Declared.BufferStates, [&](const auto& State) {
					return State.Buffer == Resource && State.bDirectAccess;
				});
		}();
		requiref(bDeclared,
			"Render graph pass '{}' accessed undeclared {} resource '{}'.", Pass.Name,
			Kind == ERDGResourceKind::Texture ? "texture" : "buffer", Graph.Compiled->Resources[Resource->Index].Name);
		requiref(Resource->Native, "RDG resource has no backing during pass '{}'.", Pass.Name);
		return Resource->Native;
	}

	auto FRDGPassResources::GetDeclaredBufferView(const FRDGBufferView* View) const -> FRHIBufferView*
	{
		const auto& Views = Graph.Compiled->RuntimePasses[PassIndex].Declaration.DeclaredResources.BufferViews;
		return std::ranges::contains(Views, View) ? View->Native : nullptr;
	}

	auto FRDGPassResources::DeclaresTextureView(const FRDGTextureView* View) const -> bool
	{
		return std::ranges::contains(Graph.Compiled->RuntimePasses[PassIndex].Declaration.DeclaredResources.TextureViews, View);
	}

	auto FRDGPassResources::GetDeclaredUniformBuffer(uint64 Owner, const void* Data) const -> FRHIUniformBuffer*
	{
		if (Owner != Graph.GetGraphId()) return nullptr;
		for (const auto* Uniform : Graph.Compiled->RuntimePasses[PassIndex].Declaration.DeclaredResources.UniformBuffers)
			if (Uniform->Parameters == Data) return Uniform->Native.GetReference();
		return nullptr;
	}

	auto FRDGPassResources::GetDeclaredAttachment(FRDGTextureRef Texture, const FRHITextureSubresourceRange& Range,
		ERHIAccess Access, ERHIRenderTargetLoadAction Load, ERHIRenderTargetStoreAction Store) const -> FRDGAttachmentView
	{
		const auto& Pass = Graph.Compiled->RuntimePasses[PassIndex].Declaration;
		require(Texture->Owner == Graph.GetGraphId());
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
		return {Backing.Texture.GetReference(), Range, Load, Store,
			false, ERHIAccess::None, Access, true, Backing.TextureViews.get()};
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
