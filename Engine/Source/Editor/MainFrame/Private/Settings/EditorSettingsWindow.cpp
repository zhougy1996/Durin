#include "Settings/EditorSettingsWindow.h"
#include "Framework/Application/SlateApplication.h"

#include "EditorSlider.h"
#include "EditorStyle.h"
#include "Engine/Engine.h"
#include "Framework/EditorDecision.h"
#include "Misc/Clipboard.h"
#include "Plugins/PluginResources.h"
#include "Project/Project.h"
#include "MainFrameButtons.h"
#include "Misc/StringHelper.h"
#include "PropertyEditor/MObjectReference.h"
#include "Settings/MainFrameSettings.h"
#include "Widgets/MControls.h"
#include "Widgets/MSearchBox.h"

namespace Durin::MainFrame
{
	namespace
	{
		auto Matches(const FEditorSettingsPage& Page, std::string_view Query) -> bool
		{
			const auto Text = Page.Label + " " + Page.Keywords + " " + Page.Description + (Page.bProject ? " project" : " editor");
			bool Include = false, Positive = false;
			while (!Query.empty())
			{
				const auto End = Query.find(',');
				auto Term = Query.substr(0, End);
				Query.remove_prefix(End == Query.npos ? Query.size() : End + 1);
				while (!Term.empty() && (Term.front() == ' ' || Term.front() == '\t')) Term.remove_prefix(1);
				while (!Term.empty() && (Term.back() == ' ' || Term.back() == '\t')) Term.remove_suffix(1);
				if (Term.empty() || Term == "-") continue;
				if (Term.front() == '-')
				{
					if (StringUtils::ContainsInsensitive(Text, Term.substr(1))) return false;
				}
				else
				{
					Positive = true;
					Include |= StringUtils::ContainsInsensitive(Text, Term);
				}
			}
			return !Positive || Include;
		}

		class MThemePreview final : public MLeafWidget
		{
		public:
			explicit MThemePreview(bool Light) : Colors(FEditorTheme::ForPreferences(Light, 1)) {}

		private:
			FEditorTheme Colors;
			auto ComputeDesiredSize() const -> FVector2f override { return {100, 76}; }
			auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
			{
				const auto Size = Bounds.Max - Bounds.Min;
				auto Box = [&](float Left, float Top, float Right, float Bottom, uint32 Color) {
					FMonaBrush::Rounded(Color, 2).Paint(Out,
						{Bounds.Min + FVector2f{Left * Size.x, Top * Size.y},
						 Bounds.Min + FVector2f{Right * Size.x, Bottom * Size.y}}, Clip);
				};
				Box(0, 0, 1, 1, Colors.Input);
				Box(.03f, .08f, .32f, .92f, Colors.Panel);
				Box(.05f, .19f, .30f, .36f, Colors.Selection);
				Box(.08f, .51f, .24f, .55f, Colors.Muted);
				Box(.08f, .70f, .20f, .74f, Colors.Muted);
				Box(.37f, .16f, .63f, .23f, Colors.Foreground);
				Box(.37f, .35f, .96f, .83f, Colors.Panel);
				Box(.41f, .48f, .88f, .53f, Colors.SecondaryText);
				Box(.41f, .66f, .71f, .71f, Colors.Muted);
			}
		};

