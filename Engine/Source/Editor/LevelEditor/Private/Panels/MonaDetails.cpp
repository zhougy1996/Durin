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

	auto FMonaDetails::CreateStyleSet() -> std::shared_ptr<const FMonaStyleSet>
	{
		FMonaStyles Styles;
		Styles.Heading.Text.FontSize = 21;
		Styles.Heading.Padding = 14;
		Styles.Caption.Text.Foreground = 0xffe6c087;
		Styles.Caption.Padding = 12;
		return FMonaStyleSet::Create(std::move(Styles));
	}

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
		Mona::FMonaApplication::Get().SetSurfaceStyleSet(Panel, CreateStyleSet());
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
		else if (Phase == EMonaEdit::Preview || Phase == EMonaEdit::PreviewText)
		{
			const bool Accepted = IsCurrent() && (Phase == EMonaEdit::PreviewText
				? Binding->Preview(Value, Error) : Binding->PreviewSlider(Value, Error));
			if (!Accepted || !IsCurrent() || Active != Binding)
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

	auto MakeMonaNumber(std::string_view Label, const PropertyEditor::FNumericPropertyEdit& Binding) -> FMonaNumber
	{
		const auto Params = Binding.GetParameters();
		return {.Minimum = Params.Minimum, .Maximum = Params.Maximum, .Step = Params.Step, .Precision = Params.Precision,
			.Caption = std::string(Label), .Units = std::string(Params.Units),
			.bInteger = Binding.IsInteger()};
	}

	auto FMonaDetails::MakeValueWidget(DSceneComponent& Owner, const PropertyEditor::FRetainedPropertyRow& Row)
		-> std::shared_ptr<MWidget>
	{
		using namespace PropertyEditor;
		const auto Weak = weak_from_this();
		const auto Version = Generation;
		auto Submit = [Weak, Version](const auto& Binding, auto Proposal) {
			auto Self = Weak.lock();
			if (!Self || Version != Self->Generation || !Self->IsCurrent() || !Self->Settle(true)
				|| !Self->Prepare() || !Self->IsCurrent() || Version != Self->Generation) return;
			std::string Error;
			if (!Binding->Submit(Proposal, Error)) Self->Editor.ReportEditError(std::move(Error));
		};
		return std::visit([&]<typename T>(const std::shared_ptr<T>& Binding) -> std::shared_ptr<MWidget> {
			const auto Value = Binding->Read();
			if (!Value || !Binding->IsEditable())
			{
				auto Line = std::make_shared<MHorizontalBox>();
				Line->AddChild(std::make_shared<MLabel>(Row.Label));
				auto Label = std::make_shared<MLabel>("unavailable");
				Line->AddChild(Label, FMonaBoxSize::Fill());
				auto Display = [Label, Binding](auto Current) {
					std::string Text;
					if constexpr (std::is_same_v<T, FNumericPropertyEdit>)
					{
						const auto Params = Binding->GetParameters();
						Text = std::format("{:.{}f}", Current, Params.Precision);
						if (!Params.Units.empty()) Text += std::format(" {}", Params.Units);
					}
					else if constexpr (std::is_same_v<T, FBoolPropertyEdit>) Text = Current ? "On" : "Off";
					else Text = Binding->Display(Current);
					Label->SetText(Text + " (read only)");
				};
				if (Value) Display(*Value);
				Rows.Add(Owner, Binding, Value, std::move(Display));
				return Line;
			}
			if constexpr (std::is_same_v<T, FNumericPropertyEdit>)
			{
				auto Control = MNumericDrag::Create(*Value, MakeMonaNumber(Row.Label, *Binding),
					[Weak, Version, Binding](EMonaEdit Phase, double Next) -> std::optional<double> {
						if (auto Self = Weak.lock(); Self && Version == Self->Generation)
							return Self->Edit(Binding, Phase, Next);
						return {};
					});
				Rows.Add(Owner, Binding, Value, [Control](double Current) { Control->SetNumber(Current); });
				return Control;
			}
			else if constexpr (std::is_same_v<T, FBoolPropertyEdit>)
			{
				auto Control = MCheckBox::Create(Row.Label, *Value,
					[Submit, Binding](bool Next) { Submit(Binding, Next); });
				Rows.Add(Owner, Binding, Value, [Control](bool Current) { Control->SetChecked(Current); });
				return Control;
			}
			else
			{
				std::vector<std::string> Labels;
				for (const auto& Option : Binding->GetOptions()) Labels.push_back(Option.Label);
				auto Control = MComboBox::Create(Row.Label, std::move(Labels),
					[Submit, Binding](size_t Index) { Submit(Binding, Binding->GetOptions()[Index].Value); });
				auto Display = [Control, Binding](FPropertyEnumValue Current) {
					const auto Index = Binding->IndexOf(Current);
					if (Index) Control->SetSelection(Index);
					else Control->SetSelection({}, Binding->Display(Current));
				};
				Display(*Value);
				Rows.Add(Owner, Binding, Value, std::move(Display));
				return Control;
			}
		}, Row.Binding);
	}

	auto FMonaDetails::Build(DSceneComponent* Target) -> std::shared_ptr<MScrollBox>
	{
		auto Form = std::make_shared<MScrollBox>();
		Form->AddChild(std::make_shared<MLabel>(Target ? Target->GetName() : "Component details", &FMonaStyles::Heading));
		if (!bWritable)
		{
			Form->AddChild(std::make_shared<MLabel>(Target ? "Read-only component" : "Select one scene component in Details.", &FMonaStyles::Caption));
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
				Form->AddChild(std::make_shared<MLabel>(std::move(Heading), &FMonaStyles::Caption));
			}
			Form->AddChild(MakeValueWidget(*Target, Row));
		}
		Form->AddChild(std::make_shared<MLabel>("Click to type or drag   ·   Esc to cancel", &FMonaStyles::Caption));
		for (bool bRedo : {false, true})
			Form->AddChild(MButton::Create(bRedo ? "Redo" : "Undo", [Weak, Version, bRedo] {
				if (auto Self = Weak.lock(); Self && Version == Self->Generation)
					Self->Replay(bRedo);
			}));
		return Form;
	}
}
