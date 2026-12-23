#pragma once

#include "CoreMinimal.h"
#include "RDG/RDGParameterStruct.h"
#include "Shader/Shader.h"

namespace Durin::RDGPrivate
{
	template<int Index>
	struct TShaderFieldTag {};

	struct FRDGShaderField
	{
		FRDGParameterMemberMetadata Graph;
		FShaderParameterMemberMetadata Shader;
		std::span<const FShaderConstantMember> (*GetConstantMembers)() = nullptr;
		FRDGParameterMemberMetadata (*GetGraphMember)() = nullptr;
		const FShaderParametersMetadata* (*GetShaderStruct)() = nullptr;
	};

	template<typename Parameters, ERHIBindingType BindingType, typename Payload>
	consteval auto DescribeUniformBuffer(const char* Name, uint32 Offset) -> FRDGShaderField
	{
		FRDGShaderField Field{
			MakeRDGOpaqueMemberMetadata<Parameters, FRHIUniformBufferRange>(Name, Offset),
			MakeShaderParameterMemberMetadata<BindingType, FRHIUniformBufferRange>(Name, Offset)};
		if constexpr (!std::is_void_v<Payload>)
		{
			Field.Shader.ConstantBufferSize = sizeof(Payload);
			Field.GetConstantMembers = [] {
				return std::span<const FShaderConstantMember>(Payload::GetShaderConstantMembers());
			};
		}
		return Field;
	}

	template<typename Parameters, int First, int... Indices>
	constexpr auto DescribeShaderFields(std::integer_sequence<int, Indices...>)
	{
		return std::array{Parameters::DescribeField(TShaderFieldTag<First + Indices>{})...};
	}

	template<typename Parameters, int First, typename Indices>
	auto GetInlineGraphParametersMetadata(const char* StructName) -> const FRDGParametersMetadata*
	{
		static constexpr auto Fields = DescribeShaderFields<Parameters, First>(Indices{});
		static const auto Members = [] {
			std::array<FRDGParameterMemberMetadata, Fields.size()> Result{};
			std::ranges::transform(Fields, Result.begin(), [](const FRDGShaderField& Field) {
				return Field.GetGraphMember ? Field.GetGraphMember() : Field.Graph;
			});
			return Result;
		}();
		static const auto Metadata = MakeInlineRDGParametersMetadata<Parameters>(StructName, Members);
		return &Metadata;
	}

	template<typename Parameters, int First, typename Indices>
	auto GetInlineShaderParametersMetadata() -> const FShaderParametersMetadata*
	{
		static constexpr auto Fields = DescribeShaderFields<Parameters, First>(Indices{});
		static const auto Members = [] {
			constexpr auto IsShaderField = [](const FRDGShaderField& Field) { return Field.Shader.Name != nullptr; };
			constexpr auto Count = std::ranges::count_if(Fields, IsShaderField);
			std::array<FShaderParameterMemberMetadata, Count> Result{};
			auto Out = Result.begin();
			for (const auto& Field : Fields)
			{
				if (!IsShaderField(Field)) continue;
				*Out = Field.Shader;
				if (Field.GetConstantMembers) Out->ConstantMembers = Field.GetConstantMembers();
				if (Field.GetShaderStruct) Out->StructMetadata = Field.GetShaderStruct();
				++Out;
			}
			return Result;
		}();
		static const auto Metadata = MakeInlineShaderParametersMetadata<Parameters>("FParameters", Members);
		return &Metadata;
	}
}

// In a split pass/draw declaration the executing pass supplies this reference.
#define SHADER_PARAMETER_RDG_UNIFORM_BUFFER(UniformType, MemberName) \
	TRDGUniformBufferRef<UniformType> MemberName; \
	static auto GetShaderParameterMemberMetadata(TShaderParameterTag<__COUNTER__>) -> FShaderParameterMemberMetadata \
	{ \
		return {.Name = #MemberName, .Offset = offsetof(FParameters, MemberName), .Size = sizeof(decltype(MemberName)), \
			.ArraySize = 1, .Type = ERHIBindingType::UniformBufferDynamic, .bGraphResource = true}; \
	}

// These declarations live inside a shader class. Each field contributes one
// record at the actual member offset in the same RDG and shader parameter object.
#define BEGIN_RDG_SHADER_PARAMETER_STRUCT(Shader, GraphStructName, Domain) \
private: \
	using FRDGShaderParametersOwner = Shader; \
