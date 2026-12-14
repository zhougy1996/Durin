#pragma once

#include "CoreMinimal.h"
#include "Thumbnail/ThumbnailRenderTarget.h"
#include "DurinEdAPI.h"

namespace Durin
{
	class DObject;
	class FThumbnailPreviewScene;
	class FMaterialPSOPrecacheRequestID;
	class FAssetThumbnailPool;
	struct FThumbnailManagerTestAccess;

	// One pool-owned draw attempt. Validation snapshots and PSO requests
	// live here until readback completes; renderers supply no session factory.
	class FThumbnailDrawContext final
	{
	public:
		DURINED_API explicit FThumbnailDrawContext(DObject* Object);
		DURINED_API ~FThumbnailDrawContext();
		FThumbnailDrawContext(const FThumbnailDrawContext&) = delete;
		FThumbnailDrawContext& operator=(const FThumbnailDrawContext&) = delete;
		DURINED_API auto Fail(std::string Diagnostic) -> void;
		DURINED_API auto SetValidation(std::function<bool()> Validator) -> void;
		// Available during Draw.
		DURINED_API auto GetOutputSettings() const -> const FAssetThumbnailOutputSettings&;
		DURINED_API auto SubmitViewFamily(FThumbnailPreviewScene& Scene, const FThumbnailPreviewView& View) -> void;
		DURINED_API auto SubmitImage(FThumbnailImageRenderer Renderer) -> void;
	private:
		friend class FAssetThumbnailPool;
		friend class DThumbnailManager;
		static auto GenerateForSave(class DThumbnailRenderer& Renderer, DObject& Asset, struct FObjectThumbnail& Out) -> bool;
		friend class FThumbnailPreviewScene;
		std::shared_ptr<const struct FSkyLightUpdateStatus> SkyStatus;
		uint64 SkyPublication = 0;
		std::vector<FMaterialPSOPrecacheRequestID> ComponentPSOs;
		friend struct FThumbnailManagerTestAccess;
		DURINED_API auto DrawPrepared(class DThumbnailRenderer& Renderer, DObject* Object, FThumbnailRenderTarget& Output) -> void;
		enum class EState : uint8 { Waiting, Drawing, Submitted, Failed };
		FAsyncObjectThumbnail Result;
		EState Status = EState::Waiting;
		std::string Diagnostic;
		DURINED_API auto Validate() const -> std::expected<void, std::string>;
		struct FImpl;
		std::unique_ptr<FImpl> Impl;
	};
} // namespace Durin
