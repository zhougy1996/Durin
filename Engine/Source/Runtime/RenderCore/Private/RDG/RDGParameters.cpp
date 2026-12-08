#include "RDGBuilderInternal.h"
#include "RDG/RDGParameterStruct.h"
#include "Templates/GuardValue.h"
#include "DynamicRHI.h"

namespace Durin::RDGPrivate
{
	namespace
	{
		// Standard-layout members start at the aligned end of the previous member.
		auto AlignedEnd(uint64 End, uint32 Alignment) -> uint64;
		auto ValidateParameterMetadata(
			const FRDGParametersMetadata* Metadata,
			uint32 ExpectedSize, uint32 ExpectedAlignment,
			uint32 Depth = 0) -> void;
		auto ValidateShaderCompositionMetadata(
			const FRDGParametersMetadata* Metadata)
			-> void;

		auto AlignedEnd(uint64 End, uint32 Alignment) -> uint64
		{
			if (Alignment <= 1) return End;
			return (End + Alignment - 1) / Alignment * Alignment;
		}

		auto ValidateParameterMetadata(
			const FRDGParametersMetadata* Metadata,
			uint32 ExpectedSize, uint32 ExpectedAlignment,
			uint32 Depth) -> void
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
				// A standard-layout structure places each member at the aligned end
				// of the previous one, so a larger start proves that a member was
				// omitted from the metadata. An omitted member would silently drop
				// its uses, dependencies and barriers from every graph that submits
				// this structure. Metadata assembled without the typed builders
				// leaves the alignment unset and therefore unverified.
				if (Member.ElementAlignment != 0)
				{
					const uint64 ExpectedOffset = AlignedEnd(PreviousEnd, Member.ElementAlignment);
					requiref(Member.Offset == ExpectedOffset,
						"member coverage incomplete: struct-name={} member-name={} member-index={} offset={} expected-offset={} uncovered-size={}",
						Metadata->StructName, Member.Name, static_cast<uint64>(&Member - Metadata->Members.data()), Member.Offset, ExpectedOffset, Member.Offset > PreviousEnd
									? Member.Offset - PreviousEnd : 0);
				}
				PreviousEnd = End;

				// CPU-only members own no graph use; they are accounted for above
				// and validated no further.
				if (Member.Kind == ERDGParameterMemberKind::Opaque) continue;

