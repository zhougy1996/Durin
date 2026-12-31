#include "RDGBuilderInternal.h"
#include "RDGRecordingScope.h"
#include "Shader/ShaderParameterTraversal.h"
#include "RDG/RDGParameterStruct.h"
#include "DynamicRHI.h"
#include "Profiling/Profiling.h"

namespace Durin
{
	using namespace RDGPrivate;

	auto FRenderTargetBindingSlots::GetStructMetadata() -> const FShaderParametersMetadata*
	{
		static const std::array Members{FShaderParameterMemberMetadata{
			.Name = "RenderTargets", .Size = sizeof(FRenderTargetBindingSlots), .Type = EShaderParameterType::RenderTargetBindingSlots}};
		static const auto Metadata = MakeInlineShaderParametersMetadata<FRenderTargetBindingSlots>("FRenderTargetBindingSlots", Members);
		return &Metadata;
	}

	static bool IsValidAttachment(ERHIAccess Access, ERHIRenderTargetLoadAction Load, ERHIRenderTargetStoreAction Store)
	{
		if (IsReadOnlyDepthAccess(Access))
			return Load == ERHIRenderTargetLoadAction::Load && Store == ERHIRenderTargetStoreAction::Store;
		return (Access == ERHIAccess::ColorAttachmentReadWrite || Access == ERHIAccess::DepthStencilReadWrite)
			&& (Load == ERHIRenderTargetLoadAction::Load || Load == ERHIRenderTargetLoadAction::Clear
				|| Load == ERHIRenderTargetLoadAction::DontCare)
			&& (Store == ERHIRenderTargetStoreAction::Store || Store == ERHIRenderTargetStoreAction::DontCare);
	}

	static void ReadAttachment(const void* Address, FLoweredParameter& Out, FRDGTextureRef Texture,
		FRHITextureSubresourceRange Range, ERHIAccess Access, ERHIRenderTargetLoadAction Load, ERHIRenderTargetStoreAction Store)
	{
		requiref(Range.NumMips == 1 && Range.NumArrayLayers == 1
			&& (Access != ERHIAccess::ColorAttachmentReadWrite || Range.Aspects == ERHITextureAspect::Color),
			"texture range invalid");
		Out.Address = Address;
		Out.SetResource(Texture);
		Out.TextureRange = Range;
		Out.LoadAction = Load;
		Out.StoreAction = Store;
		Out.Access = IsValidAttachment(Access, Load, Store) ? Access : ERHIAccess::None;
		Out.bDiscard = Load != ERHIRenderTargetLoadAction::Load;
	}

	auto RDGPrivate::ResolveAttachment(const FRDGColorAttachmentBinding& Value, uint32 Slot) -> FAttachmentAccess
	{
		FAttachmentAccess Result;
		auto& [Use, Secondary] = Result;
		requiref(Value.Texture || !Value.Resolve.Texture, "Resolve target requires a color source");
		if (!Value.Texture) return {};
		constexpr auto Access = ERHIAccess::ColorAttachmentReadWrite;
		ReadAttachment(&Value, Use, Value.Texture, Value.Range, Access, Value.LoadAction, Value.StoreAction);
		Use.ColorSlot = Slot;
		if (Value.Resolve.Texture)
		{
			ReadAttachment(&Value, Secondary, Value.Resolve.Texture, Value.Resolve.Range, Access,
				ERHIRenderTargetLoadAction::DontCare, ERHIRenderTargetStoreAction::Store);
			Secondary.ColorSlot = Use.ColorSlot;
		}
		return Result;
	}

	auto RDGPrivate::ResolveAttachment(const FRDGDepthStencilAttachmentBinding& Value) -> FAttachmentAccess
	{
		FAttachmentAccess Result;
		auto& [Use, Secondary] = Result;
		if (!Value.Texture) return {};
		requiref(Value.Access != ERHIAccess::ColorAttachmentReadWrite, "required access invalid");
		const auto Both = ERHITextureAspect::Depth | ERHITextureAspect::Stencil;
		requiref(Value.Range.Aspects == ERHITextureAspect::Depth || Value.Range.Aspects == Both,
			"texture range invalid: depth attachment requires the depth plane");
		requiref(Value.Range.Aspects == Both || (Value.StencilLoadAction == ERHIRenderTargetLoadAction::DontCare
			&& Value.StencilStoreAction == ERHIRenderTargetStoreAction::DontCare), "Stencil actions require the stencil plane");
		auto Range = Value.Range;
		Range.Aspects = ERHITextureAspect::Depth;
		ReadAttachment(&Value, Use, Value.Texture, Range, Value.Access, Value.LoadAction, Value.StoreAction);
		if (Value.Range.Aspects == Both)
		{
			Range.Aspects = ERHITextureAspect::Stencil;
			ReadAttachment(&Value, Secondary, Value.Texture, Range, Value.Access, Value.StencilLoadAction, Value.StencilStoreAction);
		}
		return Result;
	}

