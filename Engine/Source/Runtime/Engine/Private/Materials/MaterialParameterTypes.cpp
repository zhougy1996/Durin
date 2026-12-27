#include "Materials/MaterialProgramCompiler.h"
#include "Shader/MaterialShader.h"
#include "Texture/Texture.h"
#include "Texture/TextureCube.h"
#include "Texture/Texture2D.h"
#include "RHITextureReference.h"
#include "MaterialParameterValidation.h"
#include "Materials/MaterialTypes.h"
#include "Materials/MaterialParameterValues.h"
#include "DObject/ObjectLifecycle.h"
#include "Materials/MaterialRenderTypes.h"
#include "Materials/MaterialShaderMap.h"

namespace Durin
{
	FMaterialUniformInputs::FMaterialUniformInputs(FUniformProgram InProgram)
		: Program(std::move(InProgram))
	{
		if (!Program) return;
		// Finite publication reserves infinity for an unwritten input. It never reaches execution.
		Missing = Program->NumericParameters.size();
		Numeric.resize(Missing, FLanes{std::numeric_limits<float>::infinity()});
		Textures.resize(Program->TextureParameters.size());
	}

	auto FMaterialUniformInputs::FindNumeric(const FMaterialInputIndex& Input) const -> std::optional<FLanes>
	{
		if (!Program || Input.IsTexture() || Input.Index >= Numeric.size()) return {};
		const auto& Declaration = Program->NumericParameters[Input.Index];
		if (Declaration.Id != Input.Id || Declaration.Type != Input.Type || !std::isfinite(Numeric[Input.Index][0])) return {};
		return Numeric[Input.Index];
	}

	auto FMaterialUniformInputs::Prepare(const FUniformExpressionSet& Expressions, const FMaterialInputIndex& Input,
		const FMaterialParameterValue& Value) -> std::optional<FWrite>
	{
		if (!Expressions.Matches(Input, Value)) return {};
		if (Input.IsTexture())
		{
			const auto& Texture = Value.GetTexture();
			if (!Texture.IsValid()) return {};
			return FWrite{Input.Index, Texture};
		}
		FVector4 Vector;
		switch (Input.Type)
		{
		case EMaterialParameterType::Scalar: Vector = FVector4(Value.GetScalar(), 0, 0, 0); break;
		case EMaterialParameterType::Vector2: Vector = FVector4(Value.GetVector2(), 0, 0); break;
		case EMaterialParameterType::Vector: Vector = FVector4(Value.GetVector(), 0); break;
		case EMaterialParameterType::Vector4: Vector = Value.GetVector4(); break;
		default: return {};
		}
		FLanes Packed;
		for (uint32 Lane = 0; Lane < Packed.size(); ++Lane)
		{
			if (!(std::abs(Vector[Lane]) <= std::numeric_limits<float>::max())) return {};
			Packed[Lane] = static_cast<float>(Vector[Lane]);
		}
		return FWrite{Input.Index, Packed};
	}

	bool FMaterialUniformInputs::IsChanged(const FWrite& Write) const
	{
		if (const auto* Packed = std::get_if<FLanes>(&Write.Value)) return Numeric[Write.Index] != *Packed;
		return Textures[Write.Index] != std::get<FMaterialTextureValue>(Write.Value);
	}

	void FMaterialUniformInputs::Commit(FWrite&& Write)
	{
		const auto Index = Write.Index;
		if (auto* Packed = std::get_if<FLanes>(&Write.Value))
		{
			if (!std::isfinite(Numeric[Index][0])) --Missing;
			Numeric[Index] = *Packed;
		}
		else Textures[Index] = std::get<FMaterialTextureValue>(std::move(Write.Value));
	}

	auto FMaterialUniformInputs::SetParameter(const FMaterialInputIndex& Input, const FMaterialParameterValue& Value) -> bool
	{
		if (!Program) return false;
		auto Write = Prepare(*Program, Input, Value);
		if (!Write) return false;
		Commit(std::move(*Write));
		return true;
	}

