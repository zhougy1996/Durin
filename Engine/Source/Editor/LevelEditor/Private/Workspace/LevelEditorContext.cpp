#include "Workspace/LevelEditorContext.h"
#include "Workspace/LevelEditorSelectionState.h"
#include "DObject/Package.h"
#include "DObject/ObjectLifecycle.h"

#include "Engine/World.h"
#include "Engine/Level.h"
#include "Components/ActorComponent.h"
#include "Components/SplineComponent.h"
#include "Engine/Actor.h"
#include "Editor/EditorEngine.h"
#include "Actors/EditorActorSubsystem.h"

namespace Durin::LevelEditor
{
	namespace
	{
		auto IsCurrentElement(DActorComponent* Component, const FEditorSubElementSelection& Element) -> bool
		{
			if (!Component || !Element.IsValid()) return false;
			const auto* Spline = Cast<DSplineComponent>(Component);
			if (!Spline) return true;
			const uint32 Count = Element.Kind == EEditorSubElementKind::Segment
				? Spline->GetNumSplineSegments() : Spline->GetNumSplinePoints();
			return static_cast<uint32>(Element.Index) < Count;
		}
	}

	auto FLevelEditorContext::GetActorEditor() const -> DEditorActorSubsystem*
	{
		return EditorHost ? EditorHost->GetEditorSubsystem<DEditorActorSubsystem>() : nullptr;
	}
	auto FLevelEditorContext::Synchronize(DWorld* CurrentWorld) -> void
	{
		DLevel* CurrentLevel = CurrentWorld ? CurrentWorld->GetCurrentLevel() : nullptr;
		if (World != CurrentWorld || Level != CurrentLevel)
		{
            ScriptEditPolicy.reset();
			World = CurrentWorld;
			Level = CurrentLevel;
            if (IsValid(EditorHost) && IsValid(Level))
                ScriptEditPolicy = std::make_unique<FEditorScriptTargetPolicyRegistration>(*EditorHost, *Level, [this] {
                    if (!IsValid(EditorHost) || !IsValid(Level) || !IsValid(World) || Level->GetWorld() != World
                        || World->GetCurrentLevel() != Level) return EEditorScriptTargetAccess::Unavailable;
                    return bReadOnly || !EditorHost->GetCapabilities().bEditWorld || !EditorHost->CanTransact() ? EEditorScriptTargetAccess::ReadOnly : EEditorScriptTargetAccess::Writable;
                });
			ClearSelection();
			return;
		}

		std::erase_if(SelectedActors, [this](const TObjectPtr<AActor>& Actor) { return !Actor || World == nullptr || !World->ContainsActor(Actor.Get()); });
		if (!SelectedActors.empty() && !IsActorSelected(PrimarySelectedActor.Get()))
		{
			PrimarySelectedActor = SelectedActors.empty() ? nullptr : SelectedActors.back();
		}
		else if (SelectedActors.empty()) PrimarySelectedActor = nullptr;
		if (SelectionAnchor && (World == nullptr || !World->ContainsActor(SelectionAnchor.Get()))) SelectionAnchor = nullptr;
		AActor* Primary = PrimarySelectedActor.Get();
		if (!Primary || !SelectedComponent || !Primary->OwnsComponent(SelectedComponent.Get()))
		{
			SelectedComponent = nullptr;
		}
		if (!SelectedComponent) ClearSubElementSelection();
		else (void)GetSelectedSubElements();
	}

	auto FLevelEditorContext::SelectActor(AActor* Actor) -> void
	{
		ClearSelection();
		if (World != nullptr && World->ContainsActor(Actor))
		{
			SelectedActors.emplace_back(Actor);
			PrimarySelectedActor = Actor;
			SelectionAnchor = Actor;
		}
	}

	auto FLevelEditorContext::ToggleActorSelection(AActor* Actor) -> void
	{
		if (World == nullptr || !World->ContainsActor(Actor)) return;
		const auto It = std::ranges::find_if(SelectedActors, [Actor](const TObjectPtr<AActor>& Entry) { return Entry.Get() == Actor; });
		if (It == SelectedActors.end())
		{
			SelectedActors.emplace_back(Actor);
			PrimarySelectedActor = Actor;
		}
		else
		{
			SelectedActors.erase(It);
			if (PrimarySelectedActor.Get() == Actor) PrimarySelectedActor = SelectedActors.empty() ? nullptr : SelectedActors.back();
		}
		SelectionAnchor = Actor;
		SelectComponent(nullptr);
	}

