#pragma once

#include "RDG/RDGParameters.h"

namespace Durin
{
	namespace RDGPrivate
	{
		template<int Line>
		struct TParameterFieldLine {};

		struct FParameterMetadataBuilder final
		{
			template<typename Parameters, int FirstLine, int... Offsets>
			static auto Get(const char* Name, std::integer_sequence<int, Offsets...>)
				-> const FShaderParametersMetadata*
			{
				static const auto Members = Describe<Parameters>(
					std::integer_sequence<int, (FirstLine + Offsets)...>{});
				static const auto Metadata = MakeInlineShaderParametersMetadata<Parameters>(Name, Members);
				return &Metadata;
			}

		private:
			template<typename Parameters, int... Lines>
			static auto Describe(std::integer_sequence<int, Lines...>)
			{
				constexpr size_t Count = (size_t{0} + ... + size_t(
					!std::is_void_v<decltype(Parameters::DescribeField(TParameterFieldLine<Lines>{}))>));
				std::array<FShaderParameterMemberMetadata, Count> Members{};
				auto Out = Members.begin();
				auto Append = [&]<int Line>(TParameterFieldLine<Line> Tag) {
					if constexpr (!std::is_void_v<decltype(Parameters::DescribeField(Tag))>)
						*Out++ = Parameters::DescribeField(Tag);
				};
				(Append(TParameterFieldLine<Lines>{}), ...);
				return Members;
			}
		};
	}
}

// Put each field on its own source line. Line tags keep header declarations
// identical across translation units and allow multiline field arguments.
#define RDG_PARAMETER_FIELD_TYPE(...) __VA_ARGS__
#define BEGIN_RDG_PARAMETERS(Struct, ...) \
	struct Struct final \
	{ \
		static __VA_ARGS__ auto GetStructMetadata() -> const ::Durin::FShaderParametersMetadata*; \
	private: \
		friend struct ::Durin::RDGPrivate::FParameterMetadataBuilder; \
		using FRDGDeclaredParameterType = Struct; \
		static constexpr const char* RDGStructName = #Struct; \
		static constexpr int RDGFirstFieldLine = __LINE__ + 1; \
		static void DescribeField(...); \
	public:

#define RDG_PARAMETER_FIELD(Name, Type, ...) \
	RDG_PARAMETER_FIELD_TYPE Type Name; \
	private: \
		static auto DescribeField(::Durin::RDGPrivate::TParameterFieldLine<__LINE__>) \
			-> ::Durin::FShaderParameterMemberMetadata \
		{ \
			return RDG_MEMBER(FRDGDeclaredParameterType, Name __VA_OPT__(,) __VA_ARGS__); \
		} \
	public:

#define END_RDG_PARAMETERS() \
	private: \
		static auto DescribeParameters() -> const ::Durin::FShaderParametersMetadata* \
		{ \
			return ::Durin::RDGPrivate::FParameterMetadataBuilder::Get<FRDGDeclaredParameterType, RDGFirstFieldLine>( \
				RDGStructName, std::make_integer_sequence<int, __LINE__ - RDGFirstFieldLine>{}); \
		} \
	}

namespace Durin
{
	struct FRenderTargetBindingSlots final
	{
		static RENDERCORE_API auto GetStructMetadata() -> const FShaderParametersMetadata*;

		std::array<FRDGColorAttachmentBinding, MaxSimultaneousRenderTargets> Output{};
		FRDGDepthStencilAttachmentBinding DepthStencil{};
		auto operator[](size_t Slot) -> FRDGColorAttachmentBinding& { return Output[Slot]; }
		auto operator[](size_t Slot) const -> const FRDGColorAttachmentBinding& { return Output[Slot]; }
	};
}

#define DEFINE_RDG_PARAMETERS(Struct) \
	auto Struct::GetStructMetadata() -> const FShaderParametersMetadata* \
	{ \
		return DescribeParameters(); \
	}
