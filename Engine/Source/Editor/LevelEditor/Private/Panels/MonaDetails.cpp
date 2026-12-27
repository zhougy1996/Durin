#include "Panels/MonaDetails.h"

#include "Components/SceneComponent.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Widgets/EditorRenameDialog.h"
#include "LevelEditorSelectionSet.h"
#include "ILevelEditor.h"
#include "Panels/DetailsPanelTargeting.h"
#include "Mona.h"
#include "Panels/MonaPanelWindow.h"

namespace Durin::LevelEditor
{
	namespace
	{
		class MComponentPicker final : public MHorizontalBox
		{
		public:
			std::function<void()> Rename;
			std::weak_ptr<MComboBox> PendingFocus;

			auto HasDynamicChildren() const -> bool override { return true; }
			auto UpdateChildrenAfterLayout() -> void override
			{
				if (auto Picker = PendingFocus.lock()) Picker->RequestFocus();
				PendingFocus.reset();
			}

			auto OnInput(const FMonaInput& Event) -> FMonaReply override
			{
				if (!Rename || Event.Type != EMonaInput::KeyDown || Event.Key != EKey::F2 || Event.Mods != EKeyModFlags::None) return {};
				Rename();
				return {true};
			}
		};
	}

	FMonaDetails::~FMonaDetails() { Close(); }

	auto FMonaDetails::Open(DTransactor& History, std::function<bool()> Activate) -> void
	{
		if (auto Existing = Window.lock(); Existing && Existing->IsRetainedSurface())
		{
			if (Existing->IsMinimized()) Existing->RestoreWindow();
			Existing->GetNativeWindow()->Focus();
			return;
		}
		Close();
		auto Panel = CreateMonaPanelWindow("Mona Details", {380, 480}, std::move(Activate));
		if (!Panel)
		{
			Editor.ReportEditError("Could not create the Mona Details surface.");
			return;
		}
		Attach(Panel, History);
	}

	auto FMonaDetails::Attach(const std::shared_ptr<MWindow>& Panel, DTransactor& History) -> void
	{
		if (!Panel || View || !Panel->IsRetainedSurface()) return;
		if (!Panel->SetContent(Content(History))) return Close();
		Window = Panel;
		const auto Weak = weak_from_this();
		Panel->SetCloseRequestHandler([Weak] {
			if (auto Self = Weak.lock(); Self && Self->Settle(false)) Self->Close();
		});
	}

	auto FMonaDetails::Focus() -> void
	{
		if (View) View->FocusSearch();
	}

	auto FMonaDetails::Content(DTransactor& History) -> std::shared_ptr<MWidget>
	{
		if (!View)
		{
			const auto Weak = weak_from_this();
			View = CreateDetailView({
				.bIncludeTransient = false,
				.Project = Layout,
				.IsReadOnly = [Weak] { auto Self = Weak.lock(); return !Self || Self->Selection.bReadOnly; },
				.IsCurrent = [Weak] { auto Self = Weak.lock(); return Self && Self->IsSelectionCurrent(); },
				.PrepareWrite = [Weak] { auto Self = Weak.lock(); return Self && Self->Prepare(); },
				.ReportError = [Weak](std::string Error) {
					if (auto Self = Weak.lock()) Self->Editor.ReportEditError(std::move(Error));
				},
				.BuildHeader = [Weak](const auto& Header) {
					auto Self = Weak.lock();
					return Self ? Self->BuildHeader(Header) : FDetailsViewHeader{};
				},
				.CreateHostContext = [Weak]() -> std::shared_ptr<IDetailHostContext> {
					auto Self = Weak.lock();
					return Self ? std::make_shared<FLevelDetailHostContext>(Self->Editor) : nullptr;
				},
				.History = &History,
				.Commands = &Commands
			});
		}
		return View->AsWidget();
	}

