#include <gtest/gtest.h>

#include "EditorStyle.h"
#include "Styling/MonaWindowStyle.h"
#include "Styling/MonaStyleRegistry.h"
#include "Styling/MonaCoreStyle.h"
#include "ToolMenus.h"
#include "Widgets/MonaWidgetRoot.h"
#include "Styling/MonaColor.h"
#include "EditorIcons.h"
#include "EditorToolbar.h"
#include "Editor/EditorWindowPresentation.h"
#include "Widgets/MClippingHorizontalBox.h"
#include "Framework/Commands/InputBindingManager.h"
#include "Framework/Commands/UICommandList.h"
#include "Widgets/MButton.h"
#include "Widgets/MComboBox.h"
#include "Widgets/MEditableText.h"
#include "Widgets/MLabel.h"
#include "Widgets/SComboButton.h"
#include "Widgets/SMenuAnchor.h"

namespace Durin
{
	TEST(FEditorStyleTests, ThemeColorsPreserveChannelsAndRejectMalformedEntries)
	{
		EXPECT_EQ(ParseMonaTint("#1234aB"), 0xffab3412u);
		EXPECT_EQ(ParseMonaTint("1234AB87"), 0x87ab3412u);
		EXPECT_EQ(ParseMonaTint("00000000"), 0u);
		for (auto Invalid : {"", "#abc", "11223Z", "1234567", "0012345678", "##abcdef"})
			EXPECT_FALSE(ParseMonaColor(Invalid));
	}

	TEST(FEditorStyleTests, WindowPlacementUsesDesktopOriginAndLogicalWorkArea)
	{
		for (float Scale : {1.f, 1.25f, 1.5f, 2.f})
		{
			const FVector2f Origin{-1366, 32}, Work{1366, 720};
			const auto Fit = FitEditorWindow(Origin, Work, Scale, {1280, 820}, {720, 420});
			const auto Margin = Fit.Origin - Origin;
			EXPECT_GE(Margin.x, 0);
			EXPECT_GE(Margin.y, 0);
			EXPECT_GE(Fit.Size.x, Fit.Minimum.x);
			EXPECT_GE(Fit.Size.y, Fit.Minimum.y);
			EXPECT_NEAR(2 * Margin.x + Fit.Size.x * Scale, Work.x, 0.1f);
			EXPECT_NEAR(2 * Margin.y + Fit.Size.y * Scale, Work.y, 0.1f);
		}
	}

