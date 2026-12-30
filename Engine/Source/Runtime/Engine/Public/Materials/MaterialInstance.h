#pragma once

#include "CoreMinimal.h"
#include "Serialization/StructuredArchive.h"
#include "RHITextureReference.h"

#include "Materials/MaterialInterface.h"
#include "Materials/MaterialInstanceParameters.h"

#include "MaterialInstance.gen.h"

namespace Durin
{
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

	class DTexture;

	DCLASS()
	class DMaterialInstanceEditorOnlyData : public DMaterialInterfaceEditorOnlyData
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit DMaterialInstanceEditorOnlyData(const FObjectInitializer& Initializer);
	};

	// Resolves named overrides through the parent chain and retains declaration IDs for rename tracking.
	DCLASS(Abstract)
	class DMaterialInstance : public DMaterialInterface
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit DMaterialInstance(const FObjectInitializer& ObjectInitializer);
		auto IsDynamicInstance() const -> bool override = 0;
#if DURIN_WITH_EDITORONLY_DATA
		auto GetEditorOnlyData() -> DMaterialInstanceEditorOnlyData* override { return Cast<DMaterialInstanceEditorOnlyData>(Super::GetEditorOnlyData()); }
		auto GetEditorOnlyData() const -> const DMaterialInstanceEditorOnlyData* override { return Cast<DMaterialInstanceEditorOnlyData>(Super::GetEditorOnlyData()); }
#endif

		ENGINE_API auto GetParent() const -> DMaterialInterface* override;
		ENGINE_API auto GetStaticProperties() const -> const FMaterialStaticProperties& override;
		ENGINE_API auto GetParameterDefinitions() const -> std::span<const FMaterialParameterMetadata> override;
		ENGINE_API auto GetLocalParameterValueByInfo(EMaterialParameterType Type, const FMaterialParameterInfo& Info, FMaterialParameterValue& OutValue) const -> bool;
		auto HasLocalParameterValueByInfo(EMaterialParameterType Type, const FMaterialParameterInfo& Info) const -> bool
		{
			FMaterialParameterValue Value;
			return GetLocalParameterValueByInfo(Type, Info, Value);
		}
		ENGINE_API auto ClearParameterValueByInfo(EMaterialParameterType Type, const FMaterialParameterInfo& Info) -> bool;

		template<typename TVisitor> auto VisitLocalParameterOverrides(TVisitor&& Visitor) const -> void
		{
			VisitParameterValueArrays([&](const auto& Records) {
				for (const auto& Record : Records) Visitor(Record.ParameterInfo, Record.ParameterId, Record.GetValue());
			});
		}
#if DURIN_WITH_EDITOR
		ENGINE_API auto SetPropertyOverrides(const FMaterialPropertyOverrides& Overrides) -> bool;
#endif
		auto GetPropertyOverrides() const -> const FMaterialPropertyOverrides& { return PropertyOverrides; }
		auto GetStaticBoolOverrides() const -> const std::vector<FMaterialStaticBoolOverride>&
		{
			return StaticParametersRuntime.StaticSwitchParameters;
		}
#if DURIN_WITH_EDITORONLY_DATA
		ENGINE_API auto SetStaticBoolOverrideByInfo(const FMaterialParameterInfo& Info, bool Value) -> bool;
		ENGINE_API auto ClearStaticBoolOverrideByInfo(const FMaterialParameterInfo& Info) -> bool;
#endif
		ENGINE_API auto ResolveParameterValueByInfo(EMaterialParameterType Type, const FMaterialParameterInfo& Info, FMaterialParameterMetadata& OutParameter) const -> bool override;
		// Authored assets admit edits before compilation.
		ENGINE_API auto SetParameterValueByInfo(const FMaterialParameterInfo& Info, const FMaterialParameterValue& Value) -> std::expected<void, std::string>;
		ENGINE_API auto SetScalarParameterValue(FName Name, float Value) -> std::expected<void, std::string>;
		ENGINE_API auto SetVector2ParameterValue(FName Name, const FVector2& Value) -> std::expected<void, std::string>;
		ENGINE_API auto SetVectorParameterValue(FName Name, const FVector3& Value) -> std::expected<void, std::string>;
		ENGINE_API auto SetTextureParameterValue(FName Name, DTexture* Value) -> std::expected<void, std::string>;

		ENGINE_API auto Serialize(FStructuredArchive::FRecord& Record) -> void override;
		ENGINE_API auto ValidateLoadedObjectGraph(const FObjectGraphLoadContext& Context) const -> std::expected<void, FObjectValidationError> override;
		ENGINE_API auto PostLoad() -> void override;
