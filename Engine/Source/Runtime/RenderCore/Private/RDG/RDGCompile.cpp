#include "RDGBuilderInternal.h"
#include "RDGTransitionSchedule.h"
#include "DynamicRHI.h"
#include "RHICompletion.h"
#include "Containers/InlineAllocator.h"
#include "Misc/Time.h"
#include "Profiling/Profiling.h"

namespace Durin::RDGPrivate
{
	namespace
	{
		// Keep subresource analysis exact; barriers are coalesced where they are
		// generated, so no compiled batch is rewritten after publication.
		auto IsAccessAllowed(ERDGAccessDomain Type, ERHIAccess Access) -> bool;
		auto DescribeUseError(std::string_view Reason, const FRDGPass& Pass, const FLoweredParameter& Use,
			const FGraphResource* Resource = nullptr, uint32 UseIndex = UINT32_MAX,
			uint32 OtherUseIndex = UINT32_MAX, std::string_view OtherPath = {}) -> std::string;

		auto IsAccessAllowed(ERDGAccessDomain Type, ERHIAccess Access) -> bool
		{
			ERHIAccess Allowed = ERHIAccess::None;
			switch (Type)
			{
			case ERDGAccessDomain::Graphics:
				Allowed = ERHIAccess::VertexBufferRead | ERHIAccess::IndexBufferRead
					| ERHIAccess::IndirectArgumentRead
					| ERHIAccess::GraphicsUniformRead | ERHIAccess::GraphicsShaderRead
					| ERHIAccess::ColorAttachmentReadWrite
					| ERHIAccess::DepthStencilReadWrite | ERHIAccess::DepthStencilRead
					| ERHIAccess::GraphicsShaderReadWrite;
				break;
			case ERDGAccessDomain::Compute:
				Allowed = ERHIAccess::ComputeUniformRead | ERHIAccess::ComputeShaderRead
					| ERHIAccess::ComputeShaderReadWrite
					| ERHIAccess::IndirectArgumentRead;
				break;
			case ERDGAccessDomain::Copy:
				Allowed = ERHIAccess::TransferRead | ERHIAccess::TransferWrite;
				break;
			}
			return !EnumHasAnyFlags(Access, static_cast<ERHIAccess>(
				static_cast<uint32>(~static_cast<uint32>(Allowed))));
		}

		// Earlier belongs to the same resource state, so both fields have the same kind.
		auto TextureRangesOverlap(const FLoweredParameter& A, const FLoweredParameter& B) -> bool
		{
			const auto& X = A.TextureRange;
			const auto& Y = B.TextureRange;
			return EnumHasAnyFlags(X.Aspects, Y.Aspects)
				&& X.FirstMip < Y.FirstMip + Y.NumMips
				&& Y.FirstMip < X.FirstMip + X.NumMips
				&& X.FirstArrayLayer < Y.FirstArrayLayer + Y.NumArrayLayers
				&& Y.FirstArrayLayer < X.FirstArrayLayer + X.NumArrayLayers;
		}

		auto DescribeUseError(std::string_view Reason, const FRDGPass& Pass, const FLoweredParameter& Use,
			const FGraphResource* Resource, uint32 UseIndex,
			uint32 OtherUseIndex, std::string_view OtherPath) -> std::string
		{
			return std::format("{}: pass={} resource={} field={} use={} other-field={} other-use={}",
				Reason, Pass.Event.GetName(), Resource ? Resource->Name : "", GetFieldPath(Pass, Use.Address), UseIndex, OtherPath, OtherUseIndex);
		}

		auto CullPasses(std::span<const FPassPtr> Passes, std::span<FGraphResource> Resources) -> std::vector<bool>
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("RDG.CullPasses");
			std::vector<bool> Retained(Passes.size());
			for (size_t Index = Passes.size(); Index-- > 0;)
			{
				const auto& Pass = *Passes[Index];
				if (!Pass.bRoot && !Retained[Index])
				{
					const bool bUnused = VisitPass(Pass, [&](const FSubresourceState& Use, size_t Subresource, bool, auto*) {
						return !IsWritableAccess(Use.Access)
							|| !Resources[Use.ResourceIndex].GetTrackingState(Subresource).bNeeded;
					});
					if (bUnused) continue;
				}

				Retained[Index] = true;
				for (uint32 Before : Pass.ExplicitDependencies) Retained[Before] = true;
				VisitPass(Pass, [&](const FSubresourceState& Use, size_t Subresource, bool, auto*) {
					// A buffer write can update only part of the allocation, even with discard.
					// Only texture discards replace the entire tracked subresource.
					auto& State = Resources[Use.ResourceIndex].GetTrackingState(Subresource);
					State.bNeeded = !Use.bDiscard || Use.Kind == ERDGResourceKind::Buffer;
					return true;
				});
			}
			return Retained;
		}

