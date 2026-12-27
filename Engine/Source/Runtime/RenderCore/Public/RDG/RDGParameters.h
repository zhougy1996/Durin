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
		constexpr FRDGBufferAccess() = default;
		constexpr FRDGBufferAccess(FRDGBufferParameter InBinding, ERDGUse InUse, ERHIAccess InAccess, bool Discard = false)
			: Binding(InBinding), Use(InUse), Access(InAccess), bDiscard(Discard) {}
		constexpr FRDGBufferAccess(FRDGBufferRef Buffer, uint64 Offset, uint64 Size,
			ERDGUse InUse, ERHIAccess InAccess, bool Discard = false)
			: FRDGBufferAccess({Buffer, Offset, Size}, InUse, InAccess, Discard) {}

		FRDGBufferParameter Binding;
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

	template<class T>
	class TRDGUniformBufferRef
	{
	public:
		TRDGUniformBufferRef() = default;
		// Returns null outside recording or when the current pass did not declare this reference.
		auto GetRHI() const -> FRHIUniformBuffer*;
		auto operator->() const -> const T* { return Data; }
	private:
		friend class FRDGBuilder;
		const T* Data = nullptr;
	};

	// Describes one parameter field in stable declaration order.
	struct FRDGParameterMemberMetadata final
	{
		const char* Name = nullptr;
		uint32 Offset = 0;
		uint32 ElementSize = 0;
		uint32 ArraySize = 1;
		ERDGParameterMemberKind Kind =
			ERDGParameterMemberKind::Texture;
		ERDGResourceKind ResourceKind = ERDGResourceKind::Texture;
		ERDGParameterRangeKind RangeKind =
			ERDGParameterRangeKind::None;
		ERDGUse Use = ERDGUse::Read;
		ERHIAccess Access = ERHIAccess::None;
		bool bDiscard = false;
		bool bPassManagedTransition = false;
		ERHIAccess ResultAccess = ERHIAccess::None;
		const FRDGParametersMetadata* NestedParameters = nullptr;
		const void* (*ReadUniform)(const void*) = nullptr;
		// When enabled, this exact graph member also supplies one reflected
		// shader resource binding. Reflection still owns descriptor coordinates.
		bool bShaderBinding = false;
		const char* ShaderBindingName = nullptr;
		ERHIBindingType ShaderBindingType = ERHIBindingType::Texture;
	};

	// Describes a complete graph-parameter structure without owning its members.
	struct FRDGParametersMetadata final
	{
		const char* StructName = nullptr;
		uint32 StructSize = 0;
		uint32 StructAlignment = 0;
		std::span<const FRDGParameterMemberMetadata> Members;
		bool bResourceUniformBuffer = false;
		ERHIUniformBufferStaticSlot StaticSlot = ERHIUniformBufferStaticSlot::Count;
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

		template<typename F>
		void EnumerateShaderBindings(F&& Visit) const
		{
			for (const auto* Fields : {&Textures, &Buffers, &UniformBuffers})
				for (const auto& Field : *Fields)
					if (Field.Member->bShaderBinding) Visit(Field);
		}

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
		const std::array<FRDGParameterMemberMetadata, N>& Members, bool bResourceUniformBuffer = false,
		ERHIUniformBufferStaticSlot StaticSlot = ERHIUniformBufferStaticSlot::Count)
		-> FRDGParametersMetadata
	{
		return FRDGParametersMetadata{
			.StructName = StructName.data(),
			.StructSize = static_cast<uint32>(sizeof(ParameterStruct)),
			.StructAlignment = static_cast<uint32>(alignof(ParameterStruct)),
			.Members = Members,
			.bResourceUniformBuffer = bResourceUniformBuffer,
			.StaticSlot = StaticSlot,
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

	template<typename ParameterStruct, typename MemberType, typename ExpectedType>
	constexpr auto MakeRDGResourceParameterMemberMetadata(
		const char* Name, uint32 Offset, ERDGParameterMemberKind Kind,
		ERDGResourceKind ResourceKind,
		ERDGParameterRangeKind RangeKind, ERDGUse Use,
		ERHIAccess Access, bool bDiscard = false,
		bool bPassManagedTransition = false,
		ERHIAccess ResultAccess = ERHIAccess::None)
		-> FRDGParameterMemberMetadata
	{
		using FTraits = TRDGParameterMemberTraits<MemberType>;
		constexpr bool bExpectedWrapper =
			std::same_as<ExpectedType, FRDGTextureParameter>
			|| std::same_as<ExpectedType, FRDGTextureSRVRef>
			|| std::same_as<ExpectedType, FRDGTextureUAVRef>
			|| std::same_as<ExpectedType, FRDGBufferSRVRef>
			|| std::same_as<ExpectedType, FRDGBufferUAVRef>
			|| std::same_as<ExpectedType, FRDGBufferParameter>
			|| std::same_as<ExpectedType, FRDGTextureAccess>
			|| std::same_as<ExpectedType, FRDGBufferAccess>
			|| std::same_as<ExpectedType, FRDGColorAttachmentBinding>
			|| std::same_as<ExpectedType, FRDGDepthStencilAttachmentBinding>
			|| std::same_as<ExpectedType, FRDGManagedTextureParameter>;
		static_assert(bExpectedWrapper,
			"Render graph resource metadata requires a typed graph wrapper");
		static_assert(std::same_as<typename FTraits::ValueType, ExpectedType>,
			"Render graph parameter member type does not match its declaration");
		static_assert(std::is_standard_layout_v<ParameterStruct>,
			"Render graph parameter structs must use standard layout");
		static_assert(!FTraits::bOptional, "Graph resource fields use plain wrappers or arrays of wrappers");
		return FRDGParameterMemberMetadata{
			.Name = Name,
			.Offset = Offset,
			.ElementSize = FTraits::ElementSize,
			.ArraySize = FTraits::ArraySize,
			.Kind = Kind,
			.ResourceKind = ResourceKind,
			.RangeKind = RangeKind,
			.Use = Use,
			.Access = Access,
			.bDiscard = bDiscard,
			.bPassManagedTransition = bPassManagedTransition,
			.ResultAccess = ResultAccess,
		};
	}

	namespace RDGPrivate
	{
		template<typename Resource>
		auto HasResource(const Resource& Parameter) -> bool
		{
			if constexpr (requires { Parameter.Texture; }) return bool(Parameter.Texture);
			else if constexpr (std::same_as<Resource, FRDGBufferParameter>) return Parameter.GetBuffer() != nullptr;
			else if constexpr (std::same_as<Resource, FRDGBufferAccess>) return Parameter.Binding.GetBuffer() != nullptr;
			else return bool(Parameter);
		}
	}

	template<typename ParameterStruct, typename MemberType>
	constexpr auto MakeRDGTextureAccessMetadata(const char* Name, uint32 Offset)
		-> FRDGParameterMemberMetadata
	{
		return MakeRDGResourceParameterMemberMetadata<ParameterStruct, MemberType,
			FRDGTextureAccess>(Name, Offset, ERDGParameterMemberKind::TextureAccess,
			ERDGResourceKind::Texture, ERDGParameterRangeKind::TextureSubresource,
			ERDGUse::Read, ERHIAccess::None);
	}

	template<typename ParameterStruct, typename MemberType>
	constexpr auto MakeRDGBufferAccessMetadata(const char* Name, uint32 Offset)
		-> FRDGParameterMemberMetadata
	{
		return MakeRDGResourceParameterMemberMetadata<ParameterStruct, MemberType,
			FRDGBufferAccess>(Name, Offset, ERDGParameterMemberKind::BufferAccess,
			ERDGResourceKind::Buffer, ERDGParameterRangeKind::BufferBytes,
			ERDGUse::Read, ERHIAccess::None);
	}

	// Common texture roles fix wrapper, range, use, and access as one contract.
	template<typename ParameterStruct, typename MemberType, ERDGPassType Domain = ERDGPassType::Graphics>
	constexpr auto MakeRDGTextureReadMetadata(const char* Name, uint32 Offset)
		-> FRDGParameterMemberMetadata
	{
		static_assert(Domain == ERDGPassType::Graphics || Domain == ERDGPassType::Compute);
		return MakeRDGResourceParameterMemberMetadata<ParameterStruct, MemberType,
			FRDGTextureParameter>(Name, Offset, ERDGParameterMemberKind::Texture,
			ERDGResourceKind::Texture, ERDGParameterRangeKind::TextureSubresource,
			ERDGUse::Read, Domain == ERDGPassType::Graphics
				? ERHIAccess::GraphicsShaderRead : ERHIAccess::ComputeShaderRead);
	}

	template<typename ParameterStruct, typename MemberType>
	constexpr auto MakeRDGComputeTextureWriteMetadata(const char* Name, uint32 Offset)
		-> FRDGParameterMemberMetadata
	{
		return MakeRDGResourceParameterMemberMetadata<ParameterStruct, MemberType,
			FRDGTextureParameter>(Name, Offset, ERDGParameterMemberKind::Texture,
			ERDGResourceKind::Texture, ERDGParameterRangeKind::TextureSubresource,
			ERDGUse::Write, ERHIAccess::ComputeShaderReadWrite, true);
	}

	// Declares the exact fixed-function argument range consumed by one indirect
	// draw or dispatch. It is deliberately not a reflected shader binding.
	template<typename ParameterStruct, typename MemberType>
	constexpr auto MakeRDGIndirectArgumentMetadata(const char* Name, uint32 Offset)
		-> FRDGParameterMemberMetadata
	{
		return MakeRDGResourceParameterMemberMetadata<ParameterStruct, MemberType,
			FRDGBufferParameter>(Name, Offset, ERDGParameterMemberKind::Buffer,
			ERDGResourceKind::Buffer, ERDGParameterRangeKind::BufferBytes,
			ERDGUse::Read, ERHIAccess::IndirectArgumentRead);
	}

	// The pass owns internal transitions; RDG tracks the declared entry and exit.
	template<typename ParameterStruct, typename MemberType>
	constexpr auto MakeRDGManagedTextureMetadata(const char* Name, uint32 Offset,
		ERHIAccess EntryAccess, bool bDiscard, ERHIAccess ResultAccess)
		-> FRDGParameterMemberMetadata
	{
		return MakeRDGResourceParameterMemberMetadata<ParameterStruct, MemberType,
			FRDGManagedTextureParameter>(Name, Offset, ERDGParameterMemberKind::ManagedTexture,
			ERDGResourceKind::Texture, ERDGParameterRangeKind::TextureSubresource,
			ERDGUse::ReadWrite, EntryAccess, bDiscard, true, ResultAccess);
	}

	// Shader annotations decorate an existing semantic declaration without changing its use.
	constexpr auto WithRDGShaderBinding(FRDGParameterMemberMetadata Metadata,
		ERHIBindingType BindingType, const char* BindingName = nullptr)
		-> FRDGParameterMemberMetadata
	{
		Metadata.bShaderBinding = true;
		Metadata.ShaderBindingName = BindingName != nullptr ? BindingName : Metadata.Name;
		Metadata.ShaderBindingType = BindingType;
		return Metadata;
	}

	template<typename ParameterStruct, typename MemberType, ERDGPassType Domain>
	constexpr auto MakeRDGTextureSRVMetadata(const char* Name, uint32 Offset)
		-> FRDGParameterMemberMetadata
	{
		static_assert(Domain == ERDGPassType::Graphics || Domain == ERDGPassType::Compute);
		return WithRDGShaderBinding(MakeRDGResourceParameterMemberMetadata<
			ParameterStruct, MemberType, FRDGTextureSRVRef>(
				Name, Offset, ERDGParameterMemberKind::TextureSRV, ERDGResourceKind::Texture,
				ERDGParameterRangeKind::TextureSubresource, ERDGUse::Read,
				Domain == ERDGPassType::Graphics ? ERHIAccess::GraphicsShaderRead
					: ERHIAccess::ComputeShaderRead), ERHIBindingType::Texture);
	}

	template<typename ParameterStruct, typename MemberType>
	constexpr auto MakeRDGComputeTextureSRVMetadata(const char* Name, uint32 Offset)
		-> FRDGParameterMemberMetadata
	{
		return MakeRDGTextureSRVMetadata<ParameterStruct, MemberType, ERDGPassType::Compute>(Name, Offset);
	}

	template<typename ParameterStruct, typename MemberType>
	constexpr auto MakeRDGComputeTextureUAVMetadata(const char* Name, uint32 Offset,
		ERDGUse Use, bool bDiscard) -> FRDGParameterMemberMetadata
	{
		return WithRDGShaderBinding(MakeRDGResourceParameterMemberMetadata<
			ParameterStruct, MemberType, FRDGTextureUAVRef>(
				Name, Offset, ERDGParameterMemberKind::TextureUAV, ERDGResourceKind::Texture,
				ERDGParameterRangeKind::TextureSubresource, Use,
				ERHIAccess::ComputeShaderReadWrite, bDiscard), ERHIBindingType::StorageImage);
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

	template<class T, uint32 Count = 1>
	auto MakeRDGUniformBufferMetadata(const char* Name, uint32 Offset) -> FRDGParameterMemberMetadata
	{
		using Ref = TRDGUniformBufferRef<T>;
		return {.Name = Name, .Offset = Offset, .ElementSize = sizeof(Ref), .ArraySize = Count,
			.Kind = ERDGParameterMemberKind::Nested, .NestedParameters = T::GetRDGParametersMetadata(),
			.ReadUniform = [](const void* Address) -> const void* {
				const auto& Uniform = *static_cast<const Ref*>(Address);
				return Uniform.operator->();
			}};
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

	class FRHICommandListBase;
	class FRHISubCommandList;
	namespace RDGPrivate
	{
		RENDERCORE_API auto GetUniformBufferRHI(const void* Data) -> FRHIUniformBuffer*;
	}

	template<class T>
	auto TRDGUniformBufferRef<T>::GetRHI() const -> FRHIUniformBuffer*
	{
		return RDGPrivate::GetUniformBufferRHI(Data);
	}
} // namespace Durin
