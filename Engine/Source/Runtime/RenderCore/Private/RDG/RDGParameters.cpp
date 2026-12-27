#include "RDGBuilderInternal.h"
#include "RDG/RDGParameterStruct.h"
#include "Templates/GuardValue.h"
#include "DynamicRHI.h"
#include "RenderingThread.h"
#include "Tasks/TaskScheduler.h"
#include "Profiling/Profiling.h"

namespace Durin::RDGPrivate
{
	namespace
	{
		auto GetResourceKind(ERDGParameterMemberKind Kind) -> ERDGResourceKind
		{
			using enum ERDGParameterMemberKind;
			switch (Kind)
			{
			case Buffer:
			case BufferAccess:
			case BufferSRV:
			case BufferUAV:
				return ERDGResourceKind::Buffer;
			case Texture:
			case TextureAccess:
			case TextureSRV:
			case TextureUAV:
			case ManagedTexture:
			case ColorAttachmentBinding:
			case DepthStencilAttachmentBinding:
				return ERDGResourceKind::Texture;
			case UniformBuffer:
			case UniformConstants:
			case Sampler:
			case Nested:
			case Opaque:
				break;
			}
			std::unreachable();
		}

		auto ValidateParameterMetadata(
			const FRDGParametersMetadata* Metadata,
			uint32 ExpectedSize, uint32 ExpectedAlignment,
			uint32 Depth = 0) -> void
		{
			requiref(Metadata != nullptr,
				"metadata null");
			requiref(Metadata->StructName != nullptr && Metadata->StructName[0] != '\0',
				"metadata name empty");
			requiref(Metadata->StructSize == ExpectedSize
				&& Metadata->StructAlignment == ExpectedAlignment,
				"metadata layout mismatch: struct-name={} expected-size={} actual-size={} expected-alignment={} actual-alignment={}",
				Metadata->StructName, ExpectedSize, Metadata->StructSize, ExpectedAlignment, Metadata->StructAlignment);
			requiref(Depth < 32,
				"metadata nesting limit: struct-name={} expected-size={} depth={}",
				Metadata->StructName, 32, Depth);

			uint64 PreviousEnd = 0;
			std::vector<std::string_view> MemberNames;
			MemberNames.reserve(Metadata->Members.size());
			for (const auto& Member : Metadata->Members)
			{
				requiref(Member.Name != nullptr && Member.Name[0] != '\0',
					"member name empty in {}", Metadata->StructName);
				requiref(!std::ranges::contains(MemberNames, Member.Name),
					"member name duplicate: {}.{}", Metadata->StructName, Member.Name);
				MemberNames.emplace_back(Member.Name);
				requiref(Member.ElementSize != 0 && Member.ArraySize != 0,
					"member layout empty: {}.{}", Metadata->StructName, Member.Name);
				const uint64 End = static_cast<uint64>(Member.Offset)
					+ static_cast<uint64>(Member.ElementSize) * Member.ArraySize;
				requiref(Member.Offset >= PreviousEnd && End <= Metadata->StructSize,
					"member offset invalid: {}.{}", Metadata->StructName, Member.Name);
				PreviousEnd = End;

				using enum ERDGParameterMemberKind;
				if (IsRDGNonResource(Member.Kind)) continue;
				if (Member.Kind == Nested || Member.Kind == UniformBuffer)
				{
					const bool bUniform = Member.Kind == UniformBuffer;
					requiref(Member.NestedParameters && (bUniform
						? Member.NestedParameters->UniformLayout && Member.ArraySize == 1 && Member.ElementSize == sizeof(FRDGUniformBufferRef)
						: Member.ElementSize == Member.NestedParameters->StructSize),
						"nested metadata invalid: {}.{}", Metadata->StructName, Member.Name);
					const auto Alignment = bUniform ? alignof(void*) : Member.NestedParameters->StructAlignment;
					requiref(Alignment && Metadata->StructAlignment >= Alignment && Member.Offset % Alignment == 0,
						"nested alignment invalid: {}.{}", Metadata->StructName, Member.Name);
					ValidateParameterMetadata(Member.NestedParameters,
						Member.NestedParameters->StructSize,
						Member.NestedParameters->StructAlignment, Depth + 1);
					continue;
				}
				requiref(Member.NestedParameters == nullptr,
					"unexpected nested metadata: {}.{}", Metadata->StructName, Member.Name);
				const auto CheckWrapper = [&]<typename T>() {
					requiref(Member.ElementSize == sizeof(T) && Member.Offset % alignof(T) == 0
						&& Metadata->StructAlignment >= alignof(T),
						"wrapper layout mismatch: {}.{}", Metadata->StructName, Member.Name);
				};
				const bool bManaged = Member.Kind == ManagedTexture;
				requiref(bManaged == (Member.ResultAccess != ERHIAccess::None),
					"managed result access invalid: {}.{}", Metadata->StructName, Member.Name);
				const auto CheckDynamic = [&] {
					requiref(Member.Use == ERDGUse::Read && Member.Access == ERHIAccess::None && !Member.bDiscard,
						"declaration semantics invalid: {}.{}", Metadata->StructName, Member.Name);
				};
				const auto CheckView = [&](bool bWrite) {
					const bool bValidUse = bWrite
						? Member.Use == ERDGUse::Write || (Member.Use == ERDGUse::ReadWrite && !Member.bDiscard)
						: Member.Use == ERDGUse::Read && !Member.bDiscard;
					requiref(bValidUse && Member.Access == ERHIAccess::None,
						"shader declaration incompatible: {}.{}", Metadata->StructName, Member.Name);
				};
				switch (Member.Kind)
				{
				case ColorAttachmentBinding:
					CheckWrapper.operator()<FRDGColorAttachmentBinding>();
					CheckDynamic();
					break;
				case DepthStencilAttachmentBinding:
					CheckWrapper.operator()<FRDGDepthStencilAttachmentBinding>();
					CheckDynamic();
					break;
				case TextureAccess:
					CheckWrapper.operator()<FRDGTextureAccess>();
					CheckDynamic();
					break;
				case BufferAccess:
					CheckWrapper.operator()<FRDGBufferAccess>();
					CheckDynamic();
					break;
				case Texture:
					CheckWrapper.operator()<FRDGTextureParameter>();
					break;
				case Buffer:
					CheckWrapper.operator()<FRDGBufferRef>();
					break;
				case ManagedTexture:
					CheckWrapper.operator()<FRDGManagedTextureParameter>();
					break;
				case TextureSRV:
					CheckWrapper.operator()<FRDGTextureSRVRef>();
					CheckView(false);
					break;
				case TextureUAV:
					CheckWrapper.operator()<FRDGTextureUAVRef>();
					CheckView(true);
					break;
				case BufferSRV:
					CheckWrapper.operator()<FRDGBufferSRVRef>();
					CheckView(false);
					break;
				case BufferUAV:
					CheckWrapper.operator()<FRDGBufferUAVRef>();
					CheckView(true);
					break;
				default:
					requiref(false, "invalid resource member kind: {}.{}", Metadata->StructName, Member.Name);
				}
			}
		}
	}

