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

	// Identifies one reflected shader resource at its byte offset and descriptor location.
	struct FShaderParameterBinding
	{
		std::string Name;
		uint32 Offset = 0;
		uint32 SetIndex = 0;
		uint32 BindingIndex = 0;
		ERHIBindingType Type = ERHIBindingType::UniformBuffer;
		uint32 ArraySize = 1;
		bool bGraphResource = false;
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
		ERHIBindingType Type = ERHIBindingType::UniformBuffer;
		EShaderParameterMemberKind Kind = EShaderParameterMemberKind::Resource;
		bool bOptional = false;
		bool bGraphResource = false;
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

	// Reflection maps resource-table indices to the descriptor slots used by one shader stage.
	struct FRHIShaderUniformBufferBinding
	{
		struct FSlot
		{
			uint32 ResourceIndex, SetIndex, BindingIndex;
			ERHIBindingType Type;
			auto operator==(const FSlot&) const -> bool = default;
		};
		std::vector<FSlot> Slots;
		auto operator==(const FRHIShaderUniformBufferBinding&) const -> bool = default;
		RHI_API auto Prepare(FRHIShader* Shader, FRHIUniformBuffer* Uniform) const
			-> std::shared_ptr<const class FRHIShaderParameterBatch>;
	};

	// Counted resources and views retained by an immutable batch. Logical resources
	// choose their allocation at shader-parameter bind replay. Creation is fallible.
	class FRHIShaderParameterBatch final
	{
	public:
		RHI_API static auto Create(FRHIShader* Shader, std::span<const FRHIShaderParameterResource> Parameters)
			-> std::shared_ptr<const FRHIShaderParameterBatch>;
		auto GetShader() const -> FRHIShader* { return Shader; }
		auto GetParameters() const -> std::span<const FRHIShaderParameterResource> { return Parameters; }
		RHI_API auto GetRetainedPayloadBytes() const -> size_t;
	private:
		FRHIShaderParameterBatch() = default;
		FShaderRHIRef Shader;
		std::vector<FRHIShaderParameterResource> Parameters;
		std::vector<TRefCountPtr<FRHIResource>> Resources;
	};

} // namespace Durin
