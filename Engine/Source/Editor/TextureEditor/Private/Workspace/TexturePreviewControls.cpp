#include "Workspace/TextureWorkspace.h"
#include "Workspace/MTextureEditorViewport.h"
#include "FTextureEditorToolkit.h"
#include "Texture/Texture2D.h"
#include "Texture/VolumeTexture.h"

namespace Durin::TextureEditor
{
	auto FTextureEditorWorkspace::ResolvePreviewTarget(const std::weak_ptr<FTextureEditorToolkit>& Owner, FObjectKey Key)
		-> std::shared_ptr<FTextureEditorToolkit>
	{
		auto Editor = Owner.lock();
		auto* Texture = Key.ResolveObjectPtr();
		if (!Editor || !Editor->IsActiveEditor() || !Texture || Editor->GetActiveTexture() != Texture) return {};
		Editor->WorkspaceView->bPreviewDirty = true;
		return Editor;
	}

	auto FTextureEditorWorkspace::Bind(DTexture& Texture) -> void
	{
		Target = FObjectKey(&Texture);
		bPreviewDirty = true;
		Viewport->ResetPan();
		const auto Active = CapturePreviewTarget();
		auto Zoom = [Active](float Value) {
			if (auto Self = Active())
			{
				const auto Id = Self->GetActiveTexture()->GetObjectPath();
				if (Self->Mode == ETextureEditorMode::Volume) Self->VolumePreviewStates.at(Id).Zoom = Value;
				else Self->PreviewStates.at(Id).Zoom = Value;
			}
		};
		Viewport->OnZoom = Zoom;
		auto Box = std::make_shared<MVerticalBox>();
		auto Line = std::make_shared<MHorizontalBox>();
		Line->AddChild(MButton::Create("Fit", [Zoom, Weak = std::weak_ptr(Viewport)] {
			if (auto Canvas = Weak.lock()) Canvas->ResetPan();
			Zoom(0);
		}));
		Line->AddChild(MButton::Create("1:1", [Zoom] { Zoom(1); }));
		Channel = MComboBox::Create("Channel", {"RGBA", "Red", "Green", "Blue", "Alpha"}, [Active](size_t Index) {
			if (auto Self = Active())
			{
				const auto Id = Self->GetActiveTexture()->GetObjectPath();
				const auto Value = static_cast<ETexturePreviewChannel>(Index);
				if (Self->Mode == ETextureEditorMode::Volume) Self->VolumePreviewStates.at(Id).Channel = Value;
				else Self->PreviewStates.at(Id).SelectedChannel = Value;
			}
		});
		Line->AddChild(Channel, FMonaBoxSize::Fill());
		if (Cast<DTexture2D>(&Texture))
		{
			Source = MComboBox::Create("Data", {"Built", "Source"}, [Active](size_t Index) {
				if (auto Self = Active()) Self->PreviewStates.at(Self->GetActiveTexture()->GetObjectPath()).bPreviewSource = Index == 1;
			});
			Line->AddChild(Source, FMonaBoxSize::Fill());
			Interpretation = MComboBox::Create("Display", {"Auto", "Raw", "Normal"}, [Active](size_t Index) {
				if (auto Self = Active()) Self->PreviewStates.at(Self->GetActiveTexture()->GetObjectPath()).Interpretation =
					static_cast<ETexturePreviewInterpretation>(Index);
			});
			Line->AddChild(Interpretation, FMonaBoxSize::Fill());
		}
		else
		{
			Axis = MComboBox::Create("Axis", {"XY", "XZ", "YZ"}, [Active](size_t Index) {
				if (auto Self = Active())
				{
					auto& State = Self->VolumePreviewStates.at(Self->GetActiveTexture()->GetObjectPath());
					State.Axis = static_cast<EVolumeTexturePreviewAxis>(Index);
					State.Slice = 0;
				}
			});
			Line->AddChild(Axis, FMonaBoxSize::Fill());
		}
		Box->AddChild(Line);
		auto Range = std::make_shared<MHorizontalBox>();
		MipLimit = SliceLimit = 0;
		MipValue.reset();
		SliceValue.reset();
		Range->AddChild(Mip = std::make_shared<MBorder>(), FMonaBoxSize::Fill());
		if (Cast<DVolumeTexture>(&Texture))
			Range->AddChild(Slice = std::make_shared<MBorder>(), FMonaBoxSize::Fill());
		else
		{
			Checker = MCheckBox::Create("Checkerboard", true, [Active](bool Show) {
				if (auto Self = Active()) Self->PreviewStates.at(Self->GetActiveTexture()->GetObjectPath()).bShowCheckerboard = Show;
			});
			Range->AddChild(Checker);
		}
		Box->AddChild(Range);
		Controls->SetContent(Box);
	}

	auto FTextureEditorWorkspace::UpdateRange(const std::shared_ptr<MBorder>& Slot, std::shared_ptr<MNumericDrag>& Number,
		uint32& Limit, uint32 Count, uint32 Value, std::function<void(uint32)> Apply) -> void
	{
		Slot->SetCollapsed(Count < 2);
		if (Count < 2) return;
		if (Limit == Count && Number)
		{
			Number->SetValue(int32(Value));
			return;
		}
		Limit = Count;
		auto Line = std::make_shared<MHorizontalBox>();
		Line->AddChild(std::make_shared<MLabel>(Slot == Mip ? "Mip" : "Slice"));
		Number = MNumericDrag::Create(int32(Value), 0, int32(Count - 1),
			[Apply = std::move(Apply)](EMonaEdit Phase, int32 Next) {
				if (Phase != EMonaEdit::Begin) Apply(uint32(Next));
			});
		Line->AddChild(Number, FMonaBoxSize::Fill());
		Slot->SetContent(Line);
	}
}
