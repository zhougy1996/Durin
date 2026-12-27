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
			std::vector<std::string_view> ShaderBindingNames;
			MemberNames.reserve(Metadata->Members.size());
			ShaderBindingNames.reserve(Metadata->Members.size());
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

				if (Member.Kind == ERDGParameterMemberKind::Opaque) continue;

				if (Member.bShaderBinding)
				{
					requiref(Member.ShaderBindingName != nullptr
						&& Member.ShaderBindingName[0] != '\0',
						"shader binding name empty: {}.{}", Metadata->StructName, Member.Name);
					requiref(!std::ranges::contains(ShaderBindingNames,
						Member.ShaderBindingName),
						"shader binding duplicate: {}.{}", Metadata->StructName, Member.Name);
					ShaderBindingNames.emplace_back(Member.ShaderBindingName);
				}
				else
				{
					requiref(Member.ShaderBindingName == nullptr,
						"shader binding authority missing: {}.{}", Metadata->StructName, Member.Name);
				}

				if (Member.Kind == ERDGParameterMemberKind::Nested)
				{
					requiref(Member.NestedParameters != nullptr
						&& (Member.ReadUniform || Member.ElementSize == Member.NestedParameters->StructSize),
						"nested metadata invalid: {}.{}", Metadata->StructName, Member.Name);
					const auto Alignment = Member.ReadUniform ? alignof(void*) : Member.NestedParameters->StructAlignment;
					requiref(Alignment && Metadata->StructAlignment >= Alignment && Member.Offset % Alignment == 0,
						"nested alignment invalid: {}.{}", Metadata->StructName, Member.Name);
					requiref(!Member.bShaderBinding || (Member.ReadUniform && Member.NestedParameters->bResourceUniformBuffer
						&& Member.ShaderBindingType == ERHIBindingType::UniformBuffer),
						"uniform buffer shader binding invalid: {}.{}", Metadata->StructName, Member.Name);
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
				switch (Member.Kind)
				{
				case ERDGParameterMemberKind::ColorAttachmentBinding:
					CheckWrapper.operator()<FRDGColorAttachmentBinding>();
					break;
				case ERDGParameterMemberKind::DepthStencilAttachmentBinding:
					CheckWrapper.operator()<FRDGDepthStencilAttachmentBinding>();
					break;
				case ERDGParameterMemberKind::TextureAccess:
					CheckWrapper.operator()<FRDGTextureAccess>();
					break;
				case ERDGParameterMemberKind::BufferAccess:
					CheckWrapper.operator()<FRDGBufferAccess>();
					break;
				case ERDGParameterMemberKind::Texture:
					CheckWrapper.operator()<FRDGTextureParameter>();
					break;
				case ERDGParameterMemberKind::TextureSRV:
					CheckWrapper.operator()<FRDGTextureSRVRef>();
					break;
				case ERDGParameterMemberKind::TextureUAV:
					CheckWrapper.operator()<FRDGTextureUAVRef>();
					break;
				case ERDGParameterMemberKind::BufferSRV:
					CheckWrapper.operator()<FRDGBufferSRVRef>();
					break;
				case ERDGParameterMemberKind::BufferUAV:
					CheckWrapper.operator()<FRDGBufferUAVRef>();
					break;
				case ERDGParameterMemberKind::Buffer:
					CheckWrapper.operator()<FRDGBufferParameter>();
					break;
				case ERDGParameterMemberKind::ManagedTexture:
					CheckWrapper.operator()<FRDGManagedTextureParameter>();
					break;
				case ERDGParameterMemberKind::Opaque:
				case ERDGParameterMemberKind::Nested: std::unreachable();
				}
				const bool bTextureKind = Member.ResourceKind
					== ERDGResourceKind::Texture;
				const bool bBufferKind = Member.ResourceKind
					== ERDGResourceKind::Buffer;
				bool bShapeValid = false;
				switch (Member.Kind)
				{
				case ERDGParameterMemberKind::TextureAccess:
				case ERDGParameterMemberKind::BufferAccess:
				case ERDGParameterMemberKind::ColorAttachmentBinding:
				case ERDGParameterMemberKind::DepthStencilAttachmentBinding:
					bShapeValid = (Member.Kind != ERDGParameterMemberKind::BufferAccess
						? bTextureKind && Member.RangeKind == ERDGParameterRangeKind::TextureSubresource
						: bBufferKind && Member.RangeKind == ERDGParameterRangeKind::BufferBytes)
						&& Member.Use == ERDGUse::Read && Member.Access == ERHIAccess::None
						&& !Member.bDiscard && !Member.bPassManagedTransition
						&& Member.ResultAccess == ERHIAccess::None;
					break;
				case ERDGParameterMemberKind::Texture:
					bShapeValid = bTextureKind
						&& Member.RangeKind == ERDGParameterRangeKind::TextureSubresource
						&& !Member.bPassManagedTransition
						&& Member.ResultAccess == ERHIAccess::None;
					break;
				case ERDGParameterMemberKind::TextureSRV:
				case ERDGParameterMemberKind::TextureUAV:
					bShapeValid = bTextureKind
						&& Member.RangeKind == ERDGParameterRangeKind::TextureSubresource
						&& !Member.bPassManagedTransition && Member.ResultAccess == ERHIAccess::None
						&& Member.bShaderBinding;
					if (Member.Kind == ERDGParameterMemberKind::TextureSRV)
						bShapeValid = bShapeValid && Member.Use == ERDGUse::Read && !Member.bDiscard
							&& (Member.Access == ERHIAccess::GraphicsShaderRead
								|| Member.Access == ERHIAccess::ComputeShaderRead)
							&& Member.ShaderBindingType == ERHIBindingType::Texture;
					else
						bShapeValid = bShapeValid && (Member.Use == ERDGUse::Write
							|| (Member.Use == ERDGUse::ReadWrite && !Member.bDiscard))
							&& Member.Access == ERHIAccess::ComputeShaderReadWrite
							&& Member.ShaderBindingType == ERHIBindingType::StorageImage;
					break;
				case ERDGParameterMemberKind::BufferSRV:
				case ERDGParameterMemberKind::BufferUAV:
					bShapeValid = bBufferKind && Member.RangeKind == ERDGParameterRangeKind::BufferBytes
						&& Member.bShaderBinding && IsBufferBinding(Member.ShaderBindingType)
						&& IsBufferUAVBinding(Member.ShaderBindingType) == (Member.Kind == ERDGParameterMemberKind::BufferUAV)
						&& !Member.bPassManagedTransition && Member.ResultAccess == ERHIAccess::None
						&& (Member.Kind == ERDGParameterMemberKind::BufferSRV
							? Member.Use == ERDGUse::Read && !Member.bDiscard
								&& (Member.Access == ERHIAccess::ComputeShaderRead || Member.Access == ERHIAccess::GraphicsShaderRead)
							: (Member.Use == ERDGUse::Write || (Member.Use == ERDGUse::ReadWrite && !Member.bDiscard))
								&& (Member.Access == ERHIAccess::ComputeShaderReadWrite || Member.Access == ERHIAccess::GraphicsShaderReadWrite));
					break;
				case ERDGParameterMemberKind::Buffer:
					bShapeValid = bBufferKind
						&& Member.RangeKind == ERDGParameterRangeKind::BufferBytes
						&& !Member.bPassManagedTransition
						&& Member.ResultAccess == ERHIAccess::None;
					break;
				case ERDGParameterMemberKind::ManagedTexture:
					bShapeValid = bTextureKind
						&& Member.RangeKind == ERDGParameterRangeKind::TextureSubresource
						&& Member.bPassManagedTransition
						&& Member.ResultAccess != ERHIAccess::None;
					break;
				case ERDGParameterMemberKind::Opaque:
				case ERDGParameterMemberKind::Nested: std::unreachable();
				}
				requiref(bShapeValid,
					"declaration semantics invalid: {}.{}", Metadata->StructName, Member.Name);

				if (Member.bShaderBinding)
				{
					const bool bInstanceAccess = Member.Kind == ERDGParameterMemberKind::TextureAccess
						|| Member.Kind == ERDGParameterMemberKind::BufferAccess;
					const bool bTextureBinding = (Member.Kind
						== ERDGParameterMemberKind::Texture
						|| Member.Kind == ERDGParameterMemberKind::TextureSRV
						|| Member.Kind == ERDGParameterMemberKind::TextureUAV
						|| Member.Kind == ERDGParameterMemberKind::TextureAccess)
						&& (Member.ShaderBindingType == ERHIBindingType::Texture
							|| Member.ShaderBindingType
								== ERHIBindingType::StorageImage);
					const bool bBufferBinding = (Member.Kind
						== ERDGParameterMemberKind::Buffer
						|| Member.Kind == ERDGParameterMemberKind::BufferSRV
						|| Member.Kind == ERDGParameterMemberKind::BufferUAV
						|| Member.Kind == ERDGParameterMemberKind::BufferAccess)
						&& IsBufferBinding(Member.ShaderBindingType);
					const bool bUav = Member.ShaderBindingType
						== ERHIBindingType::StorageImage
						|| IsBufferUAVBinding(Member.ShaderBindingType);
					const ERHIAccess ShaderRead = ERHIAccess::GraphicsShaderRead
						| ERHIAccess::ComputeShaderRead;
					const ERHIAccess ShaderReadWrite =
						ERHIAccess::GraphicsShaderReadWrite
						| ERHIAccess::ComputeShaderReadWrite;
					const bool bAccessCompatible = bUav
						? Member.Use != ERDGUse::Read
							&& EnumHasAnyFlags(Member.Access, ShaderReadWrite)
						: Member.Use != ERDGUse::Write
							&& EnumHasAnyFlags(Member.Access,
								ShaderRead | ShaderReadWrite);
					requiref((bTextureBinding || bBufferBinding)
						&& (bInstanceAccess || bAccessCompatible),
						"shader declaration incompatible: {}.{}", Metadata->StructName, Member.Name);
				}
			}
		}

		auto ValidateShaderCompositionMetadata(
			const FRDGParametersMetadata* Metadata)
			-> void
		{
			std::vector<std::pair<std::string_view, std::string>> Bindings;
			std::function<void(const FRDGParametersMetadata*,
				const std::string&)> Traverse;
			Traverse = [&](const FRDGParametersMetadata* StructMetadata,
				const std::string& ParentPath) -> void {
				for (const auto& Member : StructMetadata->Members)
				{
					const std::string Path = ParentPath.empty()
						? std::string(StructMetadata->StructName) + "." + Member.Name
						: ParentPath + "." + Member.Name;
					if (Member.Kind == ERDGParameterMemberKind::Nested && !Member.ReadUniform)
					{
						Traverse(Member.NestedParameters, Path);
						continue;
					}
					if (!Member.bShaderBinding) continue;
					const auto Existing = std::ranges::find_if(Bindings,
						[&](const auto& Binding) {
							return Binding.first == Member.ShaderBindingName;
						});
					requiref(Existing == Bindings.end(),
						"nested shader binding duplicate: struct-name={} member-name={} other-member-name={} binding-name={}",
						Metadata->StructName, Path, Existing->second, Member.ShaderBindingName);
					Bindings.emplace_back(Member.ShaderBindingName, Path);
				}
			};
			Traverse(Metadata, {});
		}
	}

	auto MakeParameterUse(const FRDGParameterMemberMetadata& Member) -> FLoweredParameter
	{
		FLoweredParameter Use;
		Use.Kind = Member.ResourceKind;
		Use.Use = Member.Use;
		Use.Access = Member.Access;
		Use.bDiscard = Member.bDiscard;
		Use.bPassManagedTransition = Member.bPassManagedTransition;
		Use.ResultAccess = Member.ResultAccess;
		Use.Member = &Member;
		return Use;
	}

}

