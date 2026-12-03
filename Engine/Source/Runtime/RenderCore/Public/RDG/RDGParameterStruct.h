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
}

// Each field supplies its name, parenthesized C++ type, metadata builder and
// any access or attachment arguments. Both expansions preserve declaration order.
#define DURIN_RDG_FIELD_TYPE(...) __VA_ARGS__
#define DURIN_RDG_DECLARE_FIELD(Name, Type, Builder, ...) DURIN_RDG_FIELD_TYPE Type Name;
#define DURIN_RDG_DESCRIBE_FIELD(Name, Type, Builder, ...) \
	Builder<FParameters, decltype(FParameters::Name)>( \
		#Name, offsetof(FParameters, Name) __VA_OPT__(,) __VA_ARGS__),

#define DURIN_DECLARE_RDG_PARAMETERS(Struct, Api, Fields) \
	struct Struct final \
	{ \
		Fields(DURIN_RDG_DECLARE_FIELD) \
		static Api auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*; \
	private: \
		static auto DescribeParameters() -> const FRDGParametersMetadata* \
		{ \
			using FParameters = Struct; \
			static const std::array Members{Fields(DURIN_RDG_DESCRIBE_FIELD)}; \
			static const auto Metadata = MakeInlineRDGParametersMetadata<Struct>(#Struct, Members); \
			return &Metadata; \
		} \
	}

#define DURIN_DEFINE_RDG_PARAMETERS(Struct) \
	auto Struct::GetRDGParametersMetadata() -> const FRDGParametersMetadata* \
	{ \
		return DescribeParameters(); \
	}
