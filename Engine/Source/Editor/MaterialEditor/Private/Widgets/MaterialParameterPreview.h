#pragma once

#include "DObject/StrongObjectPtr.h"
#include "DObject/WeakObjectPtr.h"
#include "Materials/MaterialInstance.h"

namespace Durin::MaterialEditor
{
	// One inspector generation owns the drag overlay. Widgets borrow it weakly.
	// Only the final editor command can change the draft or the source instance.
	class FMaterialParameterPreview
	{
	public:
		explicit FMaterialParameterPreview(DMaterialInterface* InParent) : Parent(InParent) {}

		auto Update(const FMaterialParameterInfo& Info, const FMaterialParameterValue& Value) -> void
		{
			Pending = FMaterialDynamicParameterUpdate::SetByInfo(Info, Value);
		}

		auto Clear() -> void
		{
			Pending.reset();
			Instance.Reset();
			bUnavailable = false;
		}

		// Coalesce pointer moves into one update per visible frame. An uncompiled
		// or disconnected parameter remains editable without a runtime override.
		auto Resolve(DMaterialInterface* Material) -> DMaterialInterface*
		{
			if (!Material || Material != Parent.Get() || bUnavailable) return Material;
			if (auto Change = std::exchange(Pending, {}))
			{
				if (!Instance) Instance.Reset(DMaterialInstanceDynamic::Create(Material));
				if (!Instance || !Instance->ApplyDynamicParameterUpdates(std::span(&*Change, 1)))
				{
					Instance.Reset();
					bUnavailable = true;
				}
			}
			return Instance ? Instance.Get() : Material;
		}

	private:
		bool bUnavailable = false;
		std::optional<FMaterialDynamicParameterUpdate> Pending;
		TWeakObjectPtr<DMaterialInterface> Parent;
		TStrongObjectPtr<DMaterialInstanceDynamic> Instance;
	};
}
