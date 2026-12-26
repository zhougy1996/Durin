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

		const bool UseSource = PreviewState.bPreviewSource || (!bPlatformAvailable && bSourceAvailable);
		Channel->SetSelection(size_t(PreviewState.SelectedChannel));
		Source->SetEnabled(bSourceAvailable && bPlatformAvailable);
		Source->SetSelection(UseSource ? 1 : 0);
		Checker->SetChecked(PreviewState.bShowCheckerboard);
		Interpretation->SetSelection(size_t(PreviewState.Interpretation));
		const FTexturePreviewOptions Options{
			.Usage = Texture->GetUsage(), .Interpretation = PreviewState.Interpretation,
			.Channel = PreviewState.SelectedChannel};

		const uint32 MipCount = UseSource
			? (bSourceAvailable ? 1u : 0u)
			: (bPlatformAvailable ? static_cast<uint32>(Platform->Mips.size()) : 0u);
		PreviewState.SelectedMipIndex = std::min(PreviewState.SelectedMipIndex, MipCount ? MipCount - 1 : 0);
		UpdateRange(Mip, MipValue, MipLimit, MipCount, PreviewState.SelectedMipIndex, [Weak = Owner, Key = Target](uint32 Value) {
			if (auto Self = Weak.lock(); Self && Self->GetActiveTexture() && Key.ResolveObjectPtr() == Self->GetActiveTexture())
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
			const bool bPreviewModeChanged = UseSource != PreviewState.bLastUploadWasSource;
			const bool bChannelChanged = Options != PreviewState.LastAppliedOptions;
			if (bRevisionChanged || bMipChanged || bPreviewModeChanged || !Preview.IsValid())
			{
				if (UseSource)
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
				PreviewState.bLastUploadWasSource = UseSource;
				PreviewState.LastAppliedOptions = Options;
			}
			else if (bChannelChanged)
			{
				Preview.SetOptions(Options);
				PreviewState.LastAppliedOptions = Options;
			}
		}
		Viewport->Present(Preview, PreviewState.Zoom, PreviewState.bShowCheckerboard);
		Caption->SetText(Preview.IsValid() ? std::format("{} × {}    Ctrl + wheel to zoom    Middle-drag to pan",
			Preview.GetWidth(), Preview.GetHeight()) : "No preview data is available.");
	}
}
