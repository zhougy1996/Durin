#include "Panels/MonaDetails.h"

#include "Components/SceneComponent.h"
#include "DObject/ObjectDelegates.h"
#include "DObject/PropertyChange.h"
#include "ILevelEditor.h"
#include "Panels/DetailsPanelTargeting.h"
#include "Mona.h"
#include "MonaImGui.h"
#include "Shader/ShaderData.h"
#include "Shader/ShaderMapPreparation.h"
#include "Transactions/Transactor.h"
#include "Viewport/ViewportClosePolicy.h"

namespace Durin::LevelEditor
{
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
		return DetailsPanelTargeting::ResolveSelectedSceneComponent(Editor.GetSelectionSet());
	}

	auto FMonaDetails::CanEdit(DSceneComponent* Target) const -> bool
	{
		return DetailsPanelTargeting::CanEditComponent(Target, Editor.IsReadOnly());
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
		if (bRebuild || Selection.Get() != Target || bWritable != CanEdit(Target) || !Rows.Refresh(Target))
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
			if (!IsCurrent() || !Binding->PreviewSlider(Value, Error) || !IsCurrent() || Active != Binding)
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

	auto MakeMonaNumber(const PropertyEditor::FNumericPropertyRow& Row) -> FMonaNumber
	{
		return {.Minimum = Row.Minimum, .Maximum = Row.Maximum, .Step = Row.Step, .Precision = Row.Precision,
			.Caption = Row.Label + "     ", .Units = Row.Units.empty() ? "" : " " + std::string(Row.Units)};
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
		std::string_view Group;
		for (const auto& Row : Layout(*Target))
		{
			if (Group != Row.Group)
			{
				Group = Row.Group;
				auto Heading = Row.Group;
				std::ranges::replace(Heading, '|', '/');
				Form->AddChild(std::make_shared<MLabel>(std::move(Heading), Caption));
			}
			const auto& Binding = Row.Binding;
			const auto Value = Binding ? Binding->Read() : std::nullopt;
			auto Format = MakeMonaNumber(Row);
			if (!Value || !Binding->IsEditable())
			{
				auto Label = std::make_shared<MLabel>(Format.Caption + "unavailable", Caption);
				Form->AddChild(Label);
				auto Display = [Label, Format](double Current) {
					Label->SetText(Format.Caption + std::format("{:.{}f}", Current, Format.Precision) + Format.Units + " (read only)");
				};
				if (Value) Display(*Value);
				if (Binding) Rows.Add(*Target, Binding, Value, std::move(Display));
				continue;
			}
			auto Control = std::make_shared<MNumericDrag>(*Value, std::move(Format),
				[Weak, Version, Binding](EMonaEdit Phase, double Next) -> std::optional<double> {
					if (auto Self = Weak.lock(); Self && Version == Self->Generation)
						return Self->Edit(Binding, Phase, Next);
					return {};
				});
			Rows.Add(*Target, Binding, *Value, [Control](double Current) { Control->SetNumber(Current); });
			Form->AddChild(Control);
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