	auto FLevelEditorContext::SelectActorRange(AActor* Actor, const std::vector<AActor*>& VisibleActors) -> void
	{
		if (World == nullptr || !World->ContainsActor(Actor)) return;
		AActor* Anchor = SelectionAnchor.Get();
		auto First = std::ranges::find(VisibleActors, Anchor);
		auto Last = std::ranges::find(VisibleActors, Actor);
		if (First == VisibleActors.end() || Last == VisibleActors.end())
		{
			SelectActor(Actor);
			return;
		}
		if (First > Last) std::swap(First, Last);
		std::vector<AActor*> Range(First, Last + 1);
		SetSelectedActors(Range, Actor);
	}

	auto FLevelEditorContext::SetSelectedActors(const std::vector<AActor*>& Actors, AActor* PrimaryActor) -> void
	{
		SelectedActors.clear();
		for (AActor* Actor : Actors)
		{
			if (World && World->ContainsActor(Actor) && !IsActorSelected(Actor)) SelectedActors.emplace_back(Actor);
		}
		PrimarySelectedActor = IsActorSelected(PrimaryActor) ? PrimaryActor : (SelectedActors.empty() ? nullptr : SelectedActors.back().Get());
		SelectionAnchor = PrimarySelectedActor;
		SelectComponent(nullptr);
	}

	auto FLevelEditorContext::ClearSelection() -> void
	{
		SelectedActors.clear();
		PrimarySelectedActor = nullptr;
		SelectionAnchor = nullptr;
		SelectedComponent = nullptr;
		ClearSubElementSelection();
	}

	auto FLevelEditorContext::SelectComponent(DActorComponent* Component) -> void
	{
		AActor* Primary = PrimarySelectedActor.Get();
		DActorComponent* Resolved = Primary && Component && Primary->OwnsComponent(Component) ? Component : nullptr;
		if (SelectedComponent.Get() != Resolved) ClearSubElementSelection();
		SelectedComponent = Resolved;
	}

	auto FLevelEditorContext::ModifySubElementSelection() -> void
	{
		if (!SelectionState)
			SelectionState = NewObject<DLevelEditorSelectionState>(GetTransientPackage(), NAME_None,
				EObjectFlags::Transactional | EObjectFlags::Transient);
		if (GUndo) SelectionState->Modify(false);
	}

	auto FLevelEditorContext::ClearSubElementSelection() -> void
	{
		if (!SelectionState || SelectionState->Elements.empty()) return;
		ModifySubElementSelection();
		SelectionState->Elements.clear();
		SelectionState->Component = nullptr;
	}

	auto FLevelEditorContext::SelectSubElement(DActorComponent* Component, const FEditorSubElementSelection& Element) -> void
	{
		SelectComponent(Component);
		if (!IsCurrentElement(SelectedComponent.Get(), Element)) return;
		ModifySubElementSelection();
		SelectionState->Component = Component;
		SelectionState->Elements = {Element};
	}

	auto FLevelEditorContext::ToggleSubElement(DActorComponent* Component, const FEditorSubElementSelection& Element) -> void
	{
		SelectComponent(Component);
		if (!IsCurrentElement(SelectedComponent.Get(), Element)) return;
		ModifySubElementSelection();
		if (SelectionState->Component.Get() != Component) SelectionState->Elements.clear();
		SelectionState->Component = Component;
		auto& Elements = SelectionState->Elements;
		const auto It = std::ranges::find(Elements, Element);
		if (It == Elements.end()) Elements.push_back(Element);
		else Elements.erase(It);
	}

	auto FLevelEditorContext::GetSelectedSubElement() const -> const FEditorSubElementSelection&
	{
		static const FEditorSubElementSelection Empty;
		const auto& Elements = GetSelectedSubElements();
		return Elements.empty() ? Empty : Elements.back();
	}

	auto FLevelEditorContext::GetSelectedSubElements() const -> const std::vector<FEditorSubElementSelection>&
	{
		static const std::vector<FEditorSubElementSelection> Empty;
		if (!SelectionState || SelectionState->Component.Get() != SelectedComponent.Get()) return Empty;
		auto& Elements = SelectionState->Elements;
		std::erase_if(Elements, [this](const auto& Element) { return !IsCurrentElement(SelectedComponent.Get(), Element); });
		return Elements;
	}

	auto FLevelEditorContext::IsSubElementSelected(const FEditorSubElementSelection& Element) const -> bool
	{
		return std::ranges::contains(GetSelectedSubElements(), Element);
	}

	auto FLevelEditorContext::IsActorSelected(const AActor* Actor) const -> bool
	{
		return Actor && std::ranges::contains(SelectedActors, Actor, [](const TObjectPtr<AActor>& Entry) { return Entry.Get(); });
	}

} // namespace Durin::LevelEditor
