#pragma once

#include "CoreMinimal.h"
#include "DurinEdAPI.h"
#include "PropertyEditor/RetainedPropertyLayout.h"
#include "PropertyEditor/ReferenceActions.h"
#include "Widgets/MControls.h"

namespace Durin
{
	struct FEditorHistoryCommands;
	class DTransactor;
	class IDetailHostContext;

	using FDetailsProjection = std::vector<PropertyEditor::FRetainedDetailRow> (*)(const IDetailLayoutBuilder&);

	struct FDetailsViewHeader
	{
		TObjectKey<AActor> ContextActor;
		PropertyEditor::FReferenceActions ReferenceActions;
	};

	struct FDetailsViewArgs
	{
		bool bIncludeTransient = true;
		bool bShowFunctions = true;
		// View-specific additions follow class customizations and precede default rows.
		std::function<void(IDetailLayoutBuilder&)> CustomizeLayout;
		FDetailsProjection Project = PropertyEditor::BuildVisibleDetailRows;
		std::function<bool()> IsReadOnly;
		std::function<bool()> IsCurrent;
		std::function<bool()> PrepareWrite;
		std::function<void(std::string)> ReportError;
		std::function<FDetailsViewHeader(const std::shared_ptr<MVerticalBox>&)> BuildHeader;
		std::function<std::shared_ptr<IDetailHostContext>()> CreateHostContext;
		// Optional workspace services. Commands must outlive the open view.
		DTransactor* History = nullptr;
		const FEditorHistoryCommands* Commands = nullptr;
	};

	class IMonaDetailsView
	{
	public:
		virtual ~IMonaDetailsView() = default;
		virtual auto SetObject(DObject* Object, bool bForceRefresh = false) -> void = 0;
		virtual auto SetObjects(std::span<DObject* const> Objects, bool bForceRefresh = false) -> void = 0;
		// Retire callbacks immediately and replace widgets on the next tick.
		virtual auto ForceRefresh() -> void = 0;
		virtual auto EnqueueDeferredAction(std::function<void()> Action) -> void = 0;
		virtual auto AsWidget() -> std::shared_ptr<MWidget> = 0;
		virtual auto FocusSearch() -> void = 0;
		virtual auto Tick() -> void = 0;
		virtual auto FinishActiveEdit(bool bCommit) -> bool = 0;
		virtual auto Close() -> void = 0;
	};

	DURINED_API auto CreateDetailView(FDetailsViewArgs Args) -> std::shared_ptr<IMonaDetailsView>;
	DURINED_API auto MakeMonaNumber(std::string_view Label, const PropertyEditor::FNumericPropertyEdit& Binding) -> FMonaNumber;
}
