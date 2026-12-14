#pragma once

#include "CoreMinimal.h"
#include "Thumbnail/ThumbnailRenderTypes.h"
#include "Thumbnail/AssetThumbnailTypes.h"

namespace Durin
{
	class FThumbnailPreviewScene;

	enum class EThumbnailOutput { DisplayOnly, DisplayAndReadback };

	// One submission and its optional pixel result.
	class FAsyncObjectThumbnail final
	{
	public:
		FAsyncObjectThumbnail() = default;
		FAsyncObjectThumbnail(FAsyncObjectThumbnail&&) = default;
		auto operator=(FAsyncObjectThumbnail&&) -> FAsyncObjectThumbnail& = default;
		// Returns the submitted target once drawing succeeds. Its contents follow the target lifetime and reuse policy.
		DURINED_API auto GetRenderedTexture() const -> std::expected<FTextureRHIRef, std::string>;
		// Consume requested pixels once. Display-only submissions return an error.
		DURINED_API auto PollCapture() -> std::expected<std::optional<FByteBuffer>, std::string>;
	private:
		friend class FThumbnailRenderTarget;
		friend class FThumbnailDrawContext;
		auto UsedFallbackEnvironment() const -> bool;
		struct FState;
		explicit FAsyncObjectThumbnail(std::shared_ptr<FState> InState) : State(std::move(InState)) {}
		std::shared_ptr<FState> State;
	};

	class FThumbnailRenderTarget final
	{
	public:
		DURINED_API explicit FThumbnailRenderTarget(FAssetThumbnailOutputSettings Output = {},
			EThumbnailOutput Usage = EThumbnailOutput::DisplayAndReadback);
		auto GetOutputSettings() const -> const FAssetThumbnailOutputSettings& { return Settings; }
		auto IsAvailable() const -> bool { return Target != nullptr; }
		auto GetDiagnostic() const -> const std::string& { return Error; }
		DURINED_API auto SubmitViewFamily(FThumbnailPreviewScene& Scene, const FThumbnailPreviewView& View) const -> std::expected<FAsyncObjectThumbnail, std::string>;
		DURINED_API auto SubmitImage(FThumbnailImageRenderer Renderer) const -> std::expected<FAsyncObjectThumbnail, std::string>;
	private:
		FAssetThumbnailOutputSettings Settings;
		FTextureRHIRef Target;
		std::string Error;
	};
} // namespace Durin
