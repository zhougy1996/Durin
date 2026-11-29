#pragma once

#include "CoreMinimal.h"

#include "Materials/MaterialInterface.h"
#include "Texture/Texture2D.h"
#include "Materials/MaterialParameterValues.h"

#include "MaterialInstance.gen.h"

namespace Durin
{
	enum class EMaterialDynamicParameterUpdateOperation : uint8
	{
		Set,
		Clear,
		SetTextureReference,
	};

	// Borrowed by ApplyDynamicParameterUpdates for one GameThread call.
	struct FMaterialDynamicParameterUpdate
	{
		EMaterialDynamicParameterUpdateOperation Operation =
			EMaterialDynamicParameterUpdateOperation::Set;
		FMaterialParameterValue Value;

		FMaterialParameterInfo ParameterInfo;

		static auto SetByInfo(FMaterialParameterInfo Info, FMaterialParameterValue InValue) -> FMaterialDynamicParameterUpdate
		{
			return {.Value = std::move(InValue), .ParameterInfo = Info};
		}
		// Bind an external texture to a transient instance using the declared dimension and sampler.
		static auto SetTextureReferenceByInfo(FMaterialParameterInfo Info, FRHITextureReferenceRef Reference) -> FMaterialDynamicParameterUpdate
		{
			FMaterialTextureValue Texture;
			Texture.TextureReference = std::move(Reference);
			return {.Operation = EMaterialDynamicParameterUpdateOperation::SetTextureReference,
				.Value = FMaterialParameterValue(Texture), .ParameterInfo = Info};
		}
		static auto ClearByInfo(FMaterialParameterInfo Info) -> FMaterialDynamicParameterUpdate
		{
			return {.Operation = EMaterialDynamicParameterUpdateOperation::Clear, .ParameterInfo = Info};
		}

	};

	struct FMaterialDynamicParameterCounters
	{
		uint64 LogicalMutationCount = 0;
		uint64 ChangedCommitCount = 0;
		uint64 NoOpCommitCount = 0;
		uint64 RejectedCommitCount = 0;
		uint64 OwnerPublicationCount = 0;
	};

	ENGINE_API auto GetMaterialDynamicParameterCounters()
		-> FMaterialDynamicParameterCounters;
	// GameThread-only reset; callers must first drain any relevant render work.
	ENGINE_API auto ResetMaterialDynamicParameterCounters() -> void;

	DCLASS()
	class DMaterialInstanceEditorOnlyData : public DMaterialInterfaceEditorOnlyData
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit DMaterialInstanceEditorOnlyData(const FObjectInitializer& Initializer);
#if DURIN_WITH_EDITORONLY_DATA
	private:
		friend class DMaterialInstance;
		DPROPERTY(EditorOnly)
		FMaterialImportProvenance ImportProvenance;
#endif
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
		ENGINE_API auto GetImportProvenance() const -> const FMaterialImportProvenance& override;
#endif
		// GameThread only. Parent must be a valid non-dynamic material. Outer does
		// not retain this object: callers must keep an ordinary strong reference.
		ENGINE_API static auto CreateDynamic(DMaterialInterface* InParent,
			DObject* Outer = nullptr, FName Name = {}) -> DMaterialInstance*;
		ENGINE_API auto PostInitProperties() -> void override;