		auto ValidateContents(const FRDGPass& Pass, std::span<FGraphResource> Resources) -> FRDGCompileResult
		{
			FRDGCompileResult Result;
			VisitPass(Pass, [&](const FSubresourceState& Use, size_t Subresource, bool, auto*) {
				auto& Resource = Resources[Use.ResourceIndex];
				auto& State = Resource.GetTrackingState(Subresource);
				if (!Use.bDiscard && !State.bProduced)
				{
					Result = std::unexpected(DescribeUseError("resource producer missing", Pass,
						FLoweredParameter{.Address = Use.Address}, &Resource));
					return false;
				}
				if (IsWritableAccess(Use.Access)) State.bProduced = Use.bStore;
				return true;
			});
			return Result;
		}
	}

	auto NeedsRangeBarrier(const FBarrierState& History, ERHIAccess Access) -> bool
	{
		// Equal writable access still requires a memory dependency.
		return History.Access != Access || IsWritableAccess(History.Access);
	}

	auto CanMergeAttachmentsBefore(const FRDGPass& Before, const FRDGPass& Next) -> bool
	{
		const auto Continues = [](const FLoweredParameter& Prior, const FLoweredParameter& Later) {
			return Prior.ColorSlot == Later.ColorSlot && Prior.ResourceIndex == Later.ResourceIndex
				&& Prior.TextureRange == Later.TextureRange && Prior.Access == Later.Access
				&& Prior.StoresContents() && Later.StoresContents() && Later.LoadAction == ERHIRenderTargetLoadAction::Load;
		};
		return std::ranges::equal(GetRasterAttachments(Before), GetRasterAttachments(Next),
			[&](const FAttachmentAccess& Prior, const FAttachmentAccess& Later) {
				if (!Continues(Prior.Primary, Later.Primary)) return false;
				if (!Prior.Secondary.IsValid() && !Later.Secondary.IsValid()) return true;
				// Resolve materializes at encoder end. Never move it past the pass that declares it.
				return Prior.Secondary.IsValid() && Later.Secondary.IsValid()
					&& Prior.Secondary.TextureRange.Aspects == ERHITextureAspect::Stencil
					&& Continues(Prior.Secondary, Later.Secondary);
			});
	}

	namespace
	{
		void MergeAccess(FMergeState*& Active, FMergeState& State, const FSubresourceState& Use,
			ERDGQueueAssignment Queue)
		{
			constexpr auto ShaderReads = ERHIAccess::GraphicsShaderRead | ERHIAccess::ComputeShaderRead;
			constexpr auto BufferReads = ShaderReads | ERHIAccess::GraphicsUniformRead | ERHIAccess::ComputeUniformRead
				| ERHIAccess::VertexBufferRead | ERHIAccess::IndexBufferRead | ERHIAccess::IndirectArgumentRead;
			const auto Mask = Use.Kind == ERDGResourceKind::Texture ? ShaderReads : BufferReads;
			if (IsWritableAccess(Use.Access)
				|| !EnumHasAllFlags(Mask, Use.Access))
			{
				Active = nullptr;
				return;
			}

			// A read on another queue must acquire the range even when access is unchanged.
			if (!Active || Active->Queue != Queue)
			{
				State.Queue = Queue;
				Active = &State;
			}
			Active->Access |= Use.Access;
			State.Local = Active;
		}
	}

	void InitResourceStates(std::span<FGraphResource> Resources, FRDGAllocator& Arena)
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("RDG.InitResourceStates");
		for (auto& Resource : Resources)
		{
			if (Resource.LastDeclaredPass == UINT32_MAX && !Resource.bExtracted) continue;
			const uint32 Count = Resource.GraphTexture ? FTextureLayout(*Resource.GraphTexture).Count() : 1u;
			Resource.TrackingStates = {Arena.AllocArray<FSubresourceTrackingState>(Count), Count};
			const bool bProduced = Resource.HasInitialContents();
			for (auto& State : Resource.TrackingStates)
			{
				State.bNeeded = Resource.bExtracted;
				State.bProduced = bProduced;
			}
		}
	}
}

namespace Durin
{
	using namespace RDGPrivate;

	void FRDGPass::FSubresourceState::Merge(const FLoweredParameter& Declaration)
	{
		Merge(FSubresourceState{Declaration.Address, Declaration.ResourceIndex, Declaration.Access,
			Declaration.Kind, Declaration.bDiscard, Declaration.StoresContents()});
	}

	void FRDGPass::FSubresourceState::Merge(const FSubresourceState& Other)
	{
		if (Access == ERHIAccess::None)
		{
			*this = Other;
			return;
		}
		Access |= Other.Access;
	}

	void FRDGPass::FTextureState::AddAccess(const FLoweredParameter& Use)
	{
		if (ReferenceCount == 1) Range = Use.TextureRange;
		if (!PassSlotBySubresource && Range == Use.TextureRange)
			return State.Merge(Use);

		// Keep first-use order for barrier compaction while indexing by physical subresource.
		auto MergeRange = [&](const FRHITextureSubresourceRange& Selection, const FSubresourceState& Access) {
			bool bFirstInRange = true;
			EnumerateBarrierSubresources(*Texture, Selection, [&](uint32 SubresourceIndex, uint32) {
				check(SubresourceIndex < FTextureLayout(*Texture).Count());
				auto& PassSlot = PassSlotBySubresource[SubresourceIndex];
				if (PassSlot == UINT32_MAX)
				{
					PassSlot = static_cast<uint32>(PassSubresources.size());
					PassSubresources.push_back({Access, SubresourceIndex, bFirstInRange});
					bFirstInRange = false;
				}
				else
				{
					check(PassSlot < PassSubresources.size() && PassSubresources[PassSlot].SubresourceIndex == SubresourceIndex);
					PassSubresources[PassSlot].State.Merge(Access);
				}
				return true;
			});
		};
		if (!PassSlotBySubresource)
		{
			const auto Count = FTextureLayout(*Texture).Count();
			PassSlotBySubresource = PassSubresources.get_allocator().allocate_object<uint32>(Count);
			std::uninitialized_fill_n(PassSlotBySubresource, Count, UINT32_MAX);
			const auto RangeSize = [](const FRHITextureSubresourceRange& R) {
				return uint32(R.NumMips) * R.NumArrayLayers * std::popcount(static_cast<uint32>(R.Aspects));
			};
			PassSubresources.reserve(std::min(Count, RangeSize(Range) + RangeSize(Use.TextureRange)));
			MergeRange(Range, State);
		}
		FSubresourceState Access;
		Access.Merge(Use);
		MergeRange(Use.TextureRange, Access);
	}

	auto FRDGPass::AddAccess(uint32 PassIndex, const FLoweredParameter& Use,
		FGraphResource& Resource) -> uint32
	{
		const auto AddState = [&](auto& States, auto* Handle, auto... Args) {
			if (Resource.LastDeclaredPass != PassIndex)
			{
				Resource.LastDeclaredPass = PassIndex;
				Resource.PassStateIndex = static_cast<uint32>(States.size());
				States.emplace_back(Handle, Args...);
			}
			const uint32 Index = Resource.PassStateIndex;
			check(Index < States.size());
			auto& State = States[Index];
			++State.ReferenceCount;
			return Index;
		};
		if (Use.Kind == ERDGResourceKind::Texture)
		{
			const uint32 Index = AddState(TextureStates, Resource.GraphTexture.get(), TextureStates.get_allocator());
			TextureStates[Index].AddAccess(Use);
			return Index;
		}
		check(Use.Kind == ERDGResourceKind::Buffer);
		const uint32 Index = AddState(BufferStates, Resource.GraphBuffer.get());
		auto& State = BufferStates[Index].State;
#if DO_CHECK
		if (State.Access != ERHIAccess::None)
		{
			const bool Reads = !IsWritableAccess(State.Access) && !IsWritableAccess(Use.Access);
			checkf(Reads, "RDG buffer uses overlap: pass={} resource={} field={} other-field={}",
				Event.GetName(), Resource.Name, GetFieldPath(*this, Use.Address), GetFieldPath(*this, State.Address));
		}
#endif
		State.Merge(Use);
		return Index;
	}

