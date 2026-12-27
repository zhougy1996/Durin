#pragma once

#include "CoreMinimal.h"

#include "RDG/RDG.h"
#include "RDG/RDGParameterStruct.h"

namespace Durin
{

	struct FInstanceAccessParameters final
	{
		std::array<FRDGTextureAccess, 2> Textures;
		FRDGBufferAccess Buffer;

		static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
		{
			static const std::array Members{
				MakeRDGTextureAccessMetadata<FInstanceAccessParameters, decltype(Textures)>(
					"Textures", offsetof(FInstanceAccessParameters, Textures)),
				MakeRDGBufferAccessMetadata<FInstanceAccessParameters, decltype(Buffer)>(
					"Buffer", offsetof(FInstanceAccessParameters, Buffer))};
			static const auto Metadata = MakeInlineRDGParametersMetadata<FInstanceAccessParameters>(
				"FInstanceAccessParameters", Members);
			return &Metadata;
		}
	};

	struct FNestedInstanceAccessParameters final
	{
		std::array<FInstanceAccessParameters, 2> Inputs;

		static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
		{
			static const std::array Members{
				MakeRDGNestedParameterMemberMetadata<FNestedInstanceAccessParameters, decltype(Inputs)>(
					"Inputs", offsetof(FNestedInstanceAccessParameters, Inputs), FInstanceAccessParameters::GetRDGParametersMetadata())};
			static const auto Metadata = MakeInlineRDGParametersMetadata<FNestedInstanceAccessParameters>(
				"FNestedInstanceAccessParameters", Members);
			return &Metadata;
		}
	};

	inline auto CreateTestWordBuffer(FRDGBuilder& Graph, std::string_view Name) -> FRDGBufferRef
	{
		return Graph.CreateBuffer({.Buffer = FRHIBufferDesc(4, 4,
			EBufferUsageFlags::ShaderResource | EBufferUsageFlags::UnorderedAccess)}, Name);
	}

	BEGIN_RDG_PARAMETERS(FLargeBufferGraphParameters, inline)
		RDG_PARAMETER_FIELD(Buffers, (std::array<FRDGBufferRef, 128>), MakeRDGResourceMetadata,
			ERDGUse::Write, ERHIAccess::GraphicsShaderReadWrite, true)
	END_RDG_PARAMETERS();
	inline DEFINE_RDG_PARAMETERS(FLargeBufferGraphParameters)

}
