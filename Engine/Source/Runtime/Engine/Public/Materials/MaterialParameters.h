#pragma once

#include "CoreMinimal.h"
#include "DObject/DObjectFwd.h"
#include "DObject/ObjectMacros.h"
#include "EngineAPI.h"
#include "DObject/ObjectPtr.h"
#include "Materials/MaterialFwd.h"
#include "Materials/MaterialParameterTypes.h"
#include "Texture/TextureDefines.h"
#include "RHITextureReference.h"

#include "MaterialParameters.gen.h"

namespace Durin
{
	// Selects editor presentation without changing the parameter's runtime type.
	DENUM()
	enum class EMaterialParameterPresentation : uint8
	{
		Default,
		Drag,
		Integer,
		Color,
		AssetPicker,
	};

	// Asset filtering and addressing stay on the texture resource.
	DSTRUCT()
	struct FMaterialTextureValue
	{
		GENERATED_BODY()

		DPROPERTY()
		TObjectPtr<DTexture> Texture;

		DPROPERTY()
		ESamplerSourceMode SamplerSource = ESamplerSourceMode::FromTextureAsset;

		DPROPERTY()
		EMaterialTextureFallback TextureFallback = EMaterialTextureFallback::White;

		DPROPERTY()
		EMaterialTextureDimension Dimension = EMaterialTextureDimension::Texture2D;

		ENGINE_API auto IsValid() const -> bool;

		// External bindings have no texture asset.
		FRHITextureReferenceRef TextureReference;

		auto operator==(const FMaterialTextureValue& Other) const -> bool
		{
			return Texture.Get() == Other.Texture.Get() && SamplerSource == Other.SamplerSource
				&& TextureFallback == Other.TextureFallback && Dimension == Other.Dimension
				&& TextureReference == Other.TextureReference;
		}
	};

	// Transient selected value. Accessors require the matching alternative.
	class FMaterialParameterValue
	{
	public:
		FMaterialParameterValue() = default;
		FMaterialParameterValue(std::same_as<bool> auto InValue) : Value(InValue) {}
		FMaterialParameterValue(float InValue) : Value(InValue) {}
		FMaterialParameterValue(const FVector2& InValue) : Value(InValue) {}
		FMaterialParameterValue(const FVector3& InValue) : Value(InValue) {}
		FMaterialParameterValue(const FVector4& InValue) : Value(InValue) {}
		FMaterialParameterValue(const FMaterialTextureValue& InValue) : Value(InValue) {}

		ENGINE_API auto GetType() const -> EMaterialParameterType;
		auto HasSameType(const FMaterialParameterValue& Other) const -> bool
		{
			return GetType() == Other.GetType() && (GetType() != EMaterialParameterType::Texture
				|| GetTexture().Dimension == Other.GetTexture().Dimension);
		}
		ENGINE_API auto AddReferencedObjects(FReferenceCollector& Collector) -> void;
		auto GetScalar() const -> const float& { require(std::holds_alternative<float>(Value)); return std::get<float>(Value); }
		auto GetScalar() -> float& { require(std::holds_alternative<float>(Value)); return std::get<float>(Value); }
		auto GetVector2() const -> const FVector2& { require(std::holds_alternative<FVector2>(Value)); return std::get<FVector2>(Value); }
		auto GetVector2() -> FVector2& { require(std::holds_alternative<FVector2>(Value)); return std::get<FVector2>(Value); }
		auto GetVector() const -> const FVector3& { require(std::holds_alternative<FVector3>(Value)); return std::get<FVector3>(Value); }
		auto GetVector() -> FVector3& { require(std::holds_alternative<FVector3>(Value)); return std::get<FVector3>(Value); }
		auto GetVector4() const -> const FVector4& { require(std::holds_alternative<FVector4>(Value)); return std::get<FVector4>(Value); }
		auto GetVector4() -> FVector4& { require(std::holds_alternative<FVector4>(Value)); return std::get<FVector4>(Value); }
		auto GetTexture() const -> const FMaterialTextureValue& { require(std::holds_alternative<FMaterialTextureValue>(Value)); return std::get<FMaterialTextureValue>(Value); }
		auto GetTexture() -> FMaterialTextureValue& { require(std::holds_alternative<FMaterialTextureValue>(Value)); return std::get<FMaterialTextureValue>(Value); }

