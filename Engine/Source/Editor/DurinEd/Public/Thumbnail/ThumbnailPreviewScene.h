#pragma once

#include "CoreMinimal.h"
#include "Thumbnail/AssetThumbnailTypes.h"

namespace Durin
{
	class DWorld;
	class AActor;
	class FSceneInterface;
	class FThumbnailDrawContext;
	class DPrimitiveComponent;

	// Renderer-owned native scene. Fixtures persist; each draw releases its asset bindings.
	class FThumbnailPreviewScene
	{
	public:
		DURINED_API explicit FThumbnailPreviewScene(FThumbnailVisualContract Contract = {});
		DURINED_API virtual ~FThumbnailPreviewScene();
		FThumbnailPreviewScene(const FThumbnailPreviewScene&) = delete;
		FThumbnailPreviewScene& operator=(const FThumbnailPreviewScene&) = delete;
		DURINED_API auto IsAvailable() const -> bool;
		DURINED_API auto GetDiagnostic() const -> std::string;
		DURINED_API auto GetWorld() -> DWorld*;
		DURINED_API auto GetPreviewActor() -> AActor*;
		DURINED_API auto PreparePrimitive(DPrimitiveComponent& Primitive, FThumbnailDrawContext& Context) -> std::expected<bool, std::string>;
	private:
		friend class FThumbnailRenderTarget;
		DURINED_API auto GetRenderScene() -> FSceneInterface*;
		struct FImpl;
		std::unique_ptr<FImpl> Impl;
	};
} // namespace Durin