	auto FMaterialPropertyOverrides::ApplyTo(FMaterialStaticProperties& Properties) const -> void
	{
		if (bOverrideBlendMode) Properties.BlendMode = Values.BlendMode;
		if (bOverrideShadingModel) Properties.ShadingModel = Values.ShadingModel;
		if (bOverrideOpacityMaskThreshold) Properties.OpacityMaskThreshold = Values.OpacityMaskThreshold;
		if (bOverrideTwoSided) Properties.bTwoSided = Values.bTwoSided;
		if (bOverrideDepthWritePolicy) Properties.DepthWritePolicy = Values.DepthWritePolicy;
		if (Properties.BlendMode != EMaterialBlendMode::Opaque || Properties.ShadingModel != EMaterialShadingModel::Unlit)
			Properties.bIsSky = false;
	}

	auto CanonicalizeMaterialShaderProperties(FMaterialStaticProperties Properties)
		-> FMaterialStaticProperties
	{
		Properties.BlendableLocation = EBlendableLocation::BL_SceneColorAfterTonemapping;
		Properties.BlendablePriority = 0;
		Properties.bIsBlendable = true;
		Properties.GeometryUsage &= uint8(~4u);
		if (Properties.ShadingModel == EMaterialShadingModel::SingleLayerWater)
		{
			if (Properties.PassUsage & (3u | 16u))
				Properties.PassUsage = (Properties.PassUsage & ~2u) | 1u | 16u;
		}
		else
		{
			Properties.RefractionMethod = EMaterialRefractionMethod::None;
		}
		if (Properties.RefractionMethod == EMaterialRefractionMethod::None || Properties.RefractionDepthBias == 0.0f)
			Properties.RefractionDepthBias = 0.0f;
		if (Properties.BlendMode != EMaterialBlendMode::Masked)
			Properties.OpacityMaskThreshold = FMaterialStaticProperties{}.OpacityMaskThreshold;
		else if (Properties.OpacityMaskThreshold == 0.0f)
			Properties.OpacityMaskThreshold = 0.0f;
		Properties.bIsSky = false;
		Properties.DepthWritePolicy = EMaterialDepthWritePolicy::Automatic;
		return Properties;
	}

