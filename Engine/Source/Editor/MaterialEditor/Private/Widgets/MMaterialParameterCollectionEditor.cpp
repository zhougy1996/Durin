#include "Widgets/MMaterialParameterCollectionEditor.h"
#include "Materials/MaterialParameterCollection.h"

namespace Durin::MaterialEditor
{
	auto MMaterialParameterCollectionEditor::GetToolkitId() const -> const FAssetEditorToolkitId&
	{
		static const FAssetEditorToolkitId Type("MaterialParameterCollectionEditor");
		return Type;
	}

	auto MMaterialParameterCollectionEditor::OnOpenAsset(DObject& Object) -> bool
	{
		return Cast<DMaterialParameterCollection>(&Object) != nullptr;
	}

	auto MMaterialParameterCollectionEditor::CreatePanels() -> FAssetEditorPanels
	{
		auto Panels = FDetailsAssetToolkit::CreatePanels();
		auto Row = std::make_shared<MHorizontalBox>();
		Row->AddChild(Panels.Toolbar);
		Description = std::make_shared<MWrappedLabel>("");
		Row->AddChild(Description, FMonaBoxSize::Fill(), {.Vertical = EMonaAlign::Center});
		Panels.Toolbar = Row;
		return Panels;
	}

	auto MMaterialParameterCollectionEditor::Tick(float DeltaSeconds) -> void
	{
		FDetailsAssetToolkit::Tick(DeltaSeconds);
		auto* Asset = GetPresentedAsset();
		if (!Asset) return;
		auto& Collection = *Cast<DMaterialParameterCollection>(Asset);
		if (Target == FObjectKey(Asset) && Schema == Collection.GetSchemaRevision()
			&& Defaults == Collection.GetDefaultsRevision()) return;
		Target = FObjectKey(Asset);
		Schema = Collection.GetSchemaRevision();
		Defaults = Collection.GetDefaultsRevision();
		const auto Layout = Collection.BuildLayout();
		if (!Layout) return Description->SetText(Layout.error().Message);
		Description->SetText(std::format("{} / {} declarations (unique names, ignoring case)    {} uniform bytes    Schema {}    Defaults {}",
			Collection.GetDeclarations().size(), MaterialParameterCollectionMaxDeclarationCount,
			Layout->UniformLayout.UniformPayloadSize, Schema, Defaults));
	}
}