namespace Durin
{
	using namespace RDGPrivate;

	DEFINE_RDG_PARAMETERS(FRenderTargetBindingSlots)

	auto RDGPrivate::ResolveAttachment(const FRDGParameterMemberMetadata& Member, const void* ElementData,
		uint32 Slot) -> FAttachmentAccess
	{
		FAttachmentAccess Result;
		auto& [Use, Secondary] = Result;
		auto ReadAttachment = [&](FLoweredParameter& Out, FRDGTextureRef Texture, FRHITextureSubresourceRange Range,
			ERHIAccess Access, ERHIRenderTargetLoadAction Load, ERHIRenderTargetStoreAction Store) {
			Out = MakeParameterUse(Member);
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

	auto RDGPrivate::ResolveResource(const FRDGParameterMemberMetadata& Member, const void* ElementData) -> FLoweredParameter
	{
		FLoweredParameter Use;
		auto Visit = [&]<typename Wrapper>(auto&& ReadWrapper) {
			const auto& Parameter = *static_cast<const Wrapper*>(ElementData);
			if (!RDGPrivate::HasResource(Parameter)) return FLoweredParameter{};
			Use = MakeParameterUse(Member);
			Use.Address = ElementData;
			ReadWrapper(Parameter);
			return Use;
		};

		auto ReadBufferView = [&](const auto* View) {
			Use.BufferView = View;
			Use.SetResource(View->GetBuffer());
			Use.BufferBinding = *View;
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
					Use.SetResource(Value.Binding.GetBuffer());
					Use.BufferBinding = Value.Binding;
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
				FRDGBufferParameter>([&](const auto& Value) {
					Use.SetResource(Value.GetBuffer());
					Use.BufferBinding = Value;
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
		ValidateShaderCompositionMetadata(Metadata);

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
				if (Member.Kind == ERDGParameterMemberKind::Opaque) continue;
				if (Member.ReadUniform)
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
					auto& Fields = Member.ResourceKind == ERDGResourceKind::Texture ? Textures : Buffers;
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

	auto RDGPrivate::GetUniformBufferRHI(const void* Data) -> FRHIUniformBuffer*
	{
		return GExecutingPass ? GExecutingPass->Resources.GetDeclaredUniformBuffer(Data) : nullptr;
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

	auto FRDGRecordingScope::GetShaderParameterLayout(
		const void* Data, const FRDGParametersMetadata* InMetadata) const
		-> const FRDGParameterLayout&
	{
		requiref(Data == Parameters.GetContents() && InMetadata == Parameters.GetMetadata(),
			"Render graph pass '{}' attempted composed shader submission from a "
			"copied or foreign parameter object.", PassName);
		return Parameters.GetLayout();
	}

}
