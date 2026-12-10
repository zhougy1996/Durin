#pragma once

#include "CoreMinimal.h"

#include "RDG/RDG.h"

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

	struct FInstanceShaderAccessParameters final
	{
		FRDGTextureAccess Texture;
		FRDGBufferAccess Buffer;

		static auto GetRDGParametersMetadata() -> const FRDGParametersMetadata*
		{
			static const std::array Members{
				WithRDGShaderBinding(MakeRDGTextureAccessMetadata<FInstanceShaderAccessParameters, decltype(Texture)>(
					"Texture", offsetof(FInstanceShaderAccessParameters, Texture)), ERHIBindingType::Texture, "Texture"),
				WithRDGShaderBinding(MakeRDGBufferAccessMetadata<FInstanceShaderAccessParameters, decltype(Buffer)>(
					"Buffer", offsetof(FInstanceShaderAccessParameters, Buffer)), ERHIBindingType::StorageBuffer, "Buffer")};
			static const auto Metadata = MakeInlineRDGParametersMetadata<FInstanceShaderAccessParameters>(
				"FInstanceShaderAccessParameters", Members);
			return &Metadata;
		}
	};

	inline auto CreateTestWordBuffer(FRDGBuilder& Graph, std::string_view Name) -> FRDGBufferRef
	{
		return Graph.CreateBuffer({.Buffer = FRHIBufferDesc(4, 4,
			EBufferUsageFlags::ShaderResource | EBufferUsageFlags::UnorderedAccess)}, Name);
	}

	struct FLargeBufferGraphParameters final
	{
		std::array<FRDGBufferParameter, 128> Buffers;

		static auto GetRDGParametersMetadata()
			-> const FRDGParametersMetadata*
		{
			static const std::array Members{
				MakeRDGResourceParameterMemberMetadata<
					FLargeBufferGraphParameters, decltype(Buffers),
					FRDGBufferParameter>("Buffers",
						offsetof(FLargeBufferGraphParameters, Buffers),
						ERDGParameterMemberKind::Buffer,
						ERDGResourceKind::Buffer,
						ERDGParameterRangeKind::BufferBytes,
						ERDGUse::Write, ERHIAccess::GraphicsShaderReadWrite, true),
			};
			static const auto Metadata =
				MakeInlineRDGParametersMetadata<FLargeBufferGraphParameters>(
					"FLargeBufferGraphParameters", Members);
			return &Metadata;
		}
	};

}
