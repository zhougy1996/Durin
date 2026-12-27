#pragma once

#include "CoreMinimal.h"

namespace Durin { class MWidget; class DMaterialInterface; }

namespace Durin::MaterialEditor
{
	// Owns the isolated viewport and scene used to preview editor materials.
	class FMaterialPreview final
	{
	public:
		explicit FMaterialPreview(std::string_view PreviewId);
		~FMaterialPreview();

		auto SetVisible(bool bInVisible) -> void;
		auto SetMaterial(DMaterialInterface* Material) -> void;
		auto CreateWidget() -> std::shared_ptr<MWidget>;

	private:
		class FImpl;
		std::shared_ptr<FImpl> Impl;
	};
}