		auto Display(FMainFrameSettings& Host) -> FEditorSettingsPage
		{
			auto Save = [&Host](const FMainFrameSettings& Next) {
				if (!Next.Save()) return false;
				Host = Next;
				ApplyDisplaySettings(Host, GEngine);
				return true;
			};
			return {"editor.display", "Display", "performance vsync vertical synchronization maximum fps frame rate limit unlimited foreground background tracy minimized",
				"Frame pacing for editor windows.", false,
				[&Host, Save](ISettingsForm& Form) {
					auto Edit = [&Host, Save](auto Setter) {
						return [&Host, Save, Setter](auto Value) {
							auto Next = Host;
							(Next.*Setter)(Value);
							return Save(Next);
						};
					};
					constexpr auto Max = std::numeric_limits<int32>::max();
					Form.Section("Foreground");
					Form.Toggle("Vertical synchronization (VSync)", Host.IsVSyncEnabled(), Edit(&FMainFrameSettings::SetVSyncEnabled));
					Form.Toggle("Limit frame rate", Host.IsFrameRateLimited(), Edit(&FMainFrameSettings::SetLimitFrameRate));
					if (Host.IsFrameRateLimited())
						Form.Number("Maximum FPS", Host.GetFrameRateLimit(),
							{.Min = 1, .Max = Max, .Integer = true, .Presets = {30, 60, 90, 120, 144}},
							Edit(&FMainFrameSettings::SetFrameRateLimit));
					else Form.Note("Unlimited foreground frame rate");
					Form.Section("Background");
					Form.Toggle("Reduce frame rate in background", Host.IsBackgroundFrameRateLimited(),
						Edit(&FMainFrameSettings::SetLimitBackgroundFrameRate));
					if (Host.IsBackgroundFrameRateLimited())
						Form.Number("Background maximum FPS", Host.GetBackgroundFrameRateLimit(),
							{.Min = 1, .Max = Max, .Integer = true, .Presets = {5, 15, 30, 60}},
							Edit(&FMainFrameSettings::SetBackgroundFrameRateLimit));
					Form.Note("Tracy pauses background throttling.");
					Form.Note("All windows minimized · 5 FPS");
				}, [&Host, Save] {
					auto Next = Host;
					const FMainFrameSettings Defaults;
					Next.SetVSyncEnabled(Defaults.IsVSyncEnabled());
					Next.SetLimitFrameRate(Defaults.IsFrameRateLimited());
					Next.SetFrameRateLimit(Defaults.GetFrameRateLimit());
					Next.SetLimitBackgroundFrameRate(Defaults.IsBackgroundFrameRateLimited());
					Next.SetBackgroundFrameRateLimit(Defaults.GetBackgroundFrameRateLimit());
					return Save(Next);
				}};
		}
	}

	FEditorSettingsWindow::FEditorSettingsWindow(FMainFrameSettings& Settings, PropertyEditor::FReferenceActions InActions)
		: Host(Settings), Actions(std::move(InActions)) {}

	auto FEditorSettingsWindow::Appearance() -> FEditorSettingsPage
	{
		using enum EEditorColorTheme;
		auto Save = [this](EEditorColorTheme Theme, float Scale) {
			auto Next = Host;
			Next.SetColorTheme(Theme);
			Next.SetUIScale(Scale);
			if (!Next.Save()) return false;
			Host = Next;
			ApplyAppearanceSettings(Host);
			return true;
		};
		return {"editor.appearance", "Appearance", "interface color theme dark light UI scale font",
			"Changes take effect immediately.", false,
			[this, Save](ISettingsForm& Form) {
				Form.Section("Color theme");
				auto Cards = std::make_shared<MHorizontalBox>();
				for (const auto Theme : {Dark, Light})
				{
					const bool Selected = Theme == Host.GetColorTheme();
					const char* Name = Theme == Light ? "Light" : "Dark";
					auto Card = std::make_shared<MVerticalBox>();
					Card->AddChild(std::make_shared<MThemePreview>(Theme == Light));
					auto Caption = std::make_shared<MHorizontalBox>();
					Caption->AddChild(std::make_shared<MLabel>(Name), FMonaBoxSize::Fill());
					if (Selected) Caption->AddChild(std::make_shared<MEditorIcon>(EEditorIcon::Checked), {},
						{.Vertical = EMonaAlign::Center});
					Card->AddChild(Caption, {}, {.Padding = {4, 4, 4, 0}});
					auto Button = MNew<MButton>({.OnClick = [Current = Guard(), Save, Theme] {
						if (auto Self = Current(); Self && Self->Host.GetColorTheme() != Theme)
							Self->Finish(Save(Theme, Self->Host.GetUIScale()));
					}, .Content = Card, .Layout = {.Padding = {6, 6, 6, 2}}});
					Button->SetName(Name);
					if (Selected) Button->SetStyleRole(&FMonaStyles::Primary);
					Cards->AddChild(Button, FMonaBoxSize::Fill(), {.Padding = {2, 0, 2, 0}});
				}
				Add(Cards);
				Form.Section("Interface");
				static constexpr std::array Scales{0.75f, 1.f, 1.25f, 1.5f, 2.f};
				const auto Index = std::ranges::find(Scales, Host.GetUIScale()) - Scales.begin();
				Form.Choice("UI scale", {"75%", "100%", "125%", "150%", "200%"}, Index,
					[this, Save](size_t I) { return Save(Host.GetColorTheme(), Scales.at(I)); });
			}, [Save] { return Save(Dark, 1); }};
	}

