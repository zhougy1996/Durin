#include "Backend/RHIValidation.h"
#include "DynamicRHI.h"
#include "Templates/GuardValue.h"
#include "Backend/RHIShaderBufferBinding.h"
#include "Backend/RHIShaderParameterValidationInternal.h"
#include "Backend/RHITextureUpload.h"

namespace Durin
{
#if ENABLE_RHI_VALIDATION
	class FValidationCommandBatch final : public IRHIPlatformCommandBatch
	{
	public:
		RHIValidation::FOperationList Operations;
		std::unique_ptr<IRHIPlatformCommandBatch> Native;

		static auto Wrap(RHIValidation::FOperationList Operations, std::unique_ptr<IRHIPlatformCommandBatch> Native)
			-> std::unique_ptr<IRHIPlatformCommandBatch>
		{
			if (!Native && Operations.empty()) return {};
			auto Batch = std::make_unique<FValidationCommandBatch>();
			Batch->Operations = std::move(Operations);
			Batch->Native = std::move(Native);
			return Batch;
		}
	};

	struct FValidationRenderPassChild final : IRHIPlatformRenderPassChild
	{
		RHIValidation::FOperationList Operations;
		std::unique_ptr<IRHIPlatformRenderPassChild> Native;
	};

	class FValidationSubmission final : public IRHICommandSubmission
	{
		IRHICommandSubmission& Inner;
		RHIValidation::FQueueReplay& Replay;

	public:
		FValidationSubmission(IRHICommandSubmission& Native, RHIValidation::FQueueReplay& InReplay)
			: Inner(Native), Replay(InReplay) {}

		void Submit(FBatches Batches) override
		{
			// A gap ends this ready prefix. Validate it in chain order before native submission.
			size_t Count = 0;
			for (auto& Batch : Batches)
			{
				auto Owner = std::move(Batch);
				auto& Outer = static_cast<FValidationCommandBatch&>(*Owner);
				Replay.Submit(std::move(Outer.Operations));
				if (Outer.Native) Batches[Count++] = std::move(Outer.Native);
			}
			if (Count)
			{
				Replay.CheckSubmission();
				Inner.Submit(Batches.first(Count));
			}
		}
	};

	// One effective value per descriptor element. Native descriptor caches may
	// survive a pipeline switch, but cannot supply missing logical bindings.
	struct FValidationBindings
	{
		struct FBinding
		{
			FRHIShaderParameterResource Parameter;
			TRefCountPtr<FRHIResource> Owner;

			explicit FBinding(const FRHIShaderParameterResource& P) : Parameter(P), Owner(P.Resource) {}
		};

		std::shared_ptr<const FPipelineLayoutDesc> Layout;
		std::vector<FBinding> Bindings;
		std::vector<EShaderStageFlags> Written;
		bool bComplete = false;

		void Reset(std::shared_ptr<const FPipelineLayoutDesc> NewLayout)
		{
			Bindings.clear();
			Written.clear();
			bComplete = false;
			Layout = std::move(NewLayout);
		}

		auto Resources() const { return Bindings | std::views::transform(&FBinding::Parameter); }

		void Update(std::span<const FRHIShaderParameterResource> Parameters)
		{
			const auto Slot = [](const FRHIShaderParameterResource& P) {
				return std::tuple{P.SetIndex, P.BindingIndex, P.ArrayElement};
			};
			for (const auto& P : Parameters)
			{
				auto It = std::ranges::lower_bound(Bindings, Slot(P), {}, [&](const FBinding& B) { return Slot(B.Parameter); });
				if (It == Bindings.end() || Slot(It->Parameter) != Slot(P))
				{
					bComplete = false;
					Bindings.emplace(It, P);
				}
				else *It = FBinding(P);
			}
		}

		void Push(EShaderStageFlags Stages, uint32 Offset, uint32 Size)
		{
			const uint64 End = uint64(Offset) + Size;
			RHI_VALIDATION_CHECKF(Stages != EShaderStageFlags::None && Size && !(Offset % 4) && !(Size % 4)
				&& End <= UINT32_MAX, "Invalid push constant range offset={} size={}", Offset, Size);
			auto Visible = EShaderStageFlags::None;
			for (const auto& Range : Layout->PushConstantRanges)
				if (Offset >= Range.Offset && End <= uint64(Range.Offset) + Range.Size)
					Visible |= Range.StageFlags;
			RHI_VALIDATION_CHECKF(EnumHasAllFlags(Visible, Stages),
				"Push constants outside pipeline layout offset={} size={}", Offset, Size);
			if (Written.size() < End / 4) Written.resize(End / 4);
			for (auto Word = Offset / 4; Word < End / 4; ++Word) Written[Word] |= Stages;
		}

		void CheckComplete(FName PassName)
		{
			// Slot membership and push coverage only grow until Reset. Replacements
			// already pass ValidateShaderParameterUpdate and cannot remove a slot.
			if (bComplete) return;
			const auto Valid = RHIShaderParameterValidationInternal::ValidateOrderedBindings(*Layout, Resources());
			RHI_VALIDATION_CHECKF(Valid, "Invalid shader binding snapshot: {} pass={}", ToString(Valid.error()), PassName.ToString());
			for (const auto& Range : Layout->PushConstantRanges)
				for (uint64 Byte = Range.Offset; Byte < uint64(Range.Offset) + Range.Size; Byte += 4)
					RHI_VALIDATION_CHECKF(Byte / 4 < Written.size() && EnumHasAllFlags(Written[Byte / 4], Range.StageFlags),
						"Missing push constants at offset={} pass={}", Byte, PassName.ToString());
			bComplete = true;
		}
	};

	class FValidationContext final : public IRHICommandContext
	{
		friend class IRHICommandContext;
		friend class FValidationRHI;
		RHIValidation::FContextScope* Serial;
		RHIValidation::FTracker Independent;
		FRHIQueueId Queue{};
		auto Tracker() -> RHIValidation::FTracker&
		{
			auto& Recorder = Serial ? Serial->Tracker : Independent;
			Recorder.SelectQueue(Queue);
			return Recorder;
		}

		static auto From(IRHICommandContext& Context) -> FValidationContext*
		{
			return static_cast<FValidationContext*>(Context.GetLowestLevelContext().WrappingContext);
		}

		auto Flush() -> RHIValidation::FQueueReplay&
		{
			require(Serial);
			Serial->Replay.Submit(Serial->Tracker.Finalize());
			return Serial->Replay;
		}

		RHIValidation::FDiagnostic Diagnostic;

		void AssertAccess(RHIValidation::FResourceIdentity Identity, ERHIAccess Access,
			RHIValidation::EAccessCheck Mode, uint32 CopyRegion = UINT32_MAX)
		{
			Tracker().AddOp(RHIValidation::FAssert{std::move(Identity), Access, GetPipeline(), Mode, CopyRegion, Diagnostic});
		}

		TRefCountPtr<FRHIGraphicsPipelineState> GraphicsPSO;
		TRefCountPtr<FRHIComputePipelineState> ComputePSO;
		FValidationBindings Graphics, Compute;
		FVertexDeclarationElementList Elements{};
		struct FStream
		{
			FBufferRHIRef Buffer;
			uint32 Offset = 0;
		};
		std::unordered_map<uint32, FStream> Streams;
		FStream IndexStream;
		FName PassName;
		std::optional<FRHIRenderTargetLayout> PassLayout;