		ENGINE_API auto GetParent() const -> DMaterialInterface* override;
		ENGINE_API auto GetStaticProperties() const -> const FMaterialStaticProperties& override;
		using DMaterialInterface::GetAcceptedCompiledProgram;
		ENGINE_API auto GetAcceptedCompiledProgram() const
			-> std::shared_ptr<const FMaterialProgram> override;
		ENGINE_API auto GetParameterDefinitions() const -> std::span<const FMaterialParameterDefinition> override;
		ENGINE_API auto GetLocalParameterValueByInfo(const FMaterialParameterInfo& Info, FMaterialParameterValue& OutValue) const -> bool;
		auto HasLocalParameterValueByInfo(const FMaterialParameterInfo& Info) const -> bool
		{
			FMaterialParameterValue Value;
			return GetLocalParameterValueByInfo(Info, Value);
		}
		ENGINE_API virtual auto ClearParameterValueByInfo(const FMaterialParameterInfo& Info) -> bool;
		ENGINE_API auto IsParameterValueOrphanByInfo(const FMaterialParameterInfo& Info) const -> bool;
		auto GetLocalParameterValueCount() const -> size_t
		{
			return ScalarParameterValues.size() + VectorParameterValues.size() + TextureParameterValues.size();
		}
		// Visits selected values directly from typed storage; no cached alternate record array.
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
		auto GetStaticBoolOverrides() const -> std::span<const FMaterialStaticBoolOverride>
		{
			return StaticParametersRuntime.StaticSwitchParameters;
		}
#if DURIN_WITH_EDITORONLY_DATA
		ENGINE_API auto SetStaticBoolOverrideByInfo(const FMaterialParameterInfo& Info, bool Value, bool bOverride = true) -> bool;
		ENGINE_API auto ClearStaticBoolOverrideByInfo(const FMaterialParameterInfo& Info) -> bool;
		ENGINE_API auto ClearOrphanedStaticBoolOverride(FGuid DeclarationId) -> bool;
#endif
		ENGINE_API auto ResolveParameterValueByInfo(const FMaterialParameterInfo& Info, FResolvedMaterialParameter& OutParameter) const -> bool override;
		// Authored assets admit edits before compilation; cooked assets use the compiled contract.
		ENGINE_API virtual auto SetParameterValueByInfo(const FMaterialParameterInfo& Info, const FMaterialParameterValue& Value) -> std::expected<void, std::string>;
		ENGINE_API auto SetScalarParameterValue(FName Name, float Value) -> std::expected<void, std::string>;
		ENGINE_API auto SetVector2ParameterValue(FName Name, const FVector2& Value) -> std::expected<void, std::string>;
		ENGINE_API auto SetVectorParameterValue(FName Name, const FVector3& Value) -> std::expected<void, std::string>;
		ENGINE_API auto SetTextureParameterValue(FName Name, DTexture* Value) -> std::expected<void, std::string>;
		ENGINE_API static auto AppendToClassSchema(FObjectCookContext& Context) -> void;
		ENGINE_API auto Serialize(FArchive& Ar) -> void override;
		ENGINE_API auto ValidateLoadedObjectGraph(const FObjectGraphLoadContext& Context) const -> std::expected<void, FObjectValidationError> override;
		ENGINE_API auto PostLoad() -> void override;
		ENGINE_API auto PreEditChangeProperty(FPropertyEditProposal& Proposal) -> std::expected<void, FObjectValidationError> override;
		ENGINE_API auto PreEditUndo() -> void override;
		ENGINE_API auto PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void override;

	private:
		friend class DMaterialInterface;
		friend class DMaterialInstanceDynamic;
#if DURIN_WITH_EDITOR
		friend class DMaterialInstanceConstant;
		auto ApplyParentAndPropertyOverrides(DMaterialInterface* InParent, const FMaterialPropertyOverrides& Overrides) -> bool;
#endif
		auto RefreshParameterBindings(bool bParentChanged = false) -> void;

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
		auto GetWritableImportProvenance() -> FMaterialImportProvenance* override
		{
			return GetEditorOnlyData() ? &GetEditorOnlyData()->ImportProvenance : nullptr;
		}
#endif

		mutable FMaterialStaticProperties ResolvedStaticProperties;
	};

	// Persistent asset class for authored overrides and cooked shader variants.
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
		ENGINE_API static auto AppendToClassSchema(FObjectCookContext& Context) -> void;
	};

	// Transient parameter overrides rendered with the parent's accepted program.
	DCLASS()
	class DMaterialInstanceDynamic : public DMaterialInstance
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit DMaterialInstanceDynamic(const FObjectInitializer& ObjectInitializer);
		auto IsDynamicInstance() const -> bool override { return true; }
		ENGINE_API static auto Create(DMaterialInterface* InParent, DObject* Outer = nullptr, FName Name = {}) -> DMaterialInstanceDynamic*;
		ENGINE_API auto ClearParameterValueByInfo(const FMaterialParameterInfo& Info) -> bool override;
		ENGINE_API auto SetParameterValueByInfo(const FMaterialParameterInfo& Info, const FMaterialParameterValue& Value) -> std::expected<void, std::string> override;
		// Dynamic instances only. Validates the complete borrowed batch against one
		// accepted parent contract for Set. A pending cooked parent uses serialized
		// declarations and retains overrides until publication. Clear accepts orphaned names. Commits and publishes at most once.
		ENGINE_API auto ApplyDynamicParameterUpdates(
			std::span<const FMaterialDynamicParameterUpdate> Updates)
			-> std::expected<void, std::string>;
		using DMaterialInstance::GetAcceptedCompiledProgram;
		ENGINE_API auto GetAcceptedCompiledProgram() const -> std::shared_ptr<const FMaterialProgram> override;
	};
}
