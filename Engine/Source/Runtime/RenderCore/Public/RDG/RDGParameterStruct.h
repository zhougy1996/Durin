#pragma once

#include "RDG/RDGParameters.h"

namespace Durin
{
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
		using FRDGDeclaredParameterType = Struct; \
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
			return Builder<FRDGDeclaredParameterType, decltype(Name)>( \
				#Name, offsetof(FRDGDeclaredParameterType, Name) __VA_OPT__(,) __VA_ARGS__); \
		} \
	public:

#define END_RDG_PARAMETERS() \
	private: \
		static auto DescribeParameters() -> const ::Durin::FRDGParametersMetadata* \
		{ \
			return ::Durin::RDGPrivate::FParameterMetadataBuilder::Get<FRDGDeclaredParameterType, RDGFirstFieldLine>( \
				RDGStructName, std::make_integer_sequence<int, __LINE__ - RDGFirstFieldLine>{}); \
		} \
	}

namespace Durin
{
	struct FRenderTargetBindingSlots;

	template<typename ParameterStruct, typename MemberType>
	constexpr auto MakeRDGColorAttachmentBindingMetadata(const char* Name, uint32 Offset)
		-> FRDGParameterMemberMetadata
	{
		static_assert(std::same_as<ParameterStruct, FRenderTargetBindingSlots>);
		return MakeRDGResourceParameterMemberMetadata<ParameterStruct, MemberType,
			FRDGColorAttachmentBinding>(Name, Offset, ERDGParameterMemberKind::ColorAttachmentBinding,
			ERDGResourceKind::Texture, ERDGParameterRangeKind::TextureSubresource,
			ERDGUse::Read, ERHIAccess::None);
	}

	template<typename ParameterStruct, typename MemberType>
	constexpr auto MakeRDGDepthStencilAttachmentBindingMetadata(const char* Name, uint32 Offset)
		-> FRDGParameterMemberMetadata
	{
		static_assert(std::same_as<ParameterStruct, FRenderTargetBindingSlots>);
		return MakeRDGResourceParameterMemberMetadata<ParameterStruct, MemberType,
			FRDGDepthStencilAttachmentBinding>(Name, Offset, ERDGParameterMemberKind::DepthStencilAttachmentBinding,
			ERDGResourceKind::Texture, ERDGParameterRangeKind::TextureSubresource,
			ERDGUse::Read, ERHIAccess::None);
	}

	BEGIN_RDG_PARAMETERS(FRenderTargetBindingSlots, RENDERCORE_API)
		RDG_PARAMETER_FIELD(Output, (std::array<FRDGColorAttachmentBinding, MaxSimultaneousRenderTargets>), MakeRDGColorAttachmentBindingMetadata)
		RDG_PARAMETER_FIELD(DepthStencil, (FRDGDepthStencilAttachmentBinding), MakeRDGDepthStencilAttachmentBindingMetadata)
		auto operator[](size_t Slot) -> FRDGColorAttachmentBinding& { return Output[Slot]; }
		auto operator[](size_t Slot) const -> const FRDGColorAttachmentBinding& { return Output[Slot]; }
	END_RDG_PARAMETERS();
}

#define DEFINE_RDG_PARAMETERS(Struct) \
	auto Struct::GetRDGParametersMetadata() -> const FRDGParametersMetadata* \
	{ \
		return DescribeParameters(); \
	}
