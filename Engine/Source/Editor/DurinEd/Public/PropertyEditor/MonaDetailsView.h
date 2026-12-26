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

	// Borrowed objects are consumed synchronously when constructing the property maps.
	struct FDetailsViewObjects
	{
		std::vector<DObject*> Objects;
		bool bReadOnly = false;
		TObjectKey<AActor> ContextActor;
		PropertyEditor::FReferenceActions ReferenceActions;
	};

	class IMonaDetailsHost
	{
	public:
		virtual ~IMonaDetailsHost() = default;
		virtual auto IsSelectionCurrent() const -> bool = 0;
		virtual auto IsHeaderCurrent() -> bool = 0;
		virtual auto BuildHeader(const std::shared_ptr<MVerticalBox>& Header) -> FDetailsViewObjects = 0;
		virtual auto CreateHostContext() -> std::shared_ptr<IDetailHostContext> = 0;
		virtual auto PrepareWrite() -> bool = 0;
		virtual auto ReportError(std::string Error) -> void = 0;
	};

	class IMonaDetailsView
	{
	public:
		virtual ~IMonaDetailsView() = default;
		virtual auto InvalidateLayoutCache() -> void = 0;
		virtual auto EnqueueDeferredAction(std::function<void()> Action) -> void = 0;
		virtual auto AsWidget() -> std::shared_ptr<MWidget> = 0;
		virtual auto FocusSearch() -> void = 0;
		virtual auto Tick() -> void = 0;
		virtual auto FinishActiveEdit(bool bCommit) -> bool = 0;
		virtual auto Close() -> void = 0;
	};

	using FDetailsProjection = std::vector<PropertyEditor::FRetainedDetailRow> (*)(const IDetailLayoutBuilder&);
	DURINED_API auto CreateDetailView(std::weak_ptr<IMonaDetailsHost> Host, DTransactor& History,
		const FEditorHistoryCommands& Commands, FDetailsProjection Project = PropertyEditor::BuildVisibleDetailRows)
		-> std::shared_ptr<IMonaDetailsView>;
	DURINED_API auto MakeMonaNumber(std::string_view Label, const PropertyEditor::FNumericPropertyEdit& Binding) -> FMonaNumber;
}
