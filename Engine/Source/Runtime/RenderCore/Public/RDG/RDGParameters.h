#pragma once

#include "CoreMinimal.h"

#include "RDG/RDGDefinitions.h"
#include "RDG/RDGParameterTraits.h"

namespace Durin
{
	struct FShaderParameterBinding;
	struct FRHIShaderParameterResource;

	// Carries a graph-local texture handle and its exact runtime subresource range.
	struct FRDGTextureParameter final
	{
		auto operator==(const FRDGTextureParameter&) const -> bool = default;
		FRDGTextureRef Texture = nullptr;
		FRHITextureSubresourceRange Range{};
	};

	// Instance access is normalized when the pass is submitted, never cached in
	// the shared parameter layout. Ranges are exact and discard is independent.
	struct FRDGTextureAccess
	{
		FRDGTextureRef Texture = nullptr;
		FRHITextureSubresourceRange Range{};
		ERDGUse Use = ERDGUse::Read;
		ERHIAccess Access = ERHIAccess::None;
		bool bDiscard = false;
	};

	template<ERHIAccess InAccess>
	struct TRDGTextureAccess final : FRDGTextureAccess
	{
	private:
		static constexpr auto ShaderReads = ERHIAccess::GraphicsShaderRead | ERHIAccess::ComputeShaderRead;
		static constexpr auto ReadWrite = ERHIAccess::GraphicsShaderReadWrite | ERHIAccess::ComputeShaderReadWrite
			| ERHIAccess::ColorAttachmentReadWrite | ERHIAccess::DepthStencilReadWrite;
		static_assert(InAccess != ERHIAccess::None && (EnumHasAllFlags(ShaderReads, InAccess)
			|| InAccess == ERHIAccess::DepthStencilRead || InAccess == ERHIAccess::TransferRead
			|| InAccess == ERHIAccess::TransferWrite
			|| (std::has_single_bit(static_cast<uint32>(InAccess)) && EnumHasAllFlags(ReadWrite, InAccess))),
			"Invalid RDG texture pass access");

	public:
		static constexpr ERHIAccess Access = InAccess;
		static constexpr ERDGUse Use = InAccess == ERHIAccess::TransferWrite ? ERDGUse::Write
			: EnumHasAnyFlags(ReadWrite, InAccess) ? ERDGUse::ReadWrite : ERDGUse::Read;

		constexpr TRDGTextureAccess() : FRDGTextureAccess{nullptr, {}, Use, Access} {}
		constexpr TRDGTextureAccess(FRDGTextureRef InTexture, FRHITextureSubresourceRange InRange)
			: FRDGTextureAccess{InTexture, InRange, Use, Access} {}
	};

	struct FRDGBufferAccess final
	{
		FRDGBufferRef Buffer = nullptr;
		ERDGUse Use = ERDGUse::Read;
		ERHIAccess Access = ERHIAccess::None;
		bool bDiscard = false;
	};

	// Ordinary raster boundaries: the graph owns transitions into and out of
	// attachment access. These declarations have no managed result state.
	struct FRDGColorAttachmentBinding final
	{
		FRDGTextureRef Texture = nullptr;
		FRHITextureSubresourceRange Range{};
		ERHIRenderTargetLoadAction LoadAction = ERHIRenderTargetLoadAction::Load;
		ERHIRenderTargetStoreAction StoreAction = ERHIRenderTargetStoreAction::Store;
		// A resolve is an independent stored write even when the multisample source is discarded.
		FRDGTextureParameter Resolve{};
		auto operator==(const FRDGColorAttachmentBinding&) const -> bool = default;
	};

	struct FRDGDepthStencilAttachmentBinding final
	{
		FRDGTextureRef Texture = nullptr;
		FRHITextureSubresourceRange Range{};
		ERHIRenderTargetLoadAction LoadAction = ERHIRenderTargetLoadAction::Load;
		ERHIRenderTargetStoreAction StoreAction = ERHIRenderTargetStoreAction::Store;
		ERHIAccess Access = ERHIAccess::DepthStencilReadWrite;
		ERHIRenderTargetLoadAction StencilLoadAction = ERHIRenderTargetLoadAction::DontCare;
		ERHIRenderTargetStoreAction StencilStoreAction = ERHIRenderTargetStoreAction::DontCare;
		auto operator==(const FRDGDepthStencilAttachmentBinding&) const -> bool = default;
	};

	struct FRDGAttachmentPolicy final
	{
		ERDGUse Use;
		ERHIAccess Access;
		bool bDiscard;
		bool bStore;
	};

