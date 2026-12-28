#include "ComponentElementSelection.h"

#include "LevelEditorCustomizations.h"
#include "LevelEditorSelectionSet.h"
#include "Workspace/LevelEditorSelectionState.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "Transactions/Transaction.h"

namespace Durin::LevelEditor
{
	namespace
	{
		auto MakeElementValidator(DActorComponent* Component)
		{
			auto Visualizer = Component ? FLevelEditorCustomizationRegistry::Get().FindComponentVisualizer(Component->GetClass()) : nullptr;
			return [Component, Visualizer = std::move(Visualizer)](const FEditorSubElementSelection& Element) {
				return Component && (Visualizer ? Visualizer->IsElementValid(*Component, Element) : Element.IsValid());
			};
		}
	}

	auto FComponentElementSelection::GetRevision() const -> uint64
	{
		return SelectionState ? SelectionState->Revision : 0;
	}

	auto FComponentElementSelection::Modify() -> void
	{
		if (!SelectionState)
			SelectionState.Reset(NewObject<DLevelEditorSelectionState>(GetTransientPackage(), NAME_None,
				EObjectFlags::Transactional | EObjectFlags::Transient));
		if (GUndo) SelectionState->Modify(false);
		++SelectionState->Revision;
	}

	auto FComponentElementSelection::Clear() -> void
	{
		if (!SelectionState || SelectionState->Elements.empty()) return;
		Modify();
		SelectionState->Elements.clear();
		SelectionState->Component = nullptr;
	}

	auto FComponentElementSelection::Select(DActorComponent* Component, const FEditorSubElementSelection& Element) -> void
	{
		Selection.SelectComponent(Component);
		const auto IsCurrentElement = MakeElementValidator(Selection.GetSelectedComponent());
		if (!IsCurrentElement(Element)) return;
		Modify();
		SelectionState->Component = Component;
		SelectionState->Elements = {Element};
	}

	auto FComponentElementSelection::Toggle(DActorComponent* Component, const FEditorSubElementSelection& Element) -> void
	{
		Selection.SelectComponent(Component);
		const auto IsCurrentElement = MakeElementValidator(Selection.GetSelectedComponent());
		if (!IsCurrentElement(Element)) return;
		Modify();
		if (SelectionState->Component.Get() != Component) SelectionState->Elements.clear();
		SelectionState->Component = Component;
		auto& Elements = SelectionState->Elements;
		const auto It = std::ranges::find(Elements, Element);
		if (It == Elements.end()) Elements.push_back(Element);
		else Elements.erase(It);
	}

	auto FComponentElementSelection::GetPrimary() const -> const FEditorSubElementSelection&
	{
		static const FEditorSubElementSelection Empty;
		const auto& Elements = GetElements();
		return Elements.empty() ? Empty : Elements.back();
	}

	auto FComponentElementSelection::GetElements() const -> const std::vector<FEditorSubElementSelection>&
	{
		static const std::vector<FEditorSubElementSelection> Empty;
		auto* Component = Selection.GetSelectedComponent();
		if (!SelectionState || SelectionState->Component.Get() != Component) return Empty;
		auto& Elements = SelectionState->Elements;
		if (!Elements.empty() && std::erase_if(Elements, std::not_fn(MakeElementValidator(Component))))
			++SelectionState->Revision;
		return Elements;
	}

	auto FComponentElementSelection::Synchronize() -> void
	{
		if (!Selection.GetSelectedComponent()) Clear();
		else (void)GetElements();
	}
}