	auto FMonaDetails::Refresh() -> void
	{
		auto Current = View;
		if (!Current) return;
		auto Next = Selected();
		if (Locked && Next.Actor.IsNull())
		{
			Locked.reset();
			Next = Selected();
		}
		if (Next != Selection || !IsHeaderCurrent())
		{
			Selection = std::move(Next);
			std::vector<DObject*> Objects;
			if (auto* Target = Selection.InspectedObject()) Objects.push_back(Target);
			for (const auto& Key : Selection.Actors)
				if (Key != Selection.Actor) Objects.push_back(Key.ResolveObjectPtr());
			Current->SetObjects(Objects, true);
		}
		Current->Tick();
		if (!Context.RenameDialog) Renaming = {};
	}

	auto FMonaDetails::Settle(bool bCommit) -> bool
	{
		auto Current = View;
		return !Current || Current->FinishActiveEdit(bCommit);
	}

	auto FMonaDetails::Close() -> void
	{
		if (auto Old = std::exchange(View, {})) Old->Close();
		if (auto Panel = Window.lock(); Panel && Panel->IsRetainedSurface())
		{
			Panel->SetCloseRequestHandler({});
			if (Panel->GetNativeWindow()) Panel->RequestDestroyWindow();
			else Panel->SetContent(nullptr);
		}
		Window.reset();
		CurrentHeader.reset();
		Selection = {};
		Renaming = {};
		Locked.reset();
		Components.clear();
	}

	auto FMonaDetails::Selected() const -> DetailsPanelTargeting::FTarget
	{
		auto Target = DetailsPanelTargeting::ResolveTarget(Editor.GetSelectionSet(), Editor.IsReadOnly(), Locked ? &*Locked : nullptr);
		if (Target.bMultiple) Target.Component = {};
		return Target;
	}

	auto FMonaDetails::IsHeaderCurrent() -> bool
	{
		auto* Actor = Selection.Actor.ResolveObjectPtr();
		if (!Actor) return Selection.Actor.IsNull();
		if (Selection.bMultiple) return true;
		if (ActorLabel != Actor->GetActorLabel()) return false;
		const auto CurrentRevision = DetailsPanelTargeting::GetComponentRevision(*Actor);
		if (CurrentRevision == ComponentRevision) return true;
		size_t Index = 0;
		for (const auto& Entry : Actor->GetComponents())
		{
			auto* Component = Entry.Get();
			if (!DetailsPanelTargeting::IsLiveComponent(Component)) continue;
			if (Index == Components.size() || Components[Index].Key.ResolveObjectPtr() != Component
				|| Components[Index].Name != Component->GetFName()) return false;
			++Index;
		}
		if (Index != Components.size()) return false;
		ComponentRevision = CurrentRevision;
		return true;
	}

	auto FMonaDetails::ChooseComponent(size_t Index) -> void
	{
		const auto Previous = Selection;
		const auto Key = Index ? Components[Index - 1].Key : TObjectKey<DActorComponent>{};
		if (Selected() != Previous || !IsHeaderCurrent() || !Settle(false)) return;
		const auto Parent = CurrentHeader.lock();
		if (!Parent || !Prepare() || Parent != CurrentHeader.lock() || Selected() != Previous) return;
		auto* Actor = Previous.Actor.ResolveObjectPtr();
		auto* Component = Key.ResolveObjectPtr();
		if (!Actor || (Index && (!Component || !DetailsPanelTargeting::ResolveSelectedComponent(Actor, Component)))) return;
		if (Locked) Locked->Component = Key;
		else if (auto* Set = Editor.GetMutableSelectionSet()) Set->SelectComponent(Component);
	}

