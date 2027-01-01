#include "Workspace/TextureWorkspace.h"
#include "Workspace/MTextureEditorViewport.h"
#include "FTextureEditorToolkit.h"
#include "Texture/Texture2D.h"
#include "Texture/VolumeTexture.h"
#include "Widgets/MBorder.h"
#include "Widgets/MButton.h"
#include "Widgets/MCheckBox.h"
#include "Widgets/MComboBox.h"
#include "Widgets/MLabel.h"
#include "Widgets/MNumericDrag.h"

namespace Durin::TextureEditor
{
	auto FTextureEditorWorkspace::ResolvePreviewTarget(const std::weak_ptr<FTextureEditorToolkit>& Owner, FObjectKey Key, bool Editing)
		-> std::shared_ptr<FTextureEditorToolkit>
	{
		auto Editor = Owner.lock();
		auto* Texture = Key.ResolveObjectPtr();
		if (!Editor || !Editor->WorkspaceView || Editor->WorkspaceView->Target != Key
			|| !Editor->IsActiveEditor() || !Texture || Editor->GetActiveTexture() != Texture) return {};
		if (Editing) Editor->WorkspaceView->bPreviewDirty = true;
		return Editor;
	}

	auto FTextureEditorWorkspace::Bind(DTexture& Texture) -> void
	{
		Target = FObjectKey(&Texture);
		bPreviewDirty = true;
		Viewport->ResetPan();
		const auto Active = CapturePreviewTarget();
		auto ReadSelection = [Weak = Owner, Key = Target](auto Read) {
			return TAttribute<std::optional<size_t>>::CreateLambda([Weak, Key, Read]() -> std::optional<size_t> {
				if (auto Self = ResolvePreviewTarget(Weak, Key, false)) return Read(*Self, Self->GetActiveTexture()->GetObjectPath());
				return {};
			});
		};
		auto Zoom = [Active](float Value) {
			if (auto Self = Active())
			{
				const auto Id = Self->GetActiveTexture()->GetObjectPath();
				if (Self->Mode == ETextureEditorMode::Volume) Self->VolumePreviewStates.at(Id).Zoom = Value;
				else Self->PreviewStates.at(Id).Zoom = Value;
			}
		};
		Viewport->OnZoom = Zoom;
		auto Box = MNew<MVerticalBox>({});
		auto Line = MNew<MHorizontalBox>({});
		Line->AddSlot({.Content = MNew<MButton>({.Caption = "Fit", .OnClick = [Zoom, Weak = std::weak_ptr(Viewport)] {
			if (auto Canvas = Weak.lock()) Canvas->ResetPan();
			Zoom(0);
		}})});
		Line->AddSlot({.Content = MNew<MButton>({.Caption = "1:1", .OnClick = [Zoom] { Zoom(1); }})});
		auto Channel = MNew<MComboBox>(MComboBox::FArguments{}.Caption("Channel").Options({"RGBA", "Red", "Green", "Blue", "Alpha"})
			.Selection(ReadSelection([](auto& Self, const auto& Id) {
				return size_t(Self.Mode == ETextureEditorMode::Volume
					? Self.VolumePreviewStates.at(Id).Channel : Self.PreviewStates.at(Id).SelectedChannel);
			}))
			.OnSelect([Active](size_t Index) {
				if (auto Self = Active())
				{
					const auto Id = Self->GetActiveTexture()->GetObjectPath();
					const auto Value = static_cast<ETexturePreviewChannel>(Index);
					if (Self->Mode == ETextureEditorMode::Volume) Self->VolumePreviewStates.at(Id).Channel = Value;
					else Self->PreviewStates.at(Id).SelectedChannel = Value;
				}
			}));
		Line->AddSlot({.Content = Channel, .Placement = FMonaBoxSize::Fill()});
		if (Cast<DTexture2D>(&Texture))
		{
			auto Source = MNew<MComboBox>(MComboBox::FArguments{}.Caption("Data").Options({"Built", "Source"})
				.Selection(ReadSelection([](auto& Self, const auto&) {
					return size_t(Self.WorkspaceView->bUseSource);
				}))
				.OnSelect([Active](size_t Index) {
					if (auto Self = Active()) Self->PreviewStates.at(Self->GetActiveTexture()->GetObjectPath()).bPreviewSource = Index == 1;
				}));
			Source->SetEnabled(TAttribute<bool>::CreateLambda([Weak = Owner, Key = Target] {
				auto Self = ResolvePreviewTarget(Weak, Key, false);
				return Self && Self->WorkspaceView->bCanSwitchSource;
			}));
			Line->AddSlot({.Content = Source, .Placement = FMonaBoxSize::Fill()});
			auto Interpretation = MNew<MComboBox>(MComboBox::FArguments{}.Caption("Display").Options({"Auto", "Raw", "Normal"})
				.Selection(ReadSelection([](auto& Self, const auto& Id) {
					return size_t(Self.PreviewStates.at(Id).Interpretation);
				}))
				.OnSelect([Active](size_t Index) {
					if (auto Self = Active()) Self->PreviewStates.at(Self->GetActiveTexture()->GetObjectPath()).Interpretation =
						static_cast<ETexturePreviewInterpretation>(Index);
				}));
			Line->AddSlot({.Content = Interpretation, .Placement = FMonaBoxSize::Fill()});
		}
		else
		{
			auto Axis = MNew<MComboBox>(MComboBox::FArguments{}.Caption("Axis").Options({"XY", "XZ", "YZ"})
				.Selection(ReadSelection([](auto& Self, const auto& Id) {
					return size_t(Self.VolumePreviewStates.at(Id).Axis);
				}))
				.OnSelect([Active](size_t Index) {
					if (auto Self = Active())
					{
						auto& State = Self->VolumePreviewStates.at(Self->GetActiveTexture()->GetObjectPath());
						State.Axis = static_cast<EVolumeTexturePreviewAxis>(Index);
						State.Slice = 0;
					}
				}));
			Line->AddSlot({.Content = Axis, .Placement = FMonaBoxSize::Fill()});
		}
		Box->AddSlot({.Content = Line});
		auto Range = MNew<MHorizontalBox>({});
		MipLimit = SliceLimit = 0;
		Range->AddSlot({.Content = Mip = MNew<MBorder>({}), .Placement = FMonaBoxSize::Fill()});
		if (Cast<DVolumeTexture>(&Texture))
			Range->AddSlot({.Content = Slice = MNew<MBorder>({}), .Placement = FMonaBoxSize::Fill()});
		else
		{
			auto ShowChecker = TAttribute<std::optional<bool>>::CreateLambda([Weak = Owner, Key = Target] {
				auto Self = ResolvePreviewTarget(Weak, Key, false);
				return Self && Self->PreviewStates.at(Self->GetActiveTexture()->GetObjectPath()).bShowCheckerboard;
			});
			auto Checker = MNew<MCheckBox>({.Caption = "Checkerboard", .IsChecked = std::move(ShowChecker), .OnChanged = [Active](bool Show) {
				if (auto Self = Active()) Self->PreviewStates.at(Self->GetActiveTexture()->GetObjectPath()).bShowCheckerboard = Show;
			}});
			Range->AddSlot({.Content = Checker});
		}
		Box->AddSlot({.Content = Range});
		Controls->SetContent(Box);
	}