		void CheckParameter(const FRHIShaderParameterResource& P, bool IsCompute, RHIValidation::FUAVWrites* Writes = nullptr)
		{
			RHI_VALIDATION_CHECKF(P.Resource, "Null resource set={} binding={} pass={}", P.SetIndex, P.BindingIndex, PassName.ToString());
			const auto Type = P.Resource->GetResourceType();
			if (P.Type == ERHIBindingType::Sampler)
			{
				RHI_VALIDATION_CHECK(Type == ERHIResourceType::Sampler);
				return;
			}
			if (P.Type == ERHIBindingType::Texture || P.Type == ERHIBindingType::StorageImage)
			{
				const bool Sampled = P.Type == ERHIBindingType::Texture;
				RHI_VALIDATION_CHECK((Sampled && Type == ERHIResourceType::Texture) || MatchesShaderView(P.Resource, P.Type));
				const auto* View = IsShaderView(Type) ? static_cast<FRHIView*>(P.Resource) : nullptr;
				auto* Texture = View ? View->GetTexture() : static_cast<FRHITexture*>(P.Resource);
				const auto Usage = Sampled ? ERHITextureViewUsage::Sampled : ERHITextureViewUsage::Storage;
				const auto Desc = View ? View->GetDesc().Texture : MakeDefaultTextureViewDesc(*Texture, Usage);
				if (!Writes) RHI_VALIDATION_CHECK(IsTextureViewDescValid(Texture, Desc));
				else if (!Sampled) Writes->Resources.Push({Texture, Desc.Range});
				else AssertAccess({Texture, Desc.Range}, IsCompute ? ERHIAccess::ComputeShaderRead : ERHIAccess::GraphicsShaderRead,
					RHIValidation::EAccessCheck::Binding);
				return;
			}
			const bool Uniform = P.Type == ERHIBindingType::UniformBuffer || P.Type == ERHIBindingType::UniformBufferDynamic;
			if (Type == ERHIResourceType::UniformBuffer)
			{
				const auto Capacity = static_cast<FRHIUniformBuffer*>(P.Resource)->GetSize();
				RHI_VALIDATION_CHECK(Uniform && P.Offset < Capacity && P.Size <= Capacity - P.Offset);
				return;
			}
			RHI_VALIDATION_CHECK(Uniform ? IsBufferResource(P.Resource) || Type == ERHIResourceType::UniformBufferView
				: MatchesShaderView(P.Resource, P.Type));
			const auto [Buffer, Range] = ResolveShaderBufferBinding(P);
			const uint64 Offset = Range.Offset + (P.Type == ERHIBindingType::UniformBufferDynamic ? uint64(P.Offset) : 0);
			RHI_VALIDATION_CHECKF(Uniform == (Range.Type == ERHIBufferViewType::Uniform)
				&& Range.Size && Offset <= Buffer->GetSize() && Range.Size <= Buffer->GetSize() - Offset,
				"Invalid shader buffer range set={} binding={} offset={} size={} capacity={}",
				P.SetIndex, P.BindingIndex, Offset, Range.Size, Buffer->GetSize());
			if (!Writes)
			{
				RHI_VALIDATION_CHECK(ValidateBufferViewDesc(Buffer, Range));
				if (Uniform)
				{
					const auto* Caps = GDynamicRHI ? GDynamicRHI->RHIGetCapabilities() : nullptr;
					const auto Alignment = std::max(16u, Caps ? Caps->MinUniformBufferOffsetAlignment : 0u);
					RHI_VALIDATION_CHECKF(Range.Offset % Alignment == 0 && Offset % Alignment == 0
						&& (!Caps || !Caps->MaxUniformBufferRange || Range.Size <= Caps->MaxUniformBufferRange),
						"Invalid uniform offset={} size={} alignment={}", Offset, Range.Size, Alignment);
				}
				return;
			}
			if (IsBufferUAVBinding(P.Type)) Writes->Resources.Push({Buffer, Offset, Range.Size});
			else AssertAccess({Buffer, Offset, Range.Size}, ShaderBufferAccess(P.Type, IsCompute),
				RHIValidation::EAccessCheck::Binding);
		}

		void ValidateBindings(FValidationBindings& Bindings, bool IsCompute)
		{
			if (!Bindings.Layout) return;
			Bindings.CheckComplete(PassName);
			RHIValidation::FUAVWrites Writes{IsCompute ? ERHIAccess::ComputeShaderReadWrite : ERHIAccess::GraphicsShaderReadWrite,
				GetPipeline(), Diagnostic};
			for (const auto& P : Bindings.Resources()) CheckParameter(P, IsCompute, &Writes);
			if (!Writes.Resources.View().empty()) Tracker().AddOp(std::move(Writes));
		}

		void ValidateDispatch()
		{
			RHI_VALIDATION_CHECKF(!PassLayout && ComputePSO, "Dispatch requires a compute PSO outside a render pass");
			ValidateBindings(Compute, true);
		}

		template<typename TDraw>
		void ValidateDraw(const TDraw& Args, bool Indirect = false)
		{
			constexpr bool Indexed = std::same_as<TDraw, FRHIDrawIndexedArguments>;
			RHI_VALIDATION_CHECKF(PassLayout && GraphicsPSO, "Draw requires a graphics PSO and render pass={}", PassName.ToString());
			RHI_VALIDATION_CHECKF(GraphicsPSO->IsCompatibleWithPass(*PassLayout),
				"Draw inherited incompatible render targets pass={}", PassName.ToString());
			ValidateBindings(Graphics, false);
			auto ValidateRange = [&](const FStream& Stream, uint32 Stride, uint64 Start, uint64 Length, bool GPUSelected, ERHIAccess Access) {
				auto* Buffer = Stream.Buffer.GetReference();
				RHI_VALIDATION_CHECKF(Buffer && Stride && (!Buffer->GetStride() || Buffer->GetStride() == Stride)
					&& Stream.Offset % Stride == 0 && Stream.Offset <= Buffer->GetSize()
					&& (GPUSelected ? 1 : Start + Length) <= (Buffer->GetSize() - Stream.Offset) / Stride,
					"Invalid draw stream range pass={} first={} count={} stride={}", PassName.ToString(), Start, Length, Stride);
				const uint64 Offset = Stream.Offset + (GPUSelected ? 0 : Start * Stride);
				AssertAccess({Buffer, Offset, GPUSelected ? Buffer->GetSize() - Offset : Length * Stride},
					Access, RHIValidation::EAccessCheck::Binding);
			};
			if constexpr (Indexed)
			{
				RHI_VALIDATION_CHECKF(IndexStream.Buffer, "Indexed draw requires an index buffer pass={}", PassName.ToString());
				ValidateRange(IndexStream, IndexStream.Buffer->GetStride(), Args.FirstIndex, Args.IndexCount, Indirect, ERHIAccess::IndexBufferRead);
			}
			std::array<bool, 256> Checked{};
			for (const auto& Element : Elements)
			{
				if (Element.Type == EVertexElementType::None) break;
				if (std::exchange(Checked[Element.StreamIndex], true)) continue;
				const auto It = Streams.find(Element.StreamIndex);
				RHI_VALIDATION_CHECKF(It != Streams.end(), "Missing vertex stream {} pass={}", Element.StreamIndex, PassName.ToString());
				if (Element.InputRate == FRHIVertexElementIdentity::EInputRate::Instance)
					ValidateRange(It->second, Element.Stride, Args.FirstInstance, Args.InstanceCount, Indirect, ERHIAccess::VertexBufferRead);
				else if constexpr (Indexed)
					ValidateRange(It->second, Element.Stride, 0, 0, true, ERHIAccess::VertexBufferRead);
				else
					ValidateRange(It->second, Element.Stride, Args.FirstVertex, Args.VertexCount, Indirect, ERHIAccess::VertexBufferRead);
			}
		}