	auto FRDGBuilder::FState::SetupPassResources(uint32 PassIndex, FRDGPass& Pass) -> void
	{
#if DO_CHECK
		const auto CheckTexturePair = [&Pass](const FLoweredParameter& Use, const FLoweredParameter& Earlier,
			const FGraphResource& Resource, uint32 UseIndex, uint32 Order) {
			if (TextureRangesOverlap(Use, Earlier))
			{
				// Parameter fields retain their exact capabilities. Tracking combines
				// compatible reads by resource, as UE does when collecting pass access.
				if (!IsWritableAccess(Use.Access) && !IsWritableAccess(Earlier.Access))
				{
					ERHITextureLayout Layout;
					if (GetTextureLayoutForAccess(Use.Access | Earlier.Access, Layout)) return;
				}
				checkf(false, "{}", DescribeUseError("uses overlap", Pass, Use, &Resource, UseIndex, Order, GetFieldPath(Pass, Earlier.Address)));
			}
		};
		struct FValidationState
		{
			struct FDeclaration { FLoweredParameter Use; uint32 Order; };
			TInlineArray<FDeclaration, 2> Declarations;
			ERHIAccess ReadAccess = ERHIAccess::None;
			bool bCompatibleReads = true;
		};
		TInlineArray<FValidationState, 8> TextureChecks;
#endif
		const auto& Parameters = Pass.GetParameters();
		const auto& Layout = Parameters.GetLayout();
		Pass.TextureStates.reserve(Layout.Textures.size() + (Parameters.GetRenderTargets() ? MaxSimultaneousRenderTargets + 1 : 0));
		Pass.BufferStates.reserve(Layout.Buffers.size());
		Pass.UniformBuffers.reserve(Layout.UniformBufferOffsets.size());
		const auto* Contents = static_cast<const std::byte*>(Parameters.GetContents());
		for (uint32 Offset : Layout.UniformBufferOffsets)
		{
			auto* Uniform = reinterpret_cast<const FRDGUniformBufferRef*>(Contents + Offset)->GetUniformBuffer();
			if (!Uniform) continue;
			requiref(Uniform->Owner == Owner, "Foreign RDG uniform buffer");
			if (std::ranges::contains(Pass.UniformBuffers, Uniform)) continue;
			Pass.UniformBuffers.push_back(Uniform);
		}

		uint32 AccessCount = 0;
		const auto Register = [&](const FLoweredParameter& Use, bool bAttachment = false) {
			requiref(AccessCount < UINT32_MAX, "RDG pass access index overflow");
			const uint32 UseIndex = AccessCount++;
			requiref(Use.ResourceOwner == Owner && Use.ResourceIndex < Resources.size() && Resources[Use.ResourceIndex].Kind == Use.Kind,
				"{}", DescribeUseError("resource handle invalid", Pass, Use, nullptr, UseIndex));
			auto& Resource = Resources[Use.ResourceIndex];
			const bool bWritable = IsWritableAccess(Use.Access);
			if (!bAttachment && bWritable) Pass.bRenderPassOnlyWrites = false;
			if (Resource.bExternal && bWritable) Pass.bRoot = true;
			const auto Require = [&](bool bValid, const char* Reason) {
				requiref(bValid, "{}", DescribeUseError(Reason, Pass, Use, &Resource, UseIndex));
			};
			Require(Use.Access != ERHIAccess::None
					&& !EnumHasAnyFlags(Use.Access, ERHIAccess::Discard | ERHIAccess::Tracked), "required access invalid");
#if DO_CHECK
			const auto Check = [&](bool bValid, const char* Reason) {
				checkf(bValid, "{}", DescribeUseError(Reason, Pass, Use, &Resource, UseIndex));
			};
			if (!bAttachment && !Use.TextureView && !Use.BufferView)
			{
				Check(IsPassResourceAccess(Use.Kind, Use.Access), "required access invalid");
				if (Use.Kind == ERDGResourceKind::Texture)
				{
					ERHITextureLayout Layout;
					Check(GetTextureLayoutForAccess(Use.Access, Layout)
						&& (!EnumHasAnyFlags(Use.Access, ERHIAccess::DepthStencilReadWrite | ERHIAccess::DepthStencilRead)
							|| !EnumHasAnyFlags(Use.TextureRange.Aspects, ERHITextureAspect::Color))
						&& (Use.Access != ERHIAccess::ColorAttachmentReadWrite
							|| Use.TextureRange.Aspects == ERHITextureAspect::Color), "required access invalid");
				}
			}
			Check(IsAccessAllowed(Pass.Type, Use.Access), "pass access incompatible");
			Check(!Use.bDiscard || bWritable, "read discard invalid");
#endif
			if (Use.Kind == ERDGResourceKind::Texture)
			{
				const auto& Range = Use.TextureRange;
				const auto& Desc = Resource.GraphTexture->Desc;
				Require(Range.Aspects != ERHITextureAspect::None && EnumHasAllFlags(GetTextureAspects(Desc.Format), Range.Aspects)
					&& Range.NumMips > 0 && Range.FirstMip < Desc.NumMips && Range.NumMips <= Desc.NumMips - Range.FirstMip
					&& Range.NumArrayLayers > 0 && Range.FirstArrayLayer < Desc.ArraySize
					&& Range.NumArrayLayers <= Desc.ArraySize - Range.FirstArrayLayer, "texture range invalid");
			}
			auto RegisterView = [&](const auto* View, auto& Declared) {
				if (!View) return;
				auto& LastPass = Views[View->Index].LastPass;
				if (LastPass != PassIndex)
				{
					LastPass = PassIndex;
					Declared.push_back(View);
				}
			};
			RegisterView(Use.TextureView, Pass.TextureViews);
			RegisterView(Use.BufferView, Pass.BufferViews);
			[[maybe_unused]] const uint32 StateIndex = Pass.AddAccess(PassIndex, Use, Resource);
#if DO_CHECK
			if (Use.Kind == ERDGResourceKind::Buffer) return;
			if (StateIndex == TextureChecks.View().size()) TextureChecks.Push({});
			auto& State = TextureChecks.View()[StateIndex];
			ERHITextureLayout ReadLayout;
			const bool bCompatibleReads = State.bCompatibleReads && !bWritable
				&& GetTextureLayoutForAccess(State.ReadAccess | Use.Access, ReadLayout);
			// Only writes and incompatible read layouts need pairwise range checks.
			if (!bCompatibleReads)
			{
				for (const auto& Other : State.Declarations.View())
				{
					CheckTexturePair(Use, Other.Use, Resource, UseIndex, Other.Order);
				}
			}
			State.Declarations.Push({Use, UseIndex});
			State.bCompatibleReads = bCompatibleReads;
			State.ReadAccess |= Use.Access;
#endif
		};
		EnumerateResources(Pass, ERDGResourceKind::Texture, Register);
		uint32 AttachmentCount = 0;
		for (const auto& [Primary, Secondary] : GetRasterAttachments(Pass))
		{
			requiref(!Pass.bManagedRaster || Primary.ColorSlot == UINT32_MAX || Primary.ColorSlot == AttachmentCount,
				"Raster pass '{}' requires contiguous color slots starting at zero.", Pass.Event.GetName());
			++AttachmentCount;
			Register(Primary, true);
			if (!Secondary.IsValid()) continue;
			Register(Secondary, true);
			if (Secondary.ColorSlot != UINT32_MAX)
			{
				const auto& From = Resources[Primary.ResourceIndex].GraphTexture->Desc;
				const auto& To = Resources[Secondary.ResourceIndex].GraphTexture->Desc;
				const auto Extent = [](const FRHITextureDesc& Desc, uint32 Mip) {
					const auto Shift = std::min(Mip, 31u);
					return FIntPoint(std::max(1, Desc.Extent.x >> Shift), std::max(1, Desc.Extent.y >> Shift));
				};
				FRHIRenderTargetLayout Layout;
				Layout.NumColorRenderTargets = 1;
				auto& Slot = Layout.ColorAttachments[0];
				Slot.RenderTarget.Format = From.Format;
				Slot.RenderTarget.NumSamples = From.NumSamples;
				Slot.bHasResolveTarget = true;
				Slot.ResolveTarget.Format = To.Format;
				Slot.ResolveTarget.NumSamples = To.NumSamples;
				requiref(Layout.IsValid()
					&& EnumHasAnyFlags(From.Flags, ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ResolveTargetable)
					&& EnumHasAnyFlags(To.Flags, ETextureCreateFlags::ResolveTargetable | ETextureCreateFlags::RenderTargetable)
					&& Extent(From, Primary.TextureRange.FirstMip) == Extent(To, Secondary.TextureRange.FirstMip),
					"invalid color resolve target in pass {}", Pass.Event.GetName());
			}
		}
		requiref(!AttachmentCount || Pass.bManagedRaster, "Attachments require managed raster: {}", Pass.Event.GetName());
		requiref(!Pass.bManagedRaster || AttachmentCount, "raster binding unsupported: {}", Pass.Event.GetName());
		EnumerateResources(Pass, ERDGResourceKind::Buffer, Register);
	}

