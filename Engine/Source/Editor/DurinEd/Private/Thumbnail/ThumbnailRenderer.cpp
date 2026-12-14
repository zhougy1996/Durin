#include "Thumbnail/ThumbnailRenderer.h"
#include "Thumbnail/ThumbnailPreviewScene.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	DThumbnailRenderer::DThumbnailRenderer(
		const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer)
	{
	}

	DThumbnailRenderer::~DThumbnailRenderer() = default;
	auto DThumbnailRenderer::BeginDestroy() -> void
	{
		ReleasePreviewScene();
		Super::BeginDestroy();
	}
	auto DThumbnailRenderer::ReleasePreviewScene() -> void
	{
		PreviewScene.reset();
	}
	auto DThumbnailRenderer::GetPreviewScene() -> FThumbnailPreviewScene&
	{
		checkf(IsInGameThread(), "Thumbnail preview scenes belong to the game thread.");
		if (!PreviewScene) PreviewScene = CreatePreviewScene();
		return *PreviewScene;
	}

	auto DThumbnailRenderer::CreatePreviewScene() -> std::unique_ptr<FThumbnailPreviewScene>
	{
		return std::make_unique<FThumbnailPreviewScene>();
	}

} // namespace Durin