		void ValidateAttachments(const FRHIRenderPassInfo& Info)
		{
			const auto& Layout = Info.RenderTargetLayout;
			if (!Layout.NumColorRenderTargets && !Layout.bHasDepthStencil) return;
			RHI_VALIDATION_CHECK(Layout.IsValid());
			std::optional<FIntPoint> Extent;
			std::vector<FRHIResourceRange> Used;
			auto Add = [&](const FRHIAttachmentLayout& Attachment, FRHITexture* Texture, const std::optional<FRHITextureSubresourceRange>& Selection, ERHIAccess Access) {
				RHI_VALIDATION_CHECKF(Texture
					&& Texture->GetFormat() == Attachment.Format && Texture->GetNumSamples() == Attachment.NumSamples,
					"Invalid attachment pass={}", Diagnostic.Pass.ToString());
				const auto Size = GetAttachmentExtent(Texture, Selection);
				RHI_VALIDATION_CHECK(!Extent || *Extent == Size);
				Extent = Size;
				const auto Usage = Access == ERHIAccess::ColorAttachmentReadWrite
					? ERHITextureViewUsage::ColorAttachment : ERHITextureViewUsage::DepthStencilAttachment;
				auto Desc = MakeDefaultTextureViewDesc(*Texture, Usage);
				if (Selection) Desc.Range = *Selection;
				RHI_VALIDATION_CHECK(IsTextureViewDescValid(Texture, Desc));
				const FRHIResourceRange Range(Texture, Desc.Range);
				for (const auto& Prior : Used)
					RHI_VALIDATION_CHECKF(!Range.Overlaps(Prior), "Overlapping attachments pass={}", Diagnostic.Pass.ToString());
				Used.push_back(Range);
				AssertAccess({Texture, Desc.Range}, Access,
					Access == ERHIAccess::DepthStencilRead ? RHIValidation::EAccessCheck::Binding : RHIValidation::EAccessCheck::Exact);
			};
			for (uint32 Index = 0; Index < Layout.NumColorRenderTargets; ++Index)
			{
				const auto& Color = Layout.ColorAttachments[Index];
				Add(Color.RenderTarget, Info.ColorRenderTargets[Index], Info.ColorRenderTargetRanges[Index], ERHIAccess::ColorAttachmentReadWrite);
				if (Color.bHasResolveTarget)
					Add(Color.ResolveTarget, Info.ColorResolveTargets[Index], Info.ColorResolveTargetRanges[Index], ERHIAccess::ColorAttachmentReadWrite);
				else RHI_VALIDATION_CHECK(!Info.ColorResolveTargets[Index] && !Info.ColorResolveTargetRanges[Index]);
			}
			if (Layout.bHasDepthStencil)
				Add(Layout.DepthStencilAttachment, Info.DepthStencilRenderTarget, Info.DepthStencilRange, Layout.DepthStencilAccess);
			else RHI_VALIDATION_CHECK(!Info.DepthStencilRenderTarget && !Info.DepthStencilRange);
		}

		void ValidateUniform(const FRHIShader& Shader, const FRHIShaderParameterResource& Parameter) const
		{
			if (Parameter.Type != ERHIBindingType::UniformBuffer && Parameter.Type != ERHIBindingType::UniformBufferDynamic)
				return;
			const auto& Slots = Shader.UniformRequirements;
			const auto Slot = std::ranges::find_if(Slots, [&](const auto& Item)
			{
				return Item.SetIndex == Parameter.SetIndex && Item.BindingIndex == Parameter.BindingIndex;
			});
			if (Slot == Slots.end()) return;

			uint64 Capacity, Offset, Size;
			RHI_VALIDATION_CHECK(Parameter.Resource);
			if (Parameter.Resource->GetResourceType() == ERHIResourceType::UniformBuffer)
			{
				Capacity = static_cast<const FRHIUniformBuffer*>(Parameter.Resource)->GetSize();
				Offset = Parameter.Offset;
				Size = Parameter.Size ? Parameter.Size : Capacity - std::min(Capacity, Offset);
			}
			else
			{
				RHI_VALIDATION_CHECK(IsBufferResource(Parameter.Resource) || Parameter.Resource->GetResourceType() == ERHIResourceType::UniformBufferView);
				const auto [Buffer, Range] = ResolveShaderBufferBinding(Parameter);
				Capacity = Buffer->GetSize();
				Offset = Range.Offset;
				if (Parameter.Type == ERHIBindingType::UniformBufferDynamic) Offset += Parameter.Offset;
				Size = Range.Size;
			}
			RHI_VALIDATION_CHECKF((!Slot->ArraySize || Parameter.ArrayElement < Slot->ArraySize)
				&& Offset <= Capacity && Size && Size <= Capacity - Offset && Size >= Slot->MinimumSize,
				"SetShaderParameters invalid uniform range pass={} shader={} uniform={} set={} binding={} element={} offset={} required={} provided={} capacity={}",
				PassName.ToString(), Shader.ValidationEntryPoint, Slot->Name, Slot->SetIndex, Slot->BindingIndex,
				Parameter.ArrayElement, Offset, Slot->MinimumSize, Size, Capacity);
		}

		void ValidateIndirect(FRHIBuffer* Buffer, uint64 Offset, uint32 Size)
		{
			const auto Result = ValidateIndirectArgumentBuffer(Buffer, Offset, Size, true);
			RHI_VALIDATION_CHECKF(Result.has_value(), "Invalid indirect arguments: {}", ToString(Result.error()));
			AssertAccess({Buffer, Offset, Size}, ERHIAccess::IndirectArgumentRead,
				RHIValidation::EAccessCheck::Binding);
		}

	public:
		explicit FValidationContext(IRHICommandContext& Context, RHIValidation::FContextScope* InSerial,
			const FRHIParallelRenderPassState* Pass = nullptr) : Serial(InSerial)
		{
			require(!Context.WrappedContext && !Context.WrappingContext);
			WrappedContext = &Context;
			Context.WrappingContext = this;
			ExecutingPipeline = Context.GetPipeline();
			if (Pass)
			{
				PassLayout = Pass->ValidationLayout;
				PassName = Pass->ValidationPassName;
			}
		}

		~FValidationContext() override
		{
			require(WrappedContext->WrappingContext == this);
			WrappedContext->WrappingContext = nullptr;
		}

		void ResetFrame()
		{
			GraphicsPSO = nullptr;
			ComputePSO = nullptr;
			Graphics.Reset({});
			Compute.Reset({});
			Streams.clear();
			IndexStream = {};
			PassLayout.reset();
			PassName = {};
		}

		auto RHISetComputePipelineState(FRHIComputePipelineState& State) -> void override
		{
			RHI_VALIDATION_CHECK(!PassLayout);
			if (ComputePSO.GetReference() != &State)
			{
				ComputePSO = &State;
				Compute.Reset(State.GetValidationLayout());
			}
			WrappedContext->RHISetComputePipelineState(State);
		}

		auto RHIDispatch(uint32 X, uint32 Y, uint32 Z) -> void override
		{
			TGuardValue Scope(Diagnostic, RHIValidation::FDiagnostic{"Dispatch", PassName});
			if (X && Y && Z) ValidateDispatch();
			WrappedContext->RHIDispatch(X, Y, Z);
		}

		auto RHIDispatchIndirect(FRHIBuffer* Buffer, uint64 Offset) -> void override
		{
			TGuardValue Scope(Diagnostic, RHIValidation::FDiagnostic{"DispatchIndirect", PassName});
			ValidateIndirect(Buffer, Offset, sizeof(FRHIDispatchIndirectArguments));
			ValidateDispatch();
			WrappedContext->RHIDispatchIndirect(Buffer, Offset);
		}

		auto RHIPushConstants(EShaderStageFlags StageFlags, uint32 Offset, uint32 Size, const void* Data) -> void override
		{
			const bool IsCompute = StageFlags == EShaderStageFlags::Compute;
			RHI_VALIDATION_CHECKF(Data && (IsCompute ? ComputePSO != nullptr : GraphicsPSO != nullptr),
				"Push constants require data and a bound PSO pass={}", PassName.ToString());
			auto& Bindings = IsCompute ? Compute : Graphics;
			if (Bindings.Layout) Bindings.Push(StageFlags, Offset, Size);
			WrappedContext->RHIPushConstants(StageFlags, Offset, Size, Data);
		}

