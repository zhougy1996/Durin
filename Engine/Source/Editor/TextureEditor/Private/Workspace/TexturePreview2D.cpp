#include "Workspace/TextureWorkspace.h"
#include "Workspace/MTextureEditorViewport.h"
#include "FTextureEditorToolkit.h"
#include "Texture/Texture2D.h"
#include "Texture/Texture2DCompilation.h"

namespace Durin::TextureEditor
{
	auto FTextureEditorWorkspace::UpdatePreview(FTextureEditorToolkit& Editor, DTexture2D* Texture) -> void
	{
		auto& PreviewState = Editor.PreviewStates.at(Texture->GetObjectPath());
		FTexturePreview& Preview = *PreviewState.Preview;

		const FTexturePlatformData* Platform = Texture->GetPlatformData();
		const auto Format = Texture->GetSource().GetFormat();
		const bool bSourceAvailable = Texture->GetSource().IsValid() && (Format == ETextureSourceFormat::RGBA8
			|| Format == ETextureSourceFormat::R8_UNORM || Format == ETextureSourceFormat::G16_UNORM);
		const bool bPlatformAvailable = Platform && Platform->IsValid();
		if (PreviewState.bPreviewSource && !bSourceAvailable) PreviewState.bPreviewSource = false;

		const bool bRevisionChanged = PreviewState.PlatformInput.lock() != Texture->GetPlatformDataShared() || PreviewState.SourceIdentity != Texture->GetSource().GetIdentity();
		if (bRevisionChanged) PreviewState.SelectedMipIndex = 0;

		bUseSource = PreviewState.bPreviewSource || (!bPlatformAvailable && bSourceAvailable);
		bCanSwitchSource = bSourceAvailable && bPlatformAvailable;
		const FTexturePreviewOptions Options{
			.Usage = Texture->GetUsage(), .Interpretation = PreviewState.Interpretation,
			.Channel = PreviewState.SelectedChannel};

		const uint32 MipCount = bUseSource
			? (bSourceAvailable ? 1u : 0u)
			: (bPlatformAvailable ? static_cast<uint32>(Platform->Mips.size()) : 0u);
		PreviewState.SelectedMipIndex = std::min(PreviewState.SelectedMipIndex, MipCount ? MipCount - 1 : 0);
		UpdateRange(Mip, MipLimit, MipCount, [Active = CapturePreviewTarget()](uint32 Value) {
			if (auto Self = Active())
				Self->PreviewStates.at(Self->GetActiveTexture()->GetObjectPath()).SelectedMipIndex = Value;
		});
		if (!MipCount)
		{
			Preview.Release();
			PreviewState.LastUploadedMipIndex = UINT32_MAX;
		}
		else
		{
			const bool bMipChanged = PreviewState.SelectedMipIndex != PreviewState.LastUploadedMipIndex;
			const bool bPreviewModeChanged = bUseSource != PreviewState.bLastUploadWasSource;
			const bool bChannelChanged = Options != PreviewState.LastAppliedOptions;
			if (bRevisionChanged || bMipChanged || bPreviewModeChanged || !Preview.IsValid())
			{
				if (bUseSource)
				{
					const auto Mips = Texture->GetSource().GetMipData();
					const auto View = Mips.IsValid() ? Mips.GetMipImage(0, 0, 0) : Image::FImageView{};
					Preview.Release();
					Preview.UploadSource(View, Options);
				}
				else
					Preview.Upload(*Platform, PreviewState.SelectedMipIndex, Options);
				PreviewState.LastUploadedMipIndex = PreviewState.SelectedMipIndex;
				PreviewState.PlatformInput = Texture->GetPlatformDataShared();
				PreviewState.SourceIdentity = Texture->GetSource().GetIdentity();
				PreviewState.bLastUploadWasSource = bUseSource;
				PreviewState.LastAppliedOptions = Options;
			}
			else if (bChannelChanged)
			{
				Preview.SetOptions(Options);
				PreviewState.LastAppliedOptions = Options;
			}
		}
		Viewport->Present(Preview, PreviewState.Zoom, PreviewState.bShowCheckerboard);
		Caption->SetText(Preview.IsValid() ? std::format("{} × {}",
			Preview.GetWidth(), Preview.GetHeight()) : "No preview data is available.");
	}
}
