#include "RDGBuilderInternal.h"
#include "DynamicRHI.h"

namespace Durin::RDGPrivate
{
	namespace
	{
		auto MetadataContext(const FRDGParametersMetadata& Metadata,
			const FRDGParameterMemberMetadata& Member, uint64 ExpectedSize = 0) -> FRDGMetadataErrorContext;
		// Standard-layout members start at the aligned end of the previous member.
		auto AlignedEnd(uint64 End, uint32 Alignment) -> uint64;
		auto ValidateParameterMetadata(
			const FRDGParametersMetadata* Metadata,
			uint32 ExpectedSize, uint32 ExpectedAlignment,
			uint32 Depth = 0) -> FRDGMetadataResult;
		auto ValidateShaderCompositionMetadata(
			const FRDGParametersMetadata* Metadata)
			-> FRDGMetadataResult;

		auto MetadataContext(const FRDGParametersMetadata& Metadata,
			const FRDGParameterMemberMetadata& Member, uint64 ExpectedSize) -> FRDGMetadataErrorContext
		{
			return {.StructName = Metadata.StructName, .MemberName = Member.Name ? Member.Name : "",
				.BindingName = Member.ShaderBindingName ? Member.ShaderBindingName : "",
				.MemberIndex = static_cast<uint64>(&Member - Metadata.Members.data()),
				.ExpectedSize = ExpectedSize ? ExpectedSize : Metadata.StructSize, .ActualSize = Member.ElementSize,
				.Offset = Member.Offset, .ArraySize = Member.ArraySize};
		}

		auto AlignedEnd(uint64 End, uint32 Alignment) -> uint64
		{
			if (Alignment <= 1) return End;
			return (End + Alignment - 1) / Alignment * Alignment;
		}

