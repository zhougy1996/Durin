#pragma once

#include "CoreMinimal.h"

#include "RHIAPI.h"
#include "RHIFwd.h"
#include "RHIShaderBindingLayout.h"

namespace Durin
{
	struct FShaderParametersMetadata;
	enum class EShaderParameterBindingScope : uint8 { Draw, Pass };

	// Distinguishes resource bindings from inline values and nested parameter structures.
	enum class EShaderParameterMemberKind : uint8
	{
		Resource,
		Value,
		Struct,
		StructInclude
	};

	// Host field types distinguish graph references from direct RHI values sharing a descriptor type.
	enum class EShaderParameterType : uint8
	{
		UniformBuffer = static_cast<uint8>(ERHIBindingType::UniformBuffer),
		Texture = static_cast<uint8>(ERHIBindingType::Texture),
		Sampler = static_cast<uint8>(ERHIBindingType::Sampler),
		StorageImage = static_cast<uint8>(ERHIBindingType::StorageImage),
		BufferSRV = static_cast<uint8>(ERHIBindingType::BufferSRV),
		BufferUAV = static_cast<uint8>(ERHIBindingType::BufferUAV),
		TexelBufferSRV = static_cast<uint8>(ERHIBindingType::TexelBufferSRV),
		TexelBufferUAV = static_cast<uint8>(ERHIBindingType::TexelBufferUAV),
		GraphUniformBuffer,
		GraphTexture,
		GraphStorageImage,
		GraphBufferSRV,
		GraphBufferUAV,
		GraphTexelBufferSRV,
		GraphTexelBufferUAV,
	};

	constexpr auto IsGraphParameter(EShaderParameterType Type) -> bool
	{
		return Type >= EShaderParameterType::GraphUniformBuffer;
	}

	constexpr auto GetBindingType(EShaderParameterType Type) -> ERHIBindingType
	{
		switch (Type)
		{
		case EShaderParameterType::GraphUniformBuffer: return ERHIBindingType::UniformBuffer;
		case EShaderParameterType::GraphTexture: return ERHIBindingType::Texture;
		case EShaderParameterType::GraphStorageImage: return ERHIBindingType::StorageImage;
		case EShaderParameterType::GraphBufferSRV: return ERHIBindingType::BufferSRV;
		case EShaderParameterType::GraphBufferUAV: return ERHIBindingType::BufferUAV;
		case EShaderParameterType::GraphTexelBufferSRV: return ERHIBindingType::TexelBufferSRV;
		case EShaderParameterType::GraphTexelBufferUAV: return ERHIBindingType::TexelBufferUAV;
		default: return static_cast<ERHIBindingType>(Type);
		}
	}

	// Identifies one reflected shader resource at its byte offset and descriptor location.
	struct FShaderParameterBinding
	{
		std::string Name;
		uint32 Offset = 0;
		uint32 SetIndex = 0;
		uint32 BindingIndex = 0;
		EShaderParameterType Type = EShaderParameterType::UniformBuffer;
		uint32 ArraySize = 1;
		std::string OwnerName;
		EShaderParameterBindingScope Scope = EShaderParameterBindingScope::Draw;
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
		EShaderParameterMemberKind Kind = EShaderParameterMemberKind::Resource;
		bool bOptional = false;
		// Nested metadata uses Offset relative to the containing structure.
		const FShaderParametersMetadata* StructMetadata = nullptr;
		const char* ShaderType = nullptr;
		const char* OwnerName = nullptr;
		EShaderParameterBindingScope Scope = EShaderParameterBindingScope::Draw;
		uint32 ConstantBufferSize = 0;
		std::span<const FShaderConstantMember> ConstantMembers;
	};

	// Describes a complete shader-parameter structure without owning its member storage.
	struct FShaderParametersMetadata
	{
		const char* StructName = nullptr;
		uint32 StructSize = 0;
		uint32 StructAlignment = 0;
		const FShaderParametersMetadata* IncludedParameters = nullptr;
		std::span<const FShaderParameterMemberMetadata> Members;
	};

	// Owns member metadata while exposing a stable non-owning structure descriptor.
	struct FShaderParametersMetadataStorage
	{
		std::vector<FShaderParameterMemberMetadata> OwnedMembers;
		FShaderParametersMetadata Metadata;
		std::vector<std::string> OwnedNames;
		std::string OwnedStructName;
	};

	// Carries one resolved RHI resource binding for command submission.
	struct FRHIShaderParameterResource
	{
		FRHIResource* Resource = nullptr;
		uint32 SetIndex = 0;
		uint32 BindingIndex = 0;
		uint32 ArrayElement = 0;
		ERHIBindingType Type = ERHIBindingType::UniformBuffer;
		uint32 Offset = 0;
		uint32 Size = 0;
		// Index of a resource member in Resource (a logical Uniform Buffer), or direct binding.
		uint32 ResourceIndex = INDEX_NONE_U32;
		auto operator==(const FRHIShaderParameterResource&) const -> bool = default;
	};

} // namespace Durin