				if (Member.Kind == ERDGParameterMemberKind::Nested)
				{
					requiref(Member.NestedParameters != nullptr
						&& (Member.ReadUniform || Member.ElementSize == Member.NestedParameters->StructSize),
						"nested metadata invalid: {}.{}", Metadata->StructName, Member.Name);
					ValidateParameterMetadata(Member.NestedParameters,
						Member.NestedParameters->StructSize,
						Member.NestedParameters->StructAlignment, Depth + 1);
					continue;
				}
				requiref(Member.NestedParameters == nullptr,
					"unexpected nested metadata: {}.{}", Metadata->StructName, Member.Name);
				uint32 ExpectedElementSize = 0;
				switch (Member.Kind)
				{
				case ERDGParameterMemberKind::ColorAttachmentBinding:
					ExpectedElementSize = sizeof(FRDGColorAttachmentBinding);
					break;
				case ERDGParameterMemberKind::DepthStencilAttachmentBinding:
					ExpectedElementSize = sizeof(FRDGDepthStencilAttachmentBinding);
					break;
				case ERDGParameterMemberKind::TextureAccess:
					ExpectedElementSize = sizeof(FRDGTextureAccess);
					break;
				case ERDGParameterMemberKind::BufferAccess:
					ExpectedElementSize = sizeof(FRDGBufferAccess);
					break;
				case ERDGParameterMemberKind::Texture:
					ExpectedElementSize = sizeof(FRDGTextureParameter);
					break;
				case ERDGParameterMemberKind::TextureSRV:
					ExpectedElementSize = sizeof(FRDGTextureSRVRef);
					break;
				case ERDGParameterMemberKind::TextureUAV:
					ExpectedElementSize = sizeof(FRDGTextureUAVRef);
					break;
				case ERDGParameterMemberKind::BufferSRV:
					ExpectedElementSize = sizeof(FRDGBufferSRVRef);
					break;
				case ERDGParameterMemberKind::BufferUAV:
					ExpectedElementSize = sizeof(FRDGBufferUAVRef);
					break;
				case ERDGParameterMemberKind::Buffer:
					ExpectedElementSize = sizeof(FRDGBufferParameter);
					break;
				case ERDGParameterMemberKind::Token:
					ExpectedElementSize = sizeof(FRDGTokenParameter);
					break;
				case ERDGParameterMemberKind::ColorAttachment:
				case ERDGParameterMemberKind::ManagedColorAttachment:
					ExpectedElementSize = sizeof(FRDGColorAttachmentParameter);
					break;
				case ERDGParameterMemberKind::DepthStencilAttachment:
				case ERDGParameterMemberKind::ManagedDepthStencilAttachment:
					ExpectedElementSize = sizeof(FRDGDepthStencilAttachmentParameter);
					break;
				case ERDGParameterMemberKind::ManagedTexture:
					ExpectedElementSize = sizeof(FRDGManagedTextureParameter);
					break;
				case ERDGParameterMemberKind::Nested: break;
				}
				requiref(Member.ElementSize == ExpectedElementSize,
					"wrapper layout mismatch: {}.{}", Metadata->StructName, Member.Name);
				const bool bTextureKind = Member.ResourceKind
					== ERDGResourceKind::Texture;
				const bool bBufferKind = Member.ResourceKind
					== ERDGResourceKind::Buffer;
				const bool bTokenKind = Member.ResourceKind
					== ERDGResourceKind::Token;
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
						&& Member.bShaderBinding && Member.ShaderBindingType == ERHIBindingType::StorageBuffer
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
				case ERDGParameterMemberKind::Token:
					bShapeValid = bTokenKind
						&& Member.RangeKind == ERDGParameterRangeKind::None
						&& Member.Access == ERHIAccess::None
						&& !Member.bPassManagedTransition
						&& Member.ResultAccess == ERHIAccess::None;
					break;
				case ERDGParameterMemberKind::ColorAttachment:
					bShapeValid = bTextureKind
						&& Member.RangeKind == ERDGParameterRangeKind::TextureSubresource
						&& Member.Use == ERDGUse::ReadWrite
						&& Member.Access == ERHIAccess::ColorAttachmentReadWrite
						&& !Member.bPassManagedTransition
						&& Member.ResultAccess == ERHIAccess::None;
					break;
				case ERDGParameterMemberKind::DepthStencilAttachment:
					bShapeValid = bTextureKind
						&& Member.RangeKind == ERDGParameterRangeKind::TextureSubresource
						&& Member.Use == ERDGUse::ReadWrite
						&& Member.Access == ERHIAccess::DepthStencilReadWrite
						&& !Member.bPassManagedTransition
						&& Member.ResultAccess == ERHIAccess::None;
					break;
				case ERDGParameterMemberKind::ManagedColorAttachment:
					bShapeValid = bTextureKind
						&& Member.RangeKind == ERDGParameterRangeKind::TextureSubresource
						&& Member.Use == ERDGUse::ReadWrite
						&& Member.Access == ERHIAccess::ColorAttachmentReadWrite
						&& Member.bPassManagedTransition
						&& Member.ResultAccess != ERHIAccess::None;
					break;
				case ERDGParameterMemberKind::ManagedDepthStencilAttachment:
					bShapeValid = bTextureKind
						&& Member.RangeKind == ERDGParameterRangeKind::TextureSubresource
						&& Member.Use == ERDGUse::ReadWrite
						&& Member.Access == ERHIAccess::DepthStencilReadWrite
						&& Member.bPassManagedTransition
						&& Member.ResultAccess != ERHIAccess::None;
					break;
				case ERDGParameterMemberKind::ManagedTexture:
					bShapeValid = bTextureKind
						&& Member.RangeKind == ERDGParameterRangeKind::TextureSubresource
						&& Member.bPassManagedTransition
						&& Member.ResultAccess != ERHIAccess::None;
					break;
				case ERDGParameterMemberKind::Nested: break;
				}
				requiref(bShapeValid,
					"declaration semantics invalid: {}.{}", Metadata->StructName, Member.Name);

