#pragma once

#include "CoreMinimal.h"
#include "PropertyEditor/MonaDetailsView.h"
#include "Panels/DetailsPanelTargeting.h"
#include "LevelDetailCustomization.h"

namespace Durin
{
	struct FEditorHistoryCommands;
	class DTransactor;
	class MWindow;
}

namespace Durin::LevelEditor
{
	class ILevelEditor;

	// Lives with the level toolkit. Widget callbacks only borrow the current binding.
	class FMonaDetails final : public IMonaDetailsHost, public std::enable_shared_from_this<FMonaDetails>
	{
	public:
		FMonaDetails(ILevelEditor& InEditor, FDetailsProjection InLayout, std::function<bool()> InPrepare, const FEditorHistoryCommands& InCommands,
			PropertyEditor::FReferenceActions InActions = {})
			: Editor(InEditor), Layout(InLayout), Prepare(std::move(InPrepare)), Commands(InCommands), Actions(std::move(InActions)) {}
		~FMonaDetails() override;
		auto IsOpen() const -> bool { return View != nullptr; }
		auto Content(DTransactor& History) -> std::shared_ptr<MWidget>;
		auto Focus() -> void;
		auto Open(DTransactor& History, std::function<bool()> Activate) -> void;
		auto Attach(const std::shared_ptr<MWindow>& Panel, DTransactor& History) -> void;
		auto Refresh() -> void;
		auto Settle(bool bCommit) -> bool;
		auto Close() -> void;

	private:
		auto Selected() const -> DetailsPanelTargeting::FTarget;
		auto ChooseComponent(size_t Index) -> void;
		auto IsSelectionCurrent() const -> bool override { return Selection == Selected(); }
		auto IsHeaderCurrent() -> bool override;
		auto BuildHeader(const std::shared_ptr<MVerticalBox>& Header) -> FDetailsViewObjects override;
		auto CreateHostContext() -> std::shared_ptr<IDetailHostContext> override;
		auto PrepareWrite() -> bool override { return Prepare(); }
		auto ReportError(std::string Error) -> void override;

		ILevelEditor& Editor;
		FDetailsProjection Layout;
		std::shared_ptr<IMonaDetailsView> View;
		std::weak_ptr<MVerticalBox> CurrentHeader;
		std::function<bool()> Prepare;
		const FEditorHistoryCommands& Commands;
		PropertyEditor::FReferenceActions Actions;
		std::optional<DetailsPanelTargeting::FTarget> Locked;
		std::weak_ptr<MWindow> Window;
		DetailsPanelTargeting::FTarget Selection;
		struct FComponentOption
		{
			TObjectKey<DActorComponent> Key;
			FName Name;
		};
		std::vector<FComponentOption> Components;
		DetailsPanelTargeting::FComponentRevision ComponentRevision;
		std::string ActorLabel;
	};
}