	auto MakeParameterUse(const FRDGParameterMemberMetadata& Member, ERDGPassType PassType) -> FLoweredParameter
	{
		FLoweredParameter Use;
		Use.Kind = GetResourceKind(Member.Kind);
		Use.Use = Member.Use;
		Use.Access = Member.Access;
		if (IsRDGShaderView(Member.Kind))
		{
			const bool bRead = Member.Use == ERDGUse::Read;
			if (PassType == ERDGPassType::Compute)
				Use.Access = bRead ? ERHIAccess::ComputeShaderRead : ERHIAccess::ComputeShaderReadWrite;
			else if (PassType == ERDGPassType::Graphics && Member.Kind != ERDGParameterMemberKind::TextureUAV)
				Use.Access = bRead ? ERHIAccess::GraphicsShaderRead : ERHIAccess::GraphicsShaderReadWrite;
		}
		Use.bDiscard = Member.bDiscard;
		Use.bPassManagedTransition = Member.Kind == ERDGParameterMemberKind::ManagedTexture;
		Use.ResultAccess = Member.ResultAccess;
		Use.Member = &Member;
		return Use;
	}

}

namespace Durin
{
	using namespace RDGPrivate;

	FRDGUniformBufferLayout::FRDGUniformBufferLayout(std::span<const FRDGParameterMemberMetadata> Members,
		ERHIUniformBufferStaticSlot Slot)
	{
		RHI.StaticSlot = Slot;
		for (const auto& Member : Members)
		{
			using enum ERDGParameterMemberKind;
			require(Member.ArraySize == 1);
			if (Member.Kind == UniformConstants)
			{
				require(!Constants);
				Constants = &Member;
				RHI.ConstantBufferSize = Member.ElementSize;
				continue;
			}
			require(Member.Kind == TextureSRV || Member.Kind == BufferSRV || Member.Kind == Sampler);
			Resources.push_back(&Member);
			RHI.Resources.push_back({Member.Kind == TextureSRV ? ERHIBindingType::Texture
				: Member.Kind == BufferSRV ? ERHIBindingType::BufferSRV : ERHIBindingType::Sampler});
		}
	}