		auto ValidateParameterMetadata(
			const FRDGParametersMetadata* Metadata,
			uint32 ExpectedSize, uint32 ExpectedAlignment,
			uint32 Depth) -> FRDGMetadataResult
		{
			if (Metadata == nullptr)
			{
				return std::unexpected(FRDGMetadataError{ERDGMetadataError::MetadataNull});
			}
			if (Metadata->StructName == nullptr || Metadata->StructName[0] == '\0')
			{
				return std::unexpected(FRDGMetadataError{ERDGMetadataError::MetadataNameEmpty});
			}
			if (Metadata->StructSize != ExpectedSize
				|| Metadata->StructAlignment != ExpectedAlignment)
			{
				return std::unexpected(FRDGMetadataError{ERDGMetadataError::MetadataLayoutMismatch,
					FRDGMetadataErrorContext{.StructName = Metadata->StructName,
						.ExpectedSize = ExpectedSize,
						.ActualSize = Metadata->StructSize,
						.ExpectedAlignment = ExpectedAlignment,
						.ActualAlignment = Metadata->StructAlignment}});
			}
			if (Depth >= 32)
			{
				return std::unexpected(FRDGMetadataError{ERDGMetadataError::MetadataNestingLimit,
					FRDGMetadataErrorContext{.StructName = Metadata->StructName,
						.ExpectedSize = 32,
						.Depth = Depth}});
			}

			uint64 PreviousEnd = 0;
			std::vector<std::string_view> MemberNames;
			std::vector<std::string_view> ShaderBindingNames;
			MemberNames.reserve(Metadata->Members.size());
			ShaderBindingNames.reserve(Metadata->Members.size());
			for (const auto& Member : Metadata->Members)
			{
				if (Member.Name == nullptr || Member.Name[0] == '\0')
				{
					return std::unexpected(FRDGMetadataError{ERDGMetadataError::MemberNameEmpty, MetadataContext(*Metadata, Member)});
				}
				if (std::ranges::contains(MemberNames, Member.Name))
				{
					return std::unexpected(FRDGMetadataError{ERDGMetadataError::MemberNameDuplicate, MetadataContext(*Metadata, Member)});
				}
				MemberNames.emplace_back(Member.Name);
				if (Member.ElementSize == 0 || Member.ArraySize == 0)
				{
					return std::unexpected(FRDGMetadataError{ERDGMetadataError::MemberLayoutEmpty, MetadataContext(*Metadata, Member)});
				}
				const uint64 End = static_cast<uint64>(Member.Offset)
					+ static_cast<uint64>(Member.ElementSize) * Member.ArraySize;
				if (Member.Offset < PreviousEnd || End > Metadata->StructSize)
				{
					return std::unexpected(FRDGMetadataError{ERDGMetadataError::MemberOffsetInvalid, MetadataContext(*Metadata, Member)});
				}
				// A standard-layout structure places each member at the aligned end
				// of the previous one, so a larger start proves that a member was
				// omitted from the metadata. An omitted member would silently drop
				// its uses, dependencies and barriers from every graph that submits
				// this structure. Metadata assembled without the typed builders
				// leaves the alignment unset and therefore unverified.
				if (Member.ElementAlignment != 0)
				{
					const uint64 ExpectedOffset = AlignedEnd(PreviousEnd, Member.ElementAlignment);
					if (Member.Offset != ExpectedOffset)
					{
						return std::unexpected(FRDGMetadataError{ERDGMetadataError::MemberCoverageIncomplete,
							FRDGMetadataErrorContext{.StructName = Metadata->StructName,
								.MemberName = Member.Name,
								.MemberIndex = static_cast<uint64>(&Member - Metadata->Members.data()),
								.Offset = Member.Offset,
								.ExpectedOffset = ExpectedOffset,
								.UncoveredSize = Member.Offset > PreviousEnd
									? Member.Offset - PreviousEnd : 0}});
					}
				}
				PreviousEnd = End;

				// CPU-only members own no graph use; they are accounted for above
				// and validated no further.
				if (Member.Kind == ERDGParameterMemberKind::Opaque) continue;

				if (Member.Kind == ERDGParameterMemberKind::Nested)
				{
					if (Member.bOptional || Member.NestedParameters == nullptr
						|| Member.ElementSize != Member.NestedParameters->StructSize)
					{
						return std::unexpected(FRDGMetadataError{ERDGMetadataError::NestedMetadataInvalid, MetadataContext(*Metadata, Member)});
					}
					if (auto Error = ValidateParameterMetadata(Member.NestedParameters,
						Member.NestedParameters->StructSize,
						Member.NestedParameters->StructAlignment, Depth + 1); !Error.has_value())
						return Error;
					continue;
				}
				if (Member.NestedParameters != nullptr)
				{
					return std::unexpected(FRDGMetadataError{ERDGMetadataError::UnexpectedNestedMetadata, MetadataContext(*Metadata, Member)});
				}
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
					ExpectedElementSize = sizeof(FRDGTextureSRVHandle);
					break;
				case ERDGParameterMemberKind::TextureUAV:
					ExpectedElementSize = sizeof(FRDGTextureUAVHandle);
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
				case ERDGParameterMemberKind::ValueRead:
					ExpectedElementSize = Member.bOptional
						? sizeof(std::optional<TRDGValueRead<std::byte>>)
						: sizeof(TRDGValueRead<std::byte>);
					break;
				case ERDGParameterMemberKind::ValueWrite:
					ExpectedElementSize = Member.bOptional
						? sizeof(std::optional<TRDGValueWrite<std::byte>>)
						: sizeof(TRDGValueWrite<std::byte>);
					break;
				case ERDGParameterMemberKind::Nested: break;
				}
				if (Member.ElementSize != ExpectedElementSize)
				{
					return std::unexpected(FRDGMetadataError{ERDGMetadataError::WrapperLayoutMismatch, MetadataContext(*Metadata, Member, ExpectedElementSize)});
				}
				const bool bOptionalValue = Member.bOptional
					&& (Member.Kind == ERDGParameterMemberKind::ValueRead
						|| Member.Kind == ERDGParameterMemberKind::ValueWrite);
				if (Member.bOptional != bOptionalValue
					|| bOptionalValue != (Member.ReadOptionalValueAddress != nullptr))
				{
					return std::unexpected(FRDGMetadataError{ERDGMetadataError::OptionalLayoutMismatch, MetadataContext(*Metadata, Member)});
				}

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
				case ERDGParameterMemberKind::ValueRead:
				case ERDGParameterMemberKind::ValueWrite:
					bShapeValid = bTokenKind
						&& Member.RangeKind == ERDGParameterRangeKind::None
						&& Member.Access == ERHIAccess::None
						&& !Member.bPassManagedTransition
						&& Member.ResultAccess == ERHIAccess::None
						&& Member.ValueTypeIdentity != nullptr
						&& Member.ReadValueHandle != nullptr
						&& Member.Use == (Member.Kind
							== ERDGParameterMemberKind::ValueRead
							? ERDGUse::Read : ERDGUse::Write);
					break;
				case ERDGParameterMemberKind::Nested: break;
				}
				if (!bShapeValid)
				{
					return std::unexpected(FRDGMetadataError{ERDGMetadataError::DeclarationSemanticsInvalid, MetadataContext(*Metadata, Member)});
				}