	// The same policy supplies normalized uses and native pipeline/pass layouts.
	RENDERCORE_API auto NormalizeRDGAttachment(ERHIAccess Access,
		ERHIRenderTargetLoadAction Load, ERHIRenderTargetStoreAction Store)
		-> std::optional<FRDGAttachmentPolicy>;
	RENDERCORE_API auto MakeRDGAttachmentLayout(EPixelFormat Format,
		ERHIAccess Access, ERHIRenderTargetLoadAction Load,
		ERHIRenderTargetStoreAction Store = ERHIRenderTargetStoreAction::Store,
		uint8 NumSamples = 1) -> FRHIAttachmentLayout;

	// Carries a graph-local texture whose entry/exit transitions are pass-managed.
	struct FRDGManagedTextureParameter final
	{
		FRDGTextureRef Texture = nullptr;
		FRHITextureSubresourceRange Range{};
	};

	struct FGraphUniformBuffer;

	class FRDGUniformBufferRef
	{
	public:
		explicit operator bool() const { return Uniform != nullptr; }
		auto GetUniformBuffer() const -> FGraphUniformBuffer* { return Uniform; }
		RENDERCORE_API auto GetRHI() const -> FRHIUniformBuffer*;
		RENDERCORE_API auto GetContents() const -> const void*;

	private:
		friend class FRDGBuilder;
		FGraphUniformBuffer* Uniform = nullptr;
	};

	template<class T>
	class TRDGUniformBufferRef final : public FRDGUniformBufferRef
	{
	public:
		auto operator->() const -> const T* { return static_cast<const T*>(GetContents()); }
	};

	// Describes one parameter field in stable declaration order.
	struct FRDGParameterMemberMetadata final
	{
		const char* Name = nullptr;
		uint32 Offset = 0;
		uint32 ElementSize = 0;
		uint32 ArraySize = 1;
		ERDGParameterMemberKind Kind = ERDGParameterMemberKind::Opaque;
		ERDGUse Use = ERDGUse::Read;
		ERHIAccess Access = ERHIAccess::None;
		bool bDiscard = false;
		ERHIAccess ResultAccess = ERHIAccess::None;
		const FRDGParametersMetadata* NestedParameters = nullptr;
	};

	// Resources are in native table order. The constant block has no resource index.
	struct FRDGUniformBufferLayout final
	{
		RENDERCORE_API explicit FRDGUniformBufferLayout(std::span<const FRDGParameterMemberMetadata> Members,
			ERHIUniformBufferStaticSlot Slot = ERHIUniformBufferStaticSlot::Count);

		FRHIUniformBufferLayout RHI;
		const FRDGParameterMemberMetadata* Constants = nullptr;
		std::vector<const FRDGParameterMemberMetadata*> Resources;
	};

	// Describes a complete graph-parameter structure without owning its members.
	struct FRDGParametersMetadata final
	{
		const char* StructName = nullptr;
		uint32 StructSize = 0;
		uint32 StructAlignment = 0;
		std::span<const FRDGParameterMemberMetadata> Members;
		const FRDGUniformBufferLayout* UniformLayout = nullptr;
	};

	struct FRenderTargetBindingSlots;

	// An inline array shares a declaration. Offset is relative to its own parameter block.
	struct FRDGParameterField
	{
		const FRDGParameterMemberMetadata* Member;
		uint32 Offset;
	};

	struct FRDGParameterLayout final
	{
		const FRDGParametersMetadata* Metadata = nullptr;
		std::vector<FRDGParameterField> Textures;
		std::vector<FRDGParameterField> Buffers;
		std::vector<FRDGParameterField> UniformBuffers;
		uint32 RenderTargetsOffset = INDEX_NONE_U32;

	private:
		template<CRDGParameters T>
		friend auto GetRDGParameterLayout() -> const FRDGParameterLayout*;
		RENDERCORE_API FRDGParameterLayout(const FRDGParametersMetadata* InMetadata,
			uint32 ExpectedSize, uint32 ExpectedAlignment);
	};

	// The pass and every registered uniform own a view into graph storage.
	class FRDGParameterStruct final
	{
	public:
		FRDGParameterStruct(const void* Data, const FRDGParameterLayout& InLayout)
			: Contents(static_cast<const std::byte*>(Data)), Layout(InLayout) {}

		auto GetContents() const -> const void* { return Contents; }
		auto GetLayout() const -> const FRDGParameterLayout& { return Layout; }
		auto GetMetadata() const -> const FRDGParametersMetadata* { return Layout.Metadata; }
		auto GetRenderTargets() const -> const FRenderTargetBindingSlots*
		{
			return Layout.RenderTargetsOffset == INDEX_NONE_U32 ? nullptr
				: reinterpret_cast<const FRenderTargetBindingSlots*>(Contents + Layout.RenderTargetsOffset);
		}