	DEFINE_RDG_PARAMETERS(FRenderTargetBindingSlots)

	auto RDGPrivate::ResolveAttachment(const FRDGParameterMemberMetadata& Member, const void* ElementData,
		uint32 Slot) -> FAttachmentAccess
	{
		FAttachmentAccess Result;
		auto& [Use, Secondary] = Result;
		auto ReadAttachment = [&](FLoweredParameter& Out, FRDGTextureRef Texture, FRHITextureSubresourceRange Range,
			ERHIAccess Access, ERHIRenderTargetLoadAction Load, ERHIRenderTargetStoreAction Store) {
			Out = MakeParameterUse(Member, ERDGPassType::Graphics);
			Out.Address = ElementData;
			Out.SetResource(Texture);
			Out.TextureRange = Range;
			Out.bGraphAttachment = true;
			Out.LoadAction = Load;
			if (const auto Policy = NormalizeRDGAttachment(Access, Load, Store))
			{
				Out.Use = Policy->Use;
				Out.Access = Policy->Access;
				Out.bDiscard = Policy->bDiscard;
				Out.bStore = Policy->bStore;
			}
		};
		switch (Member.Kind)
		{
		case ERDGParameterMemberKind::ColorAttachmentBinding:
		{
			const auto& Value = *static_cast<const FRDGColorAttachmentBinding*>(ElementData);
			requiref(Value.Texture || !Value.Resolve.Texture, "Resolve target requires a color source");
			if (!Value.Texture) return {};
			constexpr auto Access = ERHIAccess::ColorAttachmentReadWrite;
			ReadAttachment(Use, Value.Texture, Value.Range, Access, Value.LoadAction, Value.StoreAction);
			Use.ColorSlot = Slot;
			if (Value.Resolve.Texture)
			{
				ReadAttachment(Secondary, Value.Resolve.Texture, Value.Resolve.Range, Access,
					ERHIRenderTargetLoadAction::DontCare, ERHIRenderTargetStoreAction::Store);
				Secondary.ColorSlot = Use.ColorSlot;
			}
			return Result;
		}
		case ERDGParameterMemberKind::DepthStencilAttachmentBinding:
		{
			const auto& Value = *static_cast<const FRDGDepthStencilAttachmentBinding*>(ElementData);
			if (!Value.Texture) return {};
			requiref(Value.Access != ERHIAccess::ColorAttachmentReadWrite, "required access invalid");
			const auto Both = ERHITextureAspect::Depth | ERHITextureAspect::Stencil;
			requiref(Value.Range.Aspects == ERHITextureAspect::Depth || Value.Range.Aspects == Both,
				"texture range invalid: depth attachment requires the depth plane");
			requiref(Value.Range.Aspects == Both || (Value.StencilLoadAction == ERHIRenderTargetLoadAction::DontCare
				&& Value.StencilStoreAction == ERHIRenderTargetStoreAction::DontCare), "Stencil actions require the stencil plane");
			auto Range = Value.Range;
			Range.Aspects = ERHITextureAspect::Depth;
			ReadAttachment(Use, Value.Texture, Range, Value.Access, Value.LoadAction, Value.StoreAction);
			if (Value.Range.Aspects == Both)
			{
				Range.Aspects = ERHITextureAspect::Stencil;
				ReadAttachment(Secondary, Value.Texture, Range, Value.Access, Value.StencilLoadAction, Value.StencilStoreAction);
			}
			return Result;
		}
		default: std::unreachable();
		}
	}

