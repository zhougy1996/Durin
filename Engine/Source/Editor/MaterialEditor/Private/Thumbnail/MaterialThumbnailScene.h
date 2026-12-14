#pragma once

#include "CoreMinimal.h"
#include "Thumbnail/ThumbnailPreviewScene.h"

namespace Durin
{
	class DMaterialInterface;
	class FStreamableHandle;
}

namespace Durin::MaterialEditor
{
	class FMaterialThumbnailScene final : public FThumbnailPreviewScene
	{
	public:
		FMaterialThumbnailScene();
		~FMaterialThumbnailScene() override;
		auto Prepare(DMaterialInterface& Material, FThumbnailDrawContext& Context) -> std::expected<bool, std::string>;
		auto Draw(DMaterialInterface& Material, FThumbnailDrawContext& Context) -> void;
	private:
		std::shared_ptr<FStreamableHandle> SphereLoad;
	};
} // namespace Durin::MaterialEditor
