#include "Panels/MonaDetails.h"

#include "Components/CameraComponent.h"
#include "DObject/ObjectDelegates.h"
#include "DObject/Property.h"
#include "DObject/PropertyChange.h"
#include "Engine/Actor.h"
#include "ILevelEditor.h"
#include "LevelEditorSelectionSet.h"
#include "Mona.h"
#include "MonaImGui.h"
#include "PropertyEditor/ComponentNumberEdit.h"
#include "Shader/ShaderData.h"
#include "Shader/ShaderMapPreparation.h"
#include "Transactions/Transactor.h"
#include "Viewport/ViewportClosePolicy.h"

namespace Durin::LevelEditor
{
	auto FMonaDetailRows::Add(DObject& Owner, const std::shared_ptr<FBinding>& Binding,
		const std::shared_ptr<MNumericDrag>& Control) -> void
	{
		ByOwner.emplace(&Owner, FRow{Binding, Control, Control->GetNumber()});
	}

	auto FMonaDetailRows::Clear() -> void
	{
		Pending.clear();
		ByOwner.clear();
		bAll = false;
	}

	auto FMonaDetailRows::Invalidate(DObject& Owner, const FPropertyChangedEvent& Event) -> void
	{
		if (bAll) return;
		const auto [First, Last] = ByOwner.equal_range(&Owner);
		if (First == Last) return;
		// Only plain member and member.leaf writes identify a safe subset.
		const auto Path = Event.Path;
		const bool bMember = Event.MemberProperty == Event.LeafProperty;
		if (Event.Origin != EPropertyChangeOrigin::Edit || !Event.MemberProperty || !Event.LeafProperty
			|| (Event.ChangeType != EPropertyChangeType::ValueSet && Event.ChangeType != EPropertyChangeType::Interactive)
			|| Path.size() != (bMember ? 1u : 2u) || Path.front().Property != Event.MemberProperty
			|| Path.back().Property != Event.LeafProperty || Path.front().Selector != EPropertyPathSelector::None
			|| Path.back().Selector != EPropertyPathSelector::None)
			return InvalidateAll();

		bool bMatched = false;
		for (auto It = First; It != Last; ++It)
		{
			auto& Row = It->second;
			if (Row.Binding->GetMemberProperty() != Event.MemberProperty
				|| (!bMember && Row.Binding->GetLeaf() != Event.LeafProperty)) continue;
			bMatched = true;
			if (!std::exchange(Row.bDirty, true)) Pending.push_back(&Row);
		}
		if (!bMatched) InvalidateAll();
	}

	auto FMonaDetailRows::Refresh(const DSceneComponent* LiveOwner) -> bool
	{
		auto Update = [](FRow& Row) {
			Row.bDirty = false;
			const auto Value = Row.Binding->Read();
			if (!Value) return false;
			Row.LastValue = *Value;
			Row.Control->SetNumber(Row.LastValue);
			return true;
		};
		bool bValid = true;
		if (std::exchange(bAll, false))
		{
			for (auto& [Owner, Row] : ByOwner) bValid &= Update(Row);
		}
		else
		{
			// Direct component setters (including gizmos) can bypass property notifications.
			if (LiveOwner)
			{
				const auto [First, Last] = ByOwner.equal_range(LiveOwner);
				for (auto It = First; It != Last; ++It)
				{
					auto& Row = It->second;
					if (!Row.bDirty && !Row.Binding->MatchesValue(*LiveOwner, Row.LastValue))
						bValid &= Update(Row);
				}
			}
			for (auto* Row : Pending) bValid &= Update(*Row);
		}
		Pending.clear();
		return bValid;
	}

	FMonaDetails::~FMonaDetails() { Close(); }