	auto RDGPrivate::ResolveResource(const FRDGParameterMemberMetadata& Member, ERDGPassType PassType, const void* ElementData) -> FLoweredParameter
	{
		FLoweredParameter Use;
		auto Visit = [&]<typename Wrapper>(auto&& ReadWrapper) {
			const auto& Parameter = *static_cast<const Wrapper*>(ElementData);
			if (!RDGPrivate::HasResource(Parameter)) return FLoweredParameter{};
			Use = MakeParameterUse(Member, PassType);
			Use.Address = ElementData;
			ReadWrapper(Parameter);
			return Use;
		};

		auto ReadBufferView = [&](const auto* View) {
			Use.BufferView = View;
			Use.SetResource(View->GetBuffer());
		};
		auto ReadTextureView = [&](const auto& Handle) {
			const auto* View = Handle;
			Use.SetResource(View->Texture);
			Use.TextureView = View;
			Use.TextureRange = View->Range;
		};

		switch (Member.Kind)
		{
		case ERDGParameterMemberKind::TextureAccess:
			return Visit.template operator()<FRDGTextureAccess>(
				[&](const auto& Value) {
					Use.SetResource(Value.Texture);
					Use.TextureRange = Value.Range;
					Use.Use = Value.Use;
					Use.Access = Value.Access;
					Use.bDiscard = Value.bDiscard;
				});
		case ERDGParameterMemberKind::BufferAccess:
			return Visit.template operator()<FRDGBufferAccess>(
				[&](const auto& Value) {
					Use.SetResource(Value.Buffer);
					Use.Use = Value.Use;
					Use.Access = Value.Access;
					Use.bDiscard = Value.bDiscard;
				});
		case ERDGParameterMemberKind::Texture:
			return Visit.template operator()<
				FRDGTextureParameter>([&](const auto& Value) {
					Use.SetResource(Value.Texture);
					Use.TextureRange = Value.Range;
				});
		case ERDGParameterMemberKind::TextureSRV:
			return Visit.template operator()<FRDGTextureSRVRef>(ReadTextureView);
		case ERDGParameterMemberKind::TextureUAV:
			return Visit.template operator()<FRDGTextureUAVRef>(ReadTextureView);
		case ERDGParameterMemberKind::BufferSRV:
			return Visit.template operator()<FRDGBufferSRVRef>(ReadBufferView);
		case ERDGParameterMemberKind::BufferUAV:
			return Visit.template operator()<FRDGBufferUAVRef>(ReadBufferView);
		case ERDGParameterMemberKind::Buffer:
			return Visit.template operator()<
				FRDGBufferRef>([&](const auto& Value) {
					Use.SetResource(Value);
				});
		case ERDGParameterMemberKind::ManagedTexture:
			return Visit.template operator()<
				FRDGManagedTextureParameter>([&](const auto& Value) {
					Use.SetResource(Value.Texture);
					Use.TextureRange = Value.Range;
				});
		default: std::unreachable();
		}
	}

	auto NormalizeRDGAttachment(ERHIAccess Access,
		ERHIRenderTargetLoadAction Load, ERHIRenderTargetStoreAction Store)
		-> std::optional<FRDGAttachmentPolicy>
	{
		if (IsReadOnlyDepthAccess(Access))
		{
			if (Load != ERHIRenderTargetLoadAction::Load || Store != ERHIRenderTargetStoreAction::Store) return std::nullopt;
			return FRDGAttachmentPolicy{ERDGUse::Read, Access, false, true};
		}
		if ((Access != ERHIAccess::ColorAttachmentReadWrite && Access != ERHIAccess::DepthStencilReadWrite)
			|| (Load != ERHIRenderTargetLoadAction::Load && Load != ERHIRenderTargetLoadAction::Clear
				&& Load != ERHIRenderTargetLoadAction::DontCare)
			|| (Store != ERHIRenderTargetStoreAction::Store && Store != ERHIRenderTargetStoreAction::DontCare))
			return std::nullopt;
		return FRDGAttachmentPolicy{Load == ERHIRenderTargetLoadAction::Load ? ERDGUse::ReadWrite : ERDGUse::Write,
			Access, Load != ERHIRenderTargetLoadAction::Load, Store == ERHIRenderTargetStoreAction::Store};
	}

