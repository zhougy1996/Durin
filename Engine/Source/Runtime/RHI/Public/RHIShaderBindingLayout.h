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
		UniformBufferDynamic = 3,
		// 4 was the ambiguous storage buffer wire value.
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
		return Value <= uint32(ERHIBindingType::TexelBufferUAV) && Value != 4;
	}

	constexpr auto IsValidBindingType(ERHIBindingType Type) -> bool
	{
		return IsValidBindingType(uint32(Type));
	}

	// Defines a byte range of push constants visible to selected shader stages.
	struct FPushConstantRange
	{
		EShaderStageFlags StageFlags;
		uint32 Offset;
		uint32 Size;

		auto operator==(const FPushConstantRange&) const -> bool = default;
	};

	enum class EShaderResourceShape : uint8
	{
		Unknown, Buffer, Texture1D, Texture2D, Texture2DArray, Texture3D, TextureCube,
		TextureCubeArray, Texture2DMS, Texture2DMSArray, Texture1DArray,
		TexelUInt, TexelInt, TexelFloat,
		Last = TexelFloat
	};

	// Serialized shader reflection must carry a numeric class for each texel descriptor.
	constexpr auto IsValidReflectedShape(ERHIBindingType Type, uint32 Shape) -> bool
	{
		return Shape <= uint32(EShaderResourceShape::Last)
			&& IsTexelBufferBinding(Type) == (Shape >= uint32(EShaderResourceShape::TexelUInt));
	}

	// Compiler offsets within a constant buffer, independent of C++ parameter storage.
	struct FShaderConstantMember
	{
		std::string Name;
		uint32 Offset = 0;
		uint32 Size = 0;
		auto operator==(const FShaderConstantMember&) const -> bool = default;
	};

	enum class ERHIUniformBufferStaticSlot : uint8 { InstanceCulling, View, Scene, BasePass, SingleLayerWater, HitProxy, Count };

	// INDEX_NONE_U32 selects the uniform constants. Other indices address the resource table.
	struct FShaderStaticUniformMember
	{
		ERHIUniformBufferStaticSlot Slot = ERHIUniformBufferStaticSlot::Count;
		uint32 ResourceIndex = INDEX_NONE_U32;
		auto operator==(const FShaderStaticUniformMember&) const -> bool = default;
	};

	// Describes one resource binding reflected from a compiled shader stage.
	struct FShaderResourceBinding
	{
		std::string Name;
		EShaderStageFlags StageFlags = EShaderStageFlags::None;
		uint32 SetIndex = 0;
		uint32 BindingIndex = 0;
		ERHIBindingType Type = ERHIBindingType::UniformBuffer;
		uint32 ArraySize = 1;
		EShaderResourceShape ResourceShape = EShaderResourceShape::Unknown;
		uint32 ConstantBufferSize = 0;
		std::vector<FShaderConstantMember> ConstantMembers;

		FShaderStaticUniformMember StaticUniform;
		auto operator==(const FShaderResourceBinding&) const -> bool = default;
	};

	// Aggregates descriptor bindings and push-constant ranges for compiled shader code.
	struct FShaderReflectionData
	{
		std::vector<FShaderResourceBinding> ResourceBindings;
		std::vector<FPushConstantRange> PushConstantRanges;
		uint64 StaticSlotLayoutId = 0;
	};

	// Describes one resource slot within a descriptor-set layout.
	struct FBindingLayoutItem
	{
		EShaderStageFlags StageFlags;
		uint32 Slot = 0;
		ERHIBindingType Type = ERHIBindingType::UniformBuffer;
		uint32 ArraySize = 1;

		FBindingLayoutItem(EShaderStageFlags InStageFlags, uint32 InSlot, ERHIBindingType InType, uint32 InArraySize = 1)
			: StageFlags(InStageFlags)
			, Slot(InSlot)
			, Type(InType)
			, ArraySize(InArraySize)
		{
		}

		auto operator==(const FBindingLayoutItem&) const -> bool = default;
	};

	// Defines all resource bindings belonging to one descriptor set.
	struct FBindingLayout
	{
		std::vector<FBindingLayoutItem> BindingLayouts;

		auto operator==(const FBindingLayout&) const -> bool = default;
	};

	// Describes descriptor sets and push constants shared by a graphics pipeline.
	struct FPipelineLayoutDesc
	{
		std::vector<FBindingLayout> BindingLayouts;
		std::vector<FPushConstantRange> PushConstantRanges;

		auto operator==(const FPipelineLayoutDesc&) const -> bool = default;
	};
}
