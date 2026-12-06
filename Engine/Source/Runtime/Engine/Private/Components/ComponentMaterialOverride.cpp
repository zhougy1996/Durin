#include "Components/ComponentMaterialOverride.h"

#include "Materials/DefaultMaterialService.h"
#include "Rendering/SceneInterface.h"
#include "Materials/MaterialInterface.h"

namespace Durin::ComponentMaterialOverride
{
	auto Set(
		std::vector<TObjectPtr<DMaterialInterface>>& Overrides,
		uint32 SlotIndex,
		bool bSlotExists,
		DMaterialInterface* Material,
		uint32& PendingSlotIndex) -> EMutationResult
	{
		if (!bSlotExists) return EMutationResult::InvalidSlot;
		if (Get(Overrides, SlotIndex) == Material) return EMutationResult::Unchanged;
		if (Material)
		{
			if (SlotIndex >= Overrides.size()) Overrides.resize(static_cast<size_t>(SlotIndex) + 1);
			Overrides[SlotIndex] = Material;
		}
		else
		{
			Overrides[SlotIndex] = nullptr;
			TrimTrailingNulls(Overrides);
		}
		PendingSlotIndex = SlotIndex;
		return EMutationResult::Changed;
	}

	auto Clear(
		std::vector<TObjectPtr<DMaterialInterface>>& Overrides,
		uint32& PendingSlotIndex) -> bool
	{
		if (Overrides.empty()) return false;
		Overrides.clear();
		PendingSlotIndex = 0;
		return true;
	}

	auto Get(
		std::span<const TObjectPtr<DMaterialInterface>> Overrides,
		uint32 SlotIndex) -> DMaterialInterface*
	{
		return SlotIndex < Overrides.size() ? Overrides[SlotIndex].Get() : nullptr;
	}

	auto Resolve(
		std::span<const TObjectPtr<DMaterialInterface>> Overrides,
		uint32 SlotIndex,
		DMaterialInterface* DefaultMaterial) -> DMaterialInterface*
	{
		if (DMaterialInterface* Override = Get(Overrides, SlotIndex)) return Override;
		return DefaultMaterial;
	}

	auto TrimTrailingNulls(std::vector<TObjectPtr<DMaterialInterface>>& Overrides) -> void
	{
		while (!Overrides.empty() && !Overrides.back()) Overrides.pop_back();
	}

	auto ResolveRenderProxy(DMaterialInterface* Material, const FSceneInterface* Scene) -> FMaterialRenderProxyRef
	{
		if (!Material)
		{
			RecordMaterialFallbackReason(EMaterialFallbackReason::UnassignedDefault);
			Material = Durin::GetDefaultMaterial();
		}
		if (Material) return Scene ? Material->GetRenderProxy(Scene->GetFeatureLevel(), Scene->GetMaterialQuality())
			: Material->GetRenderProxy(FSceneInterface::GetDefaultFeatureLevel());
		return GetDefaultMaterialRenderProxy();
	}

	auto BuildRenderProxyBindingUpdate(
		uint32 SlotIndex,
		DMaterialInterface* Material,
		FMaterialRenderProxyBindingUpdate& OutUpdate, const FSceneInterface* Scene) -> void
	{
		OutUpdate.SlotIndex = SlotIndex;
		OutUpdate.MaterialProxy = ResolveRenderProxy(Material, Scene);
	}
}