	auto MakeRDGAttachmentLayout(EPixelFormat Format, ERHIAccess Access,
		ERHIRenderTargetLoadAction Load, ERHIRenderTargetStoreAction Store,
		uint8 NumSamples) -> FRHIAttachmentLayout
	{
		const auto Policy = NormalizeRDGAttachment(Access, Load, Store);
		requiref(Policy.has_value(), "Invalid graph attachment policy.");
		return {.Format = Format, .NumSamples = NumSamples, .LoadAction = Load, .StoreAction = Store};
	}

	auto MakeRDGNativeAttachmentBinding(const FRDGAttachmentView& Attachment) -> FRDGNativeAttachmentBinding
	{
		requiref(Attachment.Texture,
			"Native graph binding requires a declared graph attachment boundary.");
		auto Desc = MakeDefaultTextureViewDesc(*Attachment.Texture,
			Attachment.Access == ERHIAccess::ColorAttachmentReadWrite
				? ERHITextureViewUsage::ColorAttachment : ERHITextureViewUsage::DepthStencilAttachment);
		Desc.Range = Attachment.Range;
		requiref(IsTextureViewDescValid(Attachment.Texture, Desc),
			"Graph attachment has an unrepresentable exact native view.");
		FRDGNativeAttachmentBinding Result;
		Result.Texture = Attachment.Texture;
		Result.Range = Desc.Range;
		Result.Access = Attachment.Access;
		Result.Layout = MakeRDGAttachmentLayout(Attachment.Texture->GetFormat(), Attachment.Access,
			Attachment.LoadAction, Attachment.StoreAction, Attachment.Texture->GetNumSamples());
		Result.Layout.StencilLoadAction = Attachment.StencilLoadAction;
		Result.Layout.StencilStoreAction = Attachment.StencilStoreAction;
		Result.ResolveTexture = Attachment.ResolveTexture;
		Result.ResolveRange = Attachment.ResolveRange;
		return Result;
	}

	auto FRDGNativeAttachmentBinding::GetColorLayout() const -> FRHIColorAttachmentLayout
	{
		require(Access == ERHIAccess::ColorAttachmentReadWrite);
		FRHIColorAttachmentLayout Color;
		Color.RenderTarget = Layout;
		if (ResolveTexture)
		{
			Color.bHasResolveTarget = true;
			Color.ResolveTarget = MakeRDGAttachmentLayout(ResolveTexture->GetFormat(), Access,
				ERHIRenderTargetLoadAction::DontCare, ERHIRenderTargetStoreAction::Store, ResolveTexture->GetNumSamples());
		}
		return Color;
	}

	auto FRDGNativeAttachmentBinding::BindColor(FRHIRenderPassInfo& Pass, uint32 Index) const -> void
	{
		requiref(Texture && Index < Pass.RenderTargetLayout.NumColorRenderTargets
			&& Access == ERHIAccess::ColorAttachmentReadWrite
			&& Pass.RenderTargetLayout.ColorAttachments[Index] == GetColorLayout(),
			"Native color attachment does not match its declared graph layout.");
		Pass.ColorRenderTargets[Index] = Texture.GetReference();
		Pass.ColorRenderTargetRanges[Index] = Range;
		Pass.ColorResolveTargets[Index] = ResolveTexture.GetReference();
		if (ResolveTexture) Pass.ColorResolveTargetRanges[Index] = ResolveRange;
		else Pass.ColorResolveTargetRanges[Index].reset();
	}