				if (Member.bShaderBinding)
				{
					requiref(Member.ShaderBindingName != nullptr
						&& Member.ShaderBindingName[0] != '\0',
						"shader binding name empty: {}.{}", Metadata->StructName, Member.Name);
					requiref(!std::ranges::contains(ShaderBindingNames,
						Member.ShaderBindingName),
						"shader binding duplicate: {}.{}", Metadata->StructName, Member.Name);
					ShaderBindingNames.emplace_back(Member.ShaderBindingName);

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
						&& Member.ShaderBindingType
							== ERHIBindingType::StorageBuffer;
					const bool bUav = Member.ShaderBindingType
						== ERHIBindingType::StorageImage
						|| (Member.ShaderBindingType == ERHIBindingType::StorageBuffer
							&& Member.Use != ERDGUse::Read);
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
				else
				{
					requiref(Member.ShaderBindingName == nullptr,
						"shader binding authority missing: {}.{}", Metadata->StructName, Member.Name);
				}
			}
			// The tail must be accounted for as well: the structure ends where the
			// last declared member ends, plus its own alignment padding. An empty
			// parameter structure declares no graph uses and has no coverage to prove.
			if (!Metadata->Members.empty())
			{
				const uint64 CoveredEnd = AlignedEnd(PreviousEnd, Metadata->StructAlignment);
				requiref(CoveredEnd == Metadata->StructSize,
					"member coverage incomplete: struct-name={} member-name={} member-index={} expected-size={} actual-size={} offset={} uncovered-size={}",
					Metadata->StructName, Metadata->Members.back().Name, static_cast<uint64>(Metadata->Members.size() - 1), Metadata->StructSize, CoveredEnd, PreviousEnd, Metadata->StructSize > PreviousEnd
								? Metadata->StructSize - PreviousEnd : 0);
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
					if (Member.Kind == ERDGParameterMemberKind::Nested)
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

	auto MakeParameterUse(const FRDGParameterMemberMetadata& Member,
		std::string_view FieldPath) -> FGraphUse
	{
		FGraphUse Use;
		Use.Kind = Member.ResourceKind;
		Use.Use = Member.Use;
		Use.Access = Member.Access;
		Use.bDiscard = Member.bDiscard;
		Use.LoadAction = Member.LoadAction;
		Use.bInstanceAccess = Member.Kind == ERDGParameterMemberKind::TextureAccess
			|| Member.Kind == ERDGParameterMemberKind::BufferAccess;
		Use.bPassManagedTransition = Member.bPassManagedTransition;
		Use.ResultAccess = Member.ResultAccess;
		Use.ParameterPath = FieldPath;
		if (Member.bShaderBinding)
		{
			Use.ShaderBindingName = Member.ShaderBindingName;
			Use.ShaderBindingType = Member.ShaderBindingType;
		}
		if (Member.Kind == ERDGParameterMemberKind::ColorAttachment
			|| Member.Kind == ERDGParameterMemberKind::ManagedColorAttachment
			|| Member.Kind == ERDGParameterMemberKind::DepthStencilAttachment
			|| Member.Kind == ERDGParameterMemberKind::ManagedDepthStencilAttachment)
		{
			Use.bDiscard = Member.LoadAction != ERHIRenderTargetLoadAction::Load;
			Use.bStore = Member.StoreAction == ERHIRenderTargetStoreAction::Store;
		}
		return Use;
	}

	namespace
	{
		struct FLoweredParameterUse final
		{
			FGraphUse Use;
			bool bPresent = false;
		};
		auto LowerParameterUse(const FRDGParameterMemberMetadata& Member,
			const void* ElementData, std::string_view FieldPath, const auto& GetResourceIndex)
			-> FLoweredParameterUse
		{
			FLoweredParameterUse Result;
			auto& Use = Result.Use;
			Use = MakeParameterUse(Member, FieldPath);

			auto Visit = [&]<typename Wrapper>(auto&& ReadWrapper) {
				const auto& Parameter = *static_cast<const Wrapper*>(ElementData);
				if (!RDGPrivate::HasResource(Parameter)) return false;
				ReadWrapper(Parameter);
				return true;
			};

			auto ReadAttachment = [&](const auto& Value, ERHIAccess Access) {
				Use.ResourceIndex = GetResourceIndex(Value.Texture);
				Use.TextureRange = Value.Range;
				Use.bGraphAttachment = true;
				Use.LoadAction = Value.LoadAction;
				if (Member.Kind == ERDGParameterMemberKind::DepthStencilAttachmentBinding
					&& Access == ERHIAccess::ColorAttachmentReadWrite) return;
				if (const auto Policy = NormalizeRDGAttachment(Access, Value.LoadAction, Value.StoreAction))
				{
					Use.Use = Policy->Use;
					Use.Access = Policy->Access;
					Use.bDiscard = Policy->bDiscard;
					Use.bStore = Policy->bStore;
				}
			};
			auto ReadBufferView = [&](const auto* View) {
				Use.BufferView = View;
				Use.ResourceIndex = GetResourceIndex(View->Buffer);
				Use.BufferOffset = View->Offset;
				Use.BufferSize = View->Size;
			};
			auto ReadTextureView = [&](const auto& Handle) {
				const auto* View = Handle;
				Use.ResourceIndex = View ? GetResourceIndex(View->Texture) : UINT32_MAX;
				Use.TextureView = View;
				if (View) Use.TextureRange = View->Range;
			};

			switch (Member.Kind)
			{
			case ERDGParameterMemberKind::ColorAttachmentBinding:
				Result.bPresent = Visit.template operator()<FRDGColorAttachmentBinding>([&](const auto& Value) {
					ReadAttachment(Value, ERHIAccess::ColorAttachmentReadWrite);
				});
				break;
			case ERDGParameterMemberKind::DepthStencilAttachmentBinding:
				Result.bPresent = Visit.template operator()<FRDGDepthStencilAttachmentBinding>([&](const auto& Value) {
					ReadAttachment(Value, Value.Access);
				});
				break;
			case ERDGParameterMemberKind::TextureAccess:
				Result.bPresent = Visit.template operator()<FRDGTextureAccess>(
					[&](const auto& Value) {
						Use.ResourceIndex = GetResourceIndex(Value.Texture);
						Use.TextureRange = Value.Range;
						Use.Use = Value.Use;
						Use.Access = Value.Access;
						Use.bDiscard = Value.bDiscard;
					});
				break;
			case ERDGParameterMemberKind::BufferAccess:
				Result.bPresent = Visit.template operator()<FRDGBufferAccess>(
					[&](const auto& Value) {
						Use.ResourceIndex = GetResourceIndex(Value.Buffer);
						Use.BufferOffset = Value.Offset;
						Use.BufferSize = Value.Size;
						Use.Use = Value.Use;
						Use.Access = Value.Access;
						Use.bDiscard = Value.bDiscard;
					});
				break;
			case ERDGParameterMemberKind::Texture:
				Result.bPresent = Visit.template operator()<
					FRDGTextureParameter>([&](const auto& Value) {
						Use.ResourceIndex = GetResourceIndex(Value.Texture);
						Use.TextureRange = Value.Range;
					});
				break;
			case ERDGParameterMemberKind::TextureSRV:
				Result.bPresent = Visit.template operator()<FRDGTextureSRVRef>(ReadTextureView);
				break;
			case ERDGParameterMemberKind::TextureUAV:
				Result.bPresent = Visit.template operator()<FRDGTextureUAVRef>(ReadTextureView);
				break;
			case ERDGParameterMemberKind::BufferSRV:
				Result.bPresent = Visit.template operator()<FRDGBufferSRVRef>(ReadBufferView);
				break;
			case ERDGParameterMemberKind::BufferUAV:
				Result.bPresent = Visit.template operator()<FRDGBufferUAVRef>(ReadBufferView);
				break;
			case ERDGParameterMemberKind::Buffer:
				Result.bPresent = Visit.template operator()<
					FRDGBufferParameter>([&](const auto& Value) {
						Use.ResourceIndex = GetResourceIndex(Value.Buffer);
						Use.BufferOffset = Value.Offset;
						Use.BufferSize = Value.Size;
					});
				break;
			case ERDGParameterMemberKind::Token:
			{
				const auto& Value = *static_cast<const FRDGTokenParameter*>(ElementData);
				Result.bPresent = true;
				Use.ResourceIndex = GetResourceIndex(Value.Token);
				Use.bDiscard = Member.Use != ERDGUse::Read;
				break;
			}
			case ERDGParameterMemberKind::ColorAttachment:
			case ERDGParameterMemberKind::ManagedColorAttachment:
				Result.bPresent = Visit.template operator()<
					FRDGColorAttachmentParameter>([&](const auto& Value) {
						Use.ResourceIndex = GetResourceIndex(Value.Texture);
						Use.TextureRange = Value.Range;
					});
				break;
			case ERDGParameterMemberKind::DepthStencilAttachment:
			case ERDGParameterMemberKind::ManagedDepthStencilAttachment:
				Result.bPresent = Visit.template operator()<
					FRDGDepthStencilAttachmentParameter>([&](const auto& Value) {
						Use.ResourceIndex = GetResourceIndex(Value.Texture);
						Use.TextureRange = Value.Range;
					});
				break;
			case ERDGParameterMemberKind::ManagedTexture:
				Result.bPresent = Visit.template operator()<
					FRDGManagedTextureParameter>([&](const auto& Value) {
						Use.ResourceIndex = GetResourceIndex(Value.Texture);
						Use.TextureRange = Value.Range;
					});
				break;
			case ERDGParameterMemberKind::Nested: break;
			case ERDGParameterMemberKind::Opaque: break;
			}
			return Result;
		}
	}

}

namespace Durin
{
	using namespace RDGPrivate;

