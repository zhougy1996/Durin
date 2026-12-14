#pragma once

#include "CoreMinimal.h"

#include "MaterialEditorAPI.h"
#include "Thumbnail/ThumbnailRenderer.h"

#include "MaterialThumbnailRenderer.gen.h"

namespace Durin::MaterialEditor
{
	class FMaterialThumbnailScene;

	// Draws materials using a reusable scene and lazily loaded preview sphere.
	DCLASS()
	class DMaterialThumbnailRenderer final : public DThumbnailRenderer
	{
		GENERATED_BODY()
	public:
		MATERIALEDITOR_API explicit DMaterialThumbnailRenderer(const FObjectInitializer& Initializer);

		MATERIALEDITOR_API auto CanVisualizeAsset(DObject* Object) const -> bool override;

		MATERIALEDITOR_API auto PrepareDraw(DObject* Object, FThumbnailDrawContext& Context) -> std::expected<bool, std::string> override;
		MATERIALEDITOR_API auto Draw(DObject* Object, FThumbnailDrawContext& Context) -> void override;
	private:
		auto CreatePreviewScene() -> std::unique_ptr<FThumbnailPreviewScene> override;
		auto GetMaterialThumbnailScene() -> FMaterialThumbnailScene&;
	};
} // namespace Durin::MaterialEditor