		template<typename F>
		void Enumerate(std::span<const FRDGParameterField> Fields, F&& Visit) const
		{
			for (const auto& [Member, Offset] : Fields)
				for (uint32 Index = 0; Index < Member->ArraySize; ++Index)
					Visit(*Member, Contents + Offset + Index * Member->ElementSize);
		}

	private:
		const std::byte* Contents;
		const FRDGParameterLayout& Layout;
	};

	template<typename ParameterStruct, size_t N>
	constexpr auto MakeInlineRDGParametersMetadata(
		std::string_view StructName,
		const std::array<FRDGParameterMemberMetadata, N>& Members,
		const FRDGUniformBufferLayout* UniformLayout = nullptr)
		-> FRDGParametersMetadata
	{
		return FRDGParametersMetadata{
			.StructName = StructName.data(),
			.StructSize = static_cast<uint32>(sizeof(ParameterStruct)),
			.StructAlignment = static_cast<uint32>(alignof(ParameterStruct)),
			.Members = Members,
			.UniformLayout = UniformLayout,
		};
	}

	template<CRDGParameters ParameterStruct>
	auto GetRDGParameterLayout() -> const FRDGParameterLayout*
	{
		static const FRDGParameterLayout Layout(ParameterStruct::GetRDGParametersMetadata(),
			static_cast<uint32>(sizeof(ParameterStruct)), static_cast<uint32>(alignof(ParameterStruct)));
		return &Layout;
	}

	template<typename MemberType>
	struct TRDGParameterMemberTraits
	{
		using ValueType = MemberType;
		static constexpr bool bOptional = false;
		static constexpr uint32 ArraySize = 1;
		static constexpr uint32 ElementSize = sizeof(MemberType);
	};

	// Fixed access uses the same layout and lowering as dynamic access, including in arrays.
	template<ERHIAccess Access>
	struct TRDGParameterMemberTraits<TRDGTextureAccess<Access>> : TRDGParameterMemberTraits<FRDGTextureAccess>
	{
		static_assert(std::is_standard_layout_v<TRDGTextureAccess<Access>>);
		static_assert(sizeof(TRDGTextureAccess<Access>) == sizeof(FRDGTextureAccess));
	};

	template<typename Value>
	struct TRDGParameterMemberTraits<std::optional<Value>>
		: TRDGParameterMemberTraits<Value>
	{
		using ValueType = Value;
		static constexpr bool bOptional = true;
		static constexpr uint32 ElementSize = sizeof(std::optional<Value>);
	};

	template<typename Value, size_t Count>
	struct TRDGParameterMemberTraits<std::array<Value, Count>>
		: TRDGParameterMemberTraits<Value>
	{
		static_assert(Count > 0, "Render graph parameter arrays cannot be empty");
		using ValueType = typename TRDGParameterMemberTraits<Value>::ValueType;
		static constexpr uint32 ArraySize = static_cast<uint32>(Count);
		static constexpr uint32 ElementSize = sizeof(Value);
	};

	namespace RDGPrivate
	{
		template<typename T>
		consteval auto ResourceMemberKind() -> ERDGParameterMemberKind
		{
			using enum ERDGParameterMemberKind;
			if constexpr (std::same_as<T, FRDGTextureParameter>) return Texture;
			else if constexpr (std::same_as<T, FRDGBufferRef>) return Buffer;
			else if constexpr (std::same_as<T, FRDGTextureSRVRef>) return TextureSRV;
			else if constexpr (std::same_as<T, FRDGTextureUAVRef>) return TextureUAV;
			else if constexpr (std::same_as<T, FRDGBufferSRVRef>) return BufferSRV;
			else if constexpr (std::same_as<T, FRDGBufferUAVRef>) return BufferUAV;
			else if constexpr (std::same_as<T, FRDGTextureAccess>) return TextureAccess;
			else if constexpr (std::same_as<T, FRDGBufferAccess>) return BufferAccess;
			else if constexpr (std::same_as<T, FRDGColorAttachmentBinding>) return ColorAttachmentBinding;
			else if constexpr (std::same_as<T, FRDGDepthStencilAttachmentBinding>) return DepthStencilAttachmentBinding;
			else if constexpr (std::same_as<T, FRDGManagedTextureParameter>) return ManagedTexture;
			else static_assert(false, "Unsupported RDG resource member type");
		}
	}