	auto FMonaDetails::BuildHeader(const std::shared_ptr<MVerticalBox>& Header) -> FDetailsViewHeader
	{
		CurrentHeader = Header;
		Components.clear();
		auto* Actor = Selection.Actor.ResolveObjectPtr();
		if (!Actor)
		{
			Header->AddChild(std::make_shared<MLabel>("Select an actor in the Outliner or viewport.", &FMonaStyles::Caption));
			return {};
		}

		const auto Weak = weak_from_this();
		ActorLabel = Selection.bMultiple ? std::format("{} actors selected", Selection.Actors.size()) : Actor->GetActorLabel();
		Header->AddChild(std::make_shared<MEllipsisLabel>(ActorLabel, &FMonaStyles::Heading), {}, {.Padding = {6, 2, 6, 2}});
		if (Locked)
		{
			auto Unlock = MButton::Create("Unlock Details", [Weak, Parent = CurrentHeader] {
				auto Self = Weak.lock();
				if (!Self || !Self->View || Parent.lock() != Self->CurrentHeader.lock() || !Self->Settle(false)) return;
				Self->Locked.reset();
				Self->View->ForceRefresh();
			});
			Unlock->SetName("UnlockDetails");
			Header->AddChild(Unlock);
		}
		ComponentRevision = DetailsPanelTargeting::GetComponentRevision(*Actor);
		std::vector<std::string> Labels{"Actor"};
		size_t SelectedIndex = 0;
		for (const auto& Entry : Actor->GetComponents())
		{
			if (Selection.bMultiple) break;
			auto* Component = Entry.Get();
			if (!DetailsPanelTargeting::IsLiveComponent(Component)) continue;
			Components.push_back({TObjectKey(Component), Component->GetFName()});
			Labels.push_back(Component->GetName());
			if (Components.back().Key == Selection.Component) SelectedIndex = Components.size();
		}
		if (!Components.empty())
		{
			auto Picker = MComboBox::Create("Inspect", std::move(Labels), [Weak, Parent = CurrentHeader](size_t Index) {
				if (auto Self = Weak.lock(); Self && Self->View && Parent.lock() == Self->CurrentHeader.lock()) Self->ChooseComponent(Index);
			});
			Picker->SetSelection(SelectedIndex);
			auto Row = std::make_shared<MComponentPicker>();
			Row->AddChild(Picker, FMonaBoxSize::Fill());
			const FLevelRenameTarget Target{TObjectKey(Context.GetLevel()), Selection.Actor, Selection.Component};
			if (SelectedIndex && !Selection.bReadOnly && Target.CurrentName(Context))
			{
				// A successful rename replaces the header before the modal can restore its old focus.
				if (!Context.RenameDialog && Renaming == Target.Component) Row->PendingFocus = Picker;
				Row->Rename = [Weak, Parent = CurrentHeader, Target] {
					auto Self = Weak.lock();
					if (!Self || !Self->View || Parent.lock() != Self->CurrentHeader.lock()
						|| !Self->IsSelectionCurrent() || !Self->IsHeaderCurrent() || !Self->Settle(false)) return;
					if (FEditorRenameDialog::Open(Self->Context, Target)) Self->Renaming = Target.Component;
				};
				Row->AddChild(MButton::Create("Rename", Row->Rename), {}, {.Padding = {4, 0, 0, 0}});
			}
			Header->AddChild(Row, {}, {.Padding = {6, 0, 6, 4}});
		}
		FDetailsViewHeader Result{Selection.Actor, Actions};
		Result.ReferenceActions.SelectedActor = [Weak]() -> AActor* {
			auto Self = Weak.lock();
			auto* Set = Self ? Self->Editor.GetSelectionSet() : nullptr;
			return Set ? Set->GetPrimarySelectedActor() : nullptr;
		};
		if (!Locked) Result.ReferenceActions.LockDetails = [Weak, Parent = CurrentHeader] {
			auto Self = Weak.lock();
			if (!Self || !Self->View || Parent.lock() != Self->CurrentHeader.lock()
				|| !Self->Settle(false) || !Self->IsSelectionCurrent()) return;
			Self->Locked = Self->Selection;
			Self->View->ForceRefresh();
		};
		return Result;
	}
}
