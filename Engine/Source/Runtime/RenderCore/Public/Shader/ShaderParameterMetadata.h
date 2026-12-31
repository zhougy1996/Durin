#pragma once

#include "CoreMinimal.h"
#include "RHIAccess.h"
#include "RHIShaderBindingLayout.h"

namespace Durin
{
	struct FShaderParametersMetadata;

	// Host field types distinguish graph references from direct RHI values sharing a descriptor type.
	enum class EShaderParameterType : uint8
	{
		UniformBuffer,
		Texture,
		Sampler,
		StorageImage,
		BufferSRV,
		BufferUAV,
		TexelBufferSRV,
		TexelBufferUAV,
		GraphUniformBuffer,
		GraphTexture,
		GraphStorageImage,
		GraphBufferSRV,
		GraphBufferUAV,
		GraphTexelBufferSRV,
		GraphTexelBufferUAV,

		// Structure and pass-only fields do not represent shader descriptors.
		Struct,
		StructInclude,
		PassStruct,
		DirectTexture,
		DirectBuffer,
		TextureAccess,
		BufferAccess,
		RenderTargetBindingSlots,
		UniformConstants,
	};

	constexpr auto IsGraphParameter(EShaderParameterType Type) -> bool
	{
		using enum EShaderParameterType;
		switch (Type)
		{
		case GraphUniformBuffer:
		case GraphTexture:
		case GraphStorageImage:
		case GraphBufferSRV:
		case GraphBufferUAV:
		case GraphTexelBufferSRV:
		case GraphTexelBufferUAV: return true;
		default: return false;
		}
	}

	constexpr auto TryGetBindingType(EShaderParameterType Type) -> std::optional<ERHIBindingType>
	{
		using enum EShaderParameterType;
		switch (Type)
		{
		case Sampler: return ERHIBindingType::Sampler;
		case UniformBuffer:
		case GraphUniformBuffer: return ERHIBindingType::UniformBuffer;
		case Texture:
		case GraphTexture: return ERHIBindingType::Texture;
		case StorageImage:
		case GraphStorageImage: return ERHIBindingType::StorageImage;
		case BufferSRV:
		case GraphBufferSRV: return ERHIBindingType::BufferSRV;
		case BufferUAV:
		case GraphBufferUAV: return ERHIBindingType::BufferUAV;
		case TexelBufferSRV:
		case GraphTexelBufferSRV: return ERHIBindingType::TexelBufferSRV;
		case TexelBufferUAV:
		case GraphTexelBufferUAV: return ERHIBindingType::TexelBufferUAV;
		default: return std::nullopt;
		}
	}

	constexpr auto GetBindingType(EShaderParameterType Type) -> ERHIBindingType
	{
		const auto Binding = TryGetBindingType(Type);
		require(Binding.has_value());
		return *Binding;
	}

	// Identifies one reflected shader resource at its byte offset and descriptor location.
	struct FShaderParameterBinding
	{
		uint32 Offset = 0;
		uint32 SetIndex = 0;
		uint32 BindingIndex = 0;
		EShaderParameterType Type = EShaderParameterType::UniformBuffer;
		uint32 ArraySize = 1;
		auto operator==(const FShaderParameterBinding&) const -> bool = default;
	};

	// Describes the layout and binding semantics of one C++ shader-parameter member.
	struct FShaderParameterMemberMetadata
	{
		const char* Name = nullptr;
		uint32 Offset = 0;
		uint32 Size = 0;
		uint32 ArraySize = 1;
		EShaderParameterType Type = EShaderParameterType::UniformBuffer;
		bool bOptional = false;
		// Nested metadata uses Offset relative to the containing structure.
		const FShaderParametersMetadata* StructMetadata = nullptr;
		FShaderStaticUniformMember StaticUniform;
		uint32 ConstantBufferSize = 0;
		std::span<const FShaderConstantMember> ConstantMembers;
		ERHIAccess Access = ERHIAccess::None;
		bool bDiscard = false;

		constexpr auto GetElementSize() const -> uint32 { return Size / ArraySize; }
		constexpr bool IsStruct() const
		{
			using enum EShaderParameterType;
			return Type == Struct || Type == StructInclude || Type == PassStruct;
		}
		constexpr bool IsShaderMember() const
		{
			using enum EShaderParameterType;
			return TryGetBindingType(Type).has_value() || Type == Struct || Type == StructInclude;
		}
	};

	// Describes a complete shader-parameter structure without owning its member storage.
	struct FShaderParametersMetadata
	{
		static constexpr uint32 MaxDepth = 64;
		const char* StructName = nullptr;
		uint32 StructSize = 0;
		uint32 StructAlignment = 0;
		std::span<const FShaderParameterMemberMetadata> Members;
		// Disengaged for ordinary parameters. Count denotes a uniform without a static slot.
		std::optional<ERHIUniformBufferStaticSlot> UniformSlot;
	};

	template<typename T, size_t N>
	constexpr auto MakeInlineShaderParametersMetadata(std::string_view Name,
		const std::array<FShaderParameterMemberMetadata, N>& Members,
		std::optional<ERHIUniformBufferStaticSlot> UniformSlot = std::nullopt) -> FShaderParametersMetadata
	{
		static_assert(std::is_standard_layout_v<T>);
		return {Name.data(), sizeof(T), alignof(T), Members, UniformSlot};
	}
}
