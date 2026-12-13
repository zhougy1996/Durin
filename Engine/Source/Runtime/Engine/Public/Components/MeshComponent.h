#pragma once

#include "CoreMinimal.h"

#include "Components/PrimitiveComponent.h"
#include "DObject/ObjectPtr.h"
#include "Math/MathFwd.h"
#include "Materials/MaterialRenderProxy.h"

#include "MeshComponent.gen.h"

namespace Durin
{
	class DMaterialInterface;
	class DMaterialInstanceDynamic;

	// Owns positional material overrides independently of the backing mesh geometry.
	DCLASS()
	class DMeshComponent : public DPrimitiveComponent
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit DMeshComponent(const FObjectInitializer& ObjectInitializer);
		ENGINE_API auto GetUsedMaterials(std::vector<DMaterialInterface*>& OutMaterials) const -> void override;
		ENGINE_API virtual auto GetNumMaterials() const -> uint32;
		ENGINE_API virtual auto GetMaterialIndex(FName SlotName) const -> std::optional<uint32>;
		ENGINE_API virtual auto GetDefaultMaterial(uint32 SlotIndex) const -> DMaterialInterface*;
		ENGINE_API auto GetMaterial() const -> DMaterialInterface*;
		ENGINE_API virtual auto GetMaterial(uint32 SlotIndex) const -> DMaterialInterface*;
		ENGINE_API auto SetMaterial(DMaterialInterface* InMaterial) -> bool;
		// A null material clears the override; unavailable slots reject mutation.
		ENGINE_API virtual auto SetMaterial(uint32 SlotIndex, DMaterialInterface* InMaterial) -> bool;
		// Use the explicit source or the resolved slot material. Existing dynamic instances are shared as-is.
		ENGINE_API auto CreateDynamicMaterialInstance(uint32 SlotIndex,
			DMaterialInterface* SourceMaterial = nullptr, FName OptionalName = {}) -> DMaterialInstanceDynamic*;
		// Update matching slots only. Vector writes use opaque alpha, color writes preserve alpha.
		ENGINE_API auto SetScalarParameterValueOnMaterials(FName ParameterName, float Value) -> void;
		ENGINE_API auto SetVectorParameterValueOnMaterials(FName ParameterName, const FVector3& Value) -> void;
		ENGINE_API auto SetColorParameterValueOnMaterials(FName ParameterName, const FLinearColor& Value) -> void;
		ENGINE_API auto SetMaterialByName(FName SlotName, DMaterialInterface* InMaterial) -> bool;
		ENGINE_API auto GetMaterialByName(FName SlotName) const -> DMaterialInterface*;
		// Reset returns whether an override changed; Set also succeeds for unchanged valid slots.
		ENGINE_API auto ResetMaterial(uint32 SlotIndex) -> bool;
		ENGINE_API auto ClearMaterialOverrides() -> bool;
		ENGINE_API auto GetMaterialOverride(uint32 SlotIndex) const -> DMaterialInterface*;
		ENGINE_API auto HasMaterialOverride(uint32 SlotIndex) const -> bool;
		auto GetOverrideMaterials() const -> std::span<const TObjectPtr<DMaterialInterface>> { return OverrideMaterials; }
		ENGINE_API auto ValidateLoadedObjectGraph(const FObjectGraphLoadContext& Context) const -> std::expected<void, FObjectValidationError> override;
		ENGINE_API auto PostLoad() -> void override;
		ENGINE_API auto PreEditChangeProperty(FPropertyEditProposal& Proposal) -> std::expected<void, FObjectValidationError> override;
		ENGINE_API auto PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void override;

	protected:
		auto BuildMaterialRenderProxies(size_t SlotCount) const -> std::vector<FMaterialRenderProxyRef>;
		ENGINE_API auto CollectMeshPSOPrecacheData(const FPSOPrecacheParams& Params,
			FComponentPSOPrecacheParamsList& OutParams, std::string_view FactoryName, bool bOrientationChanging = false) -> void;
	private:
		ENGINE_API auto BuildMaterialRenderProxyBindingUpdate(std::optional<uint32> SlotIndex) const
			-> std::optional<FMaterialRenderProxyBindingUpdate> override;
		auto TrimMaterialOverrides() -> void;
		auto ResolveMaterialRenderProxy(uint32 SlotIndex) const -> FMaterialRenderProxyRef;

		// Keep dormant indices across mesh replacement; only non-null overrides are authored.
		DPROPERTY()
		std::vector<TObjectPtr<DMaterialInterface>> OverrideMaterials;
	};
}
