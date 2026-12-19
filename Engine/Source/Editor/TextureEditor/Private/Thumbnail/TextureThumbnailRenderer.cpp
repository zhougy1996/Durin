#include "Thumbnail/TextureThumbnailRenderer.h"
#include "Thumbnail/ThumbnailDrawContext.h"
#include "Texture/Texture2D.h"
#include "Preview/TexturePreview.h"
#include "DObject/WeakObjectPtr.h"
#include "RenderResource.h"

namespace Durin::TextureEditor
{
	DTextureThumbnailRenderer::DTextureThumbnailRenderer(const FObjectInitializer& Initializer) : Super(Initializer) {}
	auto DTextureThumbnailRenderer::CanVisualizeAsset(DObject* Object) const -> bool { return Cast<DTexture2D>(Object) != nullptr; }
	auto DTextureThumbnailRenderer::PrepareDraw(DObject* Object, FThumbnailDrawContext&) -> std::expected<bool, std::string>
	{
		auto* Texture = Cast<DTexture2D>(Object);
		if (!Texture) return std::unexpected("The renderer cannot visualize this asset.");
		if (!Texture->IsAsyncCacheComplete() || Texture->HasPendingRenderResourceInitialization()) return false;
		const auto* Resource = Texture->GetResource();
		if (!Resource || Resource->IsProxy() || !Resource->GetTextureRHI_GameThread()) return std::unexpected("Texture2D built render resource is unavailable.");
		return true;
	}

	auto DTextureThumbnailRenderer::Draw(DObject* Object, FThumbnailDrawContext& Context) -> void
	{
		auto* Texture = Cast<DTexture2D>(Object);
		auto Snapshot = Texture->GetResource()->GetTextureRHI_GameThread();
		auto Platform = Texture->GetPlatformDataShared();
		FTexturePreviewOptions Options;
		Options.Usage = Texture->GetUsage();
		Context.SetValidation([Texture = TWeakObjectPtr<DTexture2D>(Texture), Snapshot, Platform, Usage = Options.Usage] {
			const auto* Current = Texture.Get();
			return Current && Current->IsAsyncCacheComplete() && !Current->HasPendingRenderResourceInitialization()
				&& Current->GetResource() && Current->GetResource()->GetTextureRHI_GameThread() == Snapshot
				&& Current->GetPlatformDataShared() == Platform && Current->GetUsage() == Usage;
		});
		Context.SubmitImage([Snapshot, Options](FRHICommandListImmediate& Commands, const FTextureRHIRef& Target) {
			return RenderTexturePreview(Commands, Snapshot, Target->GetSizeX(), Target->GetSizeY(), Options, Target) != nullptr;
		});
	}
} // namespace Durin::TextureEditor