	template<typename ParameterStruct, typename MemberType>
	constexpr auto MakeRDGResourceMetadata(const char* Name, uint32 Offset, ERDGUse Use, ERHIAccess Access,
		bool bDiscard = false, ERHIAccess ResultAccess = ERHIAccess::None) -> FRDGParameterMemberMetadata
	{
		using FTraits = TRDGParameterMemberTraits<MemberType>;
		static_assert(std::is_standard_layout_v<ParameterStruct>,
			"Render graph parameter structs must use standard layout");
		static_assert(!FTraits::bOptional, "Graph resource fields use plain wrappers or arrays of wrappers");
		return FRDGParameterMemberMetadata{
			.Name = Name,
			.Offset = Offset,
			.ElementSize = FTraits::ElementSize,
			.ArraySize = FTraits::ArraySize,
			.Kind = RDGPrivate::ResourceMemberKind<typename FTraits::ValueType>(),
			.Use = Use,
			.Access = Access,
			.bDiscard = bDiscard,
			.ResultAccess = ResultAccess,
		};
	}

	namespace RDGPrivate
	{
		template<typename Resource>
		auto HasResource(const Resource& Parameter) -> bool
		{
			if constexpr (requires { Parameter.Texture; }) return bool(Parameter.Texture);
			else if constexpr (std::same_as<Resource, FRDGBufferAccess>) return Parameter.Buffer != nullptr;
			else return bool(Parameter);
		}
	}

	template<typename ParameterStruct, typename MemberType>
	constexpr auto MakeRDGTextureAccessMetadata(const char* Name, uint32 Offset)
		-> FRDGParameterMemberMetadata
	{
		static_assert(std::same_as<typename TRDGParameterMemberTraits<MemberType>::ValueType, FRDGTextureAccess>);
		return MakeRDGResourceMetadata<ParameterStruct, MemberType>(Name, Offset, ERDGUse::Read, ERHIAccess::None);
	}

	template<typename ParameterStruct, typename MemberType>
	constexpr auto MakeRDGBufferAccessMetadata(const char* Name, uint32 Offset)
		-> FRDGParameterMemberMetadata
	{
		static_assert(std::same_as<typename TRDGParameterMemberTraits<MemberType>::ValueType, FRDGBufferAccess>);
		return MakeRDGResourceMetadata<ParameterStruct, MemberType>(Name, Offset, ERDGUse::Read, ERHIAccess::None);
	}

	// Common resource roles specify access and constrain the accepted wrapper.
	template<typename ParameterStruct, typename MemberType, ERDGPassType Domain = ERDGPassType::Graphics>
	constexpr auto MakeRDGTextureReadMetadata(const char* Name, uint32 Offset)
		-> FRDGParameterMemberMetadata
	{
		static_assert(Domain == ERDGPassType::Graphics || Domain == ERDGPassType::Compute);
		static_assert(std::same_as<typename TRDGParameterMemberTraits<MemberType>::ValueType, FRDGTextureParameter>);
		return MakeRDGResourceMetadata<ParameterStruct, MemberType>(Name, Offset, ERDGUse::Read,
			Domain == ERDGPassType::Graphics ? ERHIAccess::GraphicsShaderRead : ERHIAccess::ComputeShaderRead);
	}