	DEFINE_RDG_PARAMETERS(FRenderTargetBindingSlots)

	auto FRDGBuilder::CollectPassParameterDeclarations(const FRDGParameterLayout& Layout,
		const void* Parameters) const -> FPassParameterDeclarations
	{
		const auto GetResourceIndex = [&](const auto& Handle) {
			if constexpr (std::is_pointer_v<std::remove_cvref_t<decltype(Handle)>>)
				return Handle && Handle->Owner == State->Owner ? Handle->Index : UINT32_MAX;
			else
				return Handle.Owner == State->Owner ? Handle.Index : UINT32_MAX;
		};

		FPassParameterDeclarations Result;
		const auto* Bytes = static_cast<const std::byte*>(Parameters);
		for (uint32 LayoutElementIndex = 0;
			LayoutElementIndex < Layout.Elements.size(); ++LayoutElementIndex)
		{
			const FRDGParameterLayoutElement& Element =
				Layout.Elements[LayoutElementIndex];
			const FRDGParameterMemberMetadata& Member =
				*Layout.Leaves[Element.LeafIndex].Metadata;
			const auto* Base = Layout.Leaves[Element.LeafIndex].GetBase(Bytes, State->Owner);
			if (!Base) continue;
			const void* ElementData = Base + Element.Offset;
			auto Lowered = LowerParameterUse(Member, ElementData, Element.FieldPath, GetResourceIndex);
			if (Lowered.bPresent)
			{
				if (Member.Kind == ERDGParameterMemberKind::ColorAttachmentBinding)
					Lowered.Use.ColorSlot = Element.ArrayElementIndex;
				Result.Uses.push_back(std::move(Lowered.Use));
			}
		}
		return Result;
	}