	namespace
	{
		auto CollectPassTransitions(std::span<const FPassPtr> Passes,
			std::span<FGraphResource> Resources,
			std::span<const FRDGCompiledPass> ScheduledPasses, std::span<const FRDGResourceLifetime> Lifetimes)
			-> std::vector<FRDGTransition>
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("RDG.CollectPassTransitions");
			std::vector<FRDGTransition> Transitions;
			// Transitions are coalesced per submitted use before publication: one use
			// of a mip/layer range must not create one barrier per subresource, and its
			// handoff retains the last users of that exact range for raster merging.
			std::vector<FRDGTransition> Pending;

			// Two ordered runs describe one use: identical consecutive layers, then
			// identical whole-mip ranges. Tracked imports share one published access.
			const auto Coalesce = [&](bool bLayers) {
				const auto Mergeable = [bLayers](const FRDGTransition& A,
					const FRDGTransition& B) {
					if (A.ResourceId != B.ResourceId
						|| A.Before != B.Before
						|| A.After != B.After
						|| A.bDiscardTextureContents != B.bDiscardTextureContents
						|| A.Producer != B.Producer
						|| A.TextureRange.Aspects != B.TextureRange.Aspects) return false;
					return bLayers
						? A.TextureRange.FirstMip == B.TextureRange.FirstMip
							&& A.TextureRange.NumMips == B.TextureRange.NumMips
							&& A.TextureRange.FirstArrayLayer + A.TextureRange.NumArrayLayers
								== B.TextureRange.FirstArrayLayer
						: A.TextureRange.FirstArrayLayer == B.TextureRange.FirstArrayLayer
							&& A.TextureRange.NumArrayLayers == B.TextureRange.NumArrayLayers
							&& A.TextureRange.FirstMip + A.TextureRange.NumMips
								== B.TextureRange.FirstMip;
				};
				size_t Count = 0;
				for (size_t Index = 0; Index < Pending.size(); ++Index)
				{
					auto& Entry = Pending[Index];
					if (Count != 0 && Entry.bTexture)
					{
						auto& Previous = Pending[Count - 1];
						if (Previous.bTexture && Mergeable(Previous, Entry))
						{
							if (bLayers)
								Previous.TextureRange.NumArrayLayers
									+= Entry.TextureRange.NumArrayLayers;
							else Previous.TextureRange.NumMips
								+= Entry.TextureRange.NumMips;
							continue;
						}
					}
					if (Count != Index) Pending[Count] = Entry;
					++Count;
				}
				Pending.resize(Count);
			};