	auto FEditorSettingsWindow::ConfirmLeave() -> bool
	{
		if (!ActivePage || !ActivePage->Draft) return true;
		if (RebuildPending) return false;
		if (!ActivePage->Draft->HasChanges()) return true;

		const auto Token = Generation;
		const bool Editable = !ActivePage->CanEdit || ActivePage->CanEdit();
		const auto Choice = ShowEditorDecision("Unsaved project settings",
			Editable ? "Apply changes to " + ActivePage->Label + " before leaving?"
				: "Project settings are read-only. Cancel to keep editing after Play, or discard your changes.",
			Editable ? "Apply" : "", "Discard");
		if (Generation != Token || Choice == EEditorDecision::Cancel) return false;
		// Only abandon the draft once navigation succeeds. A cancelled exit can still return to it.
		if (Choice == EEditorDecision::Secondary) return true;
		std::string Message;
		const bool Applied = ActivePage->Draft->Apply(Message);
		return Finish(Applied, std::move(Message));
	}

	auto FEditorSettingsWindow::Open(std::string Page, std::function<void()> Close) -> std::shared_ptr<MWidget>
	{
		if (!Root)
		{
			FEditorSettingsRegistry::Get().OnPagesChanged.AddSP(shared_from_this(), &FEditorSettingsWindow::RequestRebuild);
			Root = std::make_shared<MVerticalBox>();
			auto Panes = std::make_shared<MEditorStrip>(&FMonaStyles::MenuBar);
			auto Sidebar = std::make_shared<MVerticalBox>();
			auto SearchBox = MNew<MSearchBox>(MSearchBox::FArguments{}
				.SearchIcon(EditorIcon(EEditorIcon::Search))
				.ClearIcon(EditorIcon(EEditorIcon::Close))
				.HintText("Search settings")
				.OnTextChanged([Weak = weak_from_this()](std::string_view) {
					if (auto Self = Weak.lock()) Self->FilterPages();
				}));
			Search = SearchBox->GetInput();
			Search->SetName("Search settings");
			Search->SetKeepDraftOnFocusLoss(true);
			Search->SetToolTipText("Filter pages by keyword. Use commas for alternatives and - to exclude a term.");
			Sidebar->AddChild(SearchBox, {.Limits = {36.f}}, {.Padding = {12, 0, 12, 0}});
			Categories = std::make_shared<MSizeBox>();
			Sidebar->AddChild(Categories, FMonaBoxSize::Fill(), {.Padding = {8, 8, 8, 0}});
			auto Rail = std::make_shared<MBorder>();
			Rail->SetContent(Sidebar, {.Padding = {0, 14, 0, 10}});
			Panes->AddChild(Rail, {.Limits = {220.f, 250.f}});
			Scroll = std::make_shared<MScrollBox>();
			Content = std::make_shared<MSizeBox>();
			Scroll->AddChild(Content);
			Panes->AddChild(Scroll, FMonaBoxSize::Fill(), {.Padding = {18, 0, 18, 0}});
			Root->AddChild(Panes, FMonaBoxSize::Fill());
			Error = std::make_shared<MWrappedLabel>("", &FMonaStyles::ErrorText);
			Error->SetCollapsed(TAttribute<bool>::CreateWeak(std::weak_ptr(Error),
				[](auto& Label) { return Label.GetText().empty(); }, true));
			Root->AddChild(Error, {}, {.Padding = {16, 4, 16, 4}});
			auto Footer = std::make_shared<MHorizontalBox>();
			Root->AddChild(std::make_shared<MSeparator>(), {.Limits = {1.f, 1.f}});
			Status = std::make_shared<MEllipsisLabel>("", &FMonaStyles::Caption);
			Footer->AddChild(Status, FMonaBoxSize::Fill(), {.Padding = {14, 0, 8, 0}, .Vertical = EMonaAlign::Center});
			ActionSlot = std::make_shared<MSizeBox>();
			Footer->AddChild(ActionSlot, {}, {.Padding = {0, 10, 10, 10}});
			Footer->AddChild(MakeActionButton(EEditorIcon::Close, "Close", std::move(Close)), {},
				{.Padding = {0, 10, 16, 10}});
			Root->AddChild(Footer);
		}
		if (!SelectPage(Page)) return {};
		Search->ResetText("");
		return Root;
	}