	TEST(FEditorStyleTests, MenuBuildersDeferBranchesAndFinishDismissalBeforeActions)
	{
		FMonaWidgetRoot Root;
		auto& App = Root.GetApplication();
		int Builds = 0;
		bool Checked = false;
		std::vector<bool> Changes;
		std::shared_ptr<SComboButton> Button;
		auto Replacement = MNew<MButton>({.Caption = "Replacement"});
		Button = MNew<SComboButton>({.Caption = "Add", .OnGetMenuContent = [&] {
			FMenuBuilder Menu(true, {});
			Menu.BeginSection("Empty", "Unused");
			Menu.EndSection();
			Menu.BeginSection("Actions", "Actions");
			Menu.AddMenuEntry("Check", {}, {}, {.Execute = [&] { Checked = !Checked; }, .IsChecked = [&] { return Checked; }},
				{}, EUserInterfaceActionType::Check);
			Menu.AddMenuSeparator();
			Menu.AddMenuSeparator();
			Menu.AddSubMenu("More", {}, [&](FMenuBuilder& Child) {
				++Builds;
				Child.AddMenuEntry("Replace", {}, {}, {[&] {
					EXPECT_EQ(Root.GetMenuCount(), 0u);
					EXPECT_FALSE(Button->IsOpen());
					EXPECT_TRUE(App.PushMenu(Button, {}, Replacement, {10, 20}, FPopupTransitionEffect::ContextMenu));
				}});
			});
			Menu.EndSection();
			return Menu.MakeWidget();
		}, .OnMenuOpenChanged = [&](bool Open) { Changes.push_back(Open); }});
		ASSERT_TRUE(Root.SetSurface({400, 240}, 1));
		auto Strip = MNew<MVerticalBox>({});
		Strip->AddSlot({.Content = Button});
		ASSERT_TRUE(Root.SetContent(Strip));
		Root.Update();
		ASSERT_TRUE(Button->GetArrangedGeometry().IsArranged());
		Button->SetIsOpen(true);
		Root.Update();
		ASSERT_TRUE(Button->IsOpen());
		auto Key = [&](EKey Code) {
			EXPECT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, Code}));
			Root.Update();
		};
		Key(EKey::Enter);
		EXPECT_TRUE(Checked);
		EXPECT_TRUE(Button->IsOpen());
		Key(EKey::Down);
		EXPECT_EQ(Builds, 0);
		Key(EKey::Right);
		EXPECT_EQ(Builds, 1);
		EXPECT_EQ(Root.GetMenuCount(), 2u);
		Key(EKey::Enter);
		EXPECT_EQ(Changes, (std::vector<bool>{true, false}));
		EXPECT_EQ(Root.GetFocus(), Replacement);
		App.DismissAllMenus();
		EXPECT_EQ(Root.GetFocus(), Button);
		Button->SetIsOpen(true);
		Root.Update();
		Button->SetIsOpen(false);
		EXPECT_EQ(Root.GetFocus(), Button);
	}

	TEST(FEditorStyleTests, NamedMenuInstancesRespectRegistrationAndPerOpenTargets)
	{
		UToolMenus Menus;
		auto Definition = Menus.RegisterMenu("Test.Actions");
		ASSERT_TRUE(Definition);
		int Calls = 0;
		Definition->AddSection("Main").AddMenuEntry("Common", "Common", {}, {}, {[&] { ++Calls; }});
		Menus.RegisterMenu("Test.Child", "Test.Actions");
		Menus.ExtendMenu("Test.Child")->FindOrAddSection("Main").AddMenuEntry("Extra", "Extra", {}, {}, {[&] { Calls += 10; }});
		FMonaWidgetRoot Root;
		auto Owner = MNew<MVerticalBox>({});
		ASSERT_TRUE(Root.SetSurface({320, 240}, 1));
		ASSERT_TRUE(Root.SetContent(Owner));
		Root.Update();
		auto Open = [&](int Target) {
			auto Content = Menus.GenerateWidget("Test.Child", {.Populate = [&, Target](UToolMenu& Menu) {
				Menu.FindOrAddSection("Main").AddMenuEntry("Target", "Target", {}, {}, {[&, Target] { Calls += Target; }});
			}});
			ASSERT_TRUE(Content);
			ASSERT_TRUE(Root.GetApplication().PushMenu(Owner, {}, Content, {10, 10}, FPopupTransitionEffect::ContextMenu));
			Root.Update();
			Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Up});
		};
		Open(3);
		Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter});
		EXPECT_EQ(Calls, 3);
		Open(7);
		Menus.UnregisterMenu("Test.Child");
		Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter});
		EXPECT_EQ(Calls, 3);
		Root.GetApplication().DismissAllMenus();
		EXPECT_FALSE(Menus.GenerateWidget("Test.Child", {}));
	}

	TEST(FEditorStyleTests, MeasuredOverflowKeepsWholeCommandsAndKeyboardAccessAcrossScales)
	{
		FEditorStyle Theme;
		ASSERT_TRUE(Theme.Publish({}));
		FMonaWidgetRoot Root;
		Root.SetStyleSource(Theme.GetSource());
		auto Bar = MNew<MClippingHorizontalBox>({});
		auto First = MNew<MButton>({.Caption = "Save", .OnClick = [] {}});
		auto Last = MNew<MButton>({.Caption = "Reimport from a different source file...", .OnClick = [] {}});
		Bar->AddCommand(First);
		Bar->AddCommand(Last);
		int Uses = 0;
		auto Menu = MNew<SMenuAnchor>({.Caption = "More", .Entries = {{"Reimport", {[&] { ++Uses; }}, {}, "Ctrl+R"}}});
		ASSERT_TRUE(Bar->SetOverflow(Menu));
		ASSERT_TRUE(Root.SetContent(Bar));
		for (float Scale : {1.f, 1.25f, 1.5f, 2.f})
		{
			ASSERT_TRUE(Root.SetSurface({156, 64}, Scale));
			Root.Update();
			EXPECT_TRUE(First->GetArrangedGeometry().IsArranged());
			EXPECT_FALSE(Last->GetArrangedGeometry().IsArranged());
			EXPECT_TRUE(Menu->GetArrangedGeometry().IsArranged());
			EXPECT_LE(Menu->GetArrangedGeometry().Bounds.Max.x, 156.f);
			ASSERT_TRUE(Root.SetFocus(First));
			ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}));
			EXPECT_EQ(Root.GetFocus(), Menu);
			ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
			Root.Update();
			ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
			ASSERT_TRUE(Root.SetSurface({900, 64}, Scale));
			Root.Update();
			EXPECT_TRUE(Last->GetArrangedGeometry().IsArranged());
			EXPECT_FALSE(Menu->GetArrangedGeometry().IsArranged());
			EXPECT_EQ(Root.GetFocus(), Last);
			EXPECT_FALSE(Root.SetFocus(Menu));
		}
		EXPECT_EQ(Uses, 4);
	}

	TEST(FEditorStyleTests, IntegerGapReplacesBoundSpacingWithAConstant)
	{
		MEditorTool::FArguments Args;
		Args.Gap_Lambda([] { return 2.f; });
		Args.Gap(5);
		EXPECT_FALSE(Args._Gap.IsBound());
		EXPECT_FLOAT_EQ(Args._Gap.Get(), 5.f);
	}

	TEST(FEditorStyleTests, ToolbarGapTracksBoundSpacing)
	{
		FInputBindingManager Manager;
		ASSERT_TRUE(Manager.RegisterContext({"Toolbar"}));
		auto Command = Manager.RegisterCommand("Toolbar", "Play", {EKey::F5}, "Play", "Stop");
		auto List = std::make_shared<FUICommandList>();
		ASSERT_TRUE(List->TryMapAction(Command, {.Execute = [] {}}));
		float Gap = 4;
		auto Tool = MNew<MEditorTool>(MEditorTool::FArguments{}.Entry(FMenuEntryBlock::FromCommand(List, Command)).Icon(EEditorIcon::Play).Gap_Lambda([&] { return Gap; }));
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({300, 60}, 1));
		ASSERT_TRUE(Root.SetContent(Tool));
		Root.Update();
		const float Width = Tool->GetCachedDesiredSize().x;
		Gap = 16;
		Root.Update();
		EXPECT_FLOAT_EQ(Tool->GetCachedDesiredSize().x, Width + 12);
	}

	TEST(FEditorStyleTests, ToolbarFollowsMappedCommandAndRetiresHiddenActions)
	{
		FInputBindingManager Manager;
		ASSERT_TRUE(Manager.RegisterContext({"Workspace"}));
		auto Command = Manager.RegisterCommand("Workspace", "Toggle", {EKey::F5}, "Play", "Stop");
		auto List = std::make_shared<FUICommandList>();
		bool Playing = false, Enabled = false, Visible = true;
		ASSERT_TRUE(List->TryMapAction(Command, {
			.Execute = [&] { Playing = !Playing; },
			.CanExecute = [&] { return Enabled; },
			.IsChecked = [&] { return Playing; },
			.IsVisible = [&] { return Visible; }}));
		auto Tool = MNew<MEditorTool>(MEditorTool::FArguments{}.Entry(FMenuEntryBlock::FromCommand(List, Command)).Icon(EEditorIcon::Play).CheckedIcon(EEditorIcon::Stop));
		FMonaWidgetRoot Root;
		Root.SetSurface({200, 50}, 1);
		ASSERT_TRUE(Root.SetContent(Tool));
		Root.Update();
		EXPECT_FALSE(Tool->IsEnabled());
		Enabled = true;
		Root.Update();
		ASSERT_TRUE(Root.SetFocus(Tool));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
		Root.Update();
		EXPECT_TRUE(Playing);
		EXPECT_EQ(Tool->GetCaption(), "Stop");
		Visible = false;
		Root.Update();
		EXPECT_TRUE(Tool->IsCollapsed());
		EXPECT_NE(Root.GetFocus(), Tool);
		Visible = true;
		ASSERT_TRUE(List->UnmapAction(Command));
		Root.Update();
		EXPECT_FALSE(Tool->IsCollapsed());
		EXPECT_FALSE(Tool->IsEnabled());
	}

	TEST(FEditorStyleTests, PackagedIconsRetainIdentityAndSeparateTintFromCoverage)
	{
		for (size_t I = 0; I < size_t(EEditorIcon::Count); ++I)
		{
			auto Brush = EditorIcon(EEditorIcon(I));
			auto Tinted = EditorIcon(EEditorIcon(I), 0xffabcdef);
			ASSERT_TRUE(Brush.IsValid());
			ASSERT_TRUE(Brush.IconSource);
			EXPECT_EQ(Brush.IconSource, Tinted.IconSource);
			EXPECT_NE(Brush.Tint, Tinted.Tint);
			EXPECT_FALSE(Brush.IconSource->Label.empty());
			for (float Scale : {1.f, 1.25f, 1.5f, 2.f})
			{
				const auto& Image = Brush.IconSource->Resolve(Scale);
				ASSERT_TRUE(Image);
				EXPECT_EQ(Image->Width, uint32(16 * Scale));
				EXPECT_EQ(Image->Height, Image->Width);
			}
		}
	}

	TEST(FEditorStyleTests, PreviewPublicationLeavesRegisteredEditorThemeAlone)
	{
		auto& Editor = FEditorStyle::Get();
		ASSERT_FALSE(Editor.GetSource());
		ASSERT_TRUE(Editor.Publish({}));
		const auto First = MonaStyleRegistry::Find("EditorStyle");
		EXPECT_EQ(First, Editor.GetSource()->Current);
		FEditorStyle Preview;
		EXPECT_TRUE(Preview.Publish({}));
		EXPECT_EQ(MonaStyleRegistry::Find("EditorStyle"), First);
		FEditorTheme Next;
		Next.ControlHeight += 4;
		EXPECT_TRUE(Editor.Publish(Next));
		EXPECT_NE(Editor.GetSource()->Current, First);
		EXPECT_EQ(MonaStyleRegistry::Find("EditorStyle"), Editor.GetSource()->Current);
		Editor.Shutdown();
		EXPECT_FALSE(MonaStyleRegistry::Find("EditorStyle"));
	}

	TEST(FEditorStyleTests, PublishesOneRevisionToPopupFocusedEditAndLateSurface)
	{
		FEditorStyle Publisher;
		FEditorTheme Theme;
		ASSERT_TRUE(Publisher.Publish(Theme));
		FMonaWidgetRoot Primary, Floating;
		Primary.SetSurface({360, 400}, 2);
		Floating.SetSurface({320, 300}, 1.5f);
		Primary.SetStyleSource(Publisher.GetSource());
		Floating.SetStyleSource(Publisher.GetSource());
		auto Combo = MNew<MComboBox>(MComboBox::FArguments{}.Caption("Window").Options({"Viewport", "Details"}).OnSelect([](size_t) { ADD_FAILURE(); }));
		auto Bar = MNew<MVerticalBox>({});
		Bar->AddSlot({.Content = Combo});
		auto Edit = MNew<MEditableText>({.Text = "Draft", .OnCommit = [](const std::string&, EMonaTextCommit) {
			ADD_FAILURE();
			return false;
		}});
		ASSERT_TRUE(Primary.SetContent(Bar));
		ASSERT_TRUE(Floating.SetContent(Edit));
		ASSERT_TRUE(Primary.SetFocus(Combo));
		ASSERT_TRUE(Primary.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
		ASSERT_TRUE(Floating.SetFocus(Edit));
		auto Before = Primary.Update();
		auto Draft = Floating.Update();
		ASSERT_TRUE(Combo->IsOpen());
		ASSERT_FALSE(Before->empty());
		const auto& Shadow = Publisher.GetSource()->Current->GetWidgetStyle<FMonaComboStyle>("Combo").PopupShadow;
		ASSERT_TRUE(Shadow.Image);
		EXPECT_EQ(std::ranges::count(*Before, Shadow.Image, &FMonaDrawElement::GetArtwork), 9);
		EXPECT_TRUE(std::ranges::any_of(*Before, [&](const FMonaDrawElement& Box) {
			return !Box.Color && Box.Shape.OutlineColor == Theme.Focus && Box.Shape.OutlineWidth == Theme.FocusWidth;
		}));
		ASSERT_TRUE(Publisher.Publish(Theme));
		EXPECT_EQ(Primary.Update(), Before);
		EXPECT_EQ(Floating.Update(), Draft);
		const auto Height = Combo->GetCachedDesiredSize().y;
		Theme.Foreground = 0xff44ee99;
		Theme.Panel = 0xff302010;
		ASSERT_TRUE(Publisher.Publish(Theme));
		auto Tinted = Primary.Update();
		ASSERT_FALSE(Tinted->empty());
		EXPECT_NE(Tinted, Before);
		EXPECT_NE(Floating.Update(), Draft);
		ASSERT_EQ(Floating.GetPublishedStyle(), Publisher.GetSource()->Current.get());
		EXPECT_EQ(Primary.GetPublishedStyle(), Floating.GetPublishedStyle());
		EXPECT_EQ(Primary.GetPublishedStyle()->GetWidgetStyle<FMonaWindowStyle>("Window").Background, Theme.Panel);
		EXPECT_EQ(Tinted->back().Color, Theme.Foreground);
		EXPECT_EQ(Tinted->back().Bounds, Before->back().Bounds);
		EXPECT_EQ(Combo->GetCachedDesiredSize().y, Height);
		auto Invalid = Theme;
		Invalid.Body.Size = std::numeric_limits<float>::quiet_NaN();
		EXPECT_FALSE(Publisher.Publish(Invalid));
		EXPECT_EQ(Primary.Update(), Tinted);

		Theme.ControlHeight += 8;
		ASSERT_TRUE(Publisher.Publish(Theme));
		Primary.Update();
		Floating.Update();
		EXPECT_GT(Combo->GetCachedDesiredSize().y, Height);
		EXPECT_TRUE(Combo->IsOpen());
		EXPECT_EQ(Floating.GetFocus(), Edit);
		EXPECT_EQ(Edit->GetDraft(), "Draft");
		FMonaWidgetRoot Late;
		Late.SetSurface({160, 80}, 1);
		Late.SetStyleSource(Publisher.GetSource());
		auto Label = MNew<MLabel>({.Text = "Late"});
		ASSERT_TRUE(Late.SetContent(Label));
		ASSERT_FALSE(Late.Update()->empty());
		EXPECT_EQ(Late.GetSnapshot()->back().Color, Theme.Foreground);
		Label->SetStyle(FMonaLabelStyle{.Text = {.Foreground = 0xffab1234}});
		ASSERT_TRUE(Publisher.Publish({}));
		EXPECT_EQ(Late.Update()->back().Color, 0xffab1234u);
		Label->ClearStyle();
		const auto Restored = Late.Update();
		EXPECT_EQ(Restored->back().Color, FEditorTheme{}.Foreground);
		Publisher.Shutdown();
		EXPECT_FALSE(Publisher.GetSource());
		ASSERT_TRUE(Publisher.Publish(Theme));
		EXPECT_EQ(Late.Update(), Restored);
		EXPECT_EQ(Tinted->back().Color, Theme.Foreground);
	}
}
