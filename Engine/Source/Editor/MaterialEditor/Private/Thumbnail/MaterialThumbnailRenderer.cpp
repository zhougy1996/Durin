#include "Thumbnail/MaterialThumbnailRenderer.h"
#include "Thumbnail/MaterialThumbnailScene.h"
#include "Thumbnail/ThumbnailDrawContext.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"

namespace Durin::MaterialEditor
{
	DMaterialThumbnailRenderer::DMaterialThumbnailRenderer(
		const FObjectInitializer& Initializer)
		: Super(Initializer)
	{
	}

	auto DMaterialThumbnailRenderer::CreatePreviewScene() -> std::unique_ptr<FThumbnailPreviewScene>
	{
		return std::make_unique<FMaterialThumbnailScene>();
	}

	auto DMaterialThumbnailRenderer::GetMaterialThumbnailScene() -> FMaterialThumbnailScene&
	{
		return static_cast<FMaterialThumbnailScene&>(GetPreviewScene());
	}

	auto DMaterialThumbnailRenderer::CanVisualizeAsset(DObject* Object) const -> bool
	{
		return Cast<DMaterialInterface>(Object) != nullptr;
	}

	auto DMaterialThumbnailRenderer::PrepareDraw(DObject* Object, FThumbnailDrawContext& Context) -> std::expected<bool, std::string>
	{
		auto* Material = Cast<DMaterialInterface>(Object);
		if (!Material) return std::unexpected("The renderer cannot visualize this asset.");
		if (auto* Instance = Cast<DMaterialInstance>(Material); Instance && !Instance->GetParent())
			return std::unexpected("The material instance has no valid parent.");
		return GetMaterialThumbnailScene().Prepare(*Material, Context);
	}

	auto DMaterialThumbnailRenderer::Draw(DObject* Object, FThumbnailDrawContext& Context) -> void
	{
		auto* Material = Cast<DMaterialInterface>(Object);
		if (!Material) return Context.Fail("The renderer cannot visualize this asset.");
		GetMaterialThumbnailScene().Draw(*Material, Context);
	}
} // namespace Durin::MaterialEditor
