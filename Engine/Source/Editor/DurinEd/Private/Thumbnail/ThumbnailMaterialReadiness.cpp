#include "Thumbnail/ThumbnailMaterialReadiness.h"
#include "Materials/Material.h"
#include "Materials/MaterialShaderMap.h"
#include "RenderResource.h"
#include "Texture/Texture.h"

namespace Durin
{
	auto QueryMaterialThumbnailReadiness(
		DMaterialInterface& Asset) -> std::expected<std::optional<FThumbnailMaterialSnapshot>, std::string>
	{
		const auto* Owner = Asset.ResolveShaderResourceOwner();
		if (!Owner) return std::unexpected("The material has no valid shader owner.");
		const auto* Resource = Asset.GetMaterialResource();
		// A persisted thumbnail must not capture fallback while its material is changing.
		if (Owner->HasScheduledEdits() || (Resource && Resource->HasPendingCompilation())) return std::nullopt;
		if (!Resource || !Resource->HasCurrentShaderMap())
			return std::unexpected(FormatMaterialProgramDiagnostics(Asset.GetMaterialResourceDiagnostics(),
				"The material has no current compiled program."));
		const auto& Map = Resource->GetGameThreadShaderMap();
		FThumbnailMaterialSnapshot Snapshot{Map, Asset.GetMaterialRenderParameters(),
			Asset.ResolveDrawPolicy(*Resource).Apply(Map->GetCompilationOutput().StaticProperties)};
		for (const auto& Definition : Asset.GetParameterDefinitions())
		{
			if (Definition.GetType() != EMaterialParameterType::Texture) continue;
			DTexture* Texture = nullptr;
			if (!Asset.GetTextureParameterValue(Definition.Name, Texture) || !Texture) continue;
			if (!Texture->IsAsyncCacheComplete()) return std::nullopt;
			if (!Texture->HasPlatformData())
			{
				return std::unexpected("A referenced material texture is not built.");
			}
			if (Texture->HasPendingRenderResourceInitialization()) return std::nullopt;
			const auto* Resource = Texture->GetResource();
			if (!Resource || Resource->IsProxy() || !Resource->GetTextureRHI_GameThread())
			{
				return std::unexpected("A referenced material texture render resource is unavailable.");
			}
			Snapshot.Textures.emplace_back(FWeakObjectPtr(Texture), Resource->GetTextureRHI_GameThread());
		}
		return Snapshot;
	}
}
