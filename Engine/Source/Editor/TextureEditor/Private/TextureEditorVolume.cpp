#include "Workspace/TextureWorkspace.h"
#include "Workspace/MTextureEditorViewport.h"
#include "FTextureEditorToolkit.h"
#include "Texture/VolumeTexture.h"

namespace Durin::TextureEditor
{
	namespace
	{
		auto AxisSliceCount(const FVolumeTextureMipData& Mip,
			EVolumeTexturePreviewAxis Axis) -> uint32
		{
			return Axis == EVolumeTexturePreviewAxis::XY ? Mip.Depth
				: Axis == EVolumeTexturePreviewAxis::XZ ? Mip.Height : Mip.Width;
		}
	}

	auto FTextureEditorWorkspace::UpdatePreview(FTextureEditorToolkit& Editor, DVolumeTexture* Texture) -> void
	{
		auto& State = Editor.VolumePreviewStates.at(Texture->GetObjectPath());
		const FVolumeTexturePlatformData* Platform = Texture->GetPlatformData();
		const FTextureSource& Source = Texture->GetSource();
		const bool bPlatform = Platform && Platform->IsValid()
			&& (Platform->PixelFormat == EPixelFormat::R8_UNORM
				|| Platform->PixelFormat == EPixelFormat::RGBA8_UNORM);
		const bool bSource = Source.IsValid()
			&& (Source.GetFormat() == ETextureSourceFormat::R8_UNORM
				|| Source.GetFormat() == ETextureSourceFormat::RGBA8);
		const uint32 MipCount = bPlatform ? static_cast<uint32>(Platform->Mips.size()) : 1u;
		State.Mip = MipCount ? std::min(State.Mip, MipCount - 1) : 0;
		uint32 SliceCount = 0;
		if (bPlatform) SliceCount = AxisSliceCount(Platform->Mips[State.Mip], State.Axis);
		else if (bSource) SliceCount = State.Axis == EVolumeTexturePreviewAxis::XY ? Source.GetDepth()
			: State.Axis == EVolumeTexturePreviewAxis::XZ ? Source.GetHeight() : Source.GetWidth();
		if (SliceCount) State.Slice = std::min(State.Slice, SliceCount - 1);
		Channel->SetSelection(size_t(State.Channel));
		Axis->SetSelection(size_t(State.Axis));
		auto Change = [Weak = Owner, Key = Target](bool ChangeMip, uint32 Value) {
			if (auto Self = Weak.lock(); Self && Self->GetActiveTexture() && Key.ResolveObjectPtr() == Self->GetActiveTexture())
			{
				auto& Current = Self->VolumePreviewStates.at(Self->GetActiveTexture()->GetObjectPath());
				if (ChangeMip) { Current.Mip = Value; Current.Slice = 0; }
				else Current.Slice = Value;
			}
		};
		UpdateRange(Mip, MipValue, MipLimit, MipCount, State.Mip, [Change](uint32 Value) { Change(true, Value); });
		UpdateRange(Slice, SliceValue, SliceLimit, SliceCount, State.Slice, [Change](uint32 Value) { Change(false, Value); });
		if (!bPlatform && !bSource) State.Preview->Release();
		const uint64 SelectionKey = static_cast<uint64>(State.Mip)
			| (static_cast<uint64>(State.Slice) << 16)
			| (static_cast<uint64>(State.Axis) << 48)
			| (static_cast<uint64>(State.Channel) << 52)
			| (bPlatform ? 1ull << 60 : 0);
		if ((bPlatform || bSource) && (State.PlatformInput.lock() != Texture->GetPlatformDataShared() || State.SourceIdentity != Texture->GetSource().GetIdentity()
			|| State.SelectionKey != SelectionKey || !State.Preview->IsValid()))
		{
			FVolumeTexturePreviewSlice Slice = bPlatform
				? ExtractVolumeTexturePreviewSlice(Platform->Mips[State.Mip],
					Platform->PixelFormat, State.Axis, State.Slice)
				: ExtractVolumeTexturePreviewSlice(Source, State.Axis, State.Slice);
			if (Slice.IsValid()) State.Preview->UploadRGBA8(
				Slice.Width, Slice.Height, Slice.Pixels, {.Channel = State.Channel});
			else State.Preview->Release();
			State.PlatformInput = Texture->GetPlatformDataShared();
			State.SourceIdentity = Texture->GetSource().GetIdentity();
			State.SelectionKey = SelectionKey;
		}
		Viewport->Present(*State.Preview, State.Zoom, false);
		Caption->SetText(State.Preview->IsValid() ? std::format("{} × {}    Slice {} / {}",
			State.Preview->GetWidth(), State.Preview->GetHeight(), State.Slice + 1, SliceCount)
			: "R8/RGBA8 preview data is unavailable.");
	}
}
