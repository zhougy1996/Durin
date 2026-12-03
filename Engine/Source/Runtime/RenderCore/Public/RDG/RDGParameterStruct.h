#pragma once

#include "RDG/RDGParameters.h"

namespace Durin
{
	template<typename T>
	auto RDGValuePayloadType(TRDGValueHandle<T>) -> std::type_identity<T>;

	template<typename Owner, typename Member>
	constexpr auto MakeRDGValueFieldMetadata(const char* Name, uint32 Offset)
	{
		using Wrapper = typename TRDGParameterMemberTraits<Member>::ValueType;
		using Payload = typename decltype(RDGValuePayloadType(Wrapper{}.Value))::type;
		return MakeRDGValueParameterMemberMetadata<Owner, Member, Payload>(Name, Offset);
	}

	template<typename Owner, typename Member>
	auto MakeRDGNestedFieldMetadata(const char* Name, uint32 Offset)
	{
		using Element = typename TRDGParameterMemberTraits<Member>::ValueType;
		return MakeRDGNestedParameterMemberMetadata<Owner, Member>(
			Name, Offset, Element::GetRDGParametersMetadata());
	}
	namespace RDGPrivate
	{
		template<int Line>
		struct TParameterFieldLine {};

		struct FParameterMetadataBuilder final
		{
			template<typename Parameters, int FirstLine, int... Offsets>
			static auto Get(const char* Name, std::integer_sequence<int, Offsets...>)
				-> const FRDGParametersMetadata*
			{
				static const auto Members = Describe<Parameters>(
					std::integer_sequence<int, (FirstLine + Offsets)...>{});
				static const auto Metadata = MakeInlineRDGParametersMetadata<Parameters>(Name, Members);
				return &Metadata;
			}

		private:
			template<typename Parameters, int... Lines>
			static auto Describe(std::integer_sequence<int, Lines...>)
			{
				constexpr size_t Count = (size_t{0} + ... + size_t(
					!std::is_void_v<decltype(Parameters::DescribeField(TParameterFieldLine<Lines>{}))>));
				std::array<FRDGParameterMemberMetadata, Count> Members{};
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
		static __VA_ARGS__ auto GetRDGParametersMetadata() -> const ::Durin::FRDGParametersMetadata*; \
	private: \
		friend struct ::Durin::RDGPrivate::FParameterMetadataBuilder; \
		using FRDGParameterStruct = Struct; \
		static constexpr const char* RDGStructName = #Struct; \
		static constexpr int RDGFirstFieldLine = __LINE__ + 1; \
		static void DescribeField(...); \
	public:

#define RDG_PARAMETER_FIELD(Name, Type, Builder, ...) \
	RDG_PARAMETER_FIELD_TYPE Type Name; \
	private: \
		static auto DescribeField(::Durin::RDGPrivate::TParameterFieldLine<__LINE__>) \
			-> ::Durin::FRDGParameterMemberMetadata \
		{ \
			return Builder<FRDGParameterStruct, decltype(Name)>( \
				#Name, offsetof(FRDGParameterStruct, Name) __VA_OPT__(,) __VA_ARGS__); \
		} \
	public:

#define END_RDG_PARAMETERS() \
	private: \
		static auto DescribeParameters() -> const ::Durin::FRDGParametersMetadata* \
		{ \
			return ::Durin::RDGPrivate::FParameterMetadataBuilder::Get<FRDGParameterStruct, RDGFirstFieldLine>( \
				RDGStructName, std::make_integer_sequence<int, __LINE__ - RDGFirstFieldLine>{}); \
		} \
	}

#define DEFINE_RDG_PARAMETERS(Struct) \
	auto Struct::GetRDGParametersMetadata() -> const FRDGParametersMetadata* \
	{ \
		return DescribeParameters(); \
	}
