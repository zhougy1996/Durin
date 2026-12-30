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
		DMaterialInterface* Current = &Asset;
		DMaterial* BaseMaterial = nullptr;
		std::unordered_set<DMaterialInterface*> Visited;
		while (Current != nullptr && Visited.insert(Current).second)
		{
			if ((BaseMaterial = Cast<DMaterial>(Current)) != nullptr) break;
			Current = Current->GetParent();
		}
		if (BaseMaterial == nullptr)
		{
			return std::unexpected(Current == nullptr
				? "The material instance has no valid parent."
				: "The material instance parent chain contains a cycle.");
		}
		const auto* Resource = Asset.GetMaterialResource();
		const auto* ShaderOwner = Asset.ResolveShaderResourceOwner();
		const auto Status = Resource ? Resource->GetResourceStatus() : FMaterialResourceStatus{};
		if (!Status.IsReady())
		{
			if (Status.State == EMaterialResourceState::Preparing || (ShaderOwner && ShaderOwner->HasScheduledEdits()))
				return std::nullopt;
			const auto Diagnostics = Resource ? Resource->GetResourceDiagnostics() : std::span<const FMaterialProgramDiagnostic>{};
			return std::unexpected(!Diagnostics.empty() && !Diagnostics.front().Message.empty()
				? Diagnostics.front().Message
				: "The material has no current compiled program.");
		}
		FThumbnailMaterialSnapshot Snapshot{Resource->GetGameThreadShaderMap(),
			Asset.GetMaterialRenderParameters(), Asset.ResolveDrawPolicy(*Resource).Apply(Resource->GetGameThreadShaderMap()->GetCompilationOutput().StaticProperties)};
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
