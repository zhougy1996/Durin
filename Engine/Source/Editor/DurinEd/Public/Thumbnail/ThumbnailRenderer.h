#pragma once

#include "CoreMinimal.h"

#include "Thumbnail/AssetThumbnailTypes.h"
#include "DObject/Object.h"

#include "ThumbnailRenderer.gen.h"

namespace Durin
{
	class DThumbnailManager;
	class DThumbnailRenderer;
	class FThumbnailDrawContext;
	class FThumbnailPreviewScene;

	// Renders loaded objects on the game thread. The pool owns loading and
	// pending work; a renderer owns its reusable preview scene.
	DCLASS(Abstract)
	class DThumbnailRenderer : public DObject
	{
		GENERATED_BODY()

	public:
		DURINED_API ~DThumbnailRenderer() override;
		DURINED_API auto BeginDestroy() -> void override;
		// Lazily constructed; never needed for a cache hit or a 2D image renderer.
		DURINED_API auto GetPreviewScene() -> FThumbnailPreviewScene&;

		virtual auto CanVisualizeAsset(DObject* Object) const -> bool = 0;
		// False defers drawing. An error terminates this attempt.
		virtual auto PrepareDraw(DObject*, FThumbnailDrawContext&) -> std::expected<bool, std::string> { return true; }
		// Submit the image or view family during Draw. Report setup errors with Context.Fail().
		virtual auto Draw(DObject* Object, FThumbnailDrawContext& Context) -> void = 0;
	protected:
		DURINED_API virtual auto CreatePreviewScene() -> std::unique_ptr<FThumbnailPreviewScene>;
		DURINED_API explicit DThumbnailRenderer(
			const FObjectInitializer& ObjectInitializer);
	private:
		friend class DThumbnailManager;
		auto ReleasePreviewScene() -> void;
		std::unique_ptr<FThumbnailPreviewScene> PreviewScene;
	};

} // namespace Durin