public: \
	struct FParameters final \
	{ \
		static constexpr int FirstField = __COUNTER__ + 1; \
		static constexpr auto PassDomain = Domain; \
		static constexpr const char* RDGStructName = GraphStructName;

// Include nested resources in both layouts, preserving the shader's unprefixed names.
#define RDG_SHADER_STRUCT_INCLUDE(ParameterOwner, MemberName) \
	ParameterOwner::FParameters MemberName{}; \
	static constexpr auto DescribeField(RDGPrivate::TShaderFieldTag<__COUNTER__>) -> RDGPrivate::FRDGShaderField \
	{ \
		return {.Shader = {.Name = #MemberName, .Offset = offsetof(FParameters, MemberName), .Size = sizeof(decltype(MemberName)), \
				.Kind = EShaderParameterMemberKind::StructInclude}, \
			.GetGraphMember = [] { return MakeRDGNestedFieldMetadata<FParameters, decltype(MemberName)>( \
				#MemberName, offsetof(FParameters, MemberName)); }, \
			.GetShaderStruct = &GetShaderParametersMetadataOrNull<ParameterOwner>}; \
	}

#define RDG_SHADER_UNIFORM_BUFFER_REF(UniformType, MemberName) \
	TRDGUniformBufferRef<UniformType> MemberName; \
	static constexpr auto DescribeField(RDGPrivate::TShaderFieldTag<__COUNTER__>) -> RDGPrivate::FRDGShaderField \
	{ \
		return {.Shader = {.Name = #MemberName, .Offset = offsetof(FParameters, MemberName), .Size = sizeof(decltype(MemberName)), \
				.Type = ERHIBindingType::UniformBufferDynamic, .bGraphResource = true}, \
			.GetGraphMember = [] { return WithRDGShaderBinding(MakeRDGUniformBufferMetadata<UniformType>( \
				#MemberName, offsetof(FParameters, MemberName)), ERHIBindingType::UniformBufferDynamic); }}; \
	}

#define RDG_SHADER_CPU_FIELD(FieldType, MemberName) \
	FieldType MemberName{}; \
	static constexpr auto DescribeField(RDGPrivate::TShaderFieldTag<__COUNTER__>) -> RDGPrivate::FRDGShaderField \
	{ \
		return {.Graph = MakeRDGOpaqueMemberMetadata<FParameters, FieldType>(#MemberName, offsetof(FParameters, MemberName))}; \
	}

#define RDG_SHADER_TEXTURE_SRV(MemberName, SlangType) \
	FRDGTextureSRVRef MemberName = nullptr; \
	static constexpr auto DescribeField(RDGPrivate::TShaderFieldTag<__COUNTER__>) -> RDGPrivate::FRDGShaderField \
	{ \
		constexpr uint32 Offset = offsetof(FParameters, MemberName); \
		return {MakeRDGTextureSRVMetadata<FParameters, decltype(MemberName), PassDomain>(#MemberName, Offset), \
			{.Name = #MemberName, .Offset = Offset, .Size = sizeof(decltype(MemberName)), .ArraySize = 1, \
				.Type = ERHIBindingType::Texture, .bGraphResource = true, .ShaderType = SlangType}}; \
	}

#define RDG_SHADER_TEXTURE_READ(Name) \
	FRDGTextureParameter Name; \
	static constexpr auto DescribeField(RDGPrivate::TShaderFieldTag<__COUNTER__>) -> RDGPrivate::FRDGShaderField \
	{ \
		return {MakeRDGTextureReadMetadata<FParameters, decltype(Name), PassDomain>( \
			#Name, offsetof(FParameters, Name)), {}}; \
	}

#define RDG_SHADER_STORAGE_BUFFER(MemberName, Use) \
	PRIVATE_RDG_SHADER_BUFFER(MemberName, Use, ERHIBindingType::BufferSRV, ERHIBindingType::BufferUAV)

#define RDG_SHADER_TEXEL_BUFFER(MemberName, Use) \
	PRIVATE_RDG_SHADER_BUFFER(MemberName, Use, ERHIBindingType::TexelBufferSRV, ERHIBindingType::TexelBufferUAV)

#define PRIVATE_RDG_SHADER_BUFFER(MemberName, Use, ReadType, WriteType) \
	std::conditional_t<Use == ERDGUse::Read, FRDGBufferSRVRef, FRDGBufferUAVRef> MemberName = nullptr; \
	static constexpr auto DescribeField(RDGPrivate::TShaderFieldTag<__COUNTER__>) -> RDGPrivate::FRDGShaderField \
	{ \
		static_assert(PassDomain == ERDGPassType::Compute || (PassDomain == ERDGPassType::Graphics && Use == ERDGUse::Read)); \
		constexpr uint32 Offset = offsetof(FParameters, MemberName); \
		constexpr auto Access = PassDomain == ERDGPassType::Graphics ? ERHIAccess::GraphicsShaderRead : Use == ERDGUse::Read ? ERHIAccess::ComputeShaderRead : ERHIAccess::ComputeShaderReadWrite; \
		return {WithRDGShaderBinding(MakeRDGResourceParameterMemberMetadata<FParameters, decltype(MemberName), decltype(MemberName)>( \
			#MemberName, Offset, Use == ERDGUse::Read ? ERDGParameterMemberKind::BufferSRV : ERDGParameterMemberKind::BufferUAV, ERDGResourceKind::Buffer, \
			ERDGParameterRangeKind::BufferBytes, Use, Access), Use == ERDGUse::Read ? ReadType : WriteType), \
			{.Name = #MemberName, .Offset = Offset, .Size = sizeof(decltype(MemberName)), .ArraySize = 1, \
				.Type = Use == ERDGUse::Read ? ReadType : WriteType, .bGraphResource = true}}; \
	}

#define RENDER_TARGET_BINDING_SLOTS() \
	FRenderTargetBindingSlots RenderTargets; \
	static constexpr auto DescribeField(RDGPrivate::TShaderFieldTag<__COUNTER__>) -> RDGPrivate::FRDGShaderField \
	{ \
		static_assert(PassDomain == ERDGPassType::Graphics); \
		return {.GetGraphMember = [] { \
			return MakeRDGNestedFieldMetadata<FParameters, FRenderTargetBindingSlots>( \
				"RenderTargets", offsetof(FParameters, RenderTargets)); \
		}}; \
	}

#define RDG_SHADER_TEXTURE_UAV(MemberName, SlangType, Use, Discard) \
	FRDGTextureUAVRef MemberName = nullptr; \
	static constexpr auto DescribeField(RDGPrivate::TShaderFieldTag<__COUNTER__>) -> RDGPrivate::FRDGShaderField \
	{ \
		static_assert(PassDomain == ERDGPassType::Compute); \
		constexpr uint32 Offset = offsetof(FParameters, MemberName); \
		return {MakeRDGComputeTextureUAVMetadata<FParameters, decltype(MemberName)>(#MemberName, Offset, Use, Discard), \
			{.Name = #MemberName, .Offset = Offset, .Size = sizeof(decltype(MemberName)), .ArraySize = 1, \
				.Type = ERHIBindingType::StorageImage, .bGraphResource = true, .ShaderType = SlangType}}; \
	}

#define PRIVATE_RDG_SHADER_UNIFORM_BUFFER(Name, Payload, BindingType) \
	FRHIUniformBufferRange Name{}; \
	static constexpr auto DescribeField(RDGPrivate::TShaderFieldTag<__COUNTER__>) -> RDGPrivate::FRDGShaderField \
	{ \
		return RDGPrivate::DescribeUniformBuffer<FParameters, BindingType, Payload>(#Name, offsetof(FParameters, Name)); \
	}

#define RDG_SHADER_UNIFORM_BUFFER_LAYOUT(Name, Payload, BindingType) \
	PRIVATE_RDG_SHADER_UNIFORM_BUFFER(Name, Payload, BindingType)

#define RDG_SHADER_UNIFORM_BUFFER(Name) \
	PRIVATE_RDG_SHADER_UNIFORM_BUFFER(Name, void, ERHIBindingType::UniformBuffer)

#define RDG_SHADER_UNIFORM_BUFFER_DYNAMIC(Name) \
	PRIVATE_RDG_SHADER_UNIFORM_BUFFER(Name, void, ERHIBindingType::UniformBufferDynamic)

#define RDG_SHADER_SAMPLER(Name) \
	FRHISampler* Name = nullptr; \
	static constexpr auto DescribeField(RDGPrivate::TShaderFieldTag<__COUNTER__>) -> RDGPrivate::FRDGShaderField \
	{ \
		constexpr uint32 Offset = offsetof(FParameters, Name); \
		return {MakeRDGOpaqueMemberMetadata<FParameters, decltype(Name)>(#Name, Offset), \
			MakeShaderParameterMemberMetadata<ERHIBindingType::Sampler, decltype(Name)>(#Name, Offset)}; \
	}

#define END_RDG_SHADER_PARAMETER_STRUCT() \
		using FFieldIndices = std::make_integer_sequence<int, __COUNTER__ - FirstField>; \
		static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata* \
		{ \
			return RDGPrivate::GetInlineGraphParametersMetadata<FParameters, FirstField, FFieldIndices>(RDGStructName); \
		} \
	}; \
	friend auto GetOwnShaderParametersMetadata(TShaderParametersOwnerTag<FRDGShaderParametersOwner>) -> const FShaderParametersMetadata* \
	{ \
		return RDGPrivate::GetInlineShaderParametersMetadata<FParameters, FParameters::FirstField, FParameters::FFieldIndices>(); \
	}