	auto FMonaDetails::Open(DTransactor& History) -> void
	{
		if (auto Existing = Window.lock(); Existing && Existing->IsRetainedSurface())
		{
			if (Existing->IsMinimized()) Existing->RestoreWindow();
			Existing->GetNativeWindow()->Focus();
			return;
		}
		Close();
		auto Owner = MonaImGui::GetWindowForViewport(ImGui::GetMainViewport()->ID);
		auto Panel = std::make_shared<MWindow>();
		Panel->SetTitle("Mona Details");
		Panel->ReshapeWindow({180, 140}, {380, 480});
		if (!Owner || !Mona::FMonaApplication::Get().AddNativeWindow(Panel,
			[](FShaderMapBase& Map, std::span<const FShaderType* const> Types) {
				return static_cast<bool>(InitializeShaderMapFromTypesSync(Map, Types,
					FShaderCompileOptions(GetRuntimeShaderTarget())));
			}))
		{
			Editor.ReportEditError("Could not create the Mona Details surface.");
			return;
		}
		Owner->AddChildWindow(Panel);
		Attach(Panel, History);
	}

	auto FMonaDetails::Attach(const std::shared_ptr<MWindow>& Panel, DTransactor& History) -> void
	{
		Window = Panel;
		const auto Weak = weak_from_this();
		Panel->SetCloseRequestHandler([Weak] {
			if (auto Self = Weak.lock(); Self && Self->Settle(false)) Self->Close();
		});
		PropertyChanged = OnObjectPropertyChanged().AddLambda([Weak](DObject& Object, const auto& Event) {
			if (auto Self = Weak.lock(); Self && Self->Selection.Get() == &Object) Self->Rows.Invalidate(Object, Event);
		});
		Transactions = &History;
		auto Changed = [Weak](const FTransactionContext&, bool Success) {
			if (auto Self = Weak.lock(); Self && Success) Self->Rows.InvalidateAll();
		};
		Undo = History.OnUndo().AddLambda(Changed);
		Redo = History.OnRedo().AddLambda(Changed);
		Refresh();
	}

	auto FMonaDetails::Close() -> void
	{
		Settle(false);
		if (PropertyChanged.IsValid()) OnObjectPropertyChanged().Remove(PropertyChanged);
		PropertyChanged.Reset();
		if (auto* History = Transactions.Get())
		{
			History->OnUndo().Remove(Undo);
			History->OnRedo().Remove(Redo);
		}
		Transactions.Reset();
		if (auto Panel = Window.lock(); Panel && Panel->IsRetainedSurface())
		{
			Panel->SetCloseRequestHandler({});
			if (Panel->GetNativeWindow()) Panel->RequestDestroyWindow();
			else Panel->SetContent(nullptr);
		}
		Window.reset();
		Selection.Reset();
		Rows.Clear();
		bRebuild = true;
		++Generation;
	}

	auto FMonaDetails::Selected() const -> DSceneComponent*
	{
		const auto* Set = Editor.GetSelectionSet();
		if (!Set || Set->GetSelectedActors().size() != 1) return nullptr;
		auto* Actor = Set->GetPrimarySelectedActor();
		auto* Component = Cast<DSceneComponent>(Set->GetSelectedComponent());
		return Actor && !Actor->IsPendingKill() && Component && !Component->IsPendingKill()
			&& !Component->IsBeingDestroyed() && Actor->OwnsComponent(Component) ? Component : nullptr;
	}

	auto FMonaDetails::CanEdit(DSceneComponent* Target) const -> bool
	{
		return Target && !Editor.IsReadOnly() && Target->GetCreationMethod() != EComponentCreationMethod::Generated;
	}

	auto FMonaDetails::IsCurrent() const -> bool
	{
		auto* Target = Selection.Get();
		return CanEdit(Target) && Target == Selected();
	}

	auto FMonaDetails::Settle(bool bCommit) -> bool
	{
		if (!Active) return true;
		auto Binding = std::exchange(Active, {});
		++Generation;
		bRebuild = true;
		std::string Error;
		if (Binding->Finish(bCommit && IsCurrent(), Error)) return true;
		Editor.ReportEditError(std::move(Error));
		return false;
	}

	auto FMonaDetails::Refresh() -> void
	{
		auto Panel = Window.lock();
		if (!Panel || !Panel->IsRetainedSurface()) return;
		auto* Target = Selected();
		if (bRebuild || Selection.Get() != Target || bWritable != CanEdit(Target))
		{
			if (!Settle(false)) return;
			++Generation;
			Rows.Clear();
			Target = Selected();
			Selection = Target;
			bWritable = CanEdit(Target);
			bRebuild = false;
			Panel->SetContent(Build(Target));
		}
		else if (!Rows.Refresh(Target)) bRebuild = true;
	}