		auto RHISetShaderParameters(FRHIShader* InShader,
			const std::span<const FRHIShaderParameterResource>& InResourceParameters) -> void override
		{
			RHI_VALIDATION_CHECK(InShader);
			const auto Frequency = InShader->GetFrequency();
			const bool IsCompute = Frequency == EShaderFrequency::Compute;
			RHI_VALIDATION_CHECKF(IsCompute ? ComputePSO != nullptr : GraphicsPSO != nullptr,
				"Shader parameters require a bound PSO pass={}", PassName.ToString());
			auto& Bindings = IsCompute ? Compute : Graphics;
			const auto& Layout = Bindings.Layout;
			if (Layout)
			{
				const auto Stage = IsCompute ? EShaderStageFlags::Compute
					: Frequency == EShaderFrequency::Vertex ? EShaderStageFlags::Vertex
					: Frequency == EShaderFrequency::Fragment ? EShaderStageFlags::Fragment
					: EShaderStageFlags::None;
				const auto Result = ValidateShaderParameterUpdate(*Layout, Stage, InResourceParameters);
				RHI_VALIDATION_CHECKF(Result, "Invalid shader parameter update: {} pass={} shader={}",
					ToString(Result.error()), PassName.ToString(), InShader->GetEntryPoint());
				RHI_VALIDATION_CHECKF(IsCompute ? ComputePSO->MatchesValidationShader(*InShader) : GraphicsPSO->MatchesValidationShader(*InShader),
					"Shader parameter update does not belong to active pipeline pass={} shader={}", PassName.ToString(), InShader->GetEntryPoint());
			}
			for (const auto& Parameter : InResourceParameters)
			{
				ValidateUniform(*InShader, Parameter);
				// A merged graphics slot must cover every stage that consumes it.
				if (!IsCompute)
					for (const auto& Shader : GraphicsPSO->GetShaders())
						if (Shader && Shader.GetReference() != InShader) ValidateUniform(*Shader, Parameter);
				if (Layout) CheckParameter(Parameter, IsCompute);
			}
			if (Layout) Bindings.Update(InResourceParameters);
			WrappedContext->RHISetShaderParameters(InShader, InResourceParameters);
		}

		auto RHIBeginDiagnosticRegion(std::string_view Name) -> void override
		{
			WrappedContext->RHIBeginDiagnosticRegion(Name);
		}

		auto RHIEndDiagnosticRegion() -> void override
		{
			WrappedContext->RHIEndDiagnosticRegion();
		}

		auto RHIBeginGPUTimingQuery(FRHIGPUTimingQuery* Query) -> void override
		{
			WrappedContext->RHIBeginGPUTimingQuery(Query);
		}

		auto RHIEndGPUTimingQuery(FRHIGPUTimingQuery* Query) -> void override
		{
			WrappedContext->RHIEndGPUTimingQuery(Query);
		}

		auto RHISetReplayStorageOwner(std::shared_ptr<void> Owner) -> void override
		{
			WrappedContext->RHISetReplayStorageOwner(std::move(Owner));
		}

		void RHISetReplayResourceView(std::shared_ptr<void> Owner, const FRHIReplayResourceView* View) override
		{
			WrappedContext->RHISetReplayResourceView(std::move(Owner), View);
		}

		auto RHIBeginGPUSubmission(const FRHIGPUSubmissionDesc& Desc) -> void override
		{
			Queue = Desc.Queue;
			WrappedContext->RHIBeginGPUSubmission(Desc);
		}

		auto RHIEndGPUSubmission(const FRHIGPUSyncPointRef& Signal) -> void override
		{
			// Vulkan may seal this context inside End.
			Tracker().AddOp(RHIValidation::FSubmissionStatus{Signal});
			WrappedContext->RHIEndGPUSubmission(Signal);
		}

		auto RHITransition(std::span<const FRHITransitionInfo> Infos) -> void override
		{
			Tracker().Transition(Infos, GetPipeline());
			WrappedContext->RHITransition(Infos);
		}

		auto RHISetTrackedAccess(std::span<const FRHITrackedAccessInfo> Infos) -> void override
		{
			for (const auto& Info : Infos)
			{
				RHI_VALIDATION_CHECK(Info.Resource && Info.Access != ERHIAccess::Tracked);
				RHI_VALIDATION_CHECKF(IsSingleRHIPipeline(Info.Pipelines) || Info.Pipelines == ERHIPipeline::All,
					"Invalid access publication pipeline mask: {}", uint32(Info.Pipelines));
				const auto Whole = Info.Resource->GetResourceType() == ERHIResourceType::Buffer
					? FRHITransitionInfo::Whole(static_cast<FRHIBuffer*>(Info.Resource), Info.Access, Info.Access)
					: FRHITransitionInfo::Whole(static_cast<FRHITexture*>(Info.Resource), Info.Access, Info.Access);
				Tracker().AddOp(RHIValidation::FSetTrackedAccess{RHIValidation::FResourceIdentity(Whole),
					{Info.Access, Info.Pipelines}});
			}
			// Tracked barriers resolve against this publication during execution. Validation follows submission order.
			WrappedContext->RHISetTrackedAccess(Infos);
		}

		auto RHIAliasingBarrier(const FRHITransientAliasingBarrier& Barrier) -> void override
		{
			Tracker().AddOp(RHIValidation::FTransientLifetime(Barrier));
			WrappedContext->RHIAliasingBarrier(Barrier);
		}

		auto RHIBeginTransition(const std::shared_ptr<FRHITransition>& Transition) -> void override
		{
			// A phase change can seal the preceding payload before this operation.
			WrappedContext->RHIBeginTransition(Transition);
			Tracker().SplitTransition(*Transition, GetPipeline(), RHIValidation::ETransitionPhase::Begin);
		}

		auto RHIEndTransition(const std::shared_ptr<FRHITransition>& Transition) -> void override
		{
			WrappedContext->RHIEndTransition(Transition);
			Tracker().SplitTransition(*Transition, GetPipeline(), RHIValidation::ETransitionPhase::End);
		}

	private:
		void CopyUse(RHIValidation::FResourceIdentity Identity, ERHIAccess Access, uint32 Index)
		{
			AssertAccess(std::move(Identity), Access, RHIValidation::EAccessCheck::Exact, Index);
		}

		void ValidateBufferTextureUses(FRHIBuffer* Buffer, FRHITexture* Texture,
			std::span<const FRHIBufferTextureCopyRegion> Regions, bool bUpload)
		{
			for (uint32 Index = 0; Index < Regions.size(); ++Index)
			{
				const auto& Region = Regions[Index];
				const auto Size = GetBufferTextureCopyFootprint(*Texture, Region);
				require(Size);
				const FRHITextureSubresourceRange Range{Region.TextureAspect, Region.TextureMip, 1,
					Region.TextureFirstArrayLayer, Region.TextureNumArrayLayers};
				if (bUpload)
				{
					CopyUse({Buffer, Region.BufferOffset, *Size}, ERHIAccess::TransferRead, Index);
					CopyUse({Texture, Range}, ERHIAccess::TransferWrite, Index);
				}
				else
				{
					CopyUse({Texture, Range}, ERHIAccess::TransferRead, Index);
					CopyUse({Buffer, Region.BufferOffset, *Size}, ERHIAccess::TransferWrite, Index);
				}
			}
		}

	public:
		auto RHICopyBuffer(FRHIBuffer* Source,
			FRHIBuffer* Destination,
			std::span<const FRHIBufferCopyRegion> Regions) -> void override
		{
			const auto Valid = ValidateBufferCopies(Source, Destination, Regions);
			RHI_VALIDATION_CHECKF(Valid, "Invalid CopyBuffer batch: {}", ToString(Valid.error()));
			for (uint32 Index = 0; Index < Regions.size(); ++Index)
			{
				const auto& Region = Regions[Index];
				CopyUse({Source, Region.SourceOffset, Region.Size}, ERHIAccess::TransferRead, Index);
				CopyUse({Destination, Region.DestinationOffset, Region.Size}, ERHIAccess::TransferWrite, Index);
			}
			WrappedContext->RHICopyBuffer(Source, Destination, Regions);
		}

