#pragma once

#include "CoreMinimal.h"

#include "RDG/RDGDefinitions.h"
#include "RDG/RDGParameterTraits.h"
#include "Shader/ShaderParameterMetadata.h"

namespace Durin
{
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
		ERHIAccess Access = ERHIAccess::None;
		bool bDiscard = false;
	};

	namespace RDGPrivate
	{
		constexpr bool IsResourceAccessAllowed(ERDGResourceKind Kind, ERHIAccess Access)
		{
			using enum ERHIAccess;
			constexpr auto Common = GraphicsShaderRead | ComputeShaderRead | GraphicsShaderReadWrite
				| ComputeShaderReadWrite | TransferRead | TransferWrite | HostRead | HostWrite;
			constexpr auto TextureOnly = ColorAttachmentReadWrite | DepthStencilReadWrite | DepthStencilRead | Present;
			constexpr auto BufferOnly = VertexBufferRead | IndexBufferRead | GraphicsUniformRead
				| ComputeUniformRead | IndirectArgumentRead;
			return Access != None && EnumHasAllFlags(Common | (Kind == ERDGResourceKind::Texture ? TextureOnly : BufferOnly), Access);
		}

		constexpr bool IsPassResourceAccess(ERDGResourceKind Kind, ERHIAccess Access)
		{
			return IsResourceAccessAllowed(Kind, Access)
				&& (!EnumHasAnyFlags(Access, ERHIAccess::TransferRead) || Access == ERHIAccess::TransferRead)
				&& !EnumHasAnyFlags(Access, ERHIAccess::HostRead | ERHIAccess::HostWrite | ERHIAccess::Present)
				&& (!IsWritableAccess(Access) || std::has_single_bit(static_cast<uint32>(Access)));
		}
	}

	template<ERHIAccess InAccess>
	struct TRDGTextureAccess final : FRDGTextureAccess
	{
		static_assert(RDGPrivate::IsPassResourceAccess(ERDGResourceKind::Texture, InAccess),
			"Invalid RDG texture pass access");
		static constexpr ERHIAccess Access = InAccess;

		constexpr TRDGTextureAccess() : FRDGTextureAccess{nullptr, {}, Access} {}
		constexpr TRDGTextureAccess(FRDGTextureRef InTexture, FRHITextureSubresourceRange InRange, bool bInDiscard = false)
			: FRDGTextureAccess{InTexture, InRange, Access, bInDiscard} {}
	};

	struct FRDGBufferAccess final
	{
		FRDGBufferRef Buffer = nullptr;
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
		FClearValueBinding ClearValue{};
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
		FClearValueBinding ClearValue{1.0f, 0u};
	};

	RENDERCORE_API auto MakeRDGAttachmentLayout(EPixelFormat Format,
		ERHIAccess Access, ERHIRenderTargetLoadAction Load,
		ERHIRenderTargetStoreAction Store = ERHIRenderTargetStoreAction::Store,
		uint8 NumSamples = 1) -> FRHIAttachmentLayout;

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
		using FParameters = T;
		auto operator->() const -> const T* { return static_cast<const T*>(GetContents()); }
	};

	constexpr bool IsGraphView(EShaderParameterType Type)
	{
		return IsGraphParameter(Type) && Type != EShaderParameterType::GraphUniformBuffer;
	}

	constexpr bool IsGraphBuffer(EShaderParameterType Type)
	{
		using enum EShaderParameterType;
		return Type == DirectBuffer || Type == BufferAccess || (IsGraphView(Type) && IsBufferBinding(GetBindingType(Type)));
	}

	constexpr bool IsGraphTexture(EShaderParameterType Type)
	{
		using enum EShaderParameterType;
		return Type == DirectTexture || Type == TextureAccess || Type == GraphTexture || Type == GraphStorageImage;
	}

	struct FRenderTargetBindingSlots;

	// Offset is absolute within this block. Stride also covers arrays of typed access wrappers.
	struct FRDGParameterField
	{
		uint32 Offset;
		uint32 ArraySize;
		uint32 Stride;
		ERHIAccess Access;
		EShaderParameterType Type;
		bool bDiscard;

		FRDGParameterField(const FShaderParameterMemberMetadata& Field, uint32 InOffset)
			: Offset(InOffset), ArraySize(Field.ArraySize), Stride(Field.GetElementSize())
			, Access(Field.Access), Type(Field.Type), bDiscard(Field.bDiscard) {}
	};

	struct FRDGParameterLayout final
	{
		struct FUniformData
		{
			FRHIUniformBufferLayout RHI;
			uint32 ConstantsOffset = INDEX_NONE_U32;
			// Parallel to RHI.Resources in declaration order, including samplers.
			std::vector<uint32> ResourceOffsets;
		};

		const FShaderParametersMetadata* Metadata = nullptr;
		std::vector<FRDGParameterField> Textures;
		std::vector<FRDGParameterField> Buffers;
		std::vector<uint32> UniformBufferOffsets;
		uint32 RenderTargetsOffset = INDEX_NONE_U32;
		std::unique_ptr<const FUniformData> Uniform;

	private:
		template<CRDGParameters T>
		friend auto GetRDGParameterLayout() -> const FRDGParameterLayout*;
		RENDERCORE_API FRDGParameterLayout(const FShaderParametersMetadata* InMetadata,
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
		auto GetMetadata() const -> const FShaderParametersMetadata* { return Layout.Metadata; }
		auto GetRenderTargets() const -> const FRenderTargetBindingSlots*
		{
			return Layout.RenderTargetsOffset == INDEX_NONE_U32 ? nullptr
				: reinterpret_cast<const FRenderTargetBindingSlots*>(Contents + Layout.RenderTargetsOffset);
		}

		template<typename F>
		void Enumerate(std::span<const FRDGParameterField> Fields, F&& Visit) const
		{
			for (const auto& Field : Fields)
				for (uint32 Index = 0; Index < Field.ArraySize; ++Index)
					Visit(Field, Contents + Field.Offset + Index * Field.Stride);
		}

	private:
		const std::byte* Contents;
		const FRDGParameterLayout& Layout;
	};

	template<CRDGParameters ParameterStruct>
	auto GetRDGParameterLayout() -> const FRDGParameterLayout*
	{
		static const FRDGParameterLayout Layout(ParameterStruct::GetStructMetadata(),
			static_cast<uint32>(sizeof(ParameterStruct)), static_cast<uint32>(alignof(ParameterStruct)));
		return &Layout;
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

		template<typename T>
		struct TMemberTraits
		{
			using Element = T;
			static constexpr uint32 Count = 1;
		};

		template<typename T, size_t N>
		struct TMemberTraits<std::array<T, N>>
		{
			static_assert(N > 0 && N <= UINT32_MAX);
			using Element = T;
			static constexpr uint32 Count = N;
		};

		template<typename Owner, typename Member, uint32 Offset, ERHIAccess Access = ERHIAccess::None,
			bool bDiscard = false, bool bTexel = false>
		constexpr auto MakeMember(const char* Name) -> FShaderParameterMemberMetadata
		{
			using T = typename TMemberTraits<Member>::Element;
			using B = EShaderParameterType;
			constexpr auto Count = TMemberTraits<Member>::Count;
			static_assert(alignof(Owner) >= alignof(Member) && Offset % alignof(Member) == 0);
			static_assert(sizeof(Member) == sizeof(T) * Count);
			constexpr bool bDirect = std::same_as<T, FRDGTextureParameter> || std::same_as<T, FRDGBufferRef>;
			if constexpr (bDirect)
			{
				constexpr auto Kind = std::same_as<T, FRDGBufferRef> ? ERDGResourceKind::Buffer : ERDGResourceKind::Texture;
				static_assert(IsPassResourceAccess(Kind, Access), "Invalid fixed resource access");
			}
			else static_assert(Access == ERHIAccess::None, "Only direct resources accept fixed access");
			static_assert(!bDiscard || IsWritableAccess(Access) || std::same_as<T, FRDGTextureUAVRef>
				|| std::same_as<T, FRDGBufferUAVRef>, "Discard requires a writable resource");
			static_assert(!bTexel || std::same_as<T, FRDGBufferSRVRef> || std::same_as<T, FRDGBufferUAVRef>);

			FShaderParameterMemberMetadata Field{.Name = Name, .Offset = Offset, .Size = sizeof(Member),
				.ArraySize = Count, .Access = Access, .bDiscard = bDiscard};
			if constexpr (std::same_as<T, FRDGTextureParameter>) Field.Type = B::DirectTexture;
			else if constexpr (std::same_as<T, FRDGBufferRef>) Field.Type = B::DirectBuffer;
			else if constexpr (std::same_as<T, FRDGTextureSRVRef>) Field.Type = B::GraphTexture;
			else if constexpr (std::same_as<T, FRDGTextureUAVRef>) Field.Type = B::GraphStorageImage;
			else if constexpr (std::same_as<T, FRDGBufferSRVRef>) Field.Type = bTexel ? B::GraphTexelBufferSRV : B::GraphBufferSRV;
			else if constexpr (std::same_as<T, FRDGBufferUAVRef>) Field.Type = bTexel ? B::GraphTexelBufferUAV : B::GraphBufferUAV;
			else if constexpr (std::same_as<T, FRDGBufferAccess>) Field.Type = B::BufferAccess;
			else if constexpr (std::derived_from<T, FRDGTextureAccess>)
			{
				static_assert(std::is_standard_layout_v<T> && sizeof(T) == sizeof(FRDGTextureAccess));
				Field.Type = B::TextureAccess;
			}
			else if constexpr (std::same_as<T, FRHISampler*>) Field.Type = B::Sampler;
			else if constexpr (std::derived_from<T, FRDGUniformBufferRef>)
			{
				static_assert(std::same_as<Member, T> && sizeof(T) == sizeof(FRDGUniformBufferRef));
				using Parameters = typename T::FParameters;
				Field.Type = B::GraphUniformBuffer;
				Field.StructMetadata = Parameters::GetStructMetadata();
			}
			else if constexpr (CRDGParameters<T>)
			{
				static_assert(std::is_standard_layout_v<T>);
				static_assert(!std::same_as<T, FRenderTargetBindingSlots> || std::same_as<Member, T>);
				Field.Type = B::PassStruct;
				Field.StructMetadata = T::GetStructMetadata();
			}
			else static_assert(false, "Unsupported RDG member");
			Field.bOptional = IsGraphParameter(Field.Type);
			return Field;
		}

		template<typename Owner, typename T, uint32 Offset>
		consteval auto MakeConstants(const char* Name) -> FShaderParameterMemberMetadata
		{
			static_assert(std::is_trivially_copyable_v<T> && alignof(Owner) >= alignof(T) && Offset % alignof(T) == 0);
			return {.Name = Name, .Offset = Offset, .Size = sizeof(T), .Type = EShaderParameterType::UniformConstants};
		}
	}

#define RDG_MEMBER(Owner, Name, ...) \
	::Durin::RDGPrivate::MakeMember<Owner, decltype(Owner::Name), offsetof(Owner, Name) __VA_OPT__(,) __VA_ARGS__>(#Name)

#define RDG_UNIFORM_CONSTANTS(Owner, Name) \
	::Durin::RDGPrivate::MakeConstants<Owner, decltype(Owner::Name), offsetof(Owner, Name)>(#Name)

	template<typename Uniform, uint32 Offset, ERHIBindingType Type>
	consteval auto MakeStaticUniformMember() -> FShaderStaticUniformMember
	{
		constexpr auto Binding = [] {
			uint32 Index = 0;
			for (const auto& Field : Uniform::GetUniformMembers())
			{
				const bool bConstants = Field.Type == EShaderParameterType::UniformConstants;
				if (Field.Offset == Offset)
				{
					if ((bConstants ? ERHIBindingType::UniformBuffer : GetBindingType(Field.Type)) != Type) break;
					return FShaderStaticUniformMember{Uniform::StaticSlot, bConstants ? INDEX_NONE_U32 : Index};
				}
				if (!bConstants) ++Index;
			}
			return FShaderStaticUniformMember{};
		}();
		static_assert(Binding.Slot != ERHIUniformBufferStaticSlot::Count, "Missing or incompatible static uniform member");
		return Binding;
	}

	class FRHICommandListBase;
	class FRHISubCommandList;
} // namespace Durin