	auto FEditorSettingsWindow::SelectPage(const std::string& Page) -> bool
	{
		if (ActivePage && (Page.empty() || Page == SelectedPage)) return true;
		if (!ConfirmLeave()) return false;
		if (!Page.empty()) SelectedPage = Page;
		Rebuild(true);
		return true;
	}

	auto FEditorSettingsWindow::RequestRebuild() -> void
	{
		if (RebuildPending) return;
		RebuildPending = true;
		// Invalidate callbacks immediately, but never replace controls inside a commit.
		++Generation;
		Mona::FSlateApplication::Get().Defer([Weak = weak_from_this()] {
			if (auto Self = Weak.lock(); Self && Self->RebuildPending) Self->Rebuild(false);
		});
	}

	auto FEditorSettingsWindow::Rebuild(bool OpenPage) -> void
	{
		auto& Registry = FEditorSettingsRegistry::Get();
		++Generation;
		RebuildPending = false;
		Pages = Registry.GetPages();
		Pages.insert(Pages.begin(), {Appearance(), Display(Host)});
		auto Active = std::ranges::find(Pages, SelectedPage, &FEditorSettingsPage::Id);
		if (Active == Pages.end()) Active = Pages.begin();
		OpenPage = OpenPage || !ActivePage || ActivePage->Id != Active->Id || ActivePage->RegistrationId != Active->RegistrationId;
		SelectedPage = Active->Id;
		ActivePage = *Active;
		if (OpenPage)
		{
			Scroll->ScrollBy(-Scroll->GetOffset());
			Error->SetText("");
			if (ActivePage->OnOpen) ActivePage->OnOpen();
		}
		FilterPages();
		RebuildFields();
	}

	auto FEditorSettingsWindow::FilterPages() -> void
	{
		// A search narrows navigation without activating a page or replacing its draft.
		const auto Query = Search->GetCurrentText();
		size_t Rows = 0;
		auto List = std::make_shared<MScrollBox>();
		auto Title = std::make_shared<MHorizontalBox>();
		Title->AddChild(std::make_shared<MLabel>(IsProject() ? "PROJECT SETTINGS" : "EDITOR PREFERENCES", &FMonaStyles::Caption),
			{}, {.Padding = {8, 10, 0, 4}});
		List->AddChild(Title);
		for (const auto& Page : Pages)
		{
			if (Page.bProject != IsProject() || !Matches(Page, Query)) continue;
			auto Label = std::make_shared<MEllipsisLabel>(Page.Label);
			auto Button = MNew<MButton>({.OnClick = [Weak = weak_from_this(), Id = Page.Id, Token = Generation] {
				Mona::FSlateApplication::Get().Defer([Weak, Id, Token] {
					if (auto Self = Weak.lock(); Self && Self->Generation == Token) Self->SelectPage(Id);
				});
			}, .Content = Label, .Layout = {.Padding = {10, 5, 10, 5}, .Vertical = EMonaAlign::Center}});
			Button->SetName(FName(Page.Label));
			Button->SetToolTipText(Page.Label + "\n" + Page.Description);
			const bool Selected = Page.Id == SelectedPage;
			Button->SetStyleRole(Selected ? &FMonaStyles::Primary : &FMonaStyles::Tool);
			List->AddChild(Button);
			++Rows;
			if (Selected) List->RevealRow(Rows);
		}
		if (Rows == 0) List->AddChild(std::make_shared<MWrappedLabel>("No matching pages. Try another keyword.", &FMonaStyles::Caption));
		Categories->SetContent(List);
	}

