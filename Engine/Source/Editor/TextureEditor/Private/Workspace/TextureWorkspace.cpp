#include "Workspace/TextureWorkspace.h"
#include "Workspace/MTextureEditorViewport.h"
#include "FTextureEditorToolkit.h"
#include "Asset/Asset.h"
#include "Asset/AssetCompilingManager.h"
#include "Texture/Texture2D.h"
#include "Texture/VolumeTexture.h"
#include "Widgets/MonaAttribute.h"
#include "Widgets/MBorder.h"
#include "Widgets/MButton.h"
#include "Widgets/MLabel.h"
#include "Widgets/MSeparator.h"
#include "Widgets/SMenuAnchor.h"

namespace Durin::TextureEditor
{
	auto FTextureEditorWorkspace::ResetPan() -> void
	{
		bPreviewDirty = true;
		if (Viewport) Viewport->ResetPan();
	}

	auto FTextureEditorWorkspace::BuildContent(FTextureEditorToolkit& Editor) -> FAssetEditorPanels
	{
		struct FBuildState
		{
			bool Pending = false, Editable = false, Built = false, CanRetry = false;
			std::string Error;
			auto operator==(const FBuildState&) const -> bool = default;
		};
		struct MTextureToolbar final : MVerticalBox
		{
			TMonaAttribute<std::optional<FBuildState>, EMonaInvalidateWidgetReason::None> Build;
		};

		auto Root = std::make_shared<MTextureToolbar>();
		auto Tools = MNew<MHorizontalBox>({});
		auto Command = [Weak = Owner](auto Execute) {
			return [Weak, Execute] {
				auto Self = Weak.lock();
				if (!Self || !Self->IsActiveEditor() || Self->IsReadOnly() || !Self->FinishActivePropertyEdit(true)) return;
				if (auto* Texture = Self->GetActiveTexture())
				{
					Self->ErrorMessage.clear();
					Execute(*Self, *Texture);
				}
			};
		};
		auto Add = [&](const char* Label, auto Execute) {
			auto Button = MNew<MButton>({.Caption = Label, .OnClick = Command(Execute)});
			Button->SetName(Label);
			Button->SetStyleName("Tool");
			Tools->AddSlot({.Content = Button, .Layout = {.Padding = {2, 3, 2, 3}}});
			return Button;
		};
		auto Save = Add("Save", [](auto& Self, auto& Texture) { Self.SaveAsset(Texture); });
		std::shared_ptr<SMenuAnchor> SourceMenu;
		if (Editor.Mode == ETextureEditorMode::Texture2D)
		{
			FMenuEntries Entries;
			for (bool ChooseFile : {false, true})
				Entries.push_back({ChooseFile ? "Reimport From File..." : "Reimport", {
					.Execute = Command([ChooseFile](auto& Self, auto& Texture) {
						if (!Texture.IsAsyncCacheComplete()) return;
						if (ChooseFile) Self.ReimportFromFile(Cast<DTexture2D>(&Texture));
						else Self.ReimportSource(Cast<DTexture2D>(&Texture));
					}),
					.CanExecute = [Weak = Owner, ChooseFile] {
						auto Self = Weak.lock();
						auto* Image = Self ? Cast<DTexture2D>(Self->GetActiveTexture()) : nullptr;
						if (!Image || Self->IsReadOnly() || !Image->IsAsyncCacheComplete()) return false;
						if (ChooseFile) return true;
						const auto* Import = Image->GetAssetImportData();
						const auto* File = Import ? Import->GetSourceData().FindByRole("source") : nullptr;
						return File && !File->Hint.empty();
					}}});
			SourceMenu = MNew<SMenuAnchor>({.Caption = "Source", .Entries = std::move(Entries), .Capture = [Weak = Owner] {
				if (auto Self = Weak.lock()) return Self->CaptureCommandTarget();
				return FUICommandList::FGuard([] { return false; });
			}});
			Tools->AddSlot({.Content = SourceMenu, .Layout = {.Vertical = EMonaAlign::Center}});
		}
		Tools->AddSlot({.Content = MNew<MSeparator>({}), .Layout = {.Padding = {6, 0, 6, 0}, .Vertical = EMonaAlign::Center}});
		auto Reload = Add("Refresh", [](auto&, auto& Texture) { Texture.PostLoad(); });
		auto Cancel = Add("Cancel Build", [](auto&, auto& Texture) {
			FAssetCompilingManager::Get().MarkCompilationAsCanceled(Texture);
		});
		auto Status = MNew<MEllipsisLabel>({.Text = "", .Role = "Status"});
		Root->AddSlot({.Content = Tools});
		auto Error = MNew<MLabel>({.Text = "", .Role = "ErrorText"});
		Root->AddSlot({.Content = Error});
		Root->Build.Assign(*Root, TAttribute<std::optional<FBuildState>>::CreateLambda([Weak = Owner]() -> std::optional<FBuildState> {
			auto Self = Weak.lock();
			auto* Texture = Self ? Self->GetActiveTexture() : nullptr;
			if (!Texture) return {};
			const bool Pending = !Texture->IsAsyncCacheComplete();
			const bool Built = Texture->HasPlatformData();
			return FBuildState{Pending, !Self->IsReadOnly(), Built, !Pending && !Built && Texture->GetSource().IsValid(),
				Self->ErrorTarget.Get() == Texture ? Self->ErrorMessage : std::string{}};
		}), [Save, Reload, Cancel, SourceMenu, Status, Error](const std::optional<FBuildState>& State) {
			const bool Pending = State && State->Pending;
			const bool Editable = State && State->Editable;
			const bool Ready = Editable && !Pending;
			Save->SetEnabled(Ready);
			if (SourceMenu) SourceMenu->SetEnabled(Ready);
			Reload->SetCollapsed(Pending);
			Reload->SetEnabled(Ready);
			Reload->SetText(State && State->CanRetry ? "Retry Build" : "Refresh");
			Cancel->SetCollapsed(!Pending);
			Cancel->SetEnabled(Editable);
			const char* Text = Pending ? "Building..." : State && State->Built ? "Built" : "Not built";
			Status->SetText(Editable ? Text : std::format("Read only   {}", Text));
			Error->SetCollapsed(!State || State->Error.empty());
			if (State && !State->Error.empty()) Error->SetText("Error: " + State->Error);
		});
		Controls = MNew<MBorder>({});
		Viewport = std::make_shared<MTextureEditorViewport>();
		auto Preview = Editor.MakeViewportPanel(Controls, Viewport, Caption);
		return {Root, Preview, Status};
	}

	auto FTextureEditorWorkspace::ObservePreview(FTextureEditorToolkit& Editor, DTexture& Texture) -> void
	{
		if (Target != FObjectKey(&Texture)) Bind(Texture);
		// Compilation can publish or drop platform data without editing the source.
		auto* Image = Cast<DTexture2D>(&Texture);
		auto* Volume = Cast<DVolumeTexture>(&Texture);
		const std::shared_ptr<const void> Data = Image ? std::shared_ptr<const void>(Image->GetPlatformDataShared())
			: Volume->GetPlatformDataShared();
		if (!bPreviewDirty && BuildRevision == Texture.GetAuthoredBuildRevision()
			&& !Platform.owner_before(Data) && !Data.owner_before(Platform)) return;
		bPreviewDirty = false;
		BuildRevision = Texture.GetAuthoredBuildRevision();
		Platform = Data;
		if (Image) UpdatePreview(Editor, Image);
		else UpdatePreview(Editor, Volume);
	}
}
