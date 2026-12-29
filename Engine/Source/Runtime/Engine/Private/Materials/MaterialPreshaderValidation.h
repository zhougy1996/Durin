#pragma once

#include "Materials/MaterialShaderMap.h"
#include "Hash/CanonicalHash.h"

namespace Durin
{
	struct FRHICapabilities;

	auto GetEmptyMaterialRenderLayout() -> const FMaterialRenderLayout&;

	auto GetMaterialResourceLimits(const FRHICapabilities* Capabilities) -> FMaterialResourceLimits;

	inline auto BuildCollectionSchemas(std::span<const FMaterialParameterCollectionLayout> Collections)
		-> std::vector<FMaterialParameterCollectionLayout>
	{
		std::vector<FMaterialParameterCollectionLayout> Schemas;
		Schemas.reserve(Collections.size());
		for (const auto& Collection : Collections)
			Schemas.push_back({.CollectionId = Collection.CollectionId, .UniformLayout = Collection.UniformLayout,
				.SchemaVersion = Collection.SchemaVersion});
		return Schemas;
	}

	struct FMaterialParameterCollectionDeclaration;
	auto BuildCollectionUniformLayout(std::span<const FMaterialParameterCollectionDeclaration> Ordered)
		-> std::expected<FMaterialCollectionUniformLayout, FMaterialLayoutValidationResult>;

	namespace MaterialLayoutPrivate
	{
		auto LayoutIdentity(uint32 Size, const auto& Fields) -> FMaterialRenderLayoutIdentity
		{
			FXxHash128Builder Hash;
			UpdateCanonicalHash(Hash, CompiledMaterialRenderLayoutVersion);
			UpdateCanonicalHash(Hash, Size);
			for (const auto& Field : Fields)
			{
				if constexpr (std::same_as<std::remove_cvref_t<decltype(Field)>, FMaterialCollectionField>)
				{
					for (uint32 Part : {Field.ParameterId.A, Field.ParameterId.B, Field.ParameterId.C, Field.ParameterId.D})
						UpdateCanonicalHash(Hash, Part);
					UpdateCanonicalHash(Hash, Field.Type);
				}
				else UpdateCanonicalHash(Hash, Field);
			}
			const auto Digest = Hash.Finalize();
			return {CompiledMaterialRenderLayoutVersion,
				{uint32(Digest.HashLow), uint32(Digest.HashLow >> 32), uint32(Digest.HashHigh), uint32(Digest.HashHigh >> 32)}};
		}
	}

	inline auto ComputeRenderLayoutIdentity(const FMaterialRenderLayout& Layout) -> FMaterialRenderLayoutIdentity
	{
		return MaterialLayoutPrivate::LayoutIdentity(Layout.UniformPayloadSize, Layout.Resources);
	}

	struct FUniformProgramAdmission
	{
		static auto Admit(FUniformExpressionData&& Data, const FMaterialResourceLimits& Limits)
			-> FUniformProgramResult;
	};
}