	auto FEditorSettingsWindow::ProjectInfo() -> std::shared_ptr<MWidget>
	{
		auto Row = std::make_shared<MHorizontalBox>();
		const auto* Project = GetCurrentProject();
		if (!Project) return Row;
		const auto Path = GetProjectConfigPath(*Project).generic_string();
		Row->AddChild(std::make_shared<MEditorIcon>(EEditorIcon::Folder), {},
			{.Padding = {0, 0, 8, 0}, .Vertical = EMonaAlign::Center});
		auto Info = std::make_shared<MVerticalBox>();
		auto Name = std::make_shared<MEllipsisLabel>(Project->Name, &FMonaStyles::Heading);
		Name->SetToolTipText(Project->ProjectFile);
		Info->AddChild(Name);
		auto File = std::make_shared<MEllipsisLabel>(Path, &FMonaStyles::Caption);
		File->SetMiddleEllipsis(true, '/');
		File->SetToolTipText(Path);
		Info->AddChild(File);
		Row->AddChild(Info, FMonaBoxSize::Fill(), {.Vertical = EMonaAlign::Center});
		auto Copy = MNew<MButton>({.Caption = "Copy path", .OnClick = [Weak = weak_from_this(), Path] {
			if (auto Self = Weak.lock(); Self && !Clipboard::Copy(Path))
				Self->Error->SetText("Could not copy the project configuration path.");
		}});
		Copy->SetToolTipText("Copy the project configuration file path");
		Row->AddChild(Copy, {}, {.Padding = {8, 0, 0, 0}, .Vertical = EMonaAlign::Center});
		return Row;
	}

	auto FEditorSettingsWindow::RebuildFields() -> void
	{
		Fields = std::make_shared<MVerticalBox>();
		Group.reset();
		Buttons = std::make_shared<MHorizontalBox>();
		if (ActivePage->CanEdit)
		{
			auto CanEdit = [Current = Guard()] { return bool(Current()); };
			Fields->SetEnabled(TAttribute<bool>::CreateLambda(CanEdit));
			Buttons->SetEnabled(TAttribute<bool>::CreateLambda(CanEdit));
		}
		Fields->AddChild(std::make_shared<MWrappedLabel>(ActivePage->Label, &FMonaStyles::Heading), {},
			{.Padding = {0, 14, 0, 0}});
		Note(ActivePage->Description);
		ActivePage->Describe(*this);
		if (ActivePage->Reset)
			Action("Restore Defaults", true, [Reset = ActivePage->Reset](std::string&) { return Reset(); });
		if (ActivePage->Draft)
		{
			const bool Changed = ActivePage->Draft->HasChanges();
			Action("Apply", Changed, ActivePage->Draft->Apply, true);
			Status->SetStyleRole(Changed ? &FMonaStyles::Alert : &FMonaStyles::Caption);
			Status->SetText(TAttribute<std::string>::CreateWeak(weak_from_this(), [Changed](auto& Self) -> std::string {
				if (!Self.RebuildPending && Self.ActivePage->CanEdit && !Self.ActivePage->CanEdit())
					return Changed ? "Read-only · Unsaved changes" : "Read-only during Play";
				return Changed ? "Unsaved changes" : "No pending changes";
			}, std::string{}));
		}
		else
		{
			Status->SetStyleRole(&FMonaStyles::Caption);
			Status->SetText("Preferences save automatically.");
		}
		ActionSlot->SetContent(Buttons);
		auto Body = Fields;
		if (IsProject())
		{
			// Project information and copying its path stay available even during Play.
			Body = std::make_shared<MVerticalBox>();
			Body->AddChild(ProjectInfo(), {}, {.Padding = {0, 12, 0, 10}});
			Body->AddChild(std::make_shared<MSeparator>(), {.Limits = {1.f, 1.f}});
			Body->AddChild(Fields);
		}
		Content->SetContent(Body, {.Padding = {0, 0, 0, 16}});
	}

	auto FEditorSettingsWindow::Guard() -> std::function<std::shared_ptr<FEditorSettingsWindow>()>
	{
		// A menu or a deferred text commit may outlive the feature which supplied its operations.
		return [Weak = weak_from_this(), Form = std::weak_ptr(Fields)]() -> std::shared_ptr<FEditorSettingsWindow> {
			auto Self = Weak.lock();
			if (!Self || Self->RebuildPending || Self->Fields != Form.lock() || !Self->ActivePage) return {};
			if (Self->ActivePage->CanEdit && !Self->ActivePage->CanEdit()) return {};
			return Self;
		};
	}