		auto RHICopyBufferToTexture(FRHIBuffer* Source,
			FRHITexture* Destination,
			std::span<const FRHIBufferTextureCopyRegion> Regions) -> void override
		{
			const auto Valid = ValidateBufferToTextureCopies(Source, Destination, Regions);
			RHI_VALIDATION_CHECKF(Valid, "Invalid CopyBufferToTexture batch: {}", ToString(Valid.error()));
			ValidateBufferTextureUses(Source, Destination, Regions, true);
			WrappedContext->RHICopyBufferToTexture(Source, Destination, Regions);
		}

		auto RHICopyTextureToBuffer(FRHITexture* Source,
			FRHIBuffer* Destination,
			std::span<const FRHIBufferTextureCopyRegion> Regions) -> void override
		{
			const auto Valid = ValidateTextureToBufferCopies(Source, Destination, Regions);
			RHI_VALIDATION_CHECKF(Valid, "Invalid CopyTextureToBuffer batch: {}", ToString(Valid.error()));
			ValidateBufferTextureUses(Destination, Source, Regions, false);
			WrappedContext->RHICopyTextureToBuffer(Source, Destination, Regions);
		}

		auto RHICopyTexture(FRHITexture* Source,
			FRHITexture* Destination,
			std::span<const FRHITextureCopyRegion> Regions) -> void override
		{
			const auto Valid = ValidateTextureCopies(Source, Destination, Regions);
			RHI_VALIDATION_CHECKF(Valid, "Invalid CopyTexture batch: {}", ToString(Valid.error()));
			for (uint32 Index = 0; Index < Regions.size(); ++Index)
			{
				const auto& Region = Regions[Index];
				CopyUse({Source, {Region.SourceAspect, Region.SourceMip, 1, Region.SourceFirstArrayLayer,
					Region.NumArrayLayers}}, ERHIAccess::TransferRead, Index);
				CopyUse({Destination, {Region.DestinationAspect, Region.DestinationMip, 1, Region.DestinationFirstArrayLayer,
					Region.NumArrayLayers}}, ERHIAccess::TransferWrite, Index);
			}
			WrappedContext->RHICopyTexture(Source, Destination, Regions);
		}

		auto RHIWriteBuffer(FRHIBuffer* Buffer, uint32 Offset, const FRHIBufferUploadData& Data) -> void override
		{
			RHI_VALIDATION_CHECK(Buffer && Offset <= Buffer->GetSize() && Data.GetSize() <= Buffer->GetSize() - Offset);
			WrappedContext->RHIWriteBuffer(Buffer, Offset, Data);
		}

		auto RHIInitializeTexture(FRHITexture* Texture) -> void override
		{
			WrappedContext->RHIInitializeTexture(Texture);
		}

		auto RHIUpdateTexture2D(FRHITexture* Texture,
			uint32 MipIndex,
			uint32 ArraySlice,
			const FUpdateTextureRegion2D& UpdateRegion,
			uint32 SourcePitch,
			FByteView SourceData) -> void override
		{
			RHI_VALIDATION_CHECK(Texture && ValidateTexture2DUpdate(GetTextureUploadDesc(*Texture), MipIndex, ArraySlice, UpdateRegion, SourcePitch));
			const FUpdateTextureRegion3D Region{UpdateRegion.DestX, UpdateRegion.DestY, 0,
				UpdateRegion.SrcX, UpdateRegion.SrcY, 0, UpdateRegion.Width, UpdateRegion.Height, 1};
			RHI_VALIDATION_CHECK(ComputeTextureUploadLayout(Texture->GetFormat(), Region, SourcePitch, 0, SourceData.size()));
			WrappedContext->RHIUpdateTexture2D(Texture, MipIndex, ArraySlice, UpdateRegion, SourcePitch, SourceData);
		}

		auto RHIUpdateTexture3D(FRHITexture* Texture,
			uint32 MipIndex,
			const FUpdateTextureRegion3D& UpdateRegion,
			uint32 SourceRowPitch,
			uint32 SourceDepthPitch,
			FByteView SourceData) -> void override
		{
			RHI_VALIDATION_CHECK(Texture && ValidateTexture3DUpdate(GetTextureUploadDesc(*Texture), MipIndex, UpdateRegion, SourceRowPitch, SourceDepthPitch));
			RHI_VALIDATION_CHECK(ComputeTextureUploadLayout(Texture->GetFormat(), UpdateRegion, SourceRowPitch, SourceDepthPitch, SourceData.size()));
			WrappedContext->RHIUpdateTexture3D(Texture, MipIndex, UpdateRegion, SourceRowPitch, SourceDepthPitch, SourceData);
		}

		auto RHIReadTexture2D(FRHITexture* Texture, uint32 MipIndex, uint32 ArraySlice, FByteBuffer& OutData) -> bool override
		{
			return WrappedContext->RHIReadTexture2D(Texture, MipIndex, ArraySlice, OutData);
		}

		auto RHIEnqueueTextureReadback(FRHITexture* Texture,
			uint32 MipIndex,
			uint32 ArraySlice,
			std::shared_ptr<RHIPrivate::FReadbackState> Request) -> void override
		{
			WrappedContext->RHIEnqueueTextureReadback(Texture, MipIndex, ArraySlice, std::move(Request));
		}

		auto RHIPollReadbacks() -> void override
		{
			WrappedContext->RHIPollReadbacks();
		}

		auto RHIEnqueueBufferReadback(FRHIBuffer* Buffer,
			uint32 Offset,
			uint32 Size,
			std::shared_ptr<RHIPrivate::FReadbackState> Request) -> void override
		{
			RHI_VALIDATION_CHECK(Buffer && Size && Offset <= Buffer->GetSize() && Size <= Buffer->GetSize() - Offset);
			WrappedContext->RHIEnqueueBufferReadback(Buffer, Offset, Size, std::move(Request));
		}

		auto RHIWaitForBufferReadback(RHIPrivate::FReadbackState& Request) -> void override
		{
			WrappedContext->RHIWaitForBufferReadback(Request);
		}

		auto RHIBlockUntilGPUIdle() -> void override
		{
			Flush().Drain();
			WrappedContext->RHIBlockUntilGPUIdle();
		}

		auto RHIGetQueueContext(FRHIQueueId Id) -> IRHICommandContext* override
		{
			auto* Selected = WrappedContext->RHIGetQueueContext(Id);
			if (!Selected) return nullptr;
			require(Serial || Selected == WrappedContext);
			auto* Outer = Selected == WrappedContext ? this : static_cast<FValidationContext*>(Serial->Get(Selected));
			Outer->Queue = Id;
			return Outer;
		}

		auto RHIBeginFrame(const FRHIBeginFrameArgs& Args) -> void override
		{
			WrappedContext->RHIBeginFrame(Args);
		}

		auto RHIFinalizeLocalCommands() -> std::unique_ptr<IRHIPlatformCommandBatch> override
		{
			auto Operations = Tracker().Finalize();
			return FValidationCommandBatch::Wrap(std::move(Operations), WrappedContext->RHIFinalizeLocalCommands());
		}

		auto RHIFinalizePendingCommands() -> std::unique_ptr<IRHIPlatformCommandBatch> override
		{
			auto Operations = Tracker().Finalize();
			return FValidationCommandBatch::Wrap(std::move(Operations), WrappedContext->RHIFinalizePendingCommands());
		}

		auto RHIGetCommandSubmission() -> IRHICommandSubmission& override
		{
			require(Serial);
			if (!Serial->Submission)
				Serial->Submission = std::make_unique<FValidationSubmission>(WrappedContext->RHIGetCommandSubmission(), Serial->Replay);
			return *Serial->Submission;
		}

		auto RHIFinalizeBeforeBeginDrawingViewport() -> std::unique_ptr<IRHIPlatformCommandBatch> override
		{
			auto Operations = Tracker().Finalize();
			return FValidationCommandBatch::Wrap(std::move(Operations), WrappedContext->RHIFinalizeBeforeBeginDrawingViewport());
		}

		auto RHIFinalizeForPresent(FRHIViewport* Viewport) -> std::unique_ptr<IRHIPlatformCommandBatch> override
		{
			auto Operations = Tracker().Finalize();
			return FValidationCommandBatch::Wrap(std::move(Operations), WrappedContext->RHIFinalizeForPresent(Viewport));
		}