	auto FRDGNativeAttachmentBinding::BindDepthStencil(FRHIRenderPassInfo& Pass) const -> void
	{
		requiref(Texture && Pass.RenderTargetLayout.bHasDepthStencil
			&& Access != ERHIAccess::ColorAttachmentReadWrite
			&& Pass.RenderTargetLayout.DepthStencilAttachment == Layout
			&& Pass.RenderTargetLayout.DepthStencilAccess == Access,
			"Native depth attachment does not match its declared graph layout.");
		Pass.DepthStencilRenderTarget = Texture.GetReference();
		Pass.DepthStencilRange = Range;
	}

	FRDGParameterLayout::FRDGParameterLayout(const FRDGParametersMetadata* InMetadata,
		uint32 ExpectedSize, uint32 ExpectedAlignment) : Metadata(InMetadata)
	{
		ValidateParameterMetadata(Metadata, ExpectedSize, ExpectedAlignment);

		const auto Flatten = [&](auto&& Self, const FRDGParametersMetadata* Type, uint32 Base) -> void {
			if (Type == FRenderTargetBindingSlots::GetRDGParametersMetadata())
			{
				requiref(RenderTargetsOffset == INDEX_NONE_U32, "Multiple render target slot declarations");
				RenderTargetsOffset = Base;
				return;
			}
			for (const auto& Member : Type->Members)
			{
				const uint32 Offset = Base + Member.Offset;
				using enum ERDGParameterMemberKind;
				if (IsRDGNonResource(Member.Kind)) continue;
				if (Member.Kind == UniformBuffer)
					UniformBuffers.push_back({&Member, Offset});
				else if (Member.Kind == ERDGParameterMemberKind::Nested)
				{
					for (uint32 Index = 0; Index < Member.ArraySize; ++Index)
						Self(Self, Member.NestedParameters, Offset + Index * Member.ElementSize);
				}
				else
				{
					require(Member.Kind != ERDGParameterMemberKind::ColorAttachmentBinding
						&& Member.Kind != ERDGParameterMemberKind::DepthStencilAttachmentBinding);
					auto& Fields = GetResourceKind(Member.Kind) == ERDGResourceKind::Texture ? Textures : Buffers;
					Fields.push_back({&Member, Offset});
				}
			}
		};
		Flatten(Flatten, Metadata, 0);
	}

	static thread_local const FRDGRecordingScope* GExecutingPass = nullptr;

	template<ERDGResourceKind Kind>
	auto TRDGResource<Kind>::GetRHI() const -> FNative*
	{
		requiref(GExecutingPass, "RDG resource access outside pass recording.");
		if constexpr (Kind == ERDGResourceKind::Texture) return GExecutingPass->Resources.GetTexture(this);
		else return GExecutingPass->Resources.GetBuffer(this);
	}

	template auto FRDGTexture::GetRHI() const -> FRHITexture*;
	template auto FRDGBuffer::GetRHI() const -> FRHIBuffer*;

	auto FRDGBufferView::GetRHI() const -> FRHIView*
	{
		return GExecutingPass ? GExecutingPass->Resources.GetDeclaredBufferView(this) : nullptr;
	}

	auto FRDGTextureView::GetRHI() const -> FRHIView*
	{
		return GExecutingPass && GExecutingPass->Resources.DeclaresTextureView(this) ? Native : nullptr;
	}

	auto FRDGTextureView::GetParentRHI() const -> FRHITexture*
	{
		return GExecutingPass && GExecutingPass->Resources.DeclaresTextureView(this) ? Texture->Native : nullptr;
	}

	FRDGRecordingScope::FRDGRecordingScope(
		FRHIComputeCommandList& InCommands, const FRDGPassResources& InResources,
		const FRDGParameterStruct& InParameters, std::string_view InPassName,
		ERDGPassType InPassType)
		: Previous(GExecutingPass), Commands(InCommands), Resources(InResources), Parameters(InParameters),
		  PassName(InPassName), PassType(InPassType)
	{
		Resources.ApplyStaticUniformBuffers(InCommands);
		GExecutingPass = this;
	}

	auto FRDGUniformBufferRef::GetContents() const -> const void*
	{
		return Uniform ? Uniform->Parameters.GetContents() : nullptr;
	}

	auto FRDGUniformBufferRef::GetRHI() const -> FRHIUniformBuffer*
	{
		return Uniform && GExecutingPass ? GExecutingPass->Resources.GetDeclaredUniformBuffer(Uniform) : nullptr;
	}