	template<typename ParameterStruct, typename MemberType>
	constexpr auto MakeRDGComputeTextureWriteMetadata(const char* Name, uint32 Offset)
		-> FRDGParameterMemberMetadata
	{
		static_assert(std::same_as<typename TRDGParameterMemberTraits<MemberType>::ValueType, FRDGTextureParameter>);
		return MakeRDGResourceMetadata<ParameterStruct, MemberType>(Name, Offset,
			ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
	}

	// Fixed-function commands supply their own argument offset.
	template<typename ParameterStruct, typename MemberType>
	constexpr auto MakeRDGIndirectArgumentMetadata(const char* Name, uint32 Offset)
		-> FRDGParameterMemberMetadata
	{
		static_assert(std::same_as<typename TRDGParameterMemberTraits<MemberType>::ValueType, FRDGBufferRef>);
		return MakeRDGResourceMetadata<ParameterStruct, MemberType>(Name, Offset, ERDGUse::Read, ERHIAccess::IndirectArgumentRead);
	}

	// The pass owns internal transitions; RDG tracks the declared entry and exit.
	template<typename ParameterStruct, typename MemberType>
	constexpr auto MakeRDGManagedTextureMetadata(const char* Name, uint32 Offset,
		ERHIAccess EntryAccess, bool bDiscard, ERHIAccess ResultAccess)
		-> FRDGParameterMemberMetadata
	{
		static_assert(std::same_as<typename TRDGParameterMemberTraits<MemberType>::ValueType, FRDGManagedTextureParameter>);
		return MakeRDGResourceMetadata<ParameterStruct, MemberType>(Name, Offset,
			ERDGUse::ReadWrite, EntryAccess, bDiscard, ResultAccess);
	}

	template<typename ParameterStruct, typename MemberType>
	constexpr auto MakeRDGBufferSRVMetadata(const char* Name, uint32 Offset) -> FRDGParameterMemberMetadata
	{
		static_assert(std::same_as<typename TRDGParameterMemberTraits<MemberType>::ValueType, FRDGBufferSRVRef>);
		return MakeRDGResourceMetadata<ParameterStruct, MemberType>(Name, Offset,
			ERDGUse::Read, ERHIAccess::None);
	}

	template<typename ParameterStruct, typename MemberType>
	constexpr auto MakeRDGTextureSRVMetadata(const char* Name, uint32 Offset)
		-> FRDGParameterMemberMetadata
	{
		static_assert(std::same_as<typename TRDGParameterMemberTraits<MemberType>::ValueType, FRDGTextureSRVRef>);
		return MakeRDGResourceMetadata<ParameterStruct, MemberType>(Name, Offset, ERDGUse::Read,
			ERHIAccess::None);
	}

	template<typename ParameterStruct, typename MemberType>
	constexpr auto MakeRDGTextureUAVMetadata(const char* Name, uint32 Offset,
		ERDGUse Use, bool bDiscard) -> FRDGParameterMemberMetadata
	{
		static_assert(std::same_as<typename TRDGParameterMemberTraits<MemberType>::ValueType, FRDGTextureUAVRef>);
		return MakeRDGResourceMetadata<ParameterStruct, MemberType>(Name, Offset, Use,
			ERHIAccess::None, bDiscard);
	}

	template<typename ParameterStruct, typename MemberType>
	constexpr auto MakeRDGNestedParameterMemberMetadata(
		const char* Name, uint32 Offset,
		const FRDGParametersMetadata* NestedParameters)
		-> FRDGParameterMemberMetadata
	{
		using FTraits = TRDGParameterMemberTraits<MemberType>;
		static_assert(!FTraits::bOptional,
			"Only graph resource wrappers can be optional");
		static_assert(CRDGParameters<typename FTraits::ValueType>,
			"Nested graph parameter members must have registered metadata");
		static_assert(std::is_standard_layout_v<ParameterStruct>,
			"Render graph parameter structs must use standard layout");
		return {
			.Name = Name,
			.Offset = Offset,
			.ElementSize = FTraits::ElementSize,
			.ArraySize = FTraits::ArraySize,
			.Kind = ERDGParameterMemberKind::Nested,
			.NestedParameters = NestedParameters,
		};
	}

	template<class T>
	auto MakeRDGUniformBufferMetadata(const char* Name, uint32 Offset) -> FRDGParameterMemberMetadata
	{
		using Ref = TRDGUniformBufferRef<T>;
		return {.Name = Name, .Offset = Offset, .ElementSize = sizeof(Ref),
			.Kind = ERDGParameterMemberKind::UniformBuffer, .NestedParameters = T::GetRDGParametersMetadata()};
	}

	// Non-graph shader inputs participate in binding without a resource transition.
	template<typename ParameterStruct, typename MemberType>
	constexpr auto MakeRDGOpaqueMemberMetadata(const char* Name, uint32 Offset)
		-> FRDGParameterMemberMetadata
	{
		using FTraits = TRDGParameterMemberTraits<MemberType>;
		static_assert(std::is_standard_layout_v<ParameterStruct>,
			"Render graph parameter structs must use standard layout");
		return {
			.Name = Name,
			.Offset = Offset,
			.ElementSize = FTraits::ElementSize,
			.ArraySize = FTraits::ArraySize,
			.Kind = ERDGParameterMemberKind::Opaque,
		};
	}

	template<typename MemberType>
	constexpr auto MakeRDGUniformConstantsMetadata(const char* Name, uint32 Offset) -> FRDGParameterMemberMetadata
	{
		static_assert(std::is_trivially_copyable_v<MemberType>);
		return {.Name = Name, .Offset = Offset, .ElementSize = sizeof(MemberType),
			.Kind = ERDGParameterMemberKind::UniformConstants};
	}

	constexpr auto MakeRDGSamplerMetadata(const char* Name, uint32 Offset) -> FRDGParameterMemberMetadata
	{
		return {.Name = Name, .Offset = Offset, .ElementSize = sizeof(FRHISampler*), .Kind = ERDGParameterMemberKind::Sampler};
	}

	class FRHICommandListBase;
	class FRHISubCommandList;
} // namespace Durin