			const auto FlushPending = [&] {
				if (Pending.empty()) return;
				Coalesce(true);
				Coalesce(false);
				Transitions.insert(Transitions.end(), Pending.begin(), Pending.end());
				Pending.clear();
			};

			TraverseExecutionStates(Resources, Passes, ScheduledPasses, Lifetimes,
				[&](const FRDGTransition& Event) { Pending.push_back(Event); }, FlushPending);
			FlushPending();
			return Transitions;
		}

		// Graphics positions are one-based so zero precedes every pass.
		struct FAllocationWindow
		{
			uint32 Begin = 0;
			uint32 End = UINT32_MAX;
			bool bAsync = false;
		};

		struct FPassBoundary
		{
			bool bAcquire = false;
			bool bRelease = false;
			uint32 RequiredPrefix = 0; // One past the last required pass on the other queue.
			uint32 GraphicsFork = 0;
			uint32 GraphicsJoin = UINT32_MAX;
		};

		auto BuildSubmissionBatches(std::span<const FPassPtr> Passes, std::span<const FRDGCompiledPass> ScheduledPasses,
			std::span<const FRDGTransition> Transitions,
			std::span<FPassBoundary> Boundaries, FRDGExecutionPlan& Execution) -> std::vector<FRDGSubmissionId>
		{
			auto& Batches = Execution.Batches;
			const auto ScheduledCount = static_cast<uint32>(ScheduledPasses.size());
			const auto QueueForPass = [&](uint32 Index) {
				if (Index == ScheduledCount) return ERDGQueueAssignment::Graphics;
				const auto Declaration = ScheduledPasses[Index].DeclarationIndex;
				return Passes[Declaration]->RequestedQueue;
			};
			// Keep cross-queue fork/join points at submission boundaries: moving a
			// wait earlier or a signal later would serialize independent work.
			const auto PreserveQueueBoundary = [&](uint32 Before, uint32 After) {
				if (QueueForPass(Before) == QueueForPass(After)) return;
				Boundaries[Before].bRelease = true;
				auto& Incoming = Boundaries[After];
				Incoming.bAcquire = true;
				Incoming.RequiredPrefix = std::max(Incoming.RequiredPrefix, Before + 1);
			};
			for (const auto& Transition : Transitions)
			{
				const uint32 Consumer = Transition.bFinal ? ScheduledCount : Transition.PassIndex;
				if (Transition.Producer != UINT32_MAX)
					PreserveQueueBoundary(Transition.Producer, Consumer);
				else if (QueueForPass(Consumer) == ERDGQueueAssignment::AsyncCompute)
					Boundaries[Consumer].bAcquire = true;
			}

			// Each queue is FIFO. Only a new high-water mark needs a fork and a join.
			std::array<uint32, 2> Waited{};
			uint32 AsyncTail = UINT32_MAX;
			uint32 Joined = 0;
			for (uint32 Index = 0; Index < ScheduledCount; ++Index)
			{
				const auto Queue = QueueForPass(Index);
				if (Queue == ERDGQueueAssignment::AsyncCompute) AsyncTail = Index;
				auto& Prefix = Waited[size_t(Queue)];
				uint32 Required = Boundaries[Index].RequiredPrefix;
				for (uint32 Declaration : Passes[ScheduledPasses[Index].DeclarationIndex]->ExplicitDependencies)
				{
					const auto Earlier = ScheduledPasses.first(Index);
					const auto It = std::ranges::lower_bound(Earlier, Declaration, {}, &FRDGCompiledPass::DeclarationIndex);
					check(It != Earlier.end() && It->DeclarationIndex == Declaration);
					const auto Before = static_cast<uint32>(It - Earlier.begin());
					if (QueueForPass(Before) != Queue) Required = std::max(Required, Before + 1);
				}
				if (Required > Prefix)
				{
					PreserveQueueBoundary(Required - 1, Index);
					Prefix = Required;
				}
				// FIFO inherits the latest fork. The first graphics wait covering
				// an async pass is its join, including waits from explicit edges.
				if (Queue == ERDGQueueAssignment::AsyncCompute)
					Boundaries[Index].GraphicsFork = Prefix;
				else
				{
					while (Joined < Prefix) Boundaries[Joined++].GraphicsJoin = Index + 1;
				}
			}
			if (AsyncTail != UINT32_MAX) PreserveQueueBoundary(AsyncTail, ScheduledCount);

			Batches.reserve(ScheduledCount + (ScheduledCount != 0));
			std::vector<FRDGSubmissionId> PassToSubmission(ScheduledCount + 1, FRDGSubmissionId{UINT32_MAX});
			uint64 UploadBatchBytes = 0;
			for (uint32 Index = 0; Index < ScheduledCount; ++Index)
			{
				const uint32 Declaration = ScheduledPasses[Index].DeclarationIndex;
				const auto& Pass = *Passes[Declaration];
				const auto Queue = QueueForPass(Index);
				const uint64 UploadBytes = Pass.BufferTransfer && Pass.BufferTransfer->Payload ? Pass.BufferTransfer->NumBytes : 0;
				const bool bCanJoin = Index != 0 && !Boundaries[Index - 1].bRelease;
				// Consecutive uploads can share an acquire already required at the
				// first upload. Never pull a later wait in front of unrelated copies.
				const bool bJoinUploads = bCanJoin && UploadBytes != 0 && UploadBatchBytes != 0
					&& Batches.back().Queue == Queue
					&& Boundaries[Index].RequiredPrefix <= Boundaries[Batches.back().FirstPass].RequiredPrefix
					&& Batches.back().NumPasses < MaxUploadBatchCount
					&& UploadBatchBytes <= MaxUploadBatchBytes
					&& UploadBytes <= MaxUploadBatchBytes - UploadBatchBytes;
				const bool bJoinPasses = bCanJoin && !Boundaries[Index].bAcquire && UploadBytes == 0 && UploadBatchBytes == 0
					// Preserve prompt dispatch of the first ordinary pass to the RHI thread.
					&& (Batches.size() > 1
						|| (ScheduledPasses[Index - 1].bRaster && ScheduledPasses[Index].bRaster))
					&& Batches.back().Queue == Queue
					&& Batches.back().NumPasses < MaxPassesPerSubmission;
				if (bJoinUploads || bJoinPasses)
				{
					++Batches.back().NumPasses;
					UploadBatchBytes += UploadBytes;
				}
				else
				{
					Batches.push_back({.Id = {static_cast<uint32>(Batches.size())},
						.Queue = Queue, .FirstPass = Index, .NumPasses = 1,
						.Type = UploadBytes ? ERDGSubmissionBatchType::Upload : ERDGSubmissionBatchType::Ordinary});
					UploadBatchBytes = UploadBytes;
				}
				PassToSubmission[Index] = Batches.back().Id;
			}
			if (ScheduledCount != 0 || !Transitions.empty())
			{
				PassToSubmission[ScheduledCount] = {static_cast<uint32>(Batches.size())};
				Batches.push_back({.Id = PassToSubmission[ScheduledCount],
					.FirstPass = ScheduledCount, .Type = ERDGSubmissionBatchType::Epilogue});
			}
			return PassToSubmission;
		}

