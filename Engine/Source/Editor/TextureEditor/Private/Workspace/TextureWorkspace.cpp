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
		if (Viewport) Viewport->ResetPan();
	}

	auto FTextureEditorWorkspace::BuildContent(FTextureEditorToolkit& Editor) -> FAssetEditorPanels
	{
		auto Root = std::make_shared<MVerticalBox>();
		auto Tools = std::make_shared<MHorizontalBox>();
		auto Action = [&](const char* Label, auto Execute) {
			auto Button = MButton::Create(Label, [Weak = Owner, Execute] {
				auto Self = Weak.lock();
				if (!Self || !Self->IsEditorOpen() || Self->IsReadOnly() || !Self->FinishActivePropertyEdit(true)) return;
				if (auto* Texture = Self->GetActiveTexture()) Execute(*Self, *Texture);
			});
			Button->SetName(Label);
			Tools->AddChild(Button);
			return Button;
		};
		Save = Action("Save", [](auto& Self, auto& Texture) { Self.SaveAsset(Texture); });
		Reload = Action("Refresh", [](auto&, auto& Texture) { Texture.PostLoad(); });
		Cancel = Action("Cancel Build", [](auto&, auto& Texture) {
			FAssetCompilingManager::Get().MarkCompilationAsCanceled(Texture);
		});
		if (Editor.Mode == ETextureEditorMode::Texture2D)
		{
			Reimport = Action("Reimport", [](auto& Self, auto& Texture) { Self.ReimportSource(Cast<DTexture2D>(&Texture)); });
			ChooseFile = Action("Reimport From File...", [](auto& Self, auto& Texture) { Self.ReimportFromFile(Cast<DTexture2D>(&Texture)); });
		}
		Tools->AddChild(Status = std::make_shared<MEllipsisLabel>(""), FMonaBoxSize::Fill(), {.Vertical = EMonaAlign::Center});
		Root->AddChild(Tools);
		Root->AddChild(Error = std::make_shared<MLabel>(""));
		auto Preview = std::make_shared<MVerticalBox>();
		Preview->AddChild(Controls = std::make_shared<MBorder>());
		Preview->AddChild(Viewport = std::make_shared<MTextureEditorViewport>(), FMonaBoxSize::Fill());
		Preview->AddChild(Caption = std::make_shared<MLabel>(""));
		return {Root, Preview};
	}

	auto FTextureEditorWorkspace::Refresh(FTextureEditorToolkit& Editor, DTexture* Texture) -> void
	{
		if (Target != FObjectKey(Texture)) Bind(*Texture);
		const bool Pending = !Texture->IsAsyncCacheComplete();
		const bool Editable = !Editor.IsReadOnly();
		Save->SetEnabled(Editable && !Pending);
		Reload->SetEnabled(Editable);
		Cancel->SetCollapsed(!Pending);
		Cancel->SetEnabled(Editable);
		if (auto* Image = Cast<DTexture2D>(Texture))
		{
			const auto* Import = Image->GetAssetImportData();
			const auto* File = Import ? Import->GetSourceData().FindByRole("source") : nullptr;
			Reimport->SetEnabled(Editable && File && !File->Hint.empty());
			ChooseFile->SetEnabled(Editable);
			Reload->SetText(!Pending && !Image->HasPlatformData() && Image->GetSource().IsValid() ? "Retry Build" : "Refresh");
			UpdatePreview(Editor, Image);
		}
		else UpdatePreview(Editor, Cast<DVolumeTexture>(Texture));
		Status->SetText(std::format("  {}   {}", Pending ? "Building" : Texture->HasPlatformData() ? "CPU Ready" : "Not Built",
			Texture->GetObjectPath()));
		Error->SetText(Editor.ErrorMessage);
		Error->SetCollapsed(Editor.ErrorMessage.empty());
	}
}