	auto NormalizeRDGAttachment(ERHIAccess Access,
		ERHIRenderTargetLoadAction Load, ERHIRenderTargetStoreAction Store)
		-> std::optional<FRDGAttachmentPolicy>
	{
		if (Access == ERHIAccess::DepthStencilRead)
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
		ERHITextureLayout Layout;
		require(GetTextureLayoutForAccess(Policy->Access, Layout));
		return {.Format = Format, .NumSamples = NumSamples, .LoadAction = Load,
			.StoreAction = Store, .InitialLayout = Layout, .FinalLayout = Layout,
			.InitialAccess = Policy->Access, .FinalAccess = Policy->Access};
	}

	auto MakeRDGNativeAttachmentBinding(const FRDGAttachmentView& Attachment) -> FRDGNativeAttachmentBinding
	{
		requiref(Attachment && Attachment.bGraphBoundary && !Attachment.bPassManagedTransition,
			"Native graph binding requires a declared graph attachment boundary.");
		auto Desc = MakeDefaultTextureViewDesc(*Attachment.Texture,
			Attachment.Access == ERHIAccess::ColorAttachmentReadWrite
				? ERHITextureViewUsage::ColorAttachment : ERHITextureViewUsage::DepthStencilAttachment);
		Desc.Range = Attachment.Range;
		requiref(IsTextureViewDescValid(Attachment.Texture, Desc),
			"Graph attachment has an unrepresentable exact native view.");
		FTextureViewRHIRef View = Attachment.ViewCache
			? Attachment.ViewCache->GetOrCreate(Attachment.Texture, Desc)
			: GDynamicRHI ? GDynamicRHI->RHICreateTextureView(Attachment.Texture, Desc)
			: FTextureViewRHIRef(new FRHITextureView(Attachment.Texture, Desc));
		requiref(View, "Graph attachment could not create its exact native view.");
		return {std::move(View), MakeRDGAttachmentLayout(Attachment.Texture->GetFormat(),
			Attachment.Access, Attachment.LoadAction, Attachment.StoreAction, Attachment.Texture->GetNumSamples())};
	}

