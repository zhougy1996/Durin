#include "Thumbnail/TextureCubeThumbnailRenderer.h"
#include "Thumbnail/ThumbnailDrawContext.h"
#include "Preview/TexturePreview.h"
#include "Thumbnail/AssetThumbnailTypes.h"
#include "DObject/WeakObjectPtr.h"

#include "Math/Operations.h"
#include "Texture/TextureCube.h"
#include "RenderResource.h"

namespace Durin::TextureEditor
{
	namespace
	{

		auto CheckTextureCubeReadiness(
			DTextureCube* TextureCube) -> std::expected<bool, std::string>
		{
			if (TextureCube == nullptr || TextureCube->IsPendingKill())
			{
				return std::unexpected("The TextureCube asset is unavailable.");
			}
			if (!TextureCube->IsAsyncCacheComplete()) return false;
			if (!TextureCube->HasPlatformData())
			{
				return std::unexpected("The TextureCube has no installed platform data.");
			}
			if (TextureCube->HasPendingRenderResourceInitialization()) return false;
			const auto* Resource = TextureCube->GetResource();
			if (!Resource || Resource->IsProxy() || !Resource->GetTextureRHI_GameThread())
			{
				return std::unexpected("The TextureCube render resource is unavailable.");
			}
			return true;
		}

	} // namespace

	DTextureCubeThumbnailRenderer::DTextureCubeThumbnailRenderer(const FObjectInitializer& Initializer) : Super(Initializer) {}

	auto DTextureCubeThumbnailRenderer::CanVisualizeAsset(DObject* Object) const -> bool
	{
		return Cast<DTextureCube>(Object) != nullptr;
	}

	auto DTextureCubeThumbnailRenderer::PrepareDraw(DObject* Object, FThumbnailDrawContext&) -> std::expected<bool, std::string>
	{
		return CheckTextureCubeReadiness(Cast<DTextureCube>(Object));
	}

	auto DTextureCubeThumbnailRenderer::Draw(DObject* Object, FThumbnailDrawContext& Context) -> void
	{
		auto* Texture = Cast<DTextureCube>(Object);
		auto Snapshot = Texture->GetResource()->GetTextureRHI_GameThread();
		const FThumbnailVisualContract Contract;
		const FVector3 Forward = Math::Normalize(-FVector3(Contract.CameraDirectionX, Contract.CameraDirectionY, Contract.CameraDirectionZ));
		const FVector3 Right = Math::Normalize(Math::Cross(FVectorConstants::Up, Forward));
		const FVector3 Up = Math::Normalize(Math::Cross(Forward, Right));
		const float TanHalfFov = std::tan(Math::DegreesToRadians(FTextureCubeThumbnailRendererVisualContract::VerticalFieldOfViewDegrees) * 0.5f);
		Context.SetValidation([Texture = TWeakObjectPtr<DTextureCube>(Texture), Snapshot, Identity = Texture->GetSource().GetIdentity()] {
			auto Ready = CheckTextureCubeReadiness(Texture.Get());
			return Ready && *Ready && Texture.Get()->GetSource().GetIdentity() == Identity
				&& Texture.Get()->GetResource()->GetTextureRHI_GameThread() == Snapshot;
		});
		Context.SubmitImage([Snapshot, Forward, Right, Up, TanHalfFov](FRHICommandListImmediate& Commands, const FTextureRHIRef& Target) {
			return RenderTextureCubePreview(Commands, Snapshot, Target->GetSizeX(), Target->GetSizeY(), FVector3f(Forward), FVector3f(Right), FVector3f(Up), TanHalfFov, Target) != nullptr;
		});
	}

} // namespace Durin::TextureEditor