		auto RHIFinalizeForEndFrame() -> std::unique_ptr<IRHIPlatformCommandBatch> override
		{
			auto Operations = Tracker().Finalize();
			return FValidationCommandBatch::Wrap(std::move(Operations), WrappedContext->RHIFinalizeForEndFrame());
		}

		auto RHIEndFrame() -> void override
		{
			RHI_VALIDATION_CHECK(!PassLayout);
			WrappedContext->RHIEndFrame();
			ResetFrame();
		}

		auto RHIBeginRenderPass(const FRHIRenderPassInfo& InInfo, FName InName) -> void override
		{
			RHI_VALIDATION_CHECK(!PassLayout);
			PassLayout = InInfo.RenderTargetLayout;
			PassName = InName;
			TGuardValue Scope(Diagnostic, RHIValidation::FDiagnostic{"BeginRenderPass", PassName});
			ValidateAttachments(InInfo);
			WrappedContext->RHIBeginRenderPass(InInfo, InName);
		}

		auto RHIEndRenderPass() -> void override
		{
			RHI_VALIDATION_CHECK(PassLayout);
			WrappedContext->RHIEndRenderPass();
			// A compatible PSO may be reused across passes. Its immutable layout
			// remains valid until the next bind or frame boundary.
			PassLayout.reset();
			PassName = {};
		}

		auto RHIBeginDrawingViewport(FRHIViewport* InViewport, FRHITexture* InRenderTargetRHI) -> void override
		{
			WrappedContext->RHIBeginDrawingViewport(InViewport, InRenderTargetRHI);
		}

		auto RHIEndDrawingViewport(FRHIViewport* InViewport, bool bInPresent, bool bInLockToVsync) -> void override
		{
			WrappedContext->RHIEndDrawingViewport(InViewport, bInPresent, bInLockToVsync);
		}

		auto RHISetViewport(float InMinX, float InMinY, float InMinZ, float InMaxX, float InMaxY, float InMaxZ) -> void override
		{
			WrappedContext->RHISetViewport(InMinX, InMinY, InMinZ, InMaxX, InMaxY, InMaxZ);
		}

		auto RHISetScissor(float InMinX, float InMinY, float InWidth, float InHeight) -> void override
		{
			WrappedContext->RHISetScissor(InMinX, InMinY, InWidth, InHeight);
		}

		auto RHISetDepthBias(float InConstantFactor, float InClamp, float InSlopeFactor) -> void override
		{
			WrappedContext->RHISetDepthBias(InConstantFactor, InClamp, InSlopeFactor);
		}

		auto RHISetGraphicsPipelineState(FRHIGraphicsPipelineState& InGraphicsPipelineState) -> void override
		{
			RHI_VALIDATION_CHECKF(!PassLayout || InGraphicsPipelineState.IsCompatibleWithPass(*PassLayout),
				"SetGraphicsPipelineState incompatible render targets pass={}", PassName.ToString());
			if (GraphicsPSO.GetReference() != &InGraphicsPipelineState)
			{
				GraphicsPSO = &InGraphicsPipelineState;
				Graphics.Reset(InGraphicsPipelineState.GetValidationLayout());
				Elements = InGraphicsPipelineState.GetValidationVertexElements();
			}
			WrappedContext->RHISetGraphicsPipelineState(InGraphicsPipelineState);
		}

		auto RHIBindVertexBuffer(uint32 StreamIndex, FRHIBuffer* VertexBuffer, uint32 Offset) -> void override
		{
			if (VertexBuffer)
			{
				RHI_VALIDATION_CHECK(EnumHasAnyFlags(VertexBuffer->GetUsage(), EBufferUsageFlags::VertexBuffer) && Offset <= VertexBuffer->GetSize());
				Streams[StreamIndex] = {VertexBuffer, Offset};
			}
			else Streams.erase(StreamIndex);
			WrappedContext->RHIBindVertexBuffer(StreamIndex, VertexBuffer, Offset);
		}

		auto RHIBindIndexBuffer(FRHIBuffer* IndexBuffer, uint32 Offset) -> void override
		{
			if (IndexBuffer)
			{
				const auto Stride = IndexBuffer->GetStride();
				RHI_VALIDATION_CHECK(EnumHasAnyFlags(IndexBuffer->GetUsage(), EBufferUsageFlags::IndexBuffer)
					&& (Stride == 2 || Stride == 4) && Offset <= IndexBuffer->GetSize() && Offset % Stride == 0);
			}
			IndexStream = {IndexBuffer, Offset};
			WrappedContext->RHIBindIndexBuffer(IndexBuffer, Offset);
		}

		auto RHIDraw(const FRHIDrawArguments& Arguments) -> void override
		{
			TGuardValue Scope(Diagnostic, RHIValidation::FDiagnostic{"Draw", PassName});
			if (Arguments.VertexCount && Arguments.InstanceCount)
				ValidateDraw(Arguments);
			WrappedContext->RHIDraw(Arguments);
		}

		auto RHIDrawIndexed(const FRHIDrawIndexedArguments& Arguments) -> void override
		{
			TGuardValue Scope(Diagnostic, RHIValidation::FDiagnostic{"DrawIndexed", PassName});
			if (Arguments.IndexCount && Arguments.InstanceCount)
				ValidateDraw(Arguments);
			WrappedContext->RHIDrawIndexed(Arguments);
		}

		auto RHIDrawIndirect(FRHIBuffer* Buffer, uint64 Offset) -> void override
		{
			TGuardValue Scope(Diagnostic, RHIValidation::FDiagnostic{"DrawIndirect", PassName});
			ValidateIndirect(Buffer, Offset, sizeof(FRHIDrawIndirectArguments));
			ValidateDraw(FRHIDrawArguments{}, true);
			WrappedContext->RHIDrawIndirect(Buffer, Offset);
		}

		auto RHIDrawIndexedIndirect(FRHIBuffer* Buffer, uint64 Offset) -> void override
		{
			TGuardValue Scope(Diagnostic, RHIValidation::FDiagnostic{"DrawIndexedIndirect", PassName});
			ValidateIndirect(Buffer, Offset, sizeof(FRHIDrawIndexedIndirectArguments));
			ValidateDraw(FRHIDrawIndexedArguments{}, true);
			WrappedContext->RHIDrawIndexedIndirect(Buffer, Offset);
		}

		auto RHIBeginParallelRenderPass(const FRHIRenderPassInfo& Info, FName Name)
			-> std::unique_ptr<FRHIParallelRenderPassState> override
		{
			TGuardValue Scope(Diagnostic, RHIValidation::FDiagnostic{"BeginParallelRenderPass", Name});
			RHI_VALIDATION_CHECK(!PassLayout);
			ValidateAttachments(Info);
			auto Pass = WrappedContext->RHIBeginParallelRenderPass(Info, Name);
			if (Pass)
			{
				PassLayout = Info.RenderTargetLayout;
				PassName = Name;
				Pass->ValidationLayout = Info.RenderTargetLayout;
				Pass->ValidationPassName = Name;
			}
			return Pass;
		}

		auto RHIEndParallelRenderPass(FRHIParallelRenderPassState& Pass,
			std::span<std::unique_ptr<IRHIPlatformRenderPassChild>> Children) -> void override
		{
			std::vector<std::unique_ptr<IRHIPlatformRenderPassChild>> Native;
			Native.reserve(Children.size());
			for (auto& Child : Children)
				Native.push_back(std::move(static_cast<FValidationRenderPassChild&>(*Child).Native));

			// Publish only accepted children, in execution order regardless of worker completion.
			RHI_VALIDATION_CHECK(PassLayout && *PassLayout == Pass.ValidationLayout);
			PassLayout.reset();
			PassName = {};
			WrappedContext->RHIEndParallelRenderPass(Pass, Native);
			for (auto& Child : Children)
				Tracker().Append(std::move(static_cast<FValidationRenderPassChild&>(*Child).Operations));
		}
	};