	auto FMonaDetails::Edit(const std::shared_ptr<FBinding>& Binding, EMonaEdit Phase, double Value)
		-> std::optional<double>
	{
		std::string Error;
		if (Phase == EMonaEdit::Begin)
		{
			if (Active || !IsCurrent() || !Prepare() || !IsCurrent() || Binding->Read() != Value) return {};
			if (!Binding->Begin(Error))
			{
				Editor.ReportEditError(std::move(Error));
				return {};
			}
			Active = Binding;
		}
		else if (Active != Binding) return {};
		else if (Phase == EMonaEdit::Preview)
		{
			if (!IsCurrent() || !Binding->Preview(Value, Error) || !IsCurrent() || Active != Binding)
			{
				Settle(false);
				if (!Error.empty()) Editor.ReportEditError(std::move(Error));
				return {};
			}
		}
		else
		{
			Active.reset();
			Binding->Finish(Phase == EMonaEdit::Commit && IsCurrent(), Error);
		}
		if (!Error.empty())
		{
			Editor.ReportEditError(std::move(Error));
			return {};
		}
		return Binding->Read();
	}

	auto FMonaDetails::Build(DSceneComponent* Target) -> std::shared_ptr<MScrollBox>
	{
		auto Form = std::make_shared<MScrollBox>();
		FMonaStyle Title;
		Title.FontSize = 21;
		Title.Padding = 14;
		FMonaStyle Caption;
		Caption.Foreground = 0xffe6c087;
		Caption.Padding = 12;
		Form->AddChild(std::make_shared<MLabel>(Target ? Target->GetName() : "Component details", Title));
		if (!bWritable)
		{
			Form->AddChild(std::make_shared<MLabel>(Target ? "Read-only component" : "Select one scene component in Details.", Caption));
			return Form;
		}

		const auto Weak = weak_from_this();
		const auto Version = Generation;
		using PropertyEditor::EComponentNumber;
		auto Add = [&](EComponentNumber Field, std::string Label) {
			auto Binding = std::make_shared<FBinding>(*Target, Field);
			const auto Value = Binding->Read();
			if (!Value)
			{
				Form->AddChild(std::make_shared<MLabel>(Label + "unavailable", Caption));
				return;
			}
			FMonaNumber Format{.Step = 0.1, .Precision = 3, .Caption = std::move(Label)};
			if (Field == EComponentNumber::FieldOfView)
			{
				const auto& Meta = Binding->GetLeaf()->GetTypedMetadata();
				Format.Minimum = Meta.ClampMin.Float;
				Format.Maximum = Meta.ClampMax.Float;
				Format.Step = Meta.Step.Float;
				Format.Precision = Meta.Precision;
				Format.Units = " deg";
			}
			auto Control = std::make_shared<MNumericDrag>(*Value, std::move(Format),
				[Weak, Version, Binding](EMonaEdit Phase, double Next) -> std::optional<double> {
					if (auto Self = Weak.lock(); Self && Version == Self->Generation)
						return Self->Edit(Binding, Phase, Next);
					return {};
				});
			Rows.Add(*Target, Binding, Control);
			Form->AddChild(Control);
		};
		Form->AddChild(std::make_shared<MLabel>("Transform   /   Relative location", Caption));
		Add(EComponentNumber::X, "X     ");
		Add(EComponentNumber::Y, "Y     ");
		Add(EComponentNumber::Z, "Z     ");
		if (Cast<DCameraComponent>(Target))
		{
			Form->AddChild(std::make_shared<MLabel>("Camera   /   Projection", Caption));
			Add(EComponentNumber::FieldOfView, "Field of view     ");
		}
		Form->AddChild(std::make_shared<MLabel>("Drag or use arrows   ·   Esc to cancel", Caption));
		for (bool bRedo : {false, true})
			Form->AddChild(std::make_shared<MButton>(bRedo ? "Redo" : "Undo", [Weak, Version, bRedo] {
				if (auto Self = Weak.lock(); Self && Version == Self->Generation)
					Self->Replay(bRedo);
			}));
		return Form;
	}
}