		auto BuildRasterIntervals(std::span<const FPassPtr> Passes, std::span<FRDGCompiledPass> ScheduledPasses,
			std::span<const FRDGSubmissionId> PassToSubmission, std::span<const FRDGTransition> Transitions)
			-> std::vector<FRasterPassInterval>
		{
			std::vector<FRasterPassInterval> Intervals(ScheduledPasses.size());
			uint32 GroupBegin = 0;
			const auto FinishGroup = [&](uint32 End) {
				for (uint32 Member = GroupBegin; Member < End; ++Member)
				{
					Intervals[Member] = {GroupBegin, End - 1};
					auto& Pass = ScheduledPasses[Member];
					Pass.bRasterBegin = Pass.bRaster && Member == GroupBegin;
					Pass.bRasterEnd = Pass.bRaster && Member + 1 == End;
				}
				GroupBegin = End;
			};
			const auto CanMerge = [&](uint32 Index, std::span<const FRDGTransition> Incoming) {
				const auto& Current = ScheduledPasses[Index];
				const auto& Previous = ScheduledPasses[Index - 1];
				if (!Previous.bRaster || !Current.bRaster || PassToSubmission[Index - 1] != PassToSubmission[Index]) return false;
				const auto& Before = *Passes[Previous.DeclarationIndex];
				const auto& After = *Passes[Current.DeclarationIndex];
				// An owned recording must contain both native raster boundaries.
				if (Before.RecordsOwnedList() || After.RecordsOwnedList() || Before.TimingQuery || After.TimingQuery) return false;
				if (!Before.bRenderPassOnlyWrites || !After.bRenderPassOnlyWrites) return false;
				if (!CanMergeAttachmentsBefore(Before, After)) return false;
				for (const auto& Barrier : Incoming)
				{
					const bool bUsedInGroup = Barrier.Producer != UINT32_MAX && Barrier.Producer >= GroupBegin;
					if (!Barrier.bTexture)
					{
						if (IsWritableAccess(Barrier.After) || bUsedInGroup) return false;
						continue;
					}
					if (Barrier.After == ERHIAccess::GraphicsShaderRead && !Barrier.bDiscardTextureContents)
					{
						// Moving this transition ahead of any earlier user of the same subresources
						// would change the layout observed by that user.
						if (bUsedInGroup)
							return false;
					}
					else if (!std::ranges::any_of(GetRasterAttachments(Before), [&](const FAttachmentAccess& Slot) {
						const auto Matches = [&](const FLoweredParameter& Use) {
							return Use.IsValid() && Use.ResourceIndex == Barrier.ResourceId && Use.TextureRange == Barrier.TextureRange
								&& Barrier.Before == Use.Access && Barrier.After == Use.Access
								&& !Barrier.bDiscardTextureContents;
						};
						return Matches(Slot.Primary) || Matches(Slot.Secondary);
					})) return false;
				}
				return true;
			};
			for (uint32 Index = 0; Index < ScheduledPasses.size(); ++Index)
			{
				size_t Count = 0;
				while (Count < Transitions.size() && Transitions[Count].PassIndex == Index) ++Count;
				if (Index && !CanMerge(Index, Transitions.first(Count))) FinishGroup(Index);
				Transitions = Transitions.subspan(Count);
			}
			FinishGroup(static_cast<uint32>(ScheduledPasses.size()));
			return Intervals;
		}

		auto EmitBarriersAndHandoffs(std::span<const FRDGTransition> Transitions,
			std::span<const FRasterPassInterval> Intervals, std::span<FRDGCompiledPass> Passes,
			std::span<const FRDGSubmissionId> PassToSubmission, FRDGBarrierBatch& FinalBarriers,
			FRDGExecutionPlan& Execution, const FQueuePolicy& Queues,
			std::span<const FPassBoundary> Boundaries, std::span<const FGraphResource> Resources,
			std::span<FAllocationWindow> Windows) -> void
		{
			std::map<std::pair<FRDGSubmissionId, FRDGSubmissionId>, uint32> Indices;
			for (auto Event : Transitions)
			{
				if (!Event.bFinal && !Intervals[Event.PassIndex].PlaceBarrier(Event)) continue;
				const auto ConsumerPass = Event.bFinal ? static_cast<uint32>(Passes.size()) : Event.PassIndex;
				auto* Batch = Event.bFinal ? &FinalBarriers : &Passes[ConsumerPass].Barriers;
				auto Begin = Event.Producer == UINT32_MAX ? FRDGSubmissionId{UINT32_MAX} : PassToSubmission[Event.Producer];
				auto End = PassToSubmission[ConsumerPass];
				const bool bHandoff = Queues.IsAsync() && Execution.QueueOf(Begin) != Execution.QueueOf(End);
				const auto& Resource = Resources[Event.ResourceId];
				const bool bReturn = Event.bFinal && Resource.FinalAccess == ERHIAccess::None;
				if (bReturn && !bHandoff) continue; // Logical compute ran on graphics.
				if (bHandoff)
				{
					auto& Window = Windows[Event.ResourceId];
					Window.bAsync = true;
					// Move each range's ownership transfer with its physical boundary.
					// Other ranges of the same texture may extend either end further.
					if (Event.Producer == UINT32_MAX && !Resource.bExternal)
					{
						const auto Fork = Boundaries[ConsumerPass].GraphicsFork;
						if (Fork)
						{
							Begin = PassToSubmission[Fork - 1];
							Window.Begin = std::min(Window.Begin, Intervals[Fork - 1].First + 1);
						}
						else Window.Begin = 0;
					}
					if (bReturn)
					{
						const auto Join = Boundaries[Event.Producer].GraphicsJoin;
						if (Join != UINT32_MAX)
						{
							End = PassToSubmission[Join - 1];
							Window.End = std::max(Window.End, Intervals[Join - 1].Last + 1);
						}
						else Window.End = UINT32_MAX;
					}
				}
				if (bHandoff || (Queues.bSplitBarriers && Begin.Index != UINT32_MAX && Begin != End))
				{
					const auto [It, Added] = Indices.try_emplace(std::pair{Begin, End});
					if (Added) It->second = AddTransitionBatch(Execution, Begin, End);
					Batch = &Execution.Transitions[It->second].Barriers;
				}
				if (Event.bTexture)
					Batch->AddTransition(FRDGTextureTransition{Event.ResourceId, Event.TextureRange, Event.Before, Event.After, Event.bDiscardTextureContents});
				else
					Batch->AddTransition(FRDGBufferTransition{Event.ResourceId, Event.Before, Event.After});
			}
		}