	void IRHICommandContext::FlushValidation()
	{
		if (auto* Outer = FValidationContext::From(*this))
			Outer->Flush();
	}

	void IRHICommandContext::FlushValidationForSubmit()
	{
		if (auto* Outer = FValidationContext::From(*this))
			Outer->Flush().CheckSubmission();
	}

	void IRHICommandContext::ValidateAccess(const FRHIResourceRange& Range, ERHIAccess Access,
		RHIValidation::EAccessCheck Mode)
	{
		if (auto* Outer = FValidationContext::From(*this))
			Outer->AssertAccess(RHIValidation::FResourceIdentity(Range), Access, Mode);
	}

	void IRHICommandContext::RecordValidationPoolEvent(FRHIResource* Resource, RHIValidation::EPoolEvent Event)
	{
		if (auto* Outer = FValidationContext::From(*this))
			Outer->Tracker().AddOp(RHIValidation::FTransientLifetime(Resource, Event));
	}

	void IRHICommandContext::RecordValidationAccess(const FRHIResourceRange& Range, ERHIAccess Access)
	{
		if (auto* Outer = FValidationContext::From(*this))
		{
			RHIValidation::FTransition Write{{}, Outer->GetPipeline(), RHIValidation::ETransitionPhase::Full};
			Write.Entries.push_back({RHIValidation::FResourceIdentity(Range), ERHIAccess::Discard, Access, true});
			Outer->Tracker().AddOp(std::move(Write));
		}
	}

	class FValidationRHI final : public FDynamicRHI
	{
		std::unique_ptr<FDynamicRHI> Inner;
		// Native queue topology is published by Init, after wrapper construction.
		std::optional<RHIValidation::FContextScope> Serial;

		static auto Decorate(FRecordingContext Slot, const FRHIParallelRenderPassState* Pass = nullptr)
			-> FRecordingContext
		{
			if (Slot.Native) Slot.Validation = std::make_unique<FValidationContext>(*Slot.Native, nullptr, Pass);
			return Slot;
		}

		static auto Seal(FRecordingContext& Slot) -> RHIValidation::FOperationList
		{
			if (!Slot.Validation) return {};
			auto List = static_cast<FValidationContext&>(*Slot.Validation).Tracker().Finalize();
			Slot.Validation.reset();
			return List;
		}

	public:
		explicit FValidationRHI(std::unique_ptr<FDynamicRHI> Device)
			: Inner(std::move(Device)) {}

		auto GetNativeRHI() -> FDynamicRHI& override { return *Inner; }

		void Shutdown() override
		{
			if (Serial)
			{
				Serial->Tracker = {};
				Serial->Replay.Drain();
				Serial->Replay.Abandon();
				Serial->Submission.reset();
				Serial->Contexts.clear();
			}
			Inner->Shutdown();
		}

		void RHIEndFrame() override
		{
			Inner->RHIEndFrame();
			if (!Serial) return;
			for (auto& Context : Serial->Contexts) static_cast<FValidationContext&>(*Context).ResetFrame();
		}

		auto RHIGetDefaultContext() -> IRHICommandContext* override
		{
			const auto& Caps = Inner->RHIGetQueueCapabilities();
			if (!Serial) Serial.emplace(Caps);
			auto* Context = static_cast<FValidationContext*>(Serial->Get(Inner->RHIGetDefaultContext()));
			if (Context) Context->Queue = Caps.Graphics;
			return Context;
		}

		auto RHIGetCommandContext(ERHIPipeline Pipeline) noexcept -> FRecordingContext override
		{
			auto Slot = Decorate(Inner->RHIGetCommandContext(Pipeline));
			const auto& Caps = Inner->RHIGetQueueCapabilities();
			if (Slot.Validation)
				static_cast<FValidationContext&>(*Slot.Validation).Queue =
					Pipeline == ERHIPipeline::AsyncCompute && Caps.HasIndependentComputeQueue() ? Caps.Compute : Caps.Graphics;
			return Slot;
		}

		auto RHIGetParallelCommandContext(const FRHIParallelRenderPassState& Pass) noexcept -> FRecordingContext override
		{
			return Decorate(Inner->RHIGetParallelCommandContext(Pass), &Pass);
		}

		auto RHIFinalizeContexts(FRHIFinalizeContextsArgs&& Args) noexcept -> FRHIFinalizeContextsResult override
		{
			// Native finalize may destroy or reuse the encoder immediately.
			auto Graphics = Seal(Args.Graphics);
			auto Compute = Seal(Args.AsyncCompute);
			auto Result = Inner->RHIFinalizeContexts(std::move(Args));
			if (Result.RenderPassChild)
			{
				auto Child = std::make_unique<FValidationRenderPassChild>();
				Child->Operations = std::move(Graphics);
				Child->Native = std::move(Result.RenderPassChild);
				Result.RenderPassChild = std::move(Child);
			}
			else
				Result.Graphics = FValidationCommandBatch::Wrap(std::move(Graphics), std::move(Result.Graphics));
			Result.AsyncCompute = FValidationCommandBatch::Wrap(std::move(Compute), std::move(Result.AsyncCompute));
			return Result;
		}

		auto Init(ERHIInitializationMode Mode) -> void override
		{
			return Inner->Init(Mode);
		}

		auto RHIGetQueueCapabilities() const -> const FRHIQueueCapabilities& override
		{
			return Inner->RHIGetQueueCapabilities();
		}

		auto RHICreateTransition(FRHITransitionDesc Desc)
			-> std::shared_ptr<FRHITransition> override
		{
			return Inner->RHICreateTransition(std::move(Desc));
		}

		auto RHIGetCompletionStatus(const FRHIGPUSyncPointRef& SyncPoint) const
			-> ERHIGPUSubmissionState override
		{
			return Inner->RHIGetCompletionStatus(SyncPoint);
		}

		auto RHIWaitForCompletion(const FRHIGPUSyncPointRef& SyncPoint,
			uint64 TimeoutNanoseconds) -> ERHIGPUWaitResult override
		{
			return Inner->RHIWaitForCompletion(SyncPoint, TimeoutNanoseconds);
		}

		auto RHIGetCapabilities() const -> const FRHICapabilities* override
		{
			return Inner->RHIGetCapabilities();
		}

		auto RHICreateUniformBuffer(const FRHIUniformBufferLayout& Layout,
			ERHIBufferLifetimeUsage Usage, FByteView InitialData,
			std::span<FRHIResource* const> References) -> TRefCountPtr<FRHIUniformBuffer> override
		{
			return Inner->RHICreateUniformBuffer(Layout, Usage, InitialData, References);
		}

		auto RHIGetPipelineCacheStatistics() const
			-> FRHIPipelineCacheStatistics override
		{
			return Inner->RHIGetPipelineCacheStatistics();
		}

		auto RHIResetPipelineCacheStatistics() -> void override
		{
			return Inner->RHIResetPipelineCacheStatistics();
		}

		auto RHIGetMemoryStatistics() const -> FRHIMemoryStatistics override
		{
			return Inner->RHIGetMemoryStatistics();
		}

		auto RHIResetMemoryStatistics() -> void override
		{
			return Inner->RHIResetMemoryStatistics();
		}

		auto RHIGetDiagnosticSnapshot() const
			-> FRHIDiagnosticSnapshot override
		{
			return Inner->RHIGetDiagnosticSnapshot();
		}

		auto RHIResetDiagnosticStatistics() -> void override
		{
			return Inner->RHIResetDiagnosticStatistics();
		}

		auto RHICreateGPUTimingQuery() noexcept -> TRefCountPtr<FRHIGPUTimingQuery> override
		{
			return Inner->RHICreateGPUTimingQuery();
		}

		auto RHIGetGPUTimingResult(
			const FRHIGPUTimingQuery* Query) const -> FRHIGPUTimingResult override
		{
			return Inner->RHIGetGPUTimingResult(Query);
		}