	auto FTextureEditorWorkspace::UpdateRange(const std::shared_ptr<MBorder>& Slot, uint32& Limit, uint32 Count,
		std::function<void(uint32)> Apply) -> void
	{
		Slot->SetCollapsed(Count < 2);
		if (Count < 2 || Limit == Count) return;
		Limit = Count;
		auto Line = MNew<MHorizontalBox>({});
		Line->AddSlot({.Content = MNew<MLabel>({.Text = Slot == Mip ? "Mip" : "Slice"})});
		auto Value = TAttribute<int32>::CreateLambda([Weak = Owner, Key = Target, IsMip = Slot == Mip]() -> int32 {
			auto Self = ResolvePreviewTarget(Weak, Key, false);
			if (!Self) return 0;
			const auto Id = Self->GetActiveTexture()->GetObjectPath();
			if (Self->Mode != ETextureEditorMode::Volume) return int32(Self->PreviewStates.at(Id).SelectedMipIndex);
			const auto& State = Self->VolumePreviewStates.at(Id);
			return int32(IsMip ? State.Mip : State.Slice);
		});
		auto Number = MNew<MNumericDrag>(MNumericDrag::Integer(std::move(Value), 0, int32(Count - 1),
			[Apply = std::move(Apply)](EMonaEdit Phase, int32 Next) {
				if (Phase != EMonaEdit::Begin) Apply(uint32(Next));
			}));
		Line->AddSlot({.Content = Number, .Placement = FMonaBoxSize::Fill()});
		Slot->SetContent(Line);
	}
}