	auto RDGPrivate::ResolveResource(const FRDGParameterField& Field, ERDGAccessDomain PassType, const void* ElementData) -> FLoweredParameter
	{
		using enum EShaderParameterType;
		const auto Type = Field.Type;
		FLoweredParameter Use;
		Use.Kind = IsGraphBuffer(Type) ? ERDGResourceKind::Buffer : ERDGResourceKind::Texture;
		Use.Access = Field.Access;
		Use.bDiscard = Field.bDiscard;
		if (IsGraphView(Type))
		{
			const bool bRead = Type == GraphTexture || Type == GraphBufferSRV || Type == GraphTexelBufferSRV;
			if (PassType == ERDGAccessDomain::Compute)
				Use.Access = bRead ? ERHIAccess::ComputeShaderRead : ERHIAccess::ComputeShaderReadWrite;
			else if (PassType == ERDGAccessDomain::Graphics && Type != GraphStorageImage)
				Use.Access = bRead ? ERHIAccess::GraphicsShaderRead : ERHIAccess::GraphicsShaderReadWrite;
		}
		if (!ElementData) return Use;
		auto Visit = [&]<typename Wrapper>(auto&& ReadWrapper) {
			const auto& Parameter = *static_cast<const Wrapper*>(ElementData);
			if (!RDGPrivate::HasResource(Parameter)) return Use;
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

		switch (Type)
		{
		case TextureAccess:
			return Visit.template operator()<FRDGTextureAccess>(
				[&](const auto& Parameter) {
					Use.SetResource(Parameter.Texture);
					Use.TextureRange = Parameter.Range;
					Use.Access = Parameter.Access;
					Use.bDiscard = Parameter.bDiscard;
				});
		case BufferAccess:
			return Visit.template operator()<FRDGBufferAccess>(
				[&](const auto& Parameter) {
					Use.SetResource(Parameter.Buffer);
					Use.Access = Parameter.Access;
					Use.bDiscard = Parameter.bDiscard;
				});
		case DirectTexture:
			return Visit.template operator()<FRDGTextureParameter>([&](const auto& Parameter) {
				Use.SetResource(Parameter.Texture);
				Use.TextureRange = Parameter.Range;
			});
		case GraphTexture:
			return Visit.template operator()<FRDGTextureSRVRef>(ReadTextureView);
		case GraphStorageImage:
			return Visit.template operator()<FRDGTextureUAVRef>(ReadTextureView);
		case GraphTexelBufferSRV:
		case GraphBufferSRV:
			return Visit.template operator()<FRDGBufferSRVRef>(ReadBufferView);
		case GraphTexelBufferUAV:
		case GraphBufferUAV:
			return Visit.template operator()<FRDGBufferUAVRef>(ReadBufferView);
		case DirectBuffer:
			return Visit.template operator()<FRDGBufferRef>([&](const auto& Parameter) {
				Use.SetResource(Parameter);
			});
		default: std::unreachable();
		}
	}

	auto MakeRDGAttachmentLayout(EPixelFormat Format, ERHIAccess Access,
		ERHIRenderTargetLoadAction Load, ERHIRenderTargetStoreAction Store,
		uint8 NumSamples) -> FRHIAttachmentLayout
	{
		requiref(IsValidAttachment(Access, Load, Store), "Invalid graph attachment policy.");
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

	FRDGParameterLayout::FRDGParameterLayout(const FShaderParametersMetadata* InMetadata,
		uint32 ExpectedSize, uint32 ExpectedAlignment) : Metadata(InMetadata)
	{
		require(Metadata && Metadata->StructSize == ExpectedSize && Metadata->StructAlignment == ExpectedAlignment);
		std::unique_ptr<FUniformData> Native;
		if (Metadata->UniformSlot)
		{
			Native = std::make_unique<FUniformData>();
			Native->RHI.StaticSlot = *Metadata->UniformSlot;
			require(Native->RHI.StaticSlot <= ERHIUniformBufferStaticSlot::Count);
		}
		const auto Collect = [&](const FShaderParameterMemberMetadata& Member, uint32 Offset, auto)
			-> std::expected<void, std::string> {
			using enum EShaderParameterType;
			const auto Type = Member.Type;
			if (Native)
			{
				if (Member.ArraySize != 1) return std::unexpected("Uniform resource arrays are unsupported");
				if (Type == UniformConstants)
				{
					if (Native->RHI.ConstantBufferSize) return std::unexpected("Multiple uniform constant blocks");
					Native->ConstantsOffset = Offset;
					Native->RHI.ConstantBufferSize = Member.Size;
					return {};
				}
				if (Type != GraphTexture && Type != GraphBufferSRV && Type != GraphTexelBufferSRV && Type != Sampler)
					return std::unexpected("Unsupported uniform resource");
				Native->ResourceOffsets.push_back(Offset);
				Native->RHI.Resources.push_back({GetBindingType(Type)});
			}
			if (Type == RenderTargetBindingSlots)
			{
				if (RenderTargetsOffset != INDEX_NONE_U32) return std::unexpected("Multiple render target slot declarations");
				RenderTargetsOffset = Offset;
			}
			else if (Type == GraphUniformBuffer) UniformBufferOffsets.push_back(Offset);
			else if (IsGraphTexture(Type)) Textures.emplace_back(Member, Offset);
			else if (IsGraphBuffer(Type)) Buffers.emplace_back(Member, Offset);
			return {};
		};
		const auto Result = Private::VisitParameterMembers(*Metadata, [](const auto&) { return true; }, Collect);
		if (!Result) requiref(false, "Invalid RDG parameter layout: {}", Result.error());
		Uniform = std::move(Native);
		std::ranges::sort(Textures, {}, &FRDGParameterField::Offset);
		std::ranges::sort(Buffers, {}, &FRDGParameterField::Offset);
	}

#if DO_CHECK
	template<ERDGResourceKind Kind>
	auto TRDGResource<Kind>::GetRHI() const -> FNative*
	{
		const auto& Pass = FRDGRecordingScope::GetPass();
		if constexpr (Kind == ERDGResourceKind::Texture)
		{
			checkf(std::ranges::contains(Pass.TextureStates, this, &FRDGPass::FTextureState::Texture),
				"Render graph pass '{}' accessed undeclared texture.", Pass.Event.GetName());
		}
		else
		{
			checkf(std::ranges::contains(Pass.BufferStates, this, &FRDGPass::FBufferState::Buffer),
				"Render graph pass '{}' accessed undeclared buffer.", Pass.Event.GetName());
		}
		check(ResourceRHI);
		return ResourceRHI;
	}

	template auto FRDGTexture::GetRHI() const -> FRHITexture*;
	template auto FRDGBuffer::GetRHI() const -> FRHIBuffer*;

	auto FRDGBufferView::GetRHI() const -> FRHIView*
	{
		const auto& Pass = FRDGRecordingScope::GetPass();
		checkf(std::ranges::contains(Pass.BufferViews, this),
			"Render graph pass '{}' accessed undeclared buffer view.", Pass.Event.GetName());
		return ViewRHI;
	}

	auto FRDGTextureView::GetRHI() const -> FRHIView*
	{
		const auto& Pass = FRDGRecordingScope::GetPass();
		checkf(std::ranges::contains(Pass.TextureViews, this),
			"Render graph pass '{}' accessed undeclared texture view.", Pass.Event.GetName());
		return ViewRHI;
	}
#endif

	auto FRDGUniformBufferRef::GetContents() const -> const void*
	{
		return Uniform ? Uniform->Parameters.GetContents() : nullptr;
	}

	auto FRDGUniformBufferRef::GetRHI() const -> FRHIUniformBuffer*
	{
		if (!Uniform) return nullptr;
#if DO_CHECK
		const auto& Pass = FRDGRecordingScope::GetPass();
		checkf(std::ranges::contains(Pass.UniformBuffers, Uniform),
			"Render graph pass '{}' accessed undeclared uniform buffer.", Pass.Event.GetName());
#endif
		return Uniform->Native.GetReference();
	}

	FRDGBuilder::~FRDGBuilder()
	{
		// Abandoned setup can still reference the builder itself.
		if (State->Lifecycle == ERDGBuilderState::Building) WaitForSetupTasks();
	}
}
