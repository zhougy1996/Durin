#include "Settings/EditorSettingsWindow.h"
#include "Application/MonaApplication.h"

#include "Engine/Engine.h"
#include "Misc/StringHelper.h"
#include "PropertyEditor/MObjectReference.h"
#include "Settings/MainFrameSettings.h"
#include "Widgets/MControls.h"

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

		auto Appearance(FMainFrameSettings& Host) -> FEditorSettingsPage
		{
			auto Save = [&Host](EEditorColorTheme Theme, float Scale) {
				auto Next = Host;
				Next.SetColorTheme(Theme);
				Next.SetUIScale(Scale);
				if (!Next.Save()) return false;
				Host = Next;
				ApplyAppearanceSettings(Host);
				return true;
			};
			return {"editor.appearance", "Appearance", "theme dark light scale font UI",
				"Changes take effect immediately.", false,
				[&Host, Save](ISettingsForm& Form) {
					using enum EEditorColorTheme;
					Form.Choice("Color theme", {"Dark", "Light"}, Host.GetColorTheme() == Light,
						[&Host, Save](size_t Index) { return Save(Index ? Light : Dark, Host.GetUIScale()); });
					static constexpr std::array Scales{0.75f, 1.f, 1.25f, 1.5f, 2.f};
					const auto Index = std::ranges::find(Scales, Host.GetUIScale()) - Scales.begin();
					Form.Choice("UI scale", {"75%", "100%", "125%", "150%", "200%"}, Index,
						[&Host, Save](size_t I) { return Save(Host.GetColorTheme(), Scales.at(I)); });
				}, [Save] { return Save(EEditorColorTheme::Dark, 1); }};
		}

		auto Display(FMainFrameSettings& Host) -> FEditorSettingsPage
		{
			auto Save = [&Host](const FMainFrameSettings& Next) {
				if (!Next.Save()) return false;
				Host = Next;
				ApplyDisplaySettings(Host, GEngine);
				return true;
			};
			return {"editor.display", "Display", "performance vsync vertical synchronization fps frame rate limit unlimited background tracy",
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
					Form.Toggle("Vertical synchronization (VSync)", Host.IsVSyncEnabled(), Edit(&FMainFrameSettings::SetVSyncEnabled));
					Form.Toggle("Limit frame rate", Host.GetFrameRateLimit() > 0,
						[Set = Edit(&FMainFrameSettings::SetFrameRateLimit)](bool Enabled) { return Set(Enabled ? 60 : 0); });
					if (Host.GetFrameRateLimit())
						Form.Number("Maximum FPS", Host.GetFrameRateLimit(), 1, Max, Edit(&FMainFrameSettings::SetFrameRateLimit), true);
					else Form.Note("Unlimited foreground frame rate");
					Form.Toggle("Reduce frame rate in background", Host.IsBackgroundFrameRateLimited(),
						Edit(&FMainFrameSettings::SetLimitBackgroundFrameRate));
					if (Host.IsBackgroundFrameRateLimited())
						Form.Number("Background maximum FPS", Host.GetBackgroundFrameRateLimit(), 1, Max,
							Edit(&FMainFrameSettings::SetBackgroundFrameRateLimit), true);
					Form.Note("Tracy pauses background throttling.");
					Form.Note("All windows minimized · 5 FPS");
				}, [&Host, Save] {
					auto Next = Host;
					Next.SetVSyncEnabled(true);
					Next.SetFrameRateLimit(0);
					Next.SetLimitBackgroundFrameRate(true);
					Next.SetBackgroundFrameRateLimit(30);
					return Save(Next);
				}};
		}
	}

	FEditorSettingsWindow::FEditorSettingsWindow(FMainFrameSettings& Settings, PropertyEditor::FReferenceActions InActions)
		: Host(Settings), Actions(std::move(InActions)) {}

	auto FEditorSettingsWindow::Open(std::string Page, std::function<void()> Close) -> std::shared_ptr<MWidget>
	{
		if (!Root)
		{
			FEditorSettingsRegistry::Get().OnPagesChanged.AddSP(shared_from_this(), &FEditorSettingsWindow::RequestRebuild);
			Root = std::make_shared<MVerticalBox>();
			Search = std::make_shared<MEditableText>("", MEditableText::FCommit{});
			Search->SetOnTextChanged([Weak = weak_from_this()](std::string_view) {
				if (auto Self = Weak.lock()) Self->RequestRebuild();
			});
			auto SearchLabel = std::make_shared<MLabel>("Search settings", &FMonaStyles::Heading);
			SearchLabel->SetToolTipText("Separate alternatives with commas. Prefix exclusions with a minus sign.");
			Root->AddChild(SearchLabel, {}, {.Padding = {8, 4, 8, 0}});
			Root->AddChild(Search, {}, {.Padding = {8, 0, 8, 8}});
			auto Panes = std::make_shared<MHorizontalBox>();
			Categories = std::make_shared<MSizeBox>();
			Content = std::make_shared<MSizeBox>();
			Panes->AddChild(Categories, {.Limits = {210.f, 260.f}});
			Panes->AddChild(Content, FMonaBoxSize::Fill(), {.Padding = {8, 0, 0, 0}});
			Root->AddChild(Panes, FMonaBoxSize::Fill(), {.Padding = {8, 0, 8, 0}});
			Error = std::make_shared<MWrappedLabel>("", &FMonaStyles::ErrorText);
			Root->AddChild(Error);
			auto Footer = std::make_shared<MHorizontalBox>();
			Footer->AddChild(std::make_shared<MWrappedLabel>("Preferences save automatically. Use Apply for Maps."), FMonaBoxSize::Fill());
			Footer->AddChild(MNew<MButton>({.Caption = "Close", .OnClick = std::move(Close)}));
			Root->AddChild(Footer, {}, {.Padding = {8, 4, 8, 8}});
		}
		Search->ResetText("");
		if (!Page.empty()) SelectedPage = std::move(Page);
		Rebuild(true);
		return Root;
	}

	auto FEditorSettingsWindow::RequestRebuild() -> void
	{
		if (RebuildPending) return;
		RebuildPending = true;
		// Invalidate callbacks immediately, but never replace controls inside a commit.
		++Generation;
		Mona::FMonaApplication::Get().Defer([Weak = weak_from_this()] {
			if (auto Self = Weak.lock(); Self && Self->RebuildPending) Self->Rebuild(false);
		});
	}

	auto FEditorSettingsWindow::Rebuild(bool OpenPage) -> void
	{
		auto& Registry = FEditorSettingsRegistry::Get();
		++Generation;
		RebuildPending = false;
		auto Pages = Registry.GetPages();
		Pages.insert(Pages.begin(), {Appearance(Host), Display(Host)});
		std::erase_if(Pages, [&](const auto& Page) { return !Matches(Page, Search->GetCurrentText()); });
		auto Active = std::ranges::find(Pages, SelectedPage, &FEditorSettingsPage::Id);
		if (Active == Pages.end() && !Pages.empty())
		{
			Active = Pages.begin();
			SelectedPage = Active->Id;
			OpenPage = true;
		}

		auto List = std::make_shared<MScrollBox>();
		for (bool Project : {false, true})
		{
			bool Heading = true;
			for (const auto& Page : Pages)
			{
				if (Page.bProject != Project) continue;
				if (Heading) List->AddChild(std::make_shared<MLabel>(Project ? "Project" : "Editor", &FMonaStyles::Heading));
				Heading = false;
				auto Button = MNew<MButton>({.Caption = Page.Label, .OnClick = [Weak = weak_from_this(), Id = Page.Id, Token = Generation] {
					if (auto Self = Weak.lock(); Self && Self->Generation == Token
						&& Self->SelectedPage != Id)
					{
						Self->SelectedPage = Id;
						Self->Rebuild(true);
					}
				}});
				if (Page.Id == SelectedPage) Button->SetStyleRole(&FMonaStyles::Primary);
				List->AddChild(Button);
			}
		}
		Categories->SetContent(List);
		if (Active == Pages.end()) ActivePage.reset();
		else
		{
			if (!ActivePage || ActivePage->RegistrationId != Active->RegistrationId) OpenPage = true;
			ActivePage = std::move(*Active);
			if (OpenPage && ActivePage->OnOpen) ActivePage->OnOpen();
		}
		if (OpenPage || !ActivePage) Error->SetText("");
		RebuildFields();
	}

	auto FEditorSettingsWindow::RebuildFields() -> void
	{
		auto Scroll = std::make_shared<MScrollBox>();
		Fields = std::make_shared<MVerticalBox>();
		Buttons.reset();
		Scroll->AddChild(Fields);
		Content->SetContent(Scroll);
		if (!ActivePage) return Note("No matching settings. Try another search.");
		if (ActivePage->CanEdit)
			Fields->SetEnabled(TAttribute<bool>::CreateLambda([Current = Guard()] { return bool(Current()); }));
		Add(std::make_shared<MLabel>(ActivePage->Label, &FMonaStyles::Heading));
		Note(ActivePage->Description);
		ActivePage->Describe(*this);
		if (ActivePage->Reset) Action("Restore page defaults", true, [Reset = ActivePage->Reset](std::string&) { return Reset(); });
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
		Mona::FMonaApplication::Get().Defer([Weak = weak_from_this(), Form = std::weak_ptr(Fields)] {
			if (auto Self = Weak.lock(); Self && !Self->RebuildPending && Self->Fields == Form.lock())
				Self->RebuildFields();
		});
		return Accepted;
	}

	auto FEditorSettingsWindow::Add(const std::shared_ptr<MWidget>& Widget) -> void
	{
		Fields->AddChild(Widget, {}, {.Padding = {6, 3, 6, 3}});
	}

	auto FEditorSettingsWindow::Note(std::string Text, std::string_view Tooltip) -> void
	{
		auto Label = std::make_shared<MWrappedLabel>(std::move(Text));
		if (!Tooltip.empty()) Label->SetToolTipText(Tooltip);
		Add(Label);
	}

	auto FEditorSettingsWindow::Toggle(std::string Label, bool Value, std::function<bool(bool)> Save) -> void
	{
		Add(MCheckBox::Create(std::move(Label), Value, [Current = Guard(), Save](bool Next) {
			if (auto Self = Current()) Self->Finish(Save(Next));
		}));
	}

	auto FEditorSettingsWindow::Choice(std::string Label, std::vector<std::string> Options, size_t Index,
		std::function<bool(size_t)> Save) -> void
	{
		Note(std::move(Label));
		const bool Known = Index < Options.size();
		auto Combo = MNew<MComboBox>(MComboBox::FArguments{}.Options(std::move(Options))
			.Selection(Known ? std::optional(Index) : std::nullopt).FallbackText("Custom")
			.OnSelect([Current = Guard(), Save](size_t Next) {
				if (auto Self = Current()) Self->Finish(Save(Next));
			}));
		Add(Combo);
	}

	auto FEditorSettingsWindow::Number(std::string Label, double Value, double Min, double Max,
		std::function<bool(double)> Save, bool Integer) -> void
	{
		auto Row = std::make_shared<MHorizontalBox>();
		Row->AddChild(std::make_shared<MWrappedLabel>(Label), FMonaBoxSize::Fill(2));
		auto Text = Integer ? std::format("{}", static_cast<int32>(Value)) : std::format("{}", static_cast<float>(Value));
		Row->AddChild(std::make_shared<MEditableText>(Text, [Current = Guard(), Save, Min, Max, Integer, Label]
			(const std::string& Input, EMonaTextCommit) {
				auto Self = Current();
				if (!Self) return false;
				double Next = 0;
				const auto* End = Input.data() + Input.size();
				auto [Last, ErrorCode] = std::from_chars(Input.data(), End, Next);
				if (ErrorCode != std::errc{} || Last != End || !std::isfinite(Next) || Next < Min || Next > Max
					|| (Integer && Next != std::trunc(Next)))
					return Self->Finish(false, std::format("{} must be {}between {} and {}.", Label, Integer ? "an integer " : "", Min, Max));
				return Self->Finish(Save(Next));
			}), FMonaBoxSize::Fill());
		Add(Row);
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
			}, {}, [Current] { return bool(Current()); }, Actions, {true, std::move(Mount)});
		Add(Picker);
	}

	auto FEditorSettingsWindow::Action(std::string Label, bool Enabled, std::function<bool(std::string&)> Execute) -> void
	{
		auto Button = MNew<MButton>({.Caption = std::move(Label), .OnClick = [Current = Guard(), Execute] {
			if (auto Self = Current())
			{
				std::string Message;
				const bool Accepted = Execute(Message);
				Self->Finish(Accepted, std::move(Message));
			}
		}});
		Button->SetEnabled(Enabled);
		if (!Buttons)
		{
			Buttons = std::make_shared<MHorizontalBox>();
			Add(Buttons);
		}
		Buttons->AddChild(Button, FMonaBoxSize::Fill(), {.Padding = {2, 4, 2, 0}});
	}
}
