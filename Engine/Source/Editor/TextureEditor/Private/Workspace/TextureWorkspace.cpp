#include "Workspace/TextureWorkspace.h"
#include "Workspace/MTextureEditorViewport.h"
#include "FTextureEditorToolkit.h"
#include "Asset/Asset.h"
#include "Asset/AssetCompilingManager.h"
#include "Texture/Texture2D.h"
#include "Texture/VolumeTexture.h"

namespace Durin::TextureEditor
{
	auto FTextureEditorWorkspace::ResetPan() -> void
	{
		bPreviewDirty = true;
		if (Viewport) Viewport->ResetPan();
	}

	auto FTextureEditorWorkspace::BuildContent(FTextureEditorToolkit& Editor) -> FAssetEditorPanels
	{
		auto Root = std::make_shared<MVerticalBox>();
		auto Tools = std::make_shared<MHorizontalBox>();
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
			auto Button = MButton::Create(Label, Command(Execute));
			Button->SetName(Label);
			Button->SetStyleRole(&FMonaStyles::Tool);
			Tools->AddChild(Button, {}, {.Padding = {2, 3, 2, 3}});
			return Button;
		};
		Save = Add("Save", [](auto& Self, auto& Texture) { Self.SaveAsset(Texture); });
		if (Editor.Mode == ETextureEditorMode::Texture2D)
		{
			FMonaMenu Entries;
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
			SourceMenu = MMenuAnchor::CreateMenu("Source", std::move(Entries), [Weak = Owner] {
				if (auto Self = Weak.lock()) return Self->CaptureCommandTarget();
				return FMonaUICommandList::FGuard([] { return false; });
			});
			Tools->AddChild(SourceMenu, {}, {.Vertical = EMonaAlign::Center});
		}
		Tools->AddChild(std::make_shared<MSeparator>(), {}, {.Padding = {6, 0, 6, 0}, .Vertical = EMonaAlign::Center});
		Reload = Add("Refresh", [](auto&, auto& Texture) { Texture.PostLoad(); });
		Cancel = Add("Cancel Build", [](auto&, auto& Texture) {
			FAssetCompilingManager::Get().MarkCompilationAsCanceled(Texture);
		});
		Status = std::make_shared<MEllipsisLabel>("", &FMonaStyles::Status);
		Root->AddChild(Tools);
		Root->AddChild(Error = std::make_shared<MLabel>("", &FMonaStyles::ErrorText));
		Controls = std::make_shared<MBorder>();
		Viewport = std::make_shared<MTextureEditorViewport>();
		auto Preview = Editor.MakeViewportPanel(Controls, Viewport, Caption);
		return {Root, Preview, Status};
	}

	auto FTextureEditorWorkspace::ObserveBuild(FTextureEditorToolkit& Editor, DTexture& Texture) -> void
	{
		if (Target != FObjectKey(&Texture)) Bind(Texture);
		const bool Pending = !Texture.IsAsyncCacheComplete();
		const bool Editable = !Editor.IsReadOnly();
		const bool Built = Texture.HasPlatformData();
		const FBuildState State{Pending, Editable, Built, !Pending && !Built && Texture.GetSource().IsValid()};
		if (Build != State)
		{
			Build = State;
			Save->SetEnabled(Editable && !Pending);
			Reload->SetCollapsed(Pending);
			Reload->SetEnabled(Editable && !Pending);
			Cancel->SetCollapsed(!Pending);
			Cancel->SetEnabled(Editable);
			Reload->SetText(State.CanRetry ? "Retry Build" : "Refresh");
			if (SourceMenu) SourceMenu->SetEnabled(Editable && !Pending);
			const char* Text = Pending ? "Building..." : Built ? "Built" : "Not built";
			Status->SetText(Editable ? Text : std::format("Read only   {}", Text));
		}
		const bool Failed = Editor.ErrorTarget.Get() == &Texture && !Editor.ErrorMessage.empty();
		if (Failed) Error->SetText("Error: " + Editor.ErrorMessage);
		Error->SetCollapsed(!Failed);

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