		// With two FIFO queues, the latest remote begin visible at a prologue
		// covers all earlier work on that queue. Never elide resource barriers.
		auto ScheduleForksAndJoins(FRDGExecutionPlan& Plan, std::span<const FPassBoundary> Boundaries,
			std::span<const FRDGSubmissionId> PassToSubmission, const FQueuePolicy& Queues) -> void
		{
			std::array<uint32, 2> Waited{};
			for (const auto& Batch : Plan.Batches)
			{
				const auto Local = size_t(Batch.Queue);
				auto& Prefix = Waited[Local];
				if (Queues.IsAsync())
				{
					for (uint32 Index : Batch.Schedule.PrologueEnds)
					{
						const auto Begin = Plan.Transitions[Index].Begin;
						if (Begin.Index != UINT32_MAX && Plan.QueueOf(Begin) != Batch.Queue)
							Prefix = std::max(Prefix, Begin.Index + 1);
					}
				}

				const uint32 Required = Boundaries[Batch.FirstPass].RequiredPrefix;
				if (Required)
				{
					const auto Producer = PassToSubmission[Required - 1];
					if (Producer.Index + 1 > Prefix && Queues.bExecutionTransitions)
					{
						AddTransitionBatch(Plan, Producer, Batch.Id);
						Prefix = Producer.Index + 1;
					}
				}
			}
		}

	}

	auto FRDGBuilder::FCompiledState::PrepareExecutionPlan(std::vector<FRDGAllocation>& Allocations) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("RDG.PrepareExecutionPlan");
		auto& Plan = ExecutionPlan;
		const auto Transitions = CollectPassTransitions(Declarations, Resources, Passes, ResourceLifetimes);
		std::vector<FPassBoundary> Boundaries(Passes.size() + 1);
		std::vector<FAllocationWindow> Windows(Resources.size());
		const auto PassToSubmission = BuildSubmissionBatches(Declarations, Passes, Transitions, Boundaries, Plan);
		const auto RasterIntervals = BuildRasterIntervals(Declarations, Passes, PassToSubmission, Transitions);

		// Start at legal raster boundaries. Split transitions can extend the physical interval.
		for (uint32 Id = 0; Id < Resources.size(); ++Id)
		{
			const auto& Lifetime = ResourceLifetimes[Id];
			if (Resources[Id].bExternal || Lifetime.FirstPass == UINT32_MAX) continue;
			Windows[Id].Begin = RasterIntervals[Lifetime.FirstPass].First + 1;
			if (Resources[Id].FinalAccess == ERHIAccess::None)
				Windows[Id].End = RasterIntervals[Lifetime.LastPass].Last + 1;
		}
		EmitBarriersAndHandoffs(Transitions, RasterIntervals, Passes, PassToSubmission, FinalBarriers,
			Plan, Queues, Boundaries, Resources, Windows);
		ScheduleForksAndJoins(Plan, Boundaries, PassToSubmission, Queues);

		// Stable counting sort by physical acquire boundary, including the preamble.
		std::vector<uint32> Offsets(Passes.size() + 1);
		for (uint32 Id = 0; Id < Resources.size(); ++Id)
			if (!Resources[Id].bExternal && ResourceLifetimes[Id].FirstPass != UINT32_MAX)
				++Offsets[Windows[Id].Begin];
		uint32 Count = 0;
		for (auto& Offset : Offsets)
		{
			const uint32 Size = Offset;
			Offset = Count;
			Count += Size;
		}
		Allocations.resize(Count);
		for (uint32 Id = 0; Id < Resources.size(); ++Id)
		{
			if (Resources[Id].bExternal || ResourceLifetimes[Id].FirstPass == UINT32_MAX) continue;
			const auto& Window = Windows[Id];
			auto& Allocation = Allocations[Offsets[Window.Begin]++];
			Allocation.Request = Resources[Id].AllocationRequest(Id);
			Allocation.Begin = Window.Begin;
			Allocation.End = Window.End;
			Allocation.bAsync = Window.bAsync;
			Allocation.bDiscardAtEnd = Resources[Id].FinalAccess == ERHIAccess::None && !Resources[Id].bExtracted;
		}
	}

	static auto ResolveQueuePolicy(const FRHIQueueCapabilities* Queues, bool bEnableAsync) -> FQueuePolicy
	{
		FQueuePolicy Policy;
		if (!Queues) return Policy;
		Policy.bSplitBarriers = Queues->bSplitBarriers;
		Policy.bExecutionTransitions = Queues->bExecutionTransitions;
		if (Queues->Queues.empty()) return Policy;
		Policy.Graphics = Queues->Graphics;
		if (!bEnableAsync || !Queues->HasIndependentComputeQueue() || !Queues->bExecutionTransitions
			|| !Queues->bResourceHandoffs)
			return Policy;
		Policy.Compute = Queues->Compute;
		return Policy;
	}

	auto FRDGBuilder::Compile(const FRDGResourceAllocator* Allocator, std::vector<FRDGAllocation>& Allocations) -> FRDGCompileResult
	{
		WaitForSetupTasks();
		DURIN_PROFILE_CPU_ZONE_NAMED("RDG.Compile");
		DURIN_PROFILE_CPU_ZONE_TEXT(std::format("passes={} resources={}", State->Passes.size(), State->Resources.size()));
		std::optional<FScopedMicrosecondTimer> CompileTimer;
		if (Diagnostics || State->bMeasureTime) CompileTimer.emplace(State->CompileMicroseconds);
		if (State->PendingConstructions != 0)
			return std::unexpected("storage incomplete");
		auto CompiledState = std::make_unique<FRDGBuilder::FCompiledState>();
		const std::span<const FPassPtr> Passes = State->Passes;
		const uint32 PassCount = static_cast<uint32>(Passes.size());
		const uint32 ResourceCount = static_cast<uint32>(State->Resources.size());
		InitResourceStates(State->Resources, State->Root);
		auto Retained = CullPasses(Passes, State->Resources);

		{
			DURIN_PROFILE_CPU_ZONE_NAMED("RDG.BuildExecutionPlan");
			CompiledState->Owner = State->Owner;
			CompiledState->Resources = State->Resources;
			CompiledState->Passes.reserve(PassCount);
			CompiledState->Declarations = Passes;
			CompiledState->ResourceLifetimes.resize(ResourceCount);
			bool bNeedsAllocator = false;
			bool bNeedsAsyncAllocator = false;
			bool bHasAsyncPass = false;
			bool bRestrictedBuffer = false;

			for (uint32 ScheduledIndex = 0; ScheduledIndex < PassCount; ++ScheduledIndex)
			{
				if (!Retained[ScheduledIndex]) continue;
				auto& Pass = *Passes[ScheduledIndex];
				if (auto Result = ValidateContents(Pass, State->Resources); !Result) return Result;
				const bool bAsync = Pass.RequestedQueue == ERDGQueueAssignment::AsyncCompute;
				bHasAsyncPass |= bAsync;
				const uint32 CompiledPassIndex = static_cast<uint32>(CompiledState->Passes.size());
				FRDGCompiledPass CompiledPass{.Name = Pass.Event.GetName(),
					.DeclarationIndex = ScheduledIndex};
				CompiledPass.bRaster = Pass.bManagedRaster;
				uint32 BufferUses = 0, TextureUses = 0;
				Pass.EnumerateResources([&](uint32 ResourceIndex, ERDGResourceKind Kind, uint32 ReferenceCount) {
					if (Kind == ERDGResourceKind::Buffer)
					{
						BufferUses += ReferenceCount;
						// A restricted import cannot take even an exclusive handoff.
						const auto& Buffer = State->Resources[ResourceIndex].Buffer;
						if (bAsync && Buffer && !Buffer->SupportsQueueHandoffs())
							bRestrictedBuffer = true;
					}
					else TextureUses += ReferenceCount;
					bNeedsAsyncAllocator |= bAsync && !State->Resources[ResourceIndex].bExternal;
					auto& Lifetime = CompiledState->ResourceLifetimes[ResourceIndex];
					if (Lifetime.FirstPass == UINT32_MAX)
					{
						Lifetime.FirstPass = CompiledPassIndex;
						bNeedsAllocator |= !State->Resources[ResourceIndex].bExternal;
					}
					Lifetime.LastPass = CompiledPassIndex;
				});
				CompiledPass.Barriers.Reserve(BufferUses, TextureUses);
				CompiledState->Passes.push_back(std::move(CompiledPass));
			}

			for (const auto& Resource : State->Resources)
			{
				if (!Resource.bExtracted) continue;
				if (Resource.TrackingStates.empty() || !std::ranges::all_of(Resource.TrackingStates, &FSubresourceTrackingState::bProduced))
					return std::unexpected(std::format("resource producer missing: extraction of {}", Resource.Name));
			}

			// Resource declarations are frozen. Finalizers can also publish unbound CPU-only
			// fields in graph-owned pass parameters before recording can observe them.
			for (auto& Finalize : State->BufferFinalizers) Finalize();
			State->BufferFinalizers.clear();

			requiref(!bNeedsAllocator || Allocator, "RDG transient resources require an allocator.");
			CompiledState->Queues = ResolveQueuePolicy(GDynamicRHI ? &GDynamicRHI->RHIGetQueueCapabilities() : nullptr,
				bHasAsyncPass && !bRestrictedBuffer && (!bNeedsAsyncAllocator || Allocator->SupportsAsyncCompute()));

			const uint32 ScheduledCount = static_cast<uint32>(CompiledState->Passes.size());
			for (uint32 Index = 0; Index < ScheduledCount; ++Index)
			{
				const auto Declaration = CompiledState->Passes[Index].DeclarationIndex;
				const auto& Pass = *Passes[Declaration];
				VisitPass(Pass, [&](const FSubresourceState& Use, size_t SubresourceIndex, bool, FMergeState* MergeState) {
					auto& Resource = State->Resources[Use.ResourceIndex];
					check(MergeState);
					auto& Active = Resource.GetTrackingState(SubresourceIndex).ActiveMerge;
					MergeAccess(Active, *MergeState, Use, Pass.RequestedQueue);
					return true;
				}, [&](const FSubresourceState&, uint32, size_t SelectionCount) -> FMergeState* {
					return SelectionCount > 1 ? State->Root.AllocArray<FMergeState>(SelectionCount) : nullptr;
				});
			}
			CompiledState->PrepareExecutionPlan(Allocations);

			CompiledState->Retained = std::move(Retained);
			State->Compiled = std::move(CompiledState);
			if (Diagnostics) CollectDiagnostics(State->Compiled->Retained);
		}
		return {};
	}

}