		auto RHIBeginFrame(const FRHIBeginFrameArgs& Args) -> void override
		{
			return Inner->RHIBeginFrame(Args);
		}

		auto RHICreateViewport(const FRHIViewportCreateInfo& CreateInfo)
			-> TRefCountPtr<FRHIViewport> override
		{
			return Inner->RHICreateViewport(CreateInfo);
		}

		auto RHIResizeViewport(FRHIViewport* InViewport, uint32 InSizeX, uint32 InSizeY, bool bIsFullscreen) -> void override
		{
			return Inner->RHIResizeViewport(InViewport, InSizeX, InSizeY, bIsFullscreen);
		}

		auto RHICreateGraphicsPipelineState(FName DebugName, const FGraphicsPipelineStateInitializer& Initializer) noexcept -> TRefCountPtr<FRHIGraphicsPipelineState> override
		{
			return Inner->RHICreateGraphicsPipelineState(DebugName, Initializer);
		}

		auto RHICreateComputePipelineState(FName DebugName, const FComputePipelineStateInitializer& Initializer) noexcept -> TRefCountPtr<FRHIComputePipelineState> override
		{
			return Inner->RHICreateComputePipelineState(DebugName, Initializer);
		}

		auto RHISupportsParallelTranslate() const -> bool override
		{
			return Inner->RHISupportsParallelTranslate();
		}

		auto RHISupportsParallelRenderPasses() const -> bool override
		{
			return Inner->RHISupportsParallelRenderPasses();
		}

		auto RHICanTranslateShaderParameters(std::span<const FRHIShaderParameterResource> Parameters) const -> bool override
		{
			return Inner->RHICanTranslateShaderParameters(Parameters);
		}

		auto RHIGetViewportBackBuffer(FRHIViewport* InViewportRHI) -> TRefCountPtr<FRHITexture> override
		{
			return Inner->RHIGetViewportBackBuffer(InViewportRHI);
		}

		auto RHICreateVertexDeclaration(const FVertexDeclarationElementList& Elements) noexcept -> TRefCountPtr<FRHIVertexDeclaration> override
		{
			return Inner->RHICreateVertexDeclaration(Elements);
		}

		auto RHIIsTextureSupported(const FRHITextureCreateDesc& CreateDesc) const -> bool override
		{
			return Inner->RHIIsTextureSupported(CreateDesc);
		}

		auto RHICreateTexture(FRHICommandListBase& RHICmdList, const FRHITextureCreateDesc& CreateDesc) noexcept -> FTextureRHIRef override
		{
			auto Resource = Inner->RHICreateTexture(RHICmdList, CreateDesc);
			if (Resource && CreateDesc.Aliasing == ERHITransientAliasing::Enabled)
				Resource->GetValidationState().InitTransient();
			return Resource;
		}

		auto RHISupportsTransientAliasing() const -> bool override
		{
			return Inner->RHISupportsTransientAliasing();
		}

		auto RHICreateAliasedTexture(const FRHITextureCreateDesc& Desc, FRHITexture* Source) noexcept -> FTextureRHIRef override
		{
			auto Alias = Inner->RHICreateAliasedTexture(Desc, Source);
			if (Alias) Alias->GetValidationState().InitTransient(&Source->GetValidationState());
			return Alias;
		}

		auto RHICreateAliasedBuffer(const FRHIBufferCreateDesc& Desc, FRHIBuffer* Source) noexcept -> FBufferRHIRef override
		{
			auto Alias = Inner->RHICreateAliasedBuffer(Desc, Source);
			if (Alias) Alias->GetValidationState().InitTransient(&Source->GetValidationState());
			return Alias;
		}

		void RHIProcessDeleteQueue() override { Inner->RHIProcessDeleteQueue(); }

		auto RHICollectCompletedResources() -> void override
		{
			return Inner->RHICollectCompletedResources();
		}

		auto RHIUpdateTextureReference(
			FRHITextureReference* TextureReference,
			FRHITexture* NewTexture) -> void override
		{
			return Inner->RHIUpdateTextureReference(TextureReference, NewTexture);
		}

		auto RHICreateBlendState(const FBlendStateInitializerRHI& Initializer) -> FBlendStateRHIRef override
		{
			return Inner->RHICreateBlendState(Initializer);
		}

		auto RHICreateRasterizerState(const FRasterizerStateInitializerRHI& Initializer) -> FRasterizerStateRHIRef override
		{
			return Inner->RHICreateRasterizerState(Initializer);
		}

		auto RHICreateDepthStencilState(const FDepthStencilStateInitializerRHI& Initializer) -> FDepthStencilStateRHIRef override
		{
			return Inner->RHICreateDepthStencilState(Initializer);
		}

		auto RHICreateSampler(const FRHISamplerDesc& CreateDesc) noexcept -> TRefCountPtr<FRHISampler> override
		{
			return Inner->RHICreateSampler(CreateDesc);
		}

		auto RHICreateShader(const FRHIShaderCreateDesc& CreateDesc) noexcept -> TRefCountPtr<FRHIShader> override
		{
			return Inner->RHICreateShader(CreateDesc);
		}

		auto RHICreateBuffer(FRHICommandListImmediate& RHICmdList, const FRHIBufferCreateDesc& CreateDesc) noexcept -> FBufferRHIRef override
		{
			auto Resource = Inner->RHICreateBuffer(RHICmdList, CreateDesc);
			if (Resource && CreateDesc.Aliasing == ERHITransientAliasing::Enabled)
				Resource->GetValidationState().InitTransient();
			return Resource;
		}

		auto RHICreateShaderResourceView(FRHICommandListBase& RHICmdList, FRHIViewableResource* Resource, const FRHIViewDesc& Desc) noexcept -> FShaderResourceViewRHIRef override
		{
			return Inner->RHICreateShaderResourceView(RHICmdList, Resource, Desc);
		}

		auto RHICreateUnorderedAccessView(FRHICommandListBase& RHICmdList, FRHIViewableResource* Resource, const FRHIViewDesc& Desc) noexcept -> FUnorderedAccessViewRHIRef override
		{
			return Inner->RHICreateUnorderedAccessView(RHICmdList, Resource, Desc);
		}

		auto RHICreateUniformBufferView(
			FRHIBuffer* Buffer,
			const FRHIBufferViewDesc& Desc
		) noexcept -> TRefCountPtr<FRHIUniformBufferView> override
		{
			return Inner->RHICreateUniformBufferView(Buffer, Desc);
		}

		auto RHIReadTexture2D(
			FRHICommandListImmediate& RHICmdList,
			FRHITexture* Texture,
			uint32 MipIndex,
			uint32 ArraySlice,
			FByteBuffer& OutData
		) -> bool override
		{
			return Inner->RHIReadTexture2D(RHICmdList, Texture, MipIndex, ArraySlice, OutData);
		}

		auto RHIGetPipelineStateCache() -> FRHIPipelineStateCache* override
		{
			return Inner->RHIGetPipelineStateCache();
		}

		auto RHIGetPipelineCreationStatistics() const -> FRHIPipelineCreationStatistics override
		{
			return Inner->RHIGetPipelineCreationStatistics();
		}
	};
#endif

	auto RHIValidation::CreateDevice(std::unique_ptr<FDynamicRHI> Native) -> std::unique_ptr<FDynamicRHI>
	{
#if ENABLE_RHI_VALIDATION
		if (Native && IsEnabled()) return std::make_unique<FValidationRHI>(std::move(Native));
#endif
		return Native;
	}

	auto RHIValidation::FContextScope::Get(IRHICommandContext* Native) -> IRHICommandContext*
	{
#if ENABLE_RHI_VALIDATION
		if (Native && IsEnabled())
		{
			auto& Inner = Native->GetLowestLevelContext();
			auto& Outer = Inner.GetHighestLevelContext();
			if (&Inner != &Outer) return &Outer;
			return Contexts.emplace_back(std::make_unique<FValidationContext>(Inner, this)).get();
		}
#endif
		return Native;
	}
}