	auto FRDGNativeAttachmentBinding::BindColor(FRHIRenderPassInfo& Pass, uint32 Index) const -> void
	{
		requiref(View && Index < Pass.RenderTargetLayout.NumColorRenderTargets
			&& View->GetDesc().Usage == ERHITextureViewUsage::ColorAttachment
			&& !Pass.RenderTargetLayout.ColorAttachments[Index].bHasResolveTarget
			&& Pass.RenderTargetLayout.ColorAttachments[Index].RenderTarget == Layout,
			"Native color attachment does not match its declared graph layout.");
		Pass.ColorRenderTargets[Index] = View->GetTexture();
		Pass.ColorRenderTargetViews[Index] = View.GetReference();
	}

	auto FRDGNativeAttachmentBinding::BindDepthStencil(FRHIRenderPassInfo& Pass) const -> void
	{
		requiref(View && Pass.RenderTargetLayout.bHasDepthStencil
			&& View->GetDesc().Usage == ERHITextureViewUsage::DepthStencilAttachment
			&& Pass.RenderTargetLayout.DepthStencilAttachment == Layout,
			"Native depth attachment does not match its declared graph layout.");
		Pass.DepthStencilRenderTarget = View->GetTexture();
		Pass.DepthStencilRenderTargetView = View.GetReference();
	}

