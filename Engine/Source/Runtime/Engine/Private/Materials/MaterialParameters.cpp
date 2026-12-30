#include "Materials/MaterialParameters.h"
#include "Texture/Texture.h"
#include "Texture/TextureCube.h"
#include "Texture/Texture2D.h"
#include "MaterialParameterValidation.h"
#include "DObject/ObjectLifecycle.h"

namespace Durin
{
	auto FMaterialParameterValue::GetType() const -> EMaterialParameterType
	{
		return std::visit([]<typename T>(const T&) {
			if constexpr (std::is_same_v<T, float>) return EMaterialParameterType::Scalar;
			else if constexpr (std::is_same_v<T, FVector2>) return EMaterialParameterType::Vector2;
			else if constexpr (std::is_same_v<T, FVector3>) return EMaterialParameterType::Vector;
			else if constexpr (std::is_same_v<T, FVector4>) return EMaterialParameterType::Vector4;
			else if constexpr (std::is_same_v<T, bool>) return EMaterialParameterType::StaticSwitch;
			else return EMaterialParameterType::Texture;
		}, Value);
	}

	auto FMaterialParameterValue::AddReferencedObjects(FReferenceCollector& Collector) -> void
	{
		if (auto* Texture = std::get_if<FMaterialTextureValue>(&Value))
		{
			DObject* Object = Texture->Texture.Get();
			Collector.AddReferencedObject(Object);
			Texture->Texture = Cast<DTexture>(Object);
		}
	}

	auto FMaterialParameterValue::MakeScalar(float Value) -> FMaterialParameterValue
	{
		FMaterialParameterValue Result;
		Result.Value = Value;
		return Result;
	}

	auto FMaterialParameterValue::MakeVector2(const FVector2& Value) -> FMaterialParameterValue
	{
		FMaterialParameterValue Result;
		Result.Value = Value;
		return Result;
	}

	auto FMaterialParameterValue::MakeVector(const FVector3& Value) -> FMaterialParameterValue
	{
		FMaterialParameterValue Result;
		Result.Value = Value;
		return Result;
	}

	auto FMaterialParameterValue::MakeVector4(const FVector4& Value) -> FMaterialParameterValue
	{
		FMaterialParameterValue Result;
		Result.Value = Value;
		return Result;
	}

	auto FMaterialParameterValue::MakeTexture(DTexture* Value, ESamplerSourceMode Sampler,
		EMaterialTextureFallback Fallback) -> FMaterialParameterValue
	{
		FMaterialParameterValue Result;
		Result.Value = FMaterialTextureValue{Value, Sampler, Fallback, Cast<DTextureCube>(Value)
			? EMaterialTextureDimension::TextureCube : EMaterialTextureDimension::Texture2D};
		return Result;
	}

	auto FMaterialParameterValue::MakeTextureCube(DTextureCube* Value, ESamplerSourceMode Sampler,
		EMaterialTextureFallback Fallback) -> FMaterialParameterValue
	{
		auto Result = MakeTexture(Value, Sampler, Fallback);
		Result.GetTexture().Dimension = EMaterialTextureDimension::TextureCube;
		return Result;
	}

	auto FMaterialTextureValue::IsValid() const -> bool
	{
		if (!IsValidMaterialSampling(SamplerSource, TextureFallback) || Dimension > EMaterialTextureDimension::TextureCube)
			return false;
		if (Dimension == EMaterialTextureDimension::TextureCube && TextureFallback == EMaterialTextureFallback::FlatRGNormal)
			return false;
		if (!Texture) return true;
		return Dimension == EMaterialTextureDimension::TextureCube
			? Cast<DTextureCube>(Texture.Get()) != nullptr : Cast<DTexture2D>(Texture.Get()) != nullptr;
	}

	auto IsValidMaterialSampling(ESamplerSourceMode State, EMaterialTextureFallback Fallback) -> bool
	{
		return State <= ESamplerSourceMode::SharedClamp
			&& Fallback <= EMaterialTextureFallback::FlatRGNormal;
	}

	auto ValidateMaterialParameterDefinitions(
		std::span<const FMaterialParameterMetadata> Definitions, bool bRequireExpressionIds) -> FMaterialParameterValidationResult
	{
		if (std::ranges::count_if(Definitions, IsDynamicMaterialParameterType, &FMaterialParameterMetadata::GetType) > MaterialMaxParameterDefinitionCount)
		{
			return {.Error = EMaterialParameterError::TooManyDefinitions};
		}
		std::unordered_set<FGuid> Ids;
		std::unordered_set<FMaterialParameterKey, FMaterialParameterKey::FHash> Keys;
		for (const auto& Definition : Definitions)
		{
			if (bRequireExpressionIds && !Definition.Id.IsValid())
				return {EMaterialParameterError::InvalidId, Definition.Id};
			if (bRequireExpressionIds && !Ids.insert(Definition.Id).second)
				return {EMaterialParameterError::DuplicateId, Definition.Id};
			if (Definition.Name.IsNone())
				return {EMaterialParameterError::InvalidName, Definition.Id};
			if (!Keys.insert(Definition.GetKey()).second)
				return {EMaterialParameterError::DuplicateName, Definition.Id};
			if (Definition.Name.ToString().size() > MaterialMaxParameterTextBytes
				|| Definition.DisplayName.size() > MaterialMaxParameterTextBytes
				|| Definition.GroupName.ToString().size() > MaterialMaxParameterTextBytes
				|| Definition.DisplayName.find('\0') != std::string::npos)
			{
				return {EMaterialParameterError::InvalidText, Definition.Id};
			}
			if (!Private::IsAuthoringMaterialParameterValue(Definition.Value))
				return {EMaterialParameterError::InvalidDefault, Definition.Id};
			if (!IsMaterialParameterType(Definition.GetType()))
				return {EMaterialParameterError::InvalidType, Definition.Id};
			if (Definition.GetType() == EMaterialParameterType::Texture
				&& (!Definition.Value.GetTexture().IsValid()
					|| (Definition.Value.GetTexture().Dimension == EMaterialTextureDimension::TextureCube && Definition.TextureUsage == ETextureUsage::Normal)))
				return {EMaterialParameterError::InvalidMetadata, Definition.Id};
			if (!Private::IsFiniteMaterialParameterValue(Definition.Value))
				return {EMaterialParameterError::InvalidDefault, Definition.Id};
			if (Definition.Presentation > EMaterialParameterPresentation::AssetPicker
				|| Definition.TextureUsage > ETextureUsage::DataMask
				|| (Definition.bHasRange
					&& (!std::isfinite(Definition.MinimumValue)
						|| !std::isfinite(Definition.MaximumValue)
						|| Definition.MinimumValue > Definition.MaximumValue)))
			{
				return {EMaterialParameterError::InvalidMetadata, Definition.Id};
			}
		}
		return {};
	}
}
