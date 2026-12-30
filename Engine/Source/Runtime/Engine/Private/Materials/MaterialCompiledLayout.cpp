#include "Materials/MaterialCompiledLayout.h"
#include "Materials/MaterialParameters.h"
#include "Materials/MaterialParameterCollection.h"
#include "MaterialPreshaderValidation.h"
#include "RHICapabilities.h"

namespace Durin
{
	auto GetEmptyMaterialRenderLayout() -> const FMaterialRenderLayout&
	{
		static const FMaterialRenderLayout Empty = [] {
			FMaterialRenderLayout Layout;
			Layout.Identity = ComputeRenderLayoutIdentity(Layout);
			return Layout;
		}();
		return Empty;
	}

	auto BuildCollectionUniformLayout(std::span<const FMaterialParameterCollectionDeclaration> Ordered)
		-> std::expected<FMaterialCollectionUniformLayout, FMaterialLayoutValidationResult>
	{
		FMaterialCollectionUniformLayout Layout;
		Layout.Fields.reserve(Ordered.size());
		for (const auto& Parameter : Ordered)
		{
			Layout.Fields.push_back({Parameter.Id, Parameter.Type, static_cast<uint16>(Layout.Fields.size()),
				Layout.UniformPayloadSize, MaterialNumericSize(Parameter.Type)});
			Layout.UniformPayloadSize += 16;
		}
		Layout.Identity = MaterialLayoutPrivate::LayoutIdentity(Layout.UniformPayloadSize, Layout.Fields);
		if (const auto Result = ValidateCollectionLayout(Layout); !Result) return std::unexpected(Result);
		return Layout;
	}

	auto ValidateCollectionLayout(const FMaterialCollectionUniformLayout& Layout, const FMaterialResourceLimits& Limits)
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
		if (Layout.Identity != MaterialLayoutPrivate::LayoutIdentity(Layout.UniformPayloadSize, Layout.Fields))
			return {EMaterialLayoutError::InvalidIdentity};
		return {};
	}

	auto GetMaterialResourceLimits(const FRHICapabilities* Capabilities) -> FMaterialResourceLimits
	{
		FMaterialResourceLimits Limits;
		if (Capabilities)
		{
			Limits.SampledImages = std::min(Limits.SampledImages, Capabilities->MaxFragmentSampledImages);
			Limits.Samplers = std::min(Limits.Samplers, Capabilities->MaxFragmentSamplers);
			Limits.UniformBuffers = std::min(Limits.UniformBuffers, Capabilities->MaxFragmentUniformBuffers);
			Limits.StageResources = std::min(Limits.StageResources, Capabilities->MaxFragmentResources);
			Limits.UniformBufferBytes = std::min(Limits.UniformBufferBytes, Capabilities->MaxUniformBufferRange);
		}
		return Limits;
	}

	auto FUniformProgramAdmission::Admit(FUniformExpressionData&& Data, const FMaterialResourceLimits& Limits) -> FUniformProgramResult
	{
		if (const auto Result = Data.Validate(Limits); !Result) return std::unexpected(Result);
		return FUniformProgram(new const FUniformExpressionSet(std::move(Data)));
	}

	auto FUniformExpressionData::FitsResourceLimits(const FMaterialResourceLimits& Limits) const -> bool
	{
		const auto Resources = Layout.Resources.size();
		return Resources + 4 <= Limits.SampledImages && Resources + 2 <= Limits.Samplers
			&& Limits.UniformBuffers >= 5 && 2 * Resources + 13 <= Limits.StageResources
			&& Layout.UniformPayloadSize <= Limits.UniformBufferBytes;
	}

	auto FUniformExpressionData::Validate(const FMaterialResourceLimits& Limits) const -> FMaterialLayoutValidationResult
	{
		const auto Resources = Layout.Resources.size();
		if (InputCount() > MaterialMaxParameterDefinitionCount || Resources > MaterialRenderMaxResourceCount
			|| Layout.UniformPayloadSize > MaterialRenderMaxUniformPayloadBytes || !FitsResourceLimits(Limits))
			return {EMaterialLayoutError::ResourceLimit};
		if (Layout.UniformPayloadSize < MaterialUniformHeaderBytes || Layout.UniformPayloadSize % 16
			|| Resources != TextureParameters.size()) return {EMaterialLayoutError::InvalidField};
		std::set<std::pair<EMaterialParameterType, FMaterialFieldKey>> Keys;
		for (const auto& P : NumericParameters)
		{
			if (!P.Id.IsValid()) return {EMaterialLayoutError::InvalidParameter, P.Id};
			if (!IsDynamicMaterialParameterType(P.Type) || !MaterialNumericSize(P.Type)) return {EMaterialLayoutError::InvalidType, P.Id};
			if (!Keys.emplace(P.Type, P.Id).second) return {EMaterialLayoutError::DuplicateParameter, P.Id};
		}
		std::array<bool, MaterialRenderMaxResourceCount> Bound{};
		for (const auto& P : TextureParameters)
		{
			if (!P.Id.IsValid()) return {EMaterialLayoutError::InvalidParameter, P.Id};
			if (!Keys.emplace(EMaterialParameterType::Texture, P.Id).second) return {EMaterialLayoutError::DuplicateParameter, P.Id};
			if (P.ResourceIndex >= Resources || std::exchange(Bound[P.ResourceIndex], true))
				return {EMaterialLayoutError::InvalidField, P.Id};
			if (Layout.Resources[P.ResourceIndex] > EMaterialTextureDimension::TextureCube)
				return {EMaterialLayoutError::InvalidType, P.Id};
		}
		if (!ValidatePreshader()) return {EMaterialLayoutError::InvalidField};
		if (Layout.Identity != ComputeRenderLayoutIdentity(Layout))
			return {EMaterialLayoutError::InvalidIdentity};
		return {};
	}

	auto FUniformExpressionData::FindInput(EMaterialParameterType Type, const FMaterialFieldKey& Id) const -> std::optional<FMaterialInputIndex>
	{
		for (uint32 I = 0; I < NumericParameters.size(); ++I)
			if (NumericParameters[I].Type == Type && NumericParameters[I].Id == Id) return FMaterialInputIndex{I, NumericParameters[I].Type, Id};
		if (Type != EMaterialParameterType::Texture) return {};
		for (uint32 I = 0; I < TextureParameters.size(); ++I)
			if (TextureParameters[I].Id == Id) return FMaterialInputIndex{I, EMaterialParameterType::Texture, Id};
		return {};
	}

	auto FUniformExpressionData::Matches(const FMaterialInputIndex& Input, const FMaterialParameterValue& Value) const -> bool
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