	auto FMaterialParameterValue::GetType() const -> EMaterialParameterType
	{
		return std::visit([]<typename T>(const T&) {
			if constexpr (std::is_same_v<T, float>) return EMaterialParameterType::Scalar;
			else if constexpr (std::is_same_v<T, FVector2>) return EMaterialParameterType::Vector2;
			else if constexpr (std::is_same_v<T, FVector3>) return EMaterialParameterType::Vector;
			else if constexpr (std::is_same_v<T, FVector4>) return EMaterialParameterType::Vector4;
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
		std::span<const FMaterialParameterDefinition> Definitions, bool bRequireExpressionIds) -> FMaterialParameterValidationResult
	{
		if (Definitions.size() > MaterialMaxParameterDefinitionCount)
		{
			return {.Error = EMaterialParameterError::TooManyDefinitions};
		}
		std::unordered_set<FGuid> Ids;
		std::unordered_set<FName> Names;
		for (const auto& Definition : Definitions)
		{
			if (bRequireExpressionIds && !Definition.Id.IsValid())
				return {EMaterialParameterError::InvalidId, Definition.Id};
			if (bRequireExpressionIds && !Ids.insert(Definition.Id).second)
				return {EMaterialParameterError::DuplicateId, Definition.Id};
			if (Definition.Name.IsNone())
				return {EMaterialParameterError::InvalidName, Definition.Id};
			if (!Names.insert(Definition.Name).second)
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
			if (Definition.Type != Definition.Value.GetType())
				return {EMaterialParameterError::InvalidType, Definition.Id};
			if (Definition.Type == EMaterialParameterType::Texture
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

	auto ValidateMaterialStaticProperties(
		const FMaterialStaticProperties& Properties) -> std::expected<void, std::string>
	{
		if (Properties.bIsSky && (Properties.BlendMode != EMaterialBlendMode::Opaque || Properties.ShadingModel != EMaterialShadingModel::Unlit))
			return std::unexpected("Sky materials must be opaque and unlit.");
		// Built-in authored usage remains valid before renderer module registration.
		uint8 GeometryMask = 7;
		for (const auto& D : GetMaterialShaderEntries()) if (D.VertexFactory) GeometryMask |= D.GeometryUsage;
		if (!Properties.GeometryUsage || (Properties.GeometryUsage & ~GeometryMask)
			|| !Properties.PassUsage || (Properties.PassUsage & ~(Properties.ShadingModel == EMaterialShadingModel::SingleLayerWater ? 31u : 15u))
			|| ((Properties.GeometryUsage & 4) && !(Properties.GeometryUsage & 1)))
			return std::unexpected("Material geometry/pass usage masks are invalid.");
		switch (Properties.BlendMode)
		{
		case EMaterialBlendMode::Opaque:
		case EMaterialBlendMode::Masked:
		case EMaterialBlendMode::Translucent:
			break;
		default:
			return std::unexpected("Material blend mode is invalid.");
		}
		switch (Properties.ShadingModel)
		{
		case EMaterialShadingModel::DefaultLit:
		case EMaterialShadingModel::Unlit:
		case EMaterialShadingModel::ClearCoat:
		case EMaterialShadingModel::SingleLayerWater:
			break;
		default:
			return std::unexpected("Material shading model is invalid.");
		}
		if (Properties.ShadingModel == EMaterialShadingModel::ClearCoat && Properties.BlendMode == EMaterialBlendMode::Translucent)
			return std::unexpected("Translucent ClearCoat is unsupported.");
		if (Properties.ShadingModel == EMaterialShadingModel::SingleLayerWater && Properties.BlendMode == EMaterialBlendMode::Translucent)
			return std::unexpected("Single Layer Water requires Opaque or Masked blending.");
		if (Properties.RefractionMethod > EMaterialRefractionMethod::PixelNormalOffset
			|| !std::isfinite(Properties.RefractionDepthBias))
			return std::unexpected("Material refraction settings are invalid.");
		switch (Properties.DepthWritePolicy)
		{
		case EMaterialDepthWritePolicy::Automatic:
		case EMaterialDepthWritePolicy::Enabled:
		case EMaterialDepthWritePolicy::Disabled:
			break;
		default:
			return std::unexpected("Material depth-write policy is invalid.");
		}
		if (!std::isfinite(Properties.OpacityMaskThreshold)
			|| Properties.OpacityMaskThreshold < 0.0f
			|| Properties.OpacityMaskThreshold > 1.0f)
		{
			return std::unexpected("Material opacity-mask threshold must be finite and in the inclusive range [0, 1].");
		}
		return {};
	}
    auto ValidateMaterialConfiguration(EMaterialDomain Domain, const FMaterialStaticProperties& Properties) -> std::expected<void, std::string>
    {
        if (Properties.BlendableLocation > EBlendableLocation::BL_SceneColorBeforeBloom)
            return std::unexpected("Unknown blendable location.");
        if (Properties.bIsSky && Domain != EMaterialDomain::Surface) return std::unexpected("Sky materials require the Surface domain.");
        if (Domain > EMaterialDomain::PostProcess) return std::unexpected("Unsupported material domain.");
        if (const auto Valid = ValidateMaterialStaticProperties(Properties); !Valid) return Valid;
        if (Domain == EMaterialDomain::PostProcess && (Properties.ShadingModel != EMaterialShadingModel::Unlit || Properties.BlendMode != EMaterialBlendMode::Opaque))
            return std::unexpected("PostProcess requires opaque Unlit evaluation.");
        return {};
    }

}
