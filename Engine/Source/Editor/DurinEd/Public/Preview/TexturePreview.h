#pragma once

#include "CoreMinimal.h"

#include "RHIResources.h"
#include "DurinEdAPI.h"
#include "Texture/TextureDefines.h"

namespace Durin
{
	struct FTexturePlatformData;
	namespace Image { class FImageView; }
	namespace Mona { class IMonaUIBackend; }
}

namespace Durin
{
	enum class ETexturePreviewChannel : uint8
	{
		RGBA,
		Red,
		Green,
		Blue,
		Alpha,
	};

	// Interpretation is independent of channel inspection and Source/Built selection.
	enum class ETexturePreviewInterpretation : uint8 { Auto, Raw, Normal };
	struct FTexturePreviewOptions
	{
		ETextureUsage Usage = ETextureUsage::Color;
		ETexturePreviewInterpretation Interpretation = ETexturePreviewInterpretation::Auto;
		ETexturePreviewChannel Channel = ETexturePreviewChannel::RGBA;
		auto operator==(const FTexturePreviewOptions&) const -> bool = default;
		auto DecodesNormal() const -> bool
		{
			return Channel == ETexturePreviewChannel::RGBA
				&& (Interpretation == ETexturePreviewInterpretation::Normal
					|| (Interpretation == ETexturePreviewInterpretation::Auto && Usage == ETextureUsage::Normal));
		}
	};

	// Render-thread entry point shared by previews and scheduled thumbnail captures.
	// Returns display-encoded SRGBA8, with transparent aspect-fit margins.
	// Thumbnails supply a reusable render target. Interactive previews allocate their output.
	DURINED_API auto RenderTexturePreview(FRHICommandListImmediate& Commands,
		FRHITexture* Input, uint32 Width, uint32 Height,
		FTexturePreviewOptions Options, FTextureRHIRef Target = {}) -> FTextureRHIRef;

	// Projects a cube into the supplied camera basis and returns display-encoded pixels for readback.
	DURINED_API auto RenderTextureCubePreview(FRHICommandListImmediate& Commands, FRHITexture* Cube,
		uint32 Width, uint32 Height, FVector3f Forward, FVector3f Right, FVector3f Up, float TanHalfFov, FTextureRHIRef Target) -> FTextureRHIRef;

	// Lightweight GPU texture owner for editor preview surfaces.
	// Upload is synchronous (FlushRenderingCommands) because uploads are
	// bounded to one mip per user action and the user expects instant feedback.
	class DURINED_API FTexturePreview
	{
	public:
		enum class EPresentation { Immediate, Retained };
		FTexturePreview() = default;
		explicit FTexturePreview(EPresentation InPresentation) : Presentation(InPresentation) {}
		~FTexturePreview();

		FTexturePreview(const FTexturePreview&) = delete;
		FTexturePreview& operator=(const FTexturePreview&) = delete;

		// Upload the selected mip from platform data.
		auto Upload(
			const FTexturePlatformData& Platform,
			uint32 MipIndex,
			FTexturePreviewOptions Options = {}
		) -> void;

		// Upload explicitly selected grayscale or RGBA8 source data (single mip).
		auto UploadSource(
			Image::FImageView Source,
			FTexturePreviewOptions Options = {}
		) -> void;

		// Uploads one editor-generated RGBA8 inspection image.
		auto UploadRGBA8(uint32 Width, uint32 Height,
			FByteView Pixels,
			FTexturePreviewOptions Options = {}) -> void;

		// Change interpretation/channel without re-uploading the input texture.
		auto SetOptions(FTexturePreviewOptions Options) -> void;

		// Retains a built allocation; output size bounds node-preview GPU memory.
		auto SetTexture(FTextureRHIRef Texture, uint32 Width, uint32 Height,
			FTexturePreviewOptions Options = {}) -> void;

		// Release GPU resources and unregister from UI backend.
		auto Release() -> void;

		// Release the shared channel-filter pipeline before the render thread stops.
		static auto ReleaseSharedResources() -> void;

		auto GetDisplayTexture() const -> const FTextureRHIRef& { return DisplayTexture; }
		auto GetTexture() const -> FRHITexture* { return DisplayTexture.GetReference(); }
		auto GetWidth() const  -> uint32 { return PreviewWidth; }
		auto GetHeight() const -> uint32 { return PreviewHeight; }
		auto IsValid() const   -> bool { return DisplayTexture != nullptr; }

	private:
		auto UploadPixels(EPixelFormat Format, uint32 Width, uint32 Height, uint32 RowPitch,
			FByteView Pixels) -> void;
		auto RefreshDisplayTexture() -> void;
		auto UnregisterDisplayTexture() -> void;

		EPresentation Presentation = EPresentation::Immediate;
		Mona::IMonaUIBackend* RegisteredBackend = nullptr;
		FTextureRHIRef UploadedTexture;
		FTextureRHIRef DisplayTexture;
		uint32 PreviewWidth  = 0;
		uint32 PreviewHeight = 0;
		FTexturePreviewOptions DisplayOptions;
	};
}