		auto GetStaticSwitch() const -> bool { return std::get<bool>(Value); }
		static auto MakeStaticSwitch(bool Enabled) -> FMaterialParameterValue { return Enabled; }
		ENGINE_API static auto MakeScalar(float Value) -> FMaterialParameterValue;
		ENGINE_API static auto MakeVector2(const FVector2& Value) -> FMaterialParameterValue;
		ENGINE_API static auto MakeVector(const FVector3& Value) -> FMaterialParameterValue;
		ENGINE_API static auto MakeVector4(const FVector4& Value) -> FMaterialParameterValue;
		ENGINE_API static auto MakeTexture(DTexture* Value, ESamplerSourceMode Sampler = {},
			EMaterialTextureFallback Fallback = EMaterialTextureFallback::White) -> FMaterialParameterValue;
		ENGINE_API static auto MakeTextureCube(DTextureCube* Value, ESamplerSourceMode Sampler = {},
			EMaterialTextureFallback Fallback = EMaterialTextureFallback::White) -> FMaterialParameterValue;
		auto operator==(const FMaterialParameterValue&) const -> bool = default;
	private:
		std::variant<float, FVector2, FVector3, FVector4, FMaterialTextureValue, bool> Value = 0.0f;
	};

	// Transient expression, declaration and resolved parameter data.
	struct FMaterialParameterMetadata
	{
		// Editor identity for rebinding. Runtime lookup uses value type and parameter info.
		FGuid Id;

		FName Name;

		auto GetType() const -> EMaterialParameterType { return Value.GetType(); }
		auto GetKey() const -> FMaterialParameterKey { return {GetType(), Name}; }
		auto GetParameterInfo() const -> FMaterialParameterInfo { return {.Name = Name}; }

		FMaterialParameterValue Value;

		std::string DisplayName;

		FName GroupName;

		int32 SortOrder = 0;

		EMaterialParameterPresentation Presentation = EMaterialParameterPresentation::Default;

		bool bHasRange = false;

		// Applies only when bHasRange is true and Type is Scalar.
		float MinimumValue = 0.0f;

		float MaximumValue = 0.0f;

		// Applies only to Texture parameters.
		ETextureUsage TextureUsage = ETextureUsage::Color;

#if DURIN_WITH_EDITORONLY_DATA
		// Empty for declarations local to the graph owner.
		std::string DeclarationPath;
#endif
		// Set only for resolved instance and material queries.
		DMaterialInterface* Source = nullptr;
		bool bHasLocalOverride = false;

		auto operator==(const FMaterialParameterMetadata&) const -> bool = default;
	};

	enum class EMaterialParameterError : uint8
	{
		None,
		TooManyDefinitions,
		InvalidId,
		DuplicateId,
		InvalidName,
		DuplicateName,
		InvalidText,
		InvalidType,
		InvalidDefault,
		InvalidMetadata,
	};

	struct FMaterialParameterValidationResult
	{
		EMaterialParameterError Error = EMaterialParameterError::None;
		FGuid ParameterId;
		explicit operator bool() const { return Error == EMaterialParameterError::None; }
	};

	// Format only at a diagnostic presentation or logging boundary.
	ENGINE_API auto GetMaterialParameterErrorText(EMaterialParameterError Error) -> std::string_view;
	// Validates material-owned authored declarations.
	ENGINE_API auto ValidateMaterialParameterDefinitions(
		std::span<const FMaterialParameterMetadata> Definitions, bool bRequireExpressionIds = true) -> FMaterialParameterValidationResult;
}