				if (Member.bShaderBinding)
				{
					if (Member.ShaderBindingName == nullptr
						|| Member.ShaderBindingName[0] == '\0')
					{
						return std::unexpected(FRDGMetadataError{ERDGMetadataError::ShaderBindingNameEmpty, MetadataContext(*Metadata, Member)});
					}
					if (std::ranges::contains(ShaderBindingNames,
						Member.ShaderBindingName))
					{
						return std::unexpected(FRDGMetadataError{ERDGMetadataError::ShaderBindingDuplicate, MetadataContext(*Metadata, Member)});
					}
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
					if ((!bTextureBinding && !bBufferBinding)
						|| (!bInstanceAccess && !bAccessCompatible))
					{
						return std::unexpected(FRDGMetadataError{ERDGMetadataError::ShaderDeclarationIncompatible, MetadataContext(*Metadata, Member)});
					}
				}
				else if (Member.ShaderBindingName != nullptr)
				{
					return std::unexpected(FRDGMetadataError{ERDGMetadataError::ShaderBindingAuthorityMissing, MetadataContext(*Metadata, Member)});
				}
			}
			// The tail must be accounted for as well: the structure ends where the
			// last declared member ends, plus its own alignment padding. An empty
			// parameter structure declares no graph uses and has no coverage to prove.
			if (!Metadata->Members.empty())
			{
				const uint64 CoveredEnd = AlignedEnd(PreviousEnd, Metadata->StructAlignment);
				if (CoveredEnd != Metadata->StructSize)
				{
					return std::unexpected(FRDGMetadataError{ERDGMetadataError::MemberCoverageIncomplete,
						FRDGMetadataErrorContext{.StructName = Metadata->StructName,
							.MemberName = Metadata->Members.back().Name,
							.MemberIndex = static_cast<uint64>(Metadata->Members.size() - 1),
							.ExpectedSize = Metadata->StructSize,
							.ActualSize = CoveredEnd,
							.Offset = PreviousEnd,
							.UncoveredSize = Metadata->StructSize > PreviousEnd
								? Metadata->StructSize - PreviousEnd : 0}});
				}
			}
			return {};
		}

		auto ValidateShaderCompositionMetadata(
			const FRDGParametersMetadata* Metadata)
			-> FRDGMetadataResult
		{
			std::vector<std::pair<std::string_view, std::string>> Bindings;
			std::function<FRDGMetadataResult(const FRDGParametersMetadata*,
				const std::string&)> Traverse;
			Traverse = [&](const FRDGParametersMetadata* StructMetadata,
				const std::string& ParentPath) -> FRDGMetadataResult {
				for (const auto& Member : StructMetadata->Members)
				{
					const std::string Path = ParentPath.empty()
						? std::string(StructMetadata->StructName) + "." + Member.Name
						: ParentPath + "." + Member.Name;
					if (Member.Kind == ERDGParameterMemberKind::Nested)
					{
						if (auto Error = Traverse(Member.NestedParameters, Path);
							!Error.has_value()) return Error;
						continue;
					}
					if (!Member.bShaderBinding) continue;
					const auto Existing = std::ranges::find_if(Bindings,
						[&](const auto& Binding) {
							return Binding.first == Member.ShaderBindingName;
						});
					if (Existing != Bindings.end())
					{
						return std::unexpected(FRDGMetadataError{ERDGMetadataError::NestedShaderBindingDuplicate,
							FRDGMetadataErrorContext{.StructName = Metadata->StructName,
								.MemberName = Path,
								.OtherMemberName = Existing->second,
								.BindingName = Member.ShaderBindingName}});
					}
					Bindings.emplace_back(Member.ShaderBindingName, Path);
				}
				return {};
			};
			return Traverse(Metadata, {});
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
		if (Member.Kind == ERDGParameterMemberKind::ValueRead
			|| Member.Kind == ERDGParameterMemberKind::ValueWrite)
			Use.bDiscard = Member.Use == ERDGUse::Write;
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
			const void* ElementData, std::string_view FieldPath, uint64 Owner,
			std::span<const FGraphResource> Resources, const auto& GetResourceIndex, const auto& FindTextureView)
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

			auto ReadAttachment = [&](const auto& Value) {
				Use.ResourceIndex = GetResourceIndex(Value.Texture);
				Use.TextureRange = Value.Range;
				Use.bGraphAttachment = true;
				Use.LoadAction = Value.LoadAction;
				const auto ExpectedAccess = Member.Kind == ERDGParameterMemberKind::ColorAttachmentBinding
					? ERHIAccess::ColorAttachmentReadWrite : ERHIAccess::DepthStencilReadWrite;
				const auto Policy = NormalizeRDGAttachment(Value.Access, Value.LoadAction, Value.StoreAction);
				if (Policy && Value.Access == ExpectedAccess)
				{
					Use.Use = Policy->Use;
					Use.Access = Policy->Access;
					Use.bDiscard = Policy->bDiscard;
					Use.bStore = Policy->bStore;
				}
			};
			auto ReadTextureView = [&](const auto& Handle) {
				const auto* View = FindTextureView(Handle);
				Use.ResourceIndex = View ? GetResourceIndex(View->Texture) : UINT32_MAX;
				if (View) Use.TextureRange = View->Range;
			};

			switch (Member.Kind)
			{
			case ERDGParameterMemberKind::ColorAttachmentBinding:
				Result.bPresent = Visit.template operator()<FRDGColorAttachmentBinding>(ReadAttachment);
				break;
			case ERDGParameterMemberKind::DepthStencilAttachmentBinding:
				Result.bPresent = Visit.template operator()<FRDGDepthStencilAttachmentBinding>(ReadAttachment);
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
				Result.bPresent = Visit.template operator()<FRDGTextureSRVHandle>(ReadTextureView);
				break;
			case ERDGParameterMemberKind::TextureUAV:
				Result.bPresent = Visit.template operator()<FRDGTextureUAVHandle>(ReadTextureView);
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
			case ERDGParameterMemberKind::ValueRead:
			case ERDGParameterMemberKind::ValueWrite:
			{
				uint64 ValueOwner = 0;
				uint32 Index = 0;
				Result.bPresent = Member.ReadValueHandle != nullptr
					&& Member.ReadValueHandle(ElementData, ValueOwner, Index);
				Use.ResourceIndex = ValueOwner == Owner
					? Index : std::numeric_limits<uint32>::max();
				Use.bDiscard = Member.Use == ERDGUse::Write;
				if (Result.bPresent && (Index >= Resources.size()
					|| Resources[Index].ValueTypeIdentity
						!= Member.ValueTypeIdentity))
					Use.ResourceIndex = std::numeric_limits<uint32>::max();
				break;
			}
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

	auto FRDGBuilder::CollectPassParameterDeclarations(const FRDGParameterLayout& Layout,
		const void* Parameters) const -> FPassParameterDeclarations
	{
		const auto GetResourceIndex = [&](const auto& Handle) {
			return Handle.Owner == State->Owner ? Handle.Index : UINT32_MAX;
		};
		const auto FindTextureView = [&](const auto& Handle) -> const FRDGTextureParameter* {
			return Handle.Owner == State->Owner && Handle.Index < State->TextureViews.size()
				? &State->TextureViews[Handle.Index] : nullptr;
		};

		FPassParameterDeclarations Result;
		std::vector<FOptionalAlias> OptionalAliases;
		const auto* Bytes = static_cast<const std::byte*>(Parameters);
		for (uint32 LayoutElementIndex = 0;
			LayoutElementIndex < Layout.Elements.size(); ++LayoutElementIndex)
		{
			const FRDGParameterLayoutElement& Element =
				Layout.Elements[LayoutElementIndex];
			const FRDGParameterMemberMetadata& Member =
				*Layout.Leaves[Element.LeafIndex].Metadata;
			const void* ElementData = Bytes + Element.Offset;
			if (Member.bOptional && Member.ReadOptionalValueAddress != nullptr)
			{
				const void* ValueAddress = Member.ReadOptionalValueAddress(ElementData);
				if (ValueAddress != nullptr)
				{
					const auto AliasOffset = static_cast<uint32>(
						static_cast<const std::byte*>(ValueAddress) - Bytes);
					OptionalAliases.emplace_back(
						AliasOffset, LayoutElementIndex);
				}
			}

			auto Lowered = LowerParameterUse(Member, ElementData, Element.FieldPath, State->Owner,
				State->Resources, GetResourceIndex, FindTextureView);
			if (Lowered.bPresent)
				Result.Uses.push_back(std::move(Lowered.Use));
		}
		std::ranges::sort(OptionalAliases);
		Result.OptionalAliases = FOptionalAliasTable(OptionalAliases);
		return Result;
	}

	auto NormalizeRDGAttachment(ERHIAccess Access,
		ERHIRenderTargetLoadAction Load, ERHIRenderTargetStoreAction Store)
		-> std::optional<FRDGAttachmentPolicy>
	{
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
		-> FRDGParameterLayoutBuildResult
	{
		if (auto Result = ValidateParameterMetadata(Metadata, ExpectedSize, ExpectedAlignment); !Result)
			return std::unexpected(std::move(Result.error()));
		if (auto Result = ValidateShaderCompositionMetadata(Metadata); !Result)
			return std::unexpected(std::move(Result.error()));

		auto Layout = std::make_unique<FRDGParameterLayout>();
		Layout->Metadata = Metadata;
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
						Flatten(Member.NestedParameters,
							MemberOffset + ElementIndex * Member.ElementSize,
							ElementPath);
					}
					continue;
				}

				const uint32 LeafIndex = static_cast<uint32>(Layout->Leaves.size());
				const uint32 FirstElementIndex =
					static_cast<uint32>(Layout->Elements.size());
				Layout->Leaves.push_back({&Member, MemberOffset,
					FirstElementIndex, MemberPath});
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
						AddCategory(Layout->BufferElements); break;
					case ERDGParameterMemberKind::ValueRead:
					case ERDGParameterMemberKind::ValueWrite:
						AddCategory(Layout->ValueElements); break;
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
		Layout->OffsetIndex.resize(Layout->Elements.size());
		std::iota(Layout->OffsetIndex.begin(), Layout->OffsetIndex.end(), 0u);
		std::ranges::sort(Layout->OffsetIndex, {},
			[&](uint32 Index) { return Layout->Elements[Index].Offset; });
		std::ranges::sort(Layout->ShaderBindings, {},
			&FRDGParameterShaderBinding::Name);
		return Layout;
	}

	auto FRDGParameterResolver::FindElement(const void* Address,
		ERDGParameterMemberKind ExpectedKind,
		ERDGParameterMemberKind AlternateKind, bool bOptional) const
		-> const FRDGParameterLayoutElement&
	{
		const FRDGParameterLayoutElement* Found = nullptr;
		if (Layout != nullptr && Parameters != nullptr && Address != nullptr)
		{
			const uintptr_t RootAddress = reinterpret_cast<uintptr_t>(Parameters);
			const uintptr_t RequestedAddress = reinterpret_cast<uintptr_t>(Address);
			if (RequestedAddress >= RootAddress
				&& RequestedAddress - RootAddress < Layout->Metadata->StructSize)
			{
				const uint32 Offset = static_cast<uint32>(RequestedAddress - RootAddress);
				uint32 ElementIndex = std::numeric_limits<uint32>::max();
				if (bOptional)
				{
					const auto It = std::lower_bound(Layout->OffsetIndex.begin(),
						Layout->OffsetIndex.end(), Offset,
						[&](uint32 Index, uint32 Value) {
							return Layout->Elements[Index].Offset < Value;
						});
					if (It != Layout->OffsetIndex.end()
						&& Layout->Elements[*It].Offset == Offset)
						ElementIndex = *It;
				}
				else
				{
					const auto Alias = std::lower_bound(OptionalAliases.begin(),
						OptionalAliases.end(), Offset,
						[](const auto& Entry, uint32 Value) {
							return Entry.first < Value;
						});
					if (Alias != OptionalAliases.end() && Alias->first == Offset)
						ElementIndex = Alias->second;
					else
					{
						const auto It = std::lower_bound(Layout->OffsetIndex.begin(),
							Layout->OffsetIndex.end(), Offset,
							[&](uint32 Index, uint32 Value) {
								return Layout->Elements[Index].Offset < Value;
							});
						if (It != Layout->OffsetIndex.end()
							&& Layout->Elements[*It].Offset == Offset
							&& !Layout->Leaves[Layout->Elements[*It].LeafIndex]
								.Metadata->ReadOptionalValueAddress)
							ElementIndex = *It;
					}
				}
				if (ElementIndex < Layout->Elements.size())
				{
					const auto& Member = *Layout->Leaves[
						Layout->Elements[ElementIndex].LeafIndex].Metadata;
					if (Member.bOptional == bOptional
						&& (Member.Kind == ExpectedKind
							|| Member.Kind == AlternateKind))
						Found = &Layout->Elements[ElementIndex];
					else if (!bOptional && Member.bOptional
						&& (Member.Kind == ExpectedKind
							|| Member.Kind == AlternateKind))
						Found = &Layout->Elements[ElementIndex];
				}
			}
		}
		requiref(Found != nullptr,
			"Render graph pass '{}' parameter resolver accessed a member that is not "
			"declared by the executing pass parameters (requested capability '{}', "
			"optional={}).", PassName, ParameterMemberKindName(ExpectedKind), bOptional);
		return *Found;
	}

	auto FRDGParameterResolver::FindMember(const void* Address,
		ERDGParameterMemberKind ExpectedKind, ERDGParameterMemberKind AlternateKind,
		bool bOptional) const -> const FRDGParameterMemberMetadata&
	{
		const auto& Element = FindElement(Address, ExpectedKind, AlternateKind, bOptional);
		return *Layout->Leaves[Element.LeafIndex].Metadata;
	}

	auto FRDGParameterResolver::ValidateShaderParametersIdentity(
		const void* Data, const FRDGParametersMetadata* InMetadata) const
		-> void
	{
		requiref(Data == Parameters && Layout != nullptr
			&& InMetadata == Layout->Metadata,
			"Render graph pass '{}' attempted composed shader submission from a "
			"copied or foreign parameter object.", PassName);
	}

	auto FRDGParameterResolver::GetColorAttachment(const FRDGColorAttachmentBinding& Parameter) const -> FRDGAttachmentView
	{
		const auto& Element = FindElement(&Parameter, ERDGParameterMemberKind::ColorAttachmentBinding,
			ERDGParameterMemberKind::ColorAttachmentBinding, false);
		return Resources.GetDeclaredAttachment(Element.FieldPath);
	}

	auto FRDGParameterResolver::GetDepthStencilAttachment(const FRDGDepthStencilAttachmentBinding& Parameter) const -> FRDGAttachmentView
	{
		const auto& Element = FindElement(&Parameter, ERDGParameterMemberKind::DepthStencilAttachmentBinding,
			ERDGParameterMemberKind::DepthStencilAttachmentBinding, false);
		return Resources.GetDeclaredAttachment(Element.FieldPath);
	}

	auto FRDGParameterResolver::GetTexture(const FRDGTextureAccess& Parameter) const -> FRHITexture*
	{
		FindMember(&Parameter, ERDGParameterMemberKind::TextureAccess,
			ERDGParameterMemberKind::TextureAccess, false);
		return !Parameter.Texture ? nullptr : Resources.GetTexture(Parameter.Texture);
	}

	auto FRDGParameterResolver::GetBuffer(const FRDGBufferAccess& Parameter) const -> FRHIBuffer*
	{
		FindMember(&Parameter, ERDGParameterMemberKind::BufferAccess,
			ERDGParameterMemberKind::BufferAccess, false);
		return !Parameter.Buffer ? nullptr : Resources.GetBuffer(Parameter.Buffer);
	}

	auto FRDGParameterResolver::GetTexture(
		const FRDGTextureParameter& Parameter) const -> FRHITexture*
	{
		FindMember(&Parameter, ERDGParameterMemberKind::Texture,
			ERDGParameterMemberKind::Texture, false);
		return !Parameter.Texture ? nullptr : Resources.GetTexture(Parameter.Texture);
	}

	auto FRDGParameterResolver::GetTexture(
		const FRDGManagedTextureParameter& Parameter) const -> FRHITexture*
	{
		FindMember(&Parameter, ERDGParameterMemberKind::ManagedTexture,
			ERDGParameterMemberKind::ManagedTexture, false);
		return !Parameter.Texture ? nullptr : Resources.GetTexture(Parameter.Texture);
	}

	auto FRDGParameterResolver::GetBuffer(
		const FRDGBufferParameter& Parameter) const -> FRHIBuffer*
	{
		FindMember(&Parameter, ERDGParameterMemberKind::Buffer,
			ERDGParameterMemberKind::Buffer, false);
		return !Parameter.Buffer ? nullptr : Resources.GetBuffer(Parameter.Buffer);
	}

	namespace
	{
		auto MakeAttachmentView(const FRDGPassResources& Resources,
			FRDGTextureHandle Texture,
			const FRHITextureSubresourceRange& Range,
			const FRDGParameterMemberMetadata& Member)
			-> FRDGAttachmentView
		{
			return {Resources.GetTexture(Texture), Range, Member.LoadAction,
				Member.StoreAction, Member.bPassManagedTransition,
				Member.ResultAccess, ERHIAccess::None, false, &Resources.GetTextureViewCache(Texture)};
		}
	}

	auto FRDGParameterResolver::GetColorAttachment(
		const FRDGColorAttachmentParameter& Parameter) const
		-> FRDGAttachmentView
	{
		const auto& Member = FindMember(&Parameter,
			ERDGParameterMemberKind::ColorAttachment,
			ERDGParameterMemberKind::ManagedColorAttachment, false);
		return !Parameter.Texture ? FRDGAttachmentView{}
			: MakeAttachmentView(Resources, Parameter.Texture, Parameter.Range, Member);
	}

	auto FRDGParameterResolver::GetDepthStencilAttachment(
		const FRDGDepthStencilAttachmentParameter& Parameter) const
		-> FRDGAttachmentView
	{
		const auto& Member = FindMember(&Parameter,
			ERDGParameterMemberKind::DepthStencilAttachment,
			ERDGParameterMemberKind::ManagedDepthStencilAttachment, false);
		return !Parameter.Texture ? FRDGAttachmentView{}
			: MakeAttachmentView(Resources, Parameter.Texture, Parameter.Range, Member);
	}

	FRDGAllocatedResources::FRDGAllocatedResources(uint32 Count)
		: Textures(Count), Buffers(Count), TextureViews(Count), AllocationIds(Count),
		  AliasSources(Count, UINT32_MAX), AllocationDispositions(Count)
	{
	}

}
