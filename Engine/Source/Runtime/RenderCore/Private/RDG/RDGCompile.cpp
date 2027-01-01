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

	void FSubresourceTrackingState::MergeAccess(FMergeState& State, ERDGResourceKind Kind,
		ERHIAccess Access, ERDGQueueAssignment Queue)
	{
		// Only these read masks can be widened across passes without changing layout.
		constexpr auto ShaderReads = ERHIAccess::GraphicsShaderRead | ERHIAccess::ComputeShaderRead;
		constexpr auto BufferReads = ShaderReads | ERHIAccess::GraphicsUniformRead | ERHIAccess::ComputeUniformRead
			| ERHIAccess::VertexBufferRead | ERHIAccess::IndexBufferRead | ERHIAccess::IndirectArgumentRead;
		const auto Mask = Kind == ERDGResourceKind::Texture ? ShaderReads : BufferReads;
		if (!EnumHasAllFlags(Mask, Access))
		{
			ActiveMerge = nullptr;
			return;
		}

		if (!ActiveMerge || ActiveMerge->Queue != Queue)
		{
			State.Queue = Queue;
			ActiveMerge = &State;
		}
		ActiveMerge->Access |= Access;
		State.Local = ActiveMerge;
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
		const auto CompatibleTextureReads = [](ERHIAccess Access) {
			ERHITextureLayout Layout;
			return !IsWritableAccess(Access) && GetTextureLayoutForAccess(Access, Layout);
		};
		const auto CheckTexturePair = [&Pass, &CompatibleTextureReads](const FLoweredParameter& Use, const FLoweredParameter& Earlier,
			const FGraphResource& Resource, uint32 UseIndex, uint32 Order) {
			if (TextureRangesOverlap(Use, Earlier))
			{
				if (CompatibleTextureReads(Use.Access | Earlier.Access)) return;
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
			const bool bCompatibleReads = State.bCompatibleReads && CompatibleTextureReads(State.ReadAccess | Use.Access);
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
		void CoalesceRanges(std::vector<FUseDependency>& Pending)
		{
			// Two ordered runs describe one use: identical consecutive layers, then
			// identical whole-mip ranges. Tracked imports share one published access.
			const auto Coalesce = [&](bool bLayers) {
				const auto Mergeable = [bLayers](const FUseDependency& A,
					const FUseDependency& B) {
					if (A.ResourceId != B.ResourceId
						|| A.Before != B.Before
						|| A.After != B.After
						|| A.bDiscard != B.bDiscard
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

			Coalesce(true);
			Coalesce(false);
		}

		auto CollectUseDependencies(std::span<const FPassPtr> Passes,
			std::span<FGraphResource> Resources,
			std::span<const FRDGCompiledPass> ScheduledPasses, std::span<const FRDGResourceLifetime> Lifetimes)
			-> std::vector<FUseDependency>
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("RDG.CollectUseDependencies");
			std::vector<FUseDependency> Dependencies;
			// Dependencies are coalesced per submitted use before publication: one use
			// of a mip/layer range must not create one barrier per subresource, and its
			// handoff retains the last users of that exact range for raster merging.
			std::vector<FUseDependency> Pending;

			const auto FlushPending = [&] {
				if (Pending.empty()) return;
				CoalesceRanges(Pending);
				Dependencies.insert(Dependencies.end(), Pending.begin(), Pending.end());
				Pending.clear();
			};

			for (uint32 Id = 0; Id < Resources.size(); ++Id)
			{
				auto& Resource = Resources[Id];
				if (!Resource.IsLive(Lifetimes[Id])) continue;
				for (auto& State : Resource.TrackingStates)
					State.History = FUseHistory{.Access = Resource.InitialAccess};
			}

			for (uint32 PassIndex = 0; PassIndex < ScheduledPasses.size(); ++PassIndex)
			{
				const uint32 DeclarationIndex = ScheduledPasses[PassIndex].DeclarationIndex;
				const auto& Pass = *Passes[DeclarationIndex];
				const auto Queue = ScheduledPasses[PassIndex].Queue;
				VisitPass(Pass, [&](const FSubresourceState& Use, size_t SubresourceIndex,
					bool bFirstSubresource, const FMergeState* MergeState) {
						auto& Resource = Resources[Use.ResourceIndex];
						auto& History = Resource.GetTrackingState(SubresourceIndex).History;
						check(MergeState);
						const auto* Local = MergeState->Local;
						if (bFirstSubresource) FlushPending();
						const auto Access = Local ? Local->Access : Use.Access;
						check(EnumHasAllFlags(Access, Use.Access));
						if (History.NeedsDependency(Access, Queue))
						{
							const auto Range = Resource.GetTextureRange(SubresourceIndex);
							Pending.push_back(FUseDependency{Use.ResourceIndex, PassIndex, History.Access, Access,
								Range, Use.bDiscard,
								History.LastPass, Use.Kind == ERDGResourceKind::Texture});
						}
						History.Access = Access;
						History.Owner = Queue;
						History.LastPass = PassIndex;
						return true;
					});
			}
			for (uint32 Id = 0; Id < Resources.size(); ++Id)
			{
				auto& Resource = Resources[Id];
				if (!Resource.IsLive(Lifetimes[Id])) continue;
				// Pool-only lifetimes end in discard. Return queue ownership but never
				// publish an access that could overwrite the next use of the backing.
				const auto FinalAccess = Resource.FinalAccess;
				const auto EmitFinal = [&](size_t I) {
					const auto& History = Resource.GetTrackingState(I).History;
					if (!History.NeedsDependency(FinalAccess, ERDGQueueAssignment::Graphics)) return;
					const auto Range = Resource.GetTextureRange(I);
					Pending.push_back(FUseDependency{Id, UINT32_MAX, History.Access,
						FinalAccess, Range, false,
						History.LastPass, Resource.Kind == ERDGResourceKind::Texture});
				};
				if (Resource.GraphTexture && Resource.TrackingStates.size() > 1)
				{
					const auto& Texture = *Resource.GraphTexture;
					EnumerateBarrierSubresources(Texture, FTextureLayout(Texture).Whole(),
						[&](uint32 Index, uint32) { EmitFinal(Index); return true; });
				}
				else EmitFinal(0);
			}
			FlushPending();
			return Dependencies;
		}

		auto BuildSubmissionBatches(std::span<const FPassPtr> Passes, std::span<const FRDGCompiledPass> ScheduledPasses,
			std::span<const FUseDependency> Dependencies,
			std::span<FPassBoundary> Boundaries, FRDGExecutionPlan& Execution) -> std::vector<FRDGSubmissionId>
		{
			auto& Batches = Execution.Batches;
			const auto ScheduledCount = static_cast<uint32>(ScheduledPasses.size());
			const auto QueueForPass = [&](uint32 Index) {
				if (Index == ScheduledCount) return ERDGQueueAssignment::Graphics;
				return ScheduledPasses[Index].Queue;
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
			for (const auto& Edge : Dependencies)
			{
				const uint32 Consumer = Edge.PassIndex == UINT32_MAX ? ScheduledCount : Edge.PassIndex;
				if (Edge.Producer != UINT32_MAX)
					PreserveQueueBoundary(Edge.Producer, Consumer);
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
			if (ScheduledCount != 0 || !Dependencies.empty())
			{
				PassToSubmission[ScheduledCount] = {static_cast<uint32>(Batches.size())};
				Batches.push_back({.Id = PassToSubmission[ScheduledCount],
					.FirstPass = ScheduledCount, .Type = ERDGSubmissionBatchType::Epilogue});
			}
			return PassToSubmission;
		}

		auto BuildRasterIntervals(std::span<const FPassPtr> Passes, std::span<FRDGCompiledPass> ScheduledPasses,
			std::span<const FRDGSubmissionId> PassToSubmission, std::span<const FUseDependency> Dependencies)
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
			const auto CanMerge = [&](uint32 Index, std::span<const FUseDependency> Incoming) {
				const auto& Current = ScheduledPasses[Index];
				const auto& Previous = ScheduledPasses[Index - 1];
				if (!Previous.bRaster || !Current.bRaster || PassToSubmission[Index - 1] != PassToSubmission[Index]) return false;
				const auto& Before = *Passes[Previous.DeclarationIndex];
				const auto& After = *Passes[Current.DeclarationIndex];
				// An owned recording must contain both native raster boundaries.
				if (Before.RecordsOwnedList() || After.RecordsOwnedList() || Before.TimingQuery || After.TimingQuery) return false;
				if (!Before.bRenderPassOnlyWrites || !After.bRenderPassOnlyWrites) return false;
				if (!CanMergeAttachmentsBefore(Before, After)) return false;
				for (const auto& Edge : Incoming)
				{
					const bool bUsedInGroup = Edge.Producer != UINT32_MAX && Edge.Producer >= GroupBegin;
					if (!Edge.bTexture)
					{
						if (IsWritableAccess(Edge.After) || bUsedInGroup) return false;
						continue;
					}
					if (Edge.After == ERHIAccess::GraphicsShaderRead && !Edge.bDiscard)
					{
						// Moving this transition ahead of any earlier user of the same subresources
						// would change the layout observed by that user.
						if (bUsedInGroup)
							return false;
					}
					else if (!std::ranges::any_of(GetRasterAttachments(Before), [&](const FAttachmentAccess& Slot) {
						const auto Matches = [&](const FLoweredParameter& Use) {
							return Use.IsValid() && Use.ResourceIndex == Edge.ResourceId && Use.TextureRange == Edge.TextureRange
								&& Edge.Before == Use.Access && Edge.After == Use.Access
								&& !Edge.bDiscard;
						};
						return Matches(Slot.Primary) || Matches(Slot.Secondary);
					})) return false;
				}
				return true;
			};
			for (uint32 Index = 0; Index < ScheduledPasses.size(); ++Index)
			{
				size_t Count = 0;
				while (Count < Dependencies.size() && Dependencies[Count].PassIndex == Index) ++Count;
				if (Index && !CanMerge(Index, Dependencies.first(Count))) FinishGroup(Index);
				Dependencies = Dependencies.subspan(Count);
			}
			FinishGroup(static_cast<uint32>(ScheduledPasses.size()));
			return Intervals;
		}

		// With two FIFO queues, the latest remote begin visible at a prologue
		// covers all earlier work on that queue. Never elide resource barriers.
		auto ScheduleForksAndJoins(FRDGExecutionPlan& Plan, std::span<const FPassBoundary> Boundaries,
			std::span<const FRDGSubmissionId> PassToSubmission) -> void
		{
			std::array<uint32, 2> Waited{};
			for (const auto& Batch : Plan.Batches)
			{
				const auto Local = size_t(Batch.Queue);
				auto& Prefix = Waited[Local];
				for (uint32 Index : Batch.Schedule.PrologueEnds)
				{
					const auto Begin = Plan.Transitions[Index].Begin;
					if (Begin.Index != UINT32_MAX && Plan.QueueOf(Begin) != Batch.Queue)
						Prefix = std::max(Prefix, Begin.Index + 1);
				}

				const uint32 Required = Boundaries[Batch.FirstPass].RequiredPrefix;
				if (Required)
				{
					const auto Producer = PassToSubmission[Required - 1];
					if (Producer.Index + 1 > Prefix)
					{
						AddTransitionBatch(Plan, Producer, Batch.Id);
						Prefix = Producer.Index + 1;
					}
				}
			}
		}

	}

	void FRDGBuilder::FSchedule::Build(FCompiledState& Graph)
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("RDG.Schedule");
		const auto Resources = Graph.Resources;
		const auto& Passes = Graph.Passes;
		const auto& ResourceLifetimes = Graph.ResourceLifetimes;
		Dependencies = CollectUseDependencies(Graph.Declarations, Resources, Passes, ResourceLifetimes);
		Boundaries.resize(Passes.size() + 1);
		PassToSubmission = BuildSubmissionBatches(Graph.Declarations, Passes, Dependencies, Boundaries, Graph.ExecutionPlan);
		Intervals = BuildRasterIntervals(Graph.Declarations, Graph.Passes, PassToSubmission, Dependencies);

		// Project uses, not transitions, onto the graphics FIFO. A split release
		// follows its producer and its acquire precedes the consumer. Neither
		// escapes the enclosing raster interval or the async fork/join pair.
		Windows.resize(Resources.size());
		for (uint32 Id = 0; Id < Resources.size(); ++Id)
		{
			const auto& Lifetime = ResourceLifetimes[Id];
			if (Resources[Id].bExternal || Lifetime.FirstPass == UINT32_MAX) continue;
			Windows[Id].Begin = Intervals[Lifetime.FirstPass].First + 1;
			if (Resources[Id].FinalAccess == ERHIAccess::None && !Resources[Id].bExtracted)
				Windows[Id].End = Intervals[Lifetime.LastPass].Last + 1;
		}
		for (uint32 Index = 0; Index < Passes.size(); ++Index)
		{
			if (Passes[Index].Queue != ERDGQueueAssignment::AsyncCompute) continue;
			const auto Fork = Boundaries[Index].GraphicsFork;
			const auto Join = Boundaries[Index].GraphicsJoin;
			const auto Begin = Fork ? Intervals[Fork - 1].First + 1 : 0;
			const auto End = Join == UINT32_MAX ? UINT32_MAX : Intervals[Join - 1].Last + 1;
			Graph.GetPass(Index).EnumerateResources([&](uint32 Id, ERDGResourceKind, uint32) {
				auto& Window = Windows[Id];
				Window.bAsync = true;
				Window.Begin = std::min(Window.Begin, Begin);
				Window.End = std::max(Window.End, End);
			});
		}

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
		Requests.resize(Count);
		for (uint32 Id = 0; Id < Resources.size(); ++Id)
		{
			if (Resources[Id].bExternal || ResourceLifetimes[Id].FirstPass == UINT32_MAX) continue;
			const auto& Window = Windows[Id];
			auto& Allocation = Requests[Offsets[Window.Begin]++];
			Allocation = Resources[Id].AllocationRequest(Id);
			Allocation.Begin = Window.Begin;
			Allocation.End = Window.End;
			Allocation.bAsync = Window.bAsync;
			Allocation.bDiscardAtEnd = Resources[Id].FinalAccess == ERHIAccess::None && !Resources[Id].bExtracted;
		}
	}

	void FRDGBuilder::FSchedule::ResolvePooledState(FCompiledState& Graph, const FRDGPlacementPlan& Placements,
		std::vector<FRHITrackedAccessInfo>& Publications) const
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("RDG.ResolvePooledState");
		std::vector<FUseDependency> Ranges;
		// Requests follow acquisition order, even when graph IDs do not.
		for (const auto& Request : Requests)
		{
			const uint32 Id = Request.ResourceId;
			const auto& Placement = Placements[Id];
			if (Placement.Backing.Kind != ERDGBackingKind::Pooled) continue;
			const auto& Resource = Graph.Resources[Id];

			// Every async tail has a graphics acquire at its scheduled join.
			// Carry the resulting access without importing a producer or defined
			// contents into this owner. LastPass stays local to the declaration.
			if (Resource.GraphTexture && Resource.TrackingStates.size() > 1)
			{
				for (size_t I = 0; I < Resource.TrackingStates.size(); ++I)
				{
					auto& History = Resource.GetTrackingState(I).History;
					if (History.LastPass != UINT32_MAX) continue;
					if (Placement.PreviousOwner != UINT32_MAX)
						History.Access = Graph.Resources[Placement.PreviousOwner].GetTrackingState(I).History.Access;
					else if (Placement.Backing.bReborrowed)
						History.Access = ERHIAccess::Tracked;
				}
			}

			// Only the terminal object survives into the graphics epilogue.
			// Explicit exports and final access already have logical dependencies.
			if (!Placement.bTerminal || Resource.FinalAccess != ERHIAccess::None) continue;
			const auto Last = Graph.ResourceLifetimes[Id].LastPass;
			const auto It = std::ranges::find_if(Resource.TrackingStates,
				[Last](const auto& State) { return State.History.LastPass == Last; });
			require(It != Resource.TrackingStates.end());
			// An actual last use is legal for this descriptor, including copy-only
			// buffers and attachments that have no shader-readable usage.
			const auto Access = It->History.Access;
			FRHIViewableResource* Native = Resource.Texture
				? static_cast<FRHIViewableResource*>(Resource.Texture.GetReference()) : Resource.Buffer.GetReference();
			Publications.emplace_back(Native, Access, ERHIPipeline::Graphics);
			if (!Resource.GraphTexture || Resource.TrackingStates.size() == 1) continue;

			// Local epilogue barriers run after all split ends. No transition
			// starts in a previous owner's window or spans an intervening owner.
			EnumerateBarrierSubresources(*Resource.GraphTexture, FTextureLayout(*Resource.GraphTexture).Whole(),
				[&](uint32 Index, uint32) {
					const auto Before = Resource.GetTrackingState(Index).History.Access;
					if (Before != Access)
						Ranges.push_back({Id, UINT32_MAX, Before, Access, Resource.GetTextureRange(Index), false, UINT32_MAX, true});
					return true;
				});
			CoalesceRanges(Ranges);
			for (const auto& Range : Ranges)
				Graph.FinalBarriers.AddTransition(FRDGTextureTransition{Id, Range.TextureRange, Range.Before, Access, false});
			Ranges.clear();
		}
	}

	void FRDGBuilder::FSchedule::EmitBarriers(FCompiledState& Graph, const FRDGPlacementPlan& Placements) const
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("RDG.EmitBarriers");
		auto& Plan = Graph.ExecutionPlan;
		std::map<std::pair<FRDGSubmissionId, FRDGSubmissionId>, uint32> Indices;
		const auto Emit = [&](const FUseDependency& Edge)
		{
			const bool bFinal = Edge.PassIndex == UINT32_MAX;
			const auto Consumer = bFinal ? static_cast<uint32>(Graph.Passes.size()) : Intervals[Edge.PassIndex].First;
			// The native render pass already orders consecutive attachment writes.
			if (!bFinal && Consumer != Edge.PassIndex && Edge.bTexture && Edge.After != ERHIAccess::GraphicsShaderRead)
				return;

			const auto& Resource = Graph.Resources[Edge.ResourceId];
			const bool bReturn = Edge.After == ERHIAccess::None;
			uint32 Release = Edge.Producer == UINT32_MAX ? 0 : Edge.Producer + 1;
			uint32 Acquire = bFinal ? UINT32_MAX : Consumer + 1;
			if (!Release && !Resource.bExternal && !bFinal && Graph.Passes[Consumer].Queue == ERDGQueueAssignment::AsyncCompute)
				Release = Boundaries[Consumer].GraphicsFork;
			if (bReturn) Acquire = Boundaries[Edge.Producer].GraphicsJoin;

			const auto Begin = Release ? PassToSubmission[Release - 1] : FRDGSubmissionId{UINT32_MAX};
			const auto End = Acquire == UINT32_MAX ? PassToSubmission.back() : PassToSubmission[Acquire - 1];
			const bool bSplit = Plan.QueueOf(Begin) != Plan.QueueOf(End)
				|| (Graph.Queues.bSplitBarriers && Release && Begin != End);
			const auto& Window = Windows[Edge.ResourceId];
			requiref(Resource.bExternal || (Window.Begin <= (bSplit ? Release : Acquire) && Acquire <= Window.End),
				"RDG barrier outside scheduled lifetime of {}", Resource.Name);

			auto* Batch = bFinal ? &Graph.FinalBarriers : &Graph.Passes[Consumer].Barriers;
			if (bSplit)
			{
				const auto [It, Added] = Indices.try_emplace(std::pair{Begin, End});
				if (Added) It->second = AddTransitionBatch(Plan, Begin, End);
				Batch = &Plan.Transitions[It->second].Barriers;
			}
			const auto After = bReturn ? Edge.Before : Edge.After;
			if (Edge.bTexture)
				Batch->AddTransition(FRDGTextureTransition{Edge.ResourceId, Edge.TextureRange, Edge.Before, After,
					Edge.bDiscard && Edge.Before != ERHIAccess::Tracked});
			else
				Batch->AddTransition(FRDGBufferTransition{Edge.ResourceId, Edge.Before, After});
		};

		std::vector<FUseDependency> Ranges;
		for (auto Edge : Dependencies)
		{
			const auto& Resource = Graph.Resources[Edge.ResourceId];
			if (!Resource.bExternal && Edge.Producer == UINT32_MAX)
			{
				const auto& Placement = Placements[Edge.ResourceId];
				switch (Placement.StateSource())
				{
				case ERDGStateSource::PreviousOwner:
				{
					const auto& Prior = Graph.Resources[Placement.PreviousOwner];
					if (!Edge.bTexture)
					{
						Edge.Before = Prior.GetTrackingState(0).History.Access;
						break;
					}
					// One logical first use can span several physical layouts.
					EnumerateBarrierSubresources(*Resource.GraphTexture, Edge.TextureRange, [&](uint32 Index, uint32) {
						auto& Range = Ranges.emplace_back(Edge);
						Range.TextureRange = Resource.GetTextureRange(Index);
						Range.Before = Prior.GetTrackingState(Index).History.Access;
						return true;
					});
					CoalesceRanges(Ranges);
					for (const auto& Range : Ranges) Emit(Range);
					Ranges.clear();
					continue;
				}
				case ERDGStateSource::CurrentGeneration:
				case ERDGStateSource::Reborrowed:
					Edge.Before = ERHIAccess::Tracked;
					break;
				case ERDGStateSource::Fresh:
				case ERDGStateSource::TransientAcquire:
					break;
				}
			}
			Emit(Edge);
		}

		if (Graph.Queues.IsAsync()) ScheduleForksAndJoins(Plan, Boundaries, PassToSubmission);
	}

	static auto ResolveQueuePolicy(const FRHIQueueCapabilities* Queues, bool bEnableAsync) -> FQueuePolicy
	{
		FQueuePolicy Policy;
		if (!Queues) return Policy;
		Policy.bSplitBarriers = Queues->bSplitBarriers;
		if (Queues->Queues.empty()) return Policy;
		Policy.Graphics = Queues->Graphics;
		if (!bEnableAsync || !Queues->HasIndependentComputeQueue() || !Queues->bExecutionTransitions
			|| !Queues->bResourceHandoffs)
			return Policy;
		Policy.Compute = Queues->Compute;
		return Policy;
	}

	auto FRDGBuilder::Compile(const FRDGResourceAllocator* Allocator, FCompiledState& Graph, FSchedule& Schedule) -> FRDGCompileResult
	{
		WaitForSetupTasks();
		DURIN_PROFILE_CPU_ZONE_NAMED("RDG.Compile");
		DURIN_PROFILE_CPU_ZONE_TEXT(std::format("passes={} resources={}", State->Passes.size(), State->Resources.size()));
		std::optional<FScopedMicrosecondTimer> CompileTimer;
		if (Diagnostics || State->bMeasureTime) CompileTimer.emplace(State->CompileMicroseconds);
		if (State->PendingConstructions != 0)
			return std::unexpected("storage incomplete");
		const std::span<const FPassPtr> Passes = State->Passes;
		const uint32 PassCount = static_cast<uint32>(Passes.size());
		const uint32 ResourceCount = static_cast<uint32>(State->Resources.size());
		InitResourceStates(State->Resources, State->Root);
		auto Retained = CullPasses(Passes, State->Resources);

		{
			DURIN_PROFILE_CPU_ZONE_NAMED("RDG.AnalyzePasses");
			Graph.Resources = State->Resources;
			Graph.Passes.reserve(PassCount);
			Graph.Declarations = Passes;
			Graph.ResourceLifetimes.resize(ResourceCount);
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
				const uint32 CompiledPassIndex = static_cast<uint32>(Graph.Passes.size());
				FRDGCompiledPass CompiledPass{.Name = Pass.Event.GetName(),
					.DeclarationIndex = ScheduledIndex};
				CompiledPass.bRaster = Pass.bManagedRaster;
				Pass.EnumerateResources([&](uint32 ResourceIndex, ERDGResourceKind Kind, uint32) {
					if (Kind == ERDGResourceKind::Buffer)
					{
						// A restricted import cannot take even an exclusive handoff.
						const auto& Buffer = State->Resources[ResourceIndex].Buffer;
						if (bAsync && Buffer && !Buffer->SupportsQueueHandoffs())
							bRestrictedBuffer = true;
					}
					bNeedsAsyncAllocator |= bAsync && !State->Resources[ResourceIndex].bExternal;
					auto& Lifetime = Graph.ResourceLifetimes[ResourceIndex];
					if (Lifetime.FirstPass == UINT32_MAX)
					{
						Lifetime.FirstPass = CompiledPassIndex;
						bNeedsAllocator |= !State->Resources[ResourceIndex].bExternal;
					}
					Lifetime.LastPass = CompiledPassIndex;
				});
				Graph.Passes.push_back(std::move(CompiledPass));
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
			Graph.Queues = ResolveQueuePolicy(GDynamicRHI ? &GDynamicRHI->RHIGetQueueCapabilities() : nullptr,
				bHasAsyncPass && !bRestrictedBuffer && (!bNeedsAsyncAllocator || Allocator->SupportsAsyncCompute()));

			// Queue capability and backing restrictions are now known for every retained pass.
			for (auto& CompiledPass : Graph.Passes)
			{
				const auto& Pass = *Passes[CompiledPass.DeclarationIndex];
				CompiledPass.Queue = Graph.Queues.Resolve(Pass.RequestedQueue);
				VisitPass(Pass, [&](const FSubresourceState& Use, size_t SubresourceIndex, bool, FMergeState* MergeState) {
					auto& Resource = State->Resources[Use.ResourceIndex];
					check(MergeState);
					Resource.GetTrackingState(SubresourceIndex).MergeAccess(*MergeState, Use.Kind, Use.Access, CompiledPass.Queue);
					return true;
				}, [&](const FSubresourceState&, uint32, size_t SelectionCount) -> FMergeState* {
					return SelectionCount > 1 ? State->Root.AllocArray<FMergeState>(SelectionCount) : nullptr;
				});
			}
			Schedule.Build(Graph);

			Graph.Retained = std::move(Retained);
			if (Diagnostics) CollectDiagnostics(Graph);
		}
		return {};
	}

}
