#include "Widgets/MMaterialParameterCollectionEditor.h"
#include "Materials/MaterialParameterCollection.h"
#include "DObject/ObjectKey.h"
#include "Widgets/MonaAttribute.h"
#include "Widgets/MLabel.h"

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
		struct FRevision
		{
			TObjectKey<DMaterialParameterCollection> Target;
			uint64 Schema = 0, Defaults = 0;
			auto operator==(const FRevision&) const -> bool = default;
		};
		struct MCollectionToolbar final : MHorizontalBox
		{
			TMonaAttribute<FRevision, EMonaInvalidateWidgetReason::None> Revision;
		};

		auto Panels = FDetailsAssetToolkit::CreatePanels();
		auto Row = std::make_shared<MCollectionToolbar>();
		Row->AddSlot({.Content = Panels.Toolbar});
		auto Description = MNew<MWrappedLabel>({.Text = ""});
		Row->AddSlot({.Content = Description, .Placement = FMonaBoxSize::Fill(), .Layout = {.Vertical = EMonaAlign::Center}});
		Row->Revision.Assign(*Row, TAttribute<FRevision>::CreateLambda([Weak = weak_from_this()]() -> FRevision {
			auto Self = Weak.lock();
			auto* Collection = Self ? Cast<DMaterialParameterCollection>(Self->GetActiveAsset()) : nullptr;
			if (!Collection) return {};
			return {TObjectKey(Collection), Collection->GetSchemaRevision(), Collection->GetDefaultsRevision()};
		}), [Description](const FRevision& Revision) {
			auto* Collection = Revision.Target.ResolveObjectPtr();
			if (!Collection) return Description->SetText("");
			const auto Layout = Collection->BuildLayout();
			if (!Layout) return Description->SetText(Layout.error().Message);
			Description->SetText(std::format("{} / {} declarations (unique names, ignoring case)    {} uniform bytes    Schema {}    Defaults {}",
				Collection->GetDeclarations().size(), MaterialParameterCollectionMaxDeclarationCount,
				Layout->UniformLayout.UniformPayloadSize, Revision.Schema, Revision.Defaults));
		});
		Panels.Toolbar = Row;
		return Panels;
	}
}
