#pragma once

#include "CoreMinimal.h"

#include "DObject/DObjectFwd.h"
#include "DObject/ObjectMacros.h"
#include "DObject/ObjectPtr.h"
#include "Misc/EnumClassFlags.h"
#include "Misc/Guid.h"
#include "EngineAPI.h"
#include "BlendableInterface.h"
#include "Texture/TextureDefines.h"
#include "RHITextureReference.h"

#include "MaterialTypes.gen.h"

namespace Durin
{
	using FMaterialPSOPrecacheRequestID = uint64;
	class DMaterialInterface;
	class DTexture;
	class DTextureCube;

	class FMaterialRenderProxy;
	class FMaterialRenderBinding;
	struct FMaterialRenderProxyDeleter
	{
		ENGINE_API void operator()(FMaterialRenderProxy* Proxy) const;
	};
	using FMaterialRenderProxyOwner = std::unique_ptr<FMaterialRenderProxy, FMaterialRenderProxyDeleter>;

	struct FMaterialParameterCollectionLayout;

	DENUM()
	enum class EMaterialDomain : uint8 { Surface = 0, PostProcess = 1 };
	inline constexpr uint32 MaterialMaxStaticBoolDeclarations = 32;

	DENUM()
	enum class EMaterialQualityLevel : uint8
	{
		Low,
		High,
	};

	ENGINE_API auto GetMaterialQualityLevel() -> EMaterialQualityLevel;
	ENGINE_API auto SetMaterialQualityLevel(EMaterialQualityLevel Quality) -> bool;

	DENUM()
	enum class EMaterialParameterAssociation : uint8
	{
		LayerParameter,
		BlendParameter,
		GlobalParameter,
	};

	DSTRUCT()
	struct FMaterialParameterInfo
	{
		GENERATED_BODY()

		DPROPERTY()
		FName Name;

		DPROPERTY()
		EMaterialParameterAssociation Association = EMaterialParameterAssociation::GlobalParameter;

		DPROPERTY()
		int32 Index = -1;

		auto IsGlobal() const -> bool
		{
			return !Name.IsNone() && Association == EMaterialParameterAssociation::GlobalParameter && Index == -1;
		}
		auto operator==(const FMaterialParameterInfo&) const -> bool = default;
	};

	DSTRUCT()
	struct FMaterialStaticBoolOverride
	{
		GENERATED_BODY()
		DPROPERTY(Edit)
		FGuid DeclarationId;
		DPROPERTY(Edit)
		bool Value = false;
		DPROPERTY()
		FMaterialParameterInfo ParameterInfo;
		DPROPERTY(Edit)
		bool bOverride = true;
		auto operator==(const FMaterialStaticBoolOverride&) const -> bool = default;
	};

	DSTRUCT()
	struct FStaticParameterSetRuntimeData
	{
		GENERATED_BODY()
		DPROPERTY(Edit)
		std::vector<FMaterialStaticBoolOverride> StaticSwitchParameters;
	};

	// Logical parameter type used in declarations and serialized records.
	DENUM()
	enum class EMaterialParameterType : uint8
	{
		Scalar,
		Vector,
		Texture,
		// Appended to preserve the serialized values of the original alternatives.
		Vector2,
		Vector4,
	};

	// Short vector values are expression or collection data. Material overrides use four lanes.
	constexpr auto IsMaterialParameterType(EMaterialParameterType Type) -> bool
	{
		return Type == EMaterialParameterType::Scalar || Type == EMaterialParameterType::Vector4
			|| Type == EMaterialParameterType::Texture;
	}

	// Transient identity for global parameters. Serialized records already carry the type through their array.
	struct FMaterialParameterKey
	{
		EMaterialParameterType Type;
		FName Name;

		auto operator==(const FMaterialParameterKey&) const -> bool = default;
		struct FHash
		{
			auto operator()(const FMaterialParameterKey& Key) const -> size_t
			{
				return std::hash<FName>{}(Key.Name) * 31 + static_cast<size_t>(Key.Type);
			}
		};
	};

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

	// Selects the render-pass policy required by a material.
	DENUM()
	enum class EMaterialBlendMode : uint8
	{
		Opaque,
		Masked,
		Translucent,
	};

	// Selects the lighting contract implemented by a material shader map.
	DENUM()
	enum class EMaterialShadingModel : uint8
	{
		DefaultLit = 0,
		Unlit = 1,
		ClearCoat = 2,
		SingleLayerWater = 3,
	};

	DENUM()
	enum class EMaterialRefractionMethod : uint8
	{
		None = 0,
		IndexOfRefraction = 1,
		IndexOfRefractionFromF0 = 2,
		PixelNormalOffset = 3,
	};

	// Controls depth writes independently from the blend-mode default.
	DENUM()
	enum class EMaterialDepthWritePolicy : uint8
	{
		Automatic,
		Enabled,
		Disabled,
	};

	// Base-material settings. Canonicalization removes scheduling fields from shader identity.
	DSTRUCT()
	struct FMaterialStaticProperties
	{
		GENERATED_BODY()

		DPROPERTY()
		EMaterialBlendMode BlendMode = EMaterialBlendMode::Opaque;

		DPROPERTY()
		EMaterialShadingModel ShadingModel = EMaterialShadingModel::DefaultLit;

		DPROPERTY()
		bool bTwoSided = false;

		DPROPERTY()
		bool bIsSky = false;

		DPROPERTY()
		EMaterialDepthWritePolicy DepthWritePolicy = EMaterialDepthWritePolicy::Automatic;

