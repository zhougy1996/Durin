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
	struct FLevelEditorContext;

	// Lives with the level toolkit. Widget callbacks only borrow the current binding.
	class FMonaDetails final : public std::enable_shared_from_this<FMonaDetails>
	{
	public:
		FMonaDetails(ILevelEditor& InEditor, FLevelEditorContext& InContext, FDetailsProjection InLayout, std::function<bool()> InPrepare, const FEditorHistoryCommands& InCommands,
			PropertyEditor::FReferenceActions InActions = {})
			: Editor(InEditor), Context(InContext), Layout(InLayout), Prepare(std::move(InPrepare)), Commands(InCommands), Actions(std::move(InActions)) {}
		~FMonaDetails();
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
		auto IsSelectionCurrent() const -> bool { return Selection == Selected(); }
		auto IsHeaderCurrent() -> bool;
		auto BuildHeader(const std::shared_ptr<MVerticalBox>& Header) -> FDetailsViewHeader;
		ILevelEditor& Editor;
		FLevelEditorContext& Context;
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
		TObjectKey<DActorComponent> Renaming;
		DetailsPanelTargeting::FComponentRevision ComponentRevision;
		std::string ActorLabel;
	};
}
