#include "Thumbnail/ThumbnailMaterialReadiness.h"
#include "Materials/Material.h"
#include "Materials/MaterialShared.h"
#include "RenderResource.h"
#include "RHIResources.h"
#include "Texture/Texture.h"

namespace Durin
{
	auto QueryMaterialThumbnailReadiness(
		DMaterialInterface& Asset) -> std::expected<bool, std::string>
	{
		const auto* Owner = Asset.ResolveShaderResourceOwner();
		if (!Owner) return std::unexpected("The material has no valid shader owner.");
		const auto* Resource = Asset.GetMaterialResource();
		// Wait for the requested program before preparing the preview component.
		if (Owner->HasScheduledEdits() || (Resource && Resource->HasPendingCompilation())) return false;
		if (!Resource || !Resource->GetGameThreadShaderMap())
			return std::unexpected(FormatMaterialProgramDiagnostics(Asset.GetMaterialResourceDiagnostics(),
				"The material has no current compiled program."));
		std::vector<DTexture*> Textures;
		Asset.GetUsedTextures(Textures);
		for (auto* Texture : Textures)
		{
			if (!Texture->IsAsyncCacheComplete()) return false;
			if (!Texture->HasPlatformData())
			{
				return std::unexpected("A referenced material texture is not built.");
			}
			if (Texture->HasPendingRenderResourceInitialization()) return false;
			const auto* TextureResource = Texture->GetResource();
			if (!TextureResource || TextureResource->IsProxy() || !TextureResource->GetTextureRHI_GameThread())
			{
				return std::unexpected("A referenced material texture render resource is unavailable.");
			}
		}
		return true;
	}
}