		// Local=1, Spline=2. Legacy bit 4 is ignored; culling does not select a shader.
		DPROPERTY()
		uint8 GeometryUsage = 3;

		// Forward=1, GBuffer=2, Shadow=4, HitProxy=8 (editor only), SingleLayerWater=16.
		DPROPERTY()
		uint8 PassUsage = 15;

		// Alpha values below this threshold are discarded by masked passes.
		DPROPERTY()
		float OpacityMaskThreshold = 0.333f;

		DPROPERTY()
		EMaterialRefractionMethod RefractionMethod = EMaterialRefractionMethod::None;

		DPROPERTY()
		float RefractionDepthBias = 0.0f;

		DPROPERTY()
		EBlendableLocation BlendableLocation = EBlendableLocation::BL_SceneColorAfterTonemapping;

		DPROPERTY()
		int32 BlendablePriority = 0;

		DPROPERTY()
		bool bIsBlendable = true;

		DPROPERTY()
		bool bBlendableOutputAlpha = false;

		auto operator==(const FMaterialStaticProperties&) const -> bool = default;
	};

	// The two draw decisions excluded from shader identity.
	struct FMaterialDrawPolicy
	{
		EMaterialDepthWritePolicy DepthWritePolicy = EMaterialDepthWritePolicy::Automatic;
		bool bIsSky = false;

		auto Apply(FMaterialStaticProperties Compiled) const -> FMaterialStaticProperties
		{
			Compiled.DepthWritePolicy = DepthWritePolicy;
			Compiled.bIsSky = bIsSky;
			return Compiled;
		}
		auto operator==(const FMaterialDrawPolicy&) const -> bool = default;
	};

	// Stores independent authored intent; disabled fields retain their values for later edits.
	DSTRUCT()
	struct FMaterialPropertyOverrides
	{
		GENERATED_BODY()

		DPROPERTY(Edit)
		bool bOverrideBlendMode = false;

		DPROPERTY(Edit)
		bool bOverrideShadingModel = false;

		DPROPERTY(Edit)
		bool bOverrideOpacityMaskThreshold = false;

		DPROPERTY(Edit)
		bool bOverrideTwoSided = false;

		DPROPERTY(Edit)
		bool bOverrideDepthWritePolicy = false;

		DPROPERTY(Edit)
		FMaterialStaticProperties Values;

		auto HasAnyOverride() const -> bool
		{
			return bOverrideBlendMode || bOverrideShadingModel || bOverrideOpacityMaskThreshold
				|| bOverrideTwoSided || bOverrideDepthWritePolicy;
		}
		ENGINE_API auto ApplyTo(FMaterialStaticProperties& Properties) const -> void;
		auto operator==(const FMaterialPropertyOverrides&) const -> bool = default;
	};

	// Validate authored values first. This projection never changes authored inactive values.
	ENGINE_API auto CanonicalizeMaterialShaderProperties(FMaterialStaticProperties Properties)
		-> FMaterialStaticProperties;

	DENUM()
	enum class EMaterialTextureDimension : uint8 { Texture2D, TextureCube };

	DENUM()
	enum class ESamplerSourceMode : uint8
	{
		FromTextureAsset,
		SharedWrap,
		SharedClamp
	};

	DENUM()
	enum class EMaterialTextureFallback : uint8
	{
		White,
		Black,
		FlatRGNormal,
	};

	ENGINE_API auto IsValidMaterialSampling(ESamplerSourceMode State, EMaterialTextureFallback Fallback) -> bool;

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
		std::variant<float, FVector2, FVector3, FVector4, FMaterialTextureValue> Value = 0.0f;
	};

#if DURIN_WITH_EDITORONLY_DATA
	struct FMaterialParameterMetadata
	{
		FMaterialParameterValue Value;
		FName Group;
		int32 SortPriority = 0;

		FMaterialParameterMetadata() = default;
		FMaterialParameterMetadata(const FMaterialParameterValue& InValue) : Value(InValue) {}
	};
#endif

	// Derived parameter view; pointers expire when the owner revision changes.
	struct FMaterialParameterDefinition
	{

		// Stable identity survives display-name and ordering changes.
		FGuid Id;

		FName Name;

		auto GetKey() const -> FMaterialParameterKey { return {Type, Name}; }
		auto GetParameterInfo() const -> FMaterialParameterInfo { return {.Name = Name}; }

		// Derived declaration type; validation requires agreement with Value.GetType().
		EMaterialParameterType Type = EMaterialParameterType::Scalar;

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

		auto operator==(const FMaterialParameterDefinition&) const -> bool = default;
	};

	// Resolution results are transient views and intentionally are not reflected or serialized.
	struct FResolvedMaterialParameter
	{
		const FMaterialParameterDefinition* Definition = nullptr;
		FMaterialParameterValue Value;
		DMaterialInterface* Source = nullptr;
		bool bHasLocalOverride = false;
	};

	inline constexpr uint32 MaterialMaxParameterDefinitionCount = 128;
	inline constexpr uint32 MaterialMaxParameterTextBytes = 128;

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
		std::span<const FMaterialParameterDefinition> Definitions, bool bRequireExpressionIds = true) -> FMaterialParameterValidationResult;
	[[nodiscard]] ENGINE_API auto ValidateMaterialStaticProperties(
		const FMaterialStaticProperties& Properties) -> std::expected<void, std::string>;
    [[nodiscard]] ENGINE_API auto ValidateMaterialConfiguration(EMaterialDomain Domain,
        const FMaterialStaticProperties& Properties) -> std::expected<void, std::string>;

}