#if DURIN_WITH_EDITOR
		ENGINE_API auto PreEditChangeProperty(FPropertyEditProposal& Proposal) -> std::expected<void, FObjectValidationError> override;
		ENGINE_API auto PreEditUndo() -> void override;
		ENGINE_API auto PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void override;
#endif

	private:
		friend class DMaterialInterface;
		friend class FMaterialUpdateContext;
		friend class DMaterialInstanceDynamic;
#if DURIN_WITH_EDITOR
		friend class DMaterialInstanceConstant;
		auto ApplyParentAndPropertyOverrides(DMaterialInterface* InParent, const FMaterialPropertyOverrides& Overrides) -> bool;
		auto RefreshParameterBindings() -> bool;
#endif
#if DURIN_WITH_EDITORONLY_DATA
		// Reflected edits and transaction replay notify us after the authored records change.
		std::vector<FMaterialStaticBoolOverride> LastEnabledStaticOverrides;
		auto RefreshStaticSwitchCompileInputs() -> bool;
#endif

		DPROPERTY(Edit)
		TObjectPtr<DMaterialInterface> Parent;

		DPROPERTY(Edit)
		std::vector<FMaterialScalarParameterValue> ScalarParameterValues;

		DPROPERTY(Edit)
		std::vector<FMaterialVectorParameterValue> VectorParameterValues;

		DPROPERTY(Edit)
		std::vector<FMaterialTextureParameterValue> TextureParameterValues;

		auto ValidateParameterStorage(const FPropertyEditProposal* Proposal = nullptr) const -> std::expected<void, std::string>;
		template<typename TVisitor> auto VisitParameterValueArrays(TVisitor&& Visitor) -> void
		{
			Visitor(ScalarParameterValues);
			Visitor(VectorParameterValues);
			Visitor(TextureParameterValues);
		}
		template<typename TVisitor> auto VisitParameterValueArrays(TVisitor&& Visitor) const -> void
		{
			Visitor(ScalarParameterValues);
			Visitor(VectorParameterValues);
			Visitor(TextureParameterValues);
		}

		DPROPERTY(Edit)
		FMaterialPropertyOverrides PropertyOverrides;
		std::optional<std::pair<FObjectKey, FMaterialPropertyOverrides>> PreUndoConfiguration;

		DPROPERTY(Edit)
		FStaticParameterSetRuntimeData StaticParametersRuntime;

#if DURIN_WITH_EDITORONLY_DATA
		auto GetEditorOnlyDataClass() const -> DClass* override { return DMaterialInstanceEditorOnlyData::StaticClass(); }
#endif

		mutable FMaterialStaticProperties ResolvedStaticProperties;
	};

	// Persistent asset class for authored overrides.
	DCLASS()
	class DMaterialInstanceConstant : public DMaterialInstance
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit DMaterialInstanceConstant(const FObjectInitializer& ObjectInitializer);
		auto IsDynamicInstance() const -> bool override { return false; }
#if DURIN_WITH_EDITOR
		ENGINE_API auto SetParentEditorOnly(DMaterialInterface* InParent) -> bool;
		// Validates and applies a related parent/configuration edit with one request.
		ENGINE_API auto SetParentAndPropertyOverrides(DMaterialInterface* InParent,
			const FMaterialPropertyOverrides& Overrides) -> bool;
#endif

	};

	// Transient parameter overrides rendered with the parent's accepted program.
	DCLASS()
	class DMaterialInstanceDynamic : public DMaterialInstance
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit DMaterialInstanceDynamic(const FObjectInitializer& ObjectInitializer);
		auto IsDynamicInstance() const -> bool override { return true; }
		// GameThread only. Parent must be a valid non-dynamic material. Outer does
		// not retain this object: callers must keep an ordinary strong reference.
		ENGINE_API static auto Create(DMaterialInterface* InParent, DObject* Outer = nullptr, FName Name = {}) -> DMaterialInstanceDynamic*;
		// Copy local overrides only. Numeric copies and interpolation resolve inherited values.
		ENGINE_API auto CopyInterpParameters(const DMaterialInstance& Source) -> bool;
		ENGINE_API auto ClearParameterValues() -> void;
		ENGINE_API auto CopyScalarAndVectorParameters(const DMaterialInterface& Source) -> bool;
		ENGINE_API auto InterpolateMaterialInstanceParams(const DMaterialInterface& SourceA,
			const DMaterialInterface& SourceB, float Alpha) -> bool;
	};
}