	// Render-thread dispatch can outlive its caller. The graph owns pass parameters and names.
	namespace
	{
		// Graphs may be submitted from independent command list executors. Only the
		// tail updates are serialized. Recordings never depend on earlier graphs.
		std::mutex AsyncTaskMutex;
		Tasks::FTask LastAsyncExecute;
		Tasks::FTask LastAsyncDelete;

		void AppendExecution(const Tasks::FTask& Execution)
		{
			std::lock_guard Lock(AsyncTaskMutex);
			if (LastAsyncExecute.IsCompleted())
			{
				LastAsyncExecute = Execution;
				return;
			}
			Tasks::FTaskEvent Join("RDG.AsyncExecute");
			Join.AddPrerequisites(Tasks::Prerequisites(LastAsyncExecute, Execution));
			Join.Trigger();
			LastAsyncExecute = Join;
		}
	}

	FRDGBuilder::~FRDGBuilder()
	{
		if (State->Lifecycle != ERDGBuilderState::Recorded)
		{
			// Abandoned setup can still reference the builder itself.
			WaitForParallelSetupTasks(ERDGSetupTaskWaitPoint::Execute);
			return;
		}
		// Parallel graphs also offload destruction when all recording was awaited.
		if (!State->bParallelExecute && !State->AsyncExecute.IsValid()) return;
		if (!IsTaskSchedulerRunning())
		{
			if (!State->AsyncExecute.IsCompleted()) WaitForParallelRecording(State->AsyncExecute);
			return;
		}
		std::lock_guard Lock(AsyncTaskMutex);
		auto Dependencies = Tasks::Prerequisites(LastAsyncDelete, State->AsyncExecute);
		LastAsyncDelete = Tasks::Launch("RDG.AsyncDelete", [Storage = std::move(State)]() mutable {
			// Release inside the task, before its completion becomes observable.
			Storage.reset();
		}, Dependencies);
	}

	void FRDGBuilder::FinishAsyncRecording()
	{
		if (!IsTaskSchedulerRunning())
		{
			for (auto& Recording : State->Execution.Recordings) Recording.Publish();
			return;
		}
		Tasks::FTaskEvent Done("RDG.GraphExecute");
		for (auto& Recording : State->Execution.Recordings)
		{
			if (!Recording.Publications.empty())
			{
				auto Completion = Tasks::Launch("RDG.Publish", [Callbacks = std::exchange(Recording.Publications, {})]() mutable {
					for (auto& Publish : Callbacks) Publish();
					Callbacks.clear();
				}, Recording.Readers);
				Recording.Readers.assign(1, Completion);
			}
			Done.AddPrerequisites(Recording.Readers);
		}
		Done.Trigger();
		State->AsyncExecute = Done;
		AppendExecution(Done);
	}

	auto FRDGBuilder::LaunchParallelRecording(const char* Name, const FRHICommandListBase& Parent,
		FRHISubCommandList& Child, TMoveOnlyFunction<void(FRHISubCommandList&)> Record,
		std::span<const Tasks::FTask> Prerequisites) -> Tasks::FTask
	{
		// An unrelated native parent inside a callback has no graph bindings to inherit.
		const auto* Pass = GExecutingPass && &GExecutingPass->Commands == &Parent ? GExecutingPass : nullptr;
		requiref(!Pass || Pass->Recording, "Only immediate RDG passes can launch child recordings.");
		// Reserve the graph's handle before a worker can borrow its parameters.
		auto* Pending = Pass ? &Pass->Recording->Readers : nullptr;
		if (Pending) Pending->emplace_back();
		auto Task = Tasks::Launch(Name, [Graph = Pass ? &Pass->Resources.Graph : nullptr,
			Index = Pass ? Pass->Resources.PassIndex : 0u, Parameters = Pass ? &Pass->Parameters : nullptr,
			PassName = Pass ? Pass->PassName : std::string_view{}, Type = Pass ? Pass->PassType : ERDGPassType::Graphics,
			Writer = Child.AcquireWriter(), Record = std::move(Record)]() mutable {
			auto& Recorder = Writer.Get();
			if (Graph)
			{
				const FRDGPassResources Resources(*Graph, Index);
				FRDGRecordingScope Scope(Recorder, Resources, *Parameters, PassName, Type);
				Record(Recorder);
			}
			else
			{
				TGuardValue<const FRDGRecordingScope*> Scope(GExecutingPass, nullptr);
				Record(Recorder);
			}
		}, Prerequisites);
		if (Pending) Pending->back() = Task;
		else if (!Task.IsCompleted()) AppendExecution(Task);
		return Task;
	}

