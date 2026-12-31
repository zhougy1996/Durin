#pragma once

#include "CoreMinimal.h"

#include "RHIDefinitions.h"

namespace Durin
{
	// Identifies the descriptor category expected by a shader resource binding.
	enum class ERHIBindingType : uint8
	{
		UniformBuffer = 0,
		Texture = 1,
		Sampler = 2,
		// Wire values 3 (dynamic uniform) and 4 (ambiguous storage) are retired.
		StorageImage = 5,
		BufferSRV = 6,
		BufferUAV = 7,
		TexelBufferSRV = 8,
		TexelBufferUAV = 9,
	};

	constexpr auto IsTexelBufferBinding(ERHIBindingType Type) -> bool
	{
		return Type == ERHIBindingType::TexelBufferSRV || Type == ERHIBindingType::TexelBufferUAV;
	}

	constexpr auto IsBufferUAVBinding(ERHIBindingType Type) -> bool
	{
		return Type == ERHIBindingType::BufferUAV || Type == ERHIBindingType::TexelBufferUAV;
	}

	constexpr auto IsBufferBinding(ERHIBindingType Type) -> bool
	{
		return Type == ERHIBindingType::BufferSRV || Type == ERHIBindingType::BufferUAV || IsTexelBufferBinding(Type);
	}

	constexpr auto IsValidBindingType(uint32 Value) -> bool
	{
		return Value <= uint32(ERHIBindingType::TexelBufferUAV) && Value != 3 && Value != 4;
	}

	constexpr auto IsValidBindingType(ERHIBindingType Type) -> bool
	{
		return IsValidBindingType(uint32(Type));
	}

	enum class EShaderResourceShape : uint8
	{
		Unknown, Buffer, Texture1D, Texture2D, Texture2DArray, Texture3D, TextureCube,
		TextureCubeArray, Texture2DMS, Texture2DMSArray, Texture1DArray,
		TexelUInt, TexelInt, TexelFloat,
		Last = TexelFloat
	};

	// Texture1D and Texture1DArray retain their wire values but have no RHI view dimension.
	constexpr auto IsValidDescriptorShape(ERHIBindingType Type, uint32 Shape) -> bool
	{
		using S = EShaderResourceShape;
		switch (Type)
		{
		case ERHIBindingType::UniformBuffer:
		case ERHIBindingType::Sampler:
			return Shape == uint32(S::Unknown);
		case ERHIBindingType::Texture:
			return Shape >= uint32(S::Texture2D) && Shape <= uint32(S::Texture2DMSArray);
		case ERHIBindingType::StorageImage:
			return Shape == uint32(S::Texture2D) || Shape == uint32(S::Texture2DArray) || Shape == uint32(S::Texture3D);
		case ERHIBindingType::BufferSRV:
		case ERHIBindingType::BufferUAV:
			return Shape == uint32(S::Buffer);
		case ERHIBindingType::TexelBufferSRV:
		case ERHIBindingType::TexelBufferUAV:
			return Shape >= uint32(S::TexelUInt) && Shape <= uint32(S::TexelFloat);
		default:
			return false;
		}
	}

	// Compiler offsets within a constant buffer, independent of C++ parameter storage.
	struct FShaderConstantMember
	{
		std::string Name;
		uint32 Offset = 0;
		uint32 Size = 0;
		auto operator==(const FShaderConstantMember&) const -> bool = default;
	};

	// Opaque slot IDs are assigned above RHI. Dirty masks use one bit per slot.
	enum class ERHIUniformBufferStaticSlot : uint8 { Count = 32 };

	// INDEX_NONE_U32 selects the uniform constants. Other indices address the resource table.
	struct FShaderStaticUniformMember
	{
		ERHIUniformBufferStaticSlot Slot = ERHIUniformBufferStaticSlot::Count;
		uint32 ResourceIndex = INDEX_NONE_U32;
		auto operator==(const FShaderStaticUniformMember&) const -> bool = default;
	};

	// Device-facing locations, static assignments and validation facts only.
	struct FShaderDescriptor
	{
		uint32 SetIndex = 0;
		uint32 BindingIndex = 0;
		ERHIBindingType Type = ERHIBindingType::UniformBuffer;
		uint32 ArraySize = 1;
		EShaderResourceShape ResourceShape = EShaderResourceShape::Unknown;
		uint32 ConstantBufferSize = 0;
		uint64 LayoutHash = 0;

		FShaderStaticUniformMember StaticUniform;
		auto Address() const { return std::pair{SetIndex, BindingIndex}; }
		auto operator==(const FShaderDescriptor&) const -> bool = default;
	};
}
