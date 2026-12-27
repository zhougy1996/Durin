#include "Materials/MaterialCompiledLayout.h"
#include "Materials/MaterialShaderMap.h"
#include "Hash/CanonicalHash.h"

namespace Durin
{
	namespace
	{
		auto LayoutIdentity(uint32 Size, const auto& Fields) -> FMaterialRenderLayoutIdentity
		{
			FXxHash128Builder Hash;
			UpdateCanonicalHash(Hash, CompiledMaterialRenderLayoutVersion);
			UpdateCanonicalHash(Hash, MaterialBindingSchemaVersion);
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

	auto CompileCollectionLayout(std::span<const FMaterialCompilerParameterDeclaration> Parameters)
		-> std::expected<FMaterialCollectionUniformLayout, FMaterialLayoutValidationResult>
	{
		FMaterialCollectionUniformLayout Layout;
		for (const auto& Parameter : Parameters)
			Layout.Fields.push_back({Parameter.Id.GetCollectionMemberId(), Parameter.Type});
		std::ranges::sort(Layout.Fields, {}, &FMaterialCollectionField::ParameterId);
		for (uint16 Index = 0; auto& Field : Layout.Fields)
		{
			Field.CompactIndex = Index++;
			Field.Offset = Layout.UniformPayloadSize;
			Field.Size = MaterialNumericSize(Field.Type);
			Layout.UniformPayloadSize += 16;
		}
		Layout.Identity = LayoutIdentity(Layout.UniformPayloadSize, Layout.Fields);
		if (const auto Result = ValidateCollectionLayout(Layout); !Result) return std::unexpected(Result);
		return Layout;
	}

	auto ValidateCollectionLayout(const FMaterialCollectionUniformLayout& Layout, const FMaterialCompilerResourceLimits& Limits)
		-> FMaterialLayoutValidationResult
	{
		if (Layout.Fields.size() > MaterialMaxParameterDefinitionCount || Layout.UniformPayloadSize > Limits.UniformBufferBytes)
			return {EMaterialLayoutError::ResourceLimit};
		if (Layout.UniformPayloadSize != MaterialUniformHeaderBytes + Layout.Fields.size() * 16)
			return {EMaterialLayoutError::InvalidField};
		for (uint32 I = 0; I < Layout.Fields.size(); ++I)
		{
			const auto& Field = Layout.Fields[I];
			if (!Field.ParameterId.IsValid() || (I && Field.ParameterId <= Layout.Fields[I - 1].ParameterId)
				|| !Field.Size || Field.Size != MaterialNumericSize(Field.Type) || Field.CompactIndex != I
				|| Field.Offset != MaterialUniformHeaderBytes + I * 16)
				return {EMaterialLayoutError::InvalidField, Field.ParameterId, I};
		}
		if (Layout.Identity != LayoutIdentity(Layout.UniformPayloadSize, Layout.Fields))
			return {EMaterialLayoutError::InvalidIdentity};
		return {};
	}

	auto FUniformExpressionSet::DeclareInputs(std::span<const FMaterialCompilerParameterDeclaration> Parameters)
		-> std::expected<FUniformExpressionSet, FMaterialLayoutValidationResult>
	{
		FUniformExpressionSet Result;
		if (Parameters.size() > MaterialMaxParameterDefinitionCount)
			return std::unexpected(FMaterialLayoutValidationResult{EMaterialLayoutError::ResourceLimit});
		for (const auto& Parameter : Parameters)
		{
			if (Parameter.Type == EMaterialParameterType::Texture)
			{
				Result.TextureParameters.push_back({Parameter.Id, static_cast<uint16>(Result.Layout.Resources.size())});
				Result.Layout.Resources.push_back(Parameter.TextureDimension);
			}
			else
			{
				if (Parameter.TextureDimension != EMaterialTextureDimension::Texture2D)
					return std::unexpected(FMaterialLayoutValidationResult{EMaterialLayoutError::InvalidType, Parameter.Id});
				Result.NumericParameters.push_back({Parameter.Id, Parameter.Type});
			}
		}
		return Result;
	}

	auto FUniformExpressionSet::Finalize(const FMaterialCompilerResourceLimits& Limits)
		-> FMaterialLayoutValidationResult
	{
		if (Preshader.OutputWidths.size() > (MaterialRenderMaxUniformPayloadBytes - MaterialUniformHeaderBytes) / 16)
			return {EMaterialLayoutError::ResourceLimit};
		Layout.UniformPayloadSize = MaterialUniformHeaderBytes + static_cast<uint32>(Preshader.OutputWidths.size()) * 16;
		Layout.Identity = LayoutIdentity(Layout.UniformPayloadSize, Layout.Resources);
		return Validate(Limits);
	}

	auto FUniformExpressionSet::Validate(const FMaterialCompilerResourceLimits& Limits) const -> FMaterialLayoutValidationResult
	{
		const auto Resources = Layout.Resources.size();
		if (InputCount() > MaterialMaxParameterDefinitionCount || Resources > MaterialRenderMaxResourceCount
			|| Resources + 4 > Limits.SampledImages || Resources + 2 > Limits.Samplers
			|| Limits.UniformBuffers < 5 || 2 * Resources + 13 > Limits.StageResources
			|| Layout.UniformPayloadSize > MaterialRenderMaxUniformPayloadBytes || Layout.UniformPayloadSize > Limits.UniformBufferBytes)
			return {EMaterialLayoutError::ResourceLimit};
		if (Layout.UniformPayloadSize < MaterialUniformHeaderBytes || Layout.UniformPayloadSize % 16
			|| !RunPreshader(nullptr, {})
			|| Resources != TextureParameters.size()) return {EMaterialLayoutError::InvalidField};
		std::set<FMaterialFieldKey> Names;
		for (const auto& P : NumericParameters)
		{
			if (!P.Id.IsValid()) return {EMaterialLayoutError::InvalidParameter, P.Id};
			if (!MaterialNumericSize(P.Type)) return {EMaterialLayoutError::InvalidType, P.Id};
			if (!Names.insert(P.Id).second) return {EMaterialLayoutError::DuplicateParameter, P.Id};
		}
		std::array<bool, MaterialRenderMaxResourceCount> Bound{};
		for (const auto& P : TextureParameters)
		{
			if (!P.Id.IsValid()) return {EMaterialLayoutError::InvalidParameter, P.Id};
			if (!Names.insert(P.Id).second) return {EMaterialLayoutError::DuplicateParameter, P.Id};
			if (P.ResourceIndex >= Resources || std::exchange(Bound[P.ResourceIndex], true))
				return {EMaterialLayoutError::InvalidField, P.Id};
			if (Layout.Resources[P.ResourceIndex] > EMaterialTextureDimension::TextureCube)
				return {EMaterialLayoutError::InvalidType, P.Id};
		}
		if (Layout.Identity != LayoutIdentity(Layout.UniformPayloadSize, Layout.Resources))
			return {EMaterialLayoutError::InvalidIdentity};
		return {};
	}

	auto FUniformExpressionSet::FindInput(const FMaterialFieldKey& Id) const -> std::optional<FMaterialInputIndex>
	{
		for (uint32 I = 0; I < NumericParameters.size(); ++I)
			if (NumericParameters[I].Id == Id) return FMaterialInputIndex{I, NumericParameters[I].Type, Id};
		for (uint32 I = 0; I < TextureParameters.size(); ++I)
			if (TextureParameters[I].Id == Id) return FMaterialInputIndex{I, EMaterialParameterType::Texture, Id};
		return {};
	}

	auto FUniformExpressionSet::Matches(const FMaterialInputIndex& Input, const FMaterialParameterValue& Value) const -> bool
	{
		if (Value.GetType() != Input.Type) return false;
		if (!Input.IsTexture())
			return Input.Index < NumericParameters.size() && NumericParameters[Input.Index].Id == Input.Id
				&& NumericParameters[Input.Index].Type == Input.Type;
		if (Input.Index >= TextureParameters.size()) return false;
		const auto& Texture = TextureParameters[Input.Index];
		return Texture.Id == Input.Id && Texture.ResourceIndex < Layout.Resources.size()
			&& Layout.Resources[Texture.ResourceIndex] == Value.GetTexture().Dimension;
	}
}
