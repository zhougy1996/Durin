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

		static auto GetStructMetadata() -> const FShaderParametersMetadata*
		{
			static const std::array Members{
				RDG_MEMBER(FInstanceAccessParameters, Textures),
				RDG_MEMBER(FInstanceAccessParameters, Buffer)};
			static const auto Metadata = MakeInlineShaderParametersMetadata<FInstanceAccessParameters>(
				"FInstanceAccessParameters", Members);
			return &Metadata;
		}
	};

	struct FNestedInstanceAccessParameters final
	{
		std::array<FInstanceAccessParameters, 2> Inputs;

		static auto GetStructMetadata() -> const FShaderParametersMetadata*
		{
			static const std::array Members{
				RDG_MEMBER(FNestedInstanceAccessParameters, Inputs)};
			static const auto Metadata = MakeInlineShaderParametersMetadata<FNestedInstanceAccessParameters>(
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
		RDG_PARAMETER_FIELD(Buffers, (std::array<FRDGBufferRef, 128>),
			ERHIAccess::GraphicsShaderReadWrite, true)
	END_RDG_PARAMETERS();
	inline DEFINE_RDG_PARAMETERS(FLargeBufferGraphParameters)

}