	auto FEditorSettingsWindow::Finish(bool Accepted, std::string Message) -> bool
	{
		if (!Accepted && Message.empty()) Message = "Could not save settings. Check the configuration directory.";
		Error->SetText(std::move(Message));
		// Describing a page can add dependent fields, but a commit never changes the category list.
		Mona::FSlateApplication::Get().Defer([Weak = weak_from_this(), Form = std::weak_ptr(Fields)] {
			if (auto Self = Weak.lock(); Self && !Self->RebuildPending && Self->Fields == Form.lock())
				Self->RebuildFields();
		});
		return Accepted;
	}

	auto FEditorSettingsWindow::Add(const std::shared_ptr<MWidget>& Widget) -> void
	{
		if (Group) Group->AddChild(Widget, {}, {.Padding = {12, 5, 12, 5}});
		else Fields->AddChild(Widget, {}, {.Padding = {0, 2, 0, 2}});
	}

	auto FEditorSettingsWindow::Section(std::string Title) -> void
	{
		Fields->AddChild(std::make_shared<MLabel>(std::move(Title), &FMonaStyles::SecondaryText), {},
			{.Padding = {0, 12, 0, 4}});
		Group = std::make_shared<MVerticalBox>();
		auto Panel = std::make_shared<MBorder>();
		Panel->SetContent(Group, {.Padding = {0, 5, 0, 5}});
		Fields->AddChild(Panel);
	}

	auto FEditorSettingsWindow::Note(std::string Text, std::string_view Tooltip) -> void
	{
		auto Label = std::make_shared<MWrappedLabel>(std::move(Text), &FMonaStyles::Caption);
		if (!Tooltip.empty()) Label->SetToolTipText(Tooltip);
		Add(Label);
	}

	auto FEditorSettingsWindow::Toggle(std::string Label, bool Value, std::function<bool(bool)> Save) -> void
	{
		Add(MCheckBox::Create(std::move(Label), Value, [Current = Guard(), Save](bool Next) {
			if (auto Self = Current()) Self->Finish(Save(Next));
		}));
	}

	auto FEditorSettingsWindow::AddLabeled(const std::string& Label, const std::shared_ptr<MWidget>& Control) -> void
	{
		auto Row = std::make_shared<MHorizontalBox>();
		Row->AddChild(std::make_shared<MWrappedLabel>(Label), FMonaBoxSize::Fill(3),
			{.Padding = {0, 0, 10, 0}, .Vertical = EMonaAlign::Center});
		Control->SetName(FName(Label));
		Row->AddChild(Control, FMonaBoxSize::Fill(2), {.Vertical = EMonaAlign::Center});
		Add(Row);
	}

	auto FEditorSettingsWindow::Choice(std::string Label, std::vector<std::string> Options, size_t Index,
		std::function<bool(size_t)> Save) -> void
	{
		if (Options.size() == 2)
		{
			auto Choices = std::make_shared<MHorizontalBox>();
			for (size_t I = 0; I < Options.size(); ++I)
			{
				auto Button = MNew<MButton>({.Caption = Options[I], .OnClick = [Current = Guard(), Save, I, Index] {
					if (auto Self = Current(); Self && Index != I) Self->Finish(Save(I));
				}});
				if (Index == I) Button->SetStyleRole(&FMonaStyles::Primary);
				Choices->AddChild(Button, FMonaBoxSize::Fill(), {.Padding = {2, 0, 2, 0}});
			}
			AddLabeled(Label, Choices);
			return;
		}
		const bool Known = Index < Options.size();
		auto Combo = MNew<MComboBox>(MComboBox::FArguments{}.Options(std::move(Options))
			.Selection(Known ? std::optional(Index) : std::nullopt).FallbackText("Custom")
			.OnSelect([Current = Guard(), Save](size_t Next) {
				if (auto Self = Current()) Self->Finish(Save(Next));
			}));
		AddLabeled(Label, Combo);
	}

