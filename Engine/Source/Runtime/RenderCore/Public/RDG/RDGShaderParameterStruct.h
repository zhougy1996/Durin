#pragma once

#include "CoreMinimal.h"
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
		static constexpr auto Members = [] {
			std::array<FRDGParameterMemberMetadata, Fields.size()> Result{};
			std::ranges::transform(Fields, Result.begin(), &FRDGShaderField::Graph);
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
				++Out;
			}
			return Result;
		}();
		static const auto Metadata = MakeInlineShaderParametersMetadata<Parameters>("FParameters", Members);
		return &Metadata;
	}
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

#define PRIVATE_RDG_SHADER_VALUE(Name, Payload, Wrapper) \
	Wrapper Name; \
	static constexpr auto DescribeField(RDGPrivate::TShaderFieldTag<__COUNTER__>) -> RDGPrivate::FRDGShaderField \
	{ \
		return {MakeRDGValueParameterMemberMetadata<FParameters, decltype(Name), Payload>( \
			#Name, offsetof(FParameters, Name)), {}}; \
	}

#define RDG_SHADER_VALUE_READ(Name, Payload) \
	PRIVATE_RDG_SHADER_VALUE(Name, Payload, TRDGValueRead<Payload>)

#define RDG_SHADER_OPTIONAL_VALUE_READ(Name, Payload) \
	PRIVATE_RDG_SHADER_VALUE(Name, Payload, std::optional<TRDGValueRead<Payload>>)

#define RDG_SHADER_VALUE_WRITE(Name, Payload) \
	PRIVATE_RDG_SHADER_VALUE(Name, Payload, TRDGValueWrite<Payload>)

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
	std::conditional_t<Use == ERDGUse::Read, FRDGBufferSRVRef, FRDGBufferUAVRef> MemberName = nullptr; \
	static constexpr auto DescribeField(RDGPrivate::TShaderFieldTag<__COUNTER__>) -> RDGPrivate::FRDGShaderField \
	{ \
		static_assert(PassDomain == ERDGPassType::Compute); \
		constexpr uint32 Offset = offsetof(FParameters, MemberName); \
		constexpr auto Access = Use == ERDGUse::Read ? ERHIAccess::ComputeShaderRead : ERHIAccess::ComputeShaderReadWrite; \
		return {WithRDGShaderBinding(MakeRDGResourceParameterMemberMetadata<FParameters, decltype(MemberName), decltype(MemberName)>( \
			#MemberName, Offset, Use == ERDGUse::Read ? ERDGParameterMemberKind::BufferSRV : ERDGParameterMemberKind::BufferUAV, ERDGResourceKind::Buffer, \
			ERDGParameterRangeKind::BufferBytes, Use, Access), ERHIBindingType::StorageBuffer), \
			{.Name = #MemberName, .Offset = Offset, .Size = sizeof(decltype(MemberName)), .ArraySize = 1, \
				.Type = ERHIBindingType::StorageBuffer, .bGraphResource = true}}; \
	}

#define RDG_SHADER_COLOR_ATTACHMENT_BINDING(Name) \
	FRDGColorAttachmentBinding Name; \
	static constexpr auto DescribeField(RDGPrivate::TShaderFieldTag<__COUNTER__>) -> RDGPrivate::FRDGShaderField \
	{ \
		return {MakeRDGColorAttachmentBindingMetadata<FParameters, decltype(Name)>( \
			#Name, offsetof(FParameters, Name)), {}}; \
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

#define PRIVATE_RDG_SHADER_COLOR_ATTACHMENT(Name, Load, Store, ResultAccess) \
	FRDGColorAttachmentParameter Name; \
	static constexpr auto DescribeField(RDGPrivate::TShaderFieldTag<__COUNTER__>) -> RDGPrivate::FRDGShaderField \
	{ \
		static_assert(PassDomain == ERDGPassType::Graphics); \
		return {MakeRDGAttachmentMetadata<FParameters, decltype(Name)>( \
			#Name, offsetof(FParameters, Name), Load, Store, ResultAccess), {}}; \
	}

#define RDG_SHADER_COLOR_ATTACHMENT(Name, Load, Store) \
	PRIVATE_RDG_SHADER_COLOR_ATTACHMENT(Name, Load, Store, ERHIAccess::None)

#define RDG_SHADER_MANAGED_COLOR_ATTACHMENT(Name, Load, Store, ResultAccess) \
	PRIVATE_RDG_SHADER_COLOR_ATTACHMENT(Name, Load, Store, ResultAccess)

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