	void FRDGBuilder::AddDispatchCompletion(FRHICommandListImmediate& Parent, TMoveOnlyFunction<void()> Publish)
	{
		const auto& Scope = FRDGRecordingScope::ForCommandList(Parent);
		require(Scope.Recording && Publish);
		Scope.Recording->Publications.push_back(std::move(Publish));
	}

	void FRDGBuilder::WaitForParallelRecording(const Tasks::FTask& Task)
	{
		if (IsInRenderingThread())
			require(Private::FTaskRuntimeAccess::WaitWithNamedThreadSupport(Task,
				std::numeric_limits<double>::infinity(), Tasks::ETaskThread::RenderThread_Local));
		else require(Task.Wait());
	}

	void FRDGPassRecording::Drain()
	{
		for (const auto& Task : Readers)
			if (!Task.IsCompleted()) FRDGBuilder::WaitForParallelRecording(Task);
		Readers.clear();
	}

	void FRDGPassRecording::Publish()
	{
		Drain();
		for (auto& Callback : std::exchange(Publications, {})) Callback();
	}

	void FRDGBuilder::WaitForPassRecording(FRDGPassHandle Pass)
	{
		require(Pass.Owner == State->Owner && Pass.Index < State->Passes.size());
		auto& Dispatches = State->Execution.Recordings;
		const auto It = std::ranges::find(Dispatches, Pass.Index, &FRDGPassRecording::DeclarationIndex);
		if (It != Dispatches.end()) It->Publish();
	}

	auto FRDGBuilder::GetAsyncExecuteTask() -> Tasks::FTask
	{
		std::lock_guard Lock(AsyncTaskMutex);
		return LastAsyncExecute;
	}

	auto FRDGBuilder::GetAsyncDeleteTask() -> Tasks::FTask
	{
		std::lock_guard Lock(AsyncTaskMutex);
		return LastAsyncDelete;
	}

	void FRDGBuilder::WaitForAsyncExecuteTask()
	{
		if (auto Task = GetAsyncExecuteTask(); Task.IsValid()) WaitForParallelRecording(Task);
		std::lock_guard Lock(AsyncTaskMutex);
		if (LastAsyncExecute.IsCompleted()) LastAsyncExecute = {};
	}

	void FRDGBuilder::WaitForAsyncDeleteTask()
	{
		if (auto Task = GetAsyncDeleteTask(); Task.IsValid()) WaitForParallelRecording(Task);
		std::lock_guard Lock(AsyncTaskMutex);
		if (LastAsyncDelete.IsCompleted()) LastAsyncDelete = {};
	}

	FRDGRecordingScope::~FRDGRecordingScope()
	{
		GExecutingPass = Previous;
	}

	auto FRDGRecordingScope::FindForCommandList(const FRHICommandListBase& Commands) -> const FRDGRecordingScope*
	{
		requiref(!GExecutingPass || &GExecutingPass->Commands == &Commands, "RDG shader binding requires the executing pass command list.");
		return GExecutingPass;
	}

	auto FRDGRecordingScope::ForCommandList(const FRHICommandListBase& Commands) -> const FRDGRecordingScope&
	{
		requiref(FindForCommandList(Commands), "RDG shader binding requires the executing pass command list.");
		return *GExecutingPass;
	}

	void FRDGRecordingScope::ValidateShaderParameters(
		const void* Data, const FRDGParametersMetadata* InMetadata) const
	{
		requiref(Data == Parameters.GetContents() && InMetadata == Parameters.GetMetadata(),
			"Render graph pass '{}' attempted composed shader submission from a "
			"copied or foreign parameter object.", PassName);
	}

}
