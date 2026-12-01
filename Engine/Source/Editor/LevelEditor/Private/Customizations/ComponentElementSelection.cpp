#include "Customizations/ComponentElementSelection.h"

#include "Customizations/SplineEditorSelection.h"
#include "Workspace/LevelEditorContext.h"
#include "Workspace/LevelEditorSelectionState.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "Transactions/Transaction.h"

namespace Durin::LevelEditor
{
	namespace
	{
		auto IsCurrentElement(DActorComponent* Component, const FEditorSubElementSelection& Element) -> bool
		{
			if (!Component || !Element.IsValid()) return false;
			const auto* Spline = Cast<DSplineComponent>(Component);
			if (!Spline) return true;
			return SplineEditorSelection::IsValidIndex(*Spline, Element);
		}
	}

	auto FComponentElementSelection::Modify() -> void
	{
		if (!SelectionState)
			SelectionState = NewObject<DLevelEditorSelectionState>(GetTransientPackage(), NAME_None,
				EObjectFlags::Transactional | EObjectFlags::Transient);
		if (GUndo) SelectionState->Modify(false);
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
		Context.SelectComponent(Component);
		if (!IsCurrentElement(Context.GetSelectedComponent(), Element)) return;
		Modify();
		SelectionState->Component = Component;
		SelectionState->Elements = {Element};
	}

	auto FComponentElementSelection::Toggle(DActorComponent* Component, const FEditorSubElementSelection& Element) -> void
	{
		Context.SelectComponent(Component);
		if (!IsCurrentElement(Context.GetSelectedComponent(), Element)) return;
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
		auto* Component = Context.GetSelectedComponent();
		if (!SelectionState || SelectionState->Component.Get() != Component) return Empty;
		auto& Elements = SelectionState->Elements;
		std::erase_if(Elements, [Component](const auto& Element) { return !IsCurrentElement(Component, Element); });
		return Elements;
	}

	auto FComponentElementSelection::Synchronize() -> void
	{
		if (!Context.GetSelectedComponent()) Clear();
		else (void)GetElements();
	}
}