	auto FEditorSettingsWindow::Number(std::string Label, double Value, FSettingsNumber Format,
		std::function<bool(double)> Save) -> void
	{
		auto Numeric = [Integer = Format.Integer](double N) {
			return Integer ? FNumericValue(static_cast<int64>(N)) : FNumericValue(N);
		};
		const auto Min = Numeric(Format.Min), Max = Numeric(Format.Max);
		// Use the preset range for the indicator while allowing larger custom values.
		FMonaNumber Spec{.Step = Numeric(Format.Step), .Precision = Format.Precision, .bInteger = Format.Integer,
			.SliderMinimum = Min, .SliderMaximum = Format.Presets.empty() ? Max : Numeric(std::ranges::max(Format.Presets))};
		std::shared_ptr<MEditorSlider> Slider;
		if (Format.Slider)
		{
			Slider = std::make_shared<MEditorSlider>(static_cast<float>(Format.Min),
				static_cast<float>(Format.Max), static_cast<float>(Format.Step));
			Slider->SetValue(static_cast<float>(Value));
		}
		auto Submit = [Current = Guard(), Save = std::move(Save), Track = std::weak_ptr(Slider)](FNumericValue Next) {
			auto Self = Current();
			if (!Self) return false;
			if (!Save(Next.AsDouble())) return Self->Finish(false);
			if (auto Control = Track.lock()) Control->SetValue(static_cast<float>(Next.AsDouble()));
			Self->Error->SetText("");
			return true;
		};
		auto Input = MNumericDrag::Create(Numeric(Value), Spec,
			[Submit, Min, Max](EMonaEdit Phase, FNumericValue Next) -> std::optional<FNumericValue> {
				if (Phase == EMonaEdit::PreviewText && (Next < Min || Next > Max)) return {};
				if (Phase == EMonaEdit::Commit && !Submit(Next)) return {};
				return std::clamp(Next, Min, Max);
			});
		Input->SetToolTipText(std::format("Drag to adjust or click to enter a value from {} to {}.", Format.Min, Format.Max));
		AddLabeled(Label, Input);
		auto Set = [Input, Submit, Numeric](double Selection) {
			const auto Next = Numeric(Selection);
			if (Input->GetNumericValue() != Next && Submit(Next)) Input->SetNumber(Next);
		};
		if (Slider)
		{
			Slider->Commit = Set;
			Add(Slider);
		}
		if (Format.Presets.empty()) return;
		auto Presets = std::make_shared<MHorizontalBox>();
		for (double Preset : Format.Presets)
		{
			auto Button = MNew<MButton>({.Caption = std::format("{}", Preset), .OnClick = [Set, Preset] { Set(Preset); }});
			Presets->AddChild(Button, FMonaBoxSize::Fill(), {.Padding = {2, 0, 2, 0}});
		}
		Add(Presets);
	}

	auto FEditorSettingsWindow::Asset(std::string Label, const DClass* ExactClass, std::string Mount,
		const FSoftObjectPath& Value, std::function<bool(const FSoftObjectPath&)> Assign) -> void
	{
		using namespace PropertyEditor;
		if (!Mount.empty() && !Mount.ends_with('/')) Mount += '/';
		auto Current = Guard();
		auto Picker = MObjectReference::Create(std::move(Label), ExactClass,
			{Value, Value.IsValid() ? Value.ToString() : "None", false, Value.IsValid()},
			[Current, Assign](FReferenceValue Next) {
				auto Self = Current();
				return Self && Self->Finish(Assign(std::get<FSoftObjectPath>(Next)));
			}, {}, [Current](std::string Message) {
				if (auto Self = Current()) Self->Error->SetText(std::move(Message));
			}, {}, [Current] { return bool(Current()); }, Actions, {true, std::move(Mount)},
			{.Caption = Value.IsValid() ? std::string(Value.GetPackagePath().GetView()) : std::string{}});
		Add(Picker);
	}

	auto FEditorSettingsWindow::Action(std::string Label, bool Enabled, std::function<bool(std::string&)> Execute, bool Primary) -> void
	{
		auto Button = MakeActionButton(Primary ? EEditorIcon::Checked : EEditorIcon::Reset, Label,
			[Current = Guard(), Execute = std::move(Execute)] {
				if (auto Self = Current())
				{
					std::string Message;
					const bool Accepted = Execute(Message);
					Self->Finish(Accepted, std::move(Message));
				}
			});
		Button->SetEnabled(Enabled);
		Button->SetStyleRole(Primary ? &FMonaStyles::Primary : &FMonaStyles::Tool);
		Buttons->AddChild(Button, {}, {.Padding = {8, 0, 0, 0}});
	}
}
