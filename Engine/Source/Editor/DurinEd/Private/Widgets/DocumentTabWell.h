#pragma once

#include "DObject/ObjectKey.h"
#include "Docking/MTabWell.h"
#include "EditorToolbar.h"
#include "Widgets/MonaAttribute.h"

namespace Durin
{
	class FAssetEditorToolkit;
	class MDocumentTab;

	class MDocumentTabWell final : public TTabWell<MDocumentTab, MEditorStrip>
	{
	public:
		static auto Create(FAssetEditorToolkit& Owner) -> std::shared_ptr<MDocumentTabWell>;
		auto SetDocuments(std::span<DObject* const> Objects) -> void;

	private:
		explicit MDocumentTabWell(FAssetEditorToolkit& Owner);
		auto MakeMenu() const -> FMenuEntries;
		auto ComputeDesiredSize() const -> FVector2f override;
		auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void override;
		auto HasDynamicChildren() const -> bool override { return true; }
		auto UpdateChildrenAfterLayout() -> void override;

		std::weak_ptr<FAssetEditorToolkit> Editor;
		std::shared_ptr<SMenuAnchor> Menu;
		TMonaAttribute<FObjectKey, EMonaInvalidateWidgetReason::Arrange> Active;
		bool RestoreFocus = false;
	};
}