	auto BuildRDGParameterLayout(const FRDGParametersMetadata* Metadata,
		uint32 ExpectedSize, uint32 ExpectedAlignment)
		-> std::unique_ptr<const FRDGParameterLayout>
	{
		ValidateParameterMetadata(Metadata, ExpectedSize, ExpectedAlignment);
		ValidateShaderCompositionMetadata(Metadata);

		auto Layout = std::make_unique<FRDGParameterLayout>();
		Layout->Metadata = Metadata;
		std::vector<FRDGParameterLayoutLeaf::FUniformStep> UniformPath;
		std::function<void(const FRDGParametersMetadata*, uint32,
			const std::string&)> Flatten;
		Flatten = [&](const FRDGParametersMetadata* StructMetadata,
			uint32 BaseOffset, const std::string& ParentPath) {
			for (const FRDGParameterMemberMetadata& Member : StructMetadata->Members)
			{
				const uint32 MemberOffset = BaseOffset + Member.Offset;
				const std::string MemberPath = ParentPath.empty()
					? std::string(Member.Name) : ParentPath + "." + Member.Name;
				// CPU-only members contribute no leaf, element or use.
				if (Member.Kind == ERDGParameterMemberKind::Opaque) continue;
				if (Member.Kind == ERDGParameterMemberKind::Nested)
				{
					for (uint32 ElementIndex = 0;
						ElementIndex < Member.ArraySize; ++ElementIndex)
					{
						std::string ElementPath = MemberPath;
						if (Member.ArraySize > 1)
							ElementPath += "[" + std::to_string(ElementIndex) + "]";
						const uint32 Offset = MemberOffset + ElementIndex * Member.ElementSize;
						if (Member.ReadUniform) UniformPath.push_back({Offset, &Member});
						Flatten(Member.NestedParameters, Member.ReadUniform ? 0 : Offset, ElementPath);
						if (Member.ReadUniform) UniformPath.pop_back();
					}
					continue;
				}

				const uint32 LeafIndex = static_cast<uint32>(Layout->Leaves.size());
				const uint32 FirstElementIndex =
					static_cast<uint32>(Layout->Elements.size());
				Layout->Leaves.push_back({&Member, MemberOffset,
					FirstElementIndex, MemberPath, UniformPath});
				for (uint32 ElementIndex = 0;
					ElementIndex < Member.ArraySize; ++ElementIndex)
				{
					const uint32 FlatElementIndex =
						static_cast<uint32>(Layout->Elements.size());
					std::string FieldPath = std::string(Metadata->StructName)
						+ "." + MemberPath;
					if (Member.ArraySize > 1)
						FieldPath += "[" + std::to_string(ElementIndex) + "]";
					Layout->Elements.push_back({
						.Offset = MemberOffset + ElementIndex * Member.ElementSize,
						.LeafIndex = LeafIndex,
						.ArrayElementIndex = ElementIndex,
						.FieldPath = std::move(FieldPath),
					});
					auto AddCategory = [&](std::vector<uint32>& Category) {
						Category.push_back(FlatElementIndex);
					};
					switch (Member.Kind)
					{
					case ERDGParameterMemberKind::Texture:
					case ERDGParameterMemberKind::TextureSRV:
					case ERDGParameterMemberKind::TextureUAV:
					case ERDGParameterMemberKind::TextureAccess:
					case ERDGParameterMemberKind::ManagedTexture:
						AddCategory(Layout->TextureElements); break;
					case ERDGParameterMemberKind::Buffer:
					case ERDGParameterMemberKind::BufferAccess:
					case ERDGParameterMemberKind::BufferSRV:
					case ERDGParameterMemberKind::BufferUAV:
						AddCategory(Layout->BufferElements); break;
					case ERDGParameterMemberKind::Token:
						AddCategory(Layout->TokenElements); break;
					case ERDGParameterMemberKind::ColorAttachment:
					case ERDGParameterMemberKind::ColorAttachmentBinding:
					case ERDGParameterMemberKind::DepthStencilAttachmentBinding:
					case ERDGParameterMemberKind::DepthStencilAttachment:
					case ERDGParameterMemberKind::ManagedColorAttachment:
					case ERDGParameterMemberKind::ManagedDepthStencilAttachment:
						AddCategory(Layout->AttachmentElements); break;
					case ERDGParameterMemberKind::Nested: break;
					}
				}
				if (Member.bShaderBinding)
					Layout->ShaderBindings.push_back({Member.ShaderBindingName,
						LeafIndex});
			}
		};
		Flatten(Metadata, 0, {});
		std::ranges::sort(Layout->ShaderBindings, {},
			&FRDGParameterShaderBinding::Name);
		return Layout;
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

	auto FRDGBufferView::GetRHI() const -> FRHIBufferView*
	{
		return GExecutingPass ? GExecutingPass->Resources.GetDeclaredBufferView(this) : nullptr;
	}

	auto FRDGTextureView::GetRHI() const -> FRHITextureView*
	{
		return GExecutingPass && GExecutingPass->Resources.DeclaresTextureView(this) ? Native : nullptr;
	}

	auto FRDGTextureView::GetParentRHI() const -> FRHITexture*
	{
		return GExecutingPass && GExecutingPass->Resources.DeclaresTextureView(this) ? Texture->Native : nullptr;
	}

	FRDGRecordingScope::FRDGRecordingScope(
		FRHICommandListBase& InCommands, const FRDGPassResources& InResources,
		const FRDGParameterLayout* InLayout,
		const void* InParameters, std::string_view InPassName,
		ERDGPassType InPassType)
		: Previous(GExecutingPass), Commands(InCommands), Resources(InResources), Layout(InLayout),
		  Parameters(InParameters),
		  PassName(InPassName), PassType(InPassType)
	{
		Resources.ApplyStaticUniformBuffers(InCommands);
		GExecutingPass = this;
	}

	auto RDGPrivate::GetUniformBufferRHI(uint64 Owner, const void* Data) -> FRHIUniformBuffer*
	{
		return GExecutingPass ? GExecutingPass->Resources.GetDeclaredUniformBuffer(Owner, Data) : nullptr;
	}

	auto MakeRDGParallelRecording(const FRHICommandListBase& RecordingParent, FRHISubCommandList& Child,
		TMoveOnlyFunction<void(FRHISubCommandList&)> Record) -> TMoveOnlyFunction<void()>
	{
		const auto* ScopeToInherit = GExecutingPass && &GExecutingPass->Commands == &RecordingParent ? GExecutingPass : nullptr;
		return [Parent = ScopeToInherit, &Child, Record = std::move(Record)]() mutable {
			if (Parent)
			{
				FRDGRecordingScope Scope(Child, Parent->Resources, Parent->Layout,
					Parent->Parameters, Parent->PassName, Parent->PassType);
				Record(Child);
			}
			else
			{
				// A native task may run inline while its worker is servicing a different RDG pass.
				TGuardValue<const FRDGRecordingScope*> Scope(GExecutingPass, nullptr);
				Record(Child);
			}
		};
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
		requiref(Data == Parameters && Layout != nullptr
			&& InMetadata == Layout->Metadata,
			"Render graph pass '{}' attempted composed shader submission from a "
			"copied or foreign parameter object.", PassName);
		return *Layout;
	}

	auto FRDGColorAttachmentBinding::GetAttachmentView() const -> FRDGAttachmentView
	{
		if (!Texture) return {};
		require(GExecutingPass);
		return GExecutingPass->Resources.GetDeclaredAttachment(Texture, Range, ERHIAccess::ColorAttachmentReadWrite, LoadAction, StoreAction);
	}

	auto FRDGDepthStencilAttachmentBinding::GetAttachmentView() const -> FRDGAttachmentView
	{
		if (!Texture) return {};
		require(GExecutingPass);
		return GExecutingPass->Resources.GetDeclaredAttachment(Texture, Range, Access, LoadAction, StoreAction);
	}

}
