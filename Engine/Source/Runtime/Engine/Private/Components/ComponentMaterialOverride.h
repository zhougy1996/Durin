#pragma once

#include "CoreMinimal.h"

#include "DObject/ObjectPtr.h"
#include "Materials/MaterialRenderProxy.h"

namespace Durin
{
	class DMaterialInterface;
	class FSceneInterface;

	namespace ComponentMaterialOverride
	{
		// Distinguishes invalid requests and idempotent calls from state-changing override mutations.
		enum class EMutationResult : uint8
		{
			InvalidSlot,
			Unchanged,
			Changed
		};

		// Mutates positional overrides without owning component lifecycle effects.
		auto Set(
			std::vector<TObjectPtr<DMaterialInterface>>& Overrides,
			uint32 SlotIndex,
			bool bSlotExists,
			DMaterialInterface* Material,
			uint32& PendingSlotIndex) -> EMutationResult;
		auto Clear(
			std::vector<TObjectPtr<DMaterialInterface>>& Overrides,
			uint32& PendingSlotIndex) -> bool;
		auto Get(
			std::span<const TObjectPtr<DMaterialInterface>> Overrides,
			uint32 SlotIndex) -> DMaterialInterface*;
		auto Resolve(
			std::span<const TObjectPtr<DMaterialInterface>> Overrides,
			uint32 SlotIndex,
			DMaterialInterface* DefaultMaterial) -> DMaterialInterface*;
		auto TrimTrailingNulls(
			std::vector<TObjectPtr<DMaterialInterface>>& Overrides) -> void;
		auto ResolveRenderProxy(DMaterialInterface* Material, const FSceneInterface* Scene) -> FMaterialRenderProxyRef;
		auto BuildRenderProxyBindingUpdate(
			uint32 SlotIndex,
			DMaterialInterface* Material,
			FMaterialRenderProxyBindingUpdate& OutUpdate, const FSceneInterface* Scene) -> void;
	}
}
