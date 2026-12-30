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
		struct FArguments { FAssetEditorToolkit& Owner; };
		MDocumentTabWell() : TTabWell(MEditorStrip::FArguments{}) {}
		auto Construct(FArguments Args) -> void;
		auto SetDocuments(std::span<DObject* const> Objects) -> void;

	private:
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
