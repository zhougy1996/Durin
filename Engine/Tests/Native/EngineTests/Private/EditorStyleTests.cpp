#include <gtest/gtest.h>

#include "EditorStyle.h"
#include "Styling/MonaColor.h"
#include "EditorIcons.h"
#include "EditorToolbar.h"
#include "Editor/EditorWindowPresentation.h"
#include "Widgets/MClippingHorizontalBox.h"
#include "Application/MonaInputBindingManager.h"
#include "Application/MonaUICommandList.h"
#include "Widgets/MControls.h"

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

	TEST(FEditorStyleTests, MeasuredOverflowKeepsWholeCommandsAndKeyboardAccessAcrossScales)
	{
		FEditorStyle Theme;
		ASSERT_TRUE(Theme.Publish({}));
		FMonaWidgetRoot Root;
		Root.SetStyleSource(Theme.GetSource());
		auto Bar = std::make_shared<MClippingHorizontalBox>();
		auto First = MNew<MButton>({.Caption = "Save", .OnClick = [] {}});
		auto Last = MNew<MButton>({.Caption = "Reimport from a different source file...", .OnClick = [] {}});
		Bar->AddCommand(First);
		Bar->AddCommand(Last);
		int Uses = 0;
		auto Menu = MMenuAnchor::CreateMenu("More", {{"Reimport", {[&] { ++Uses; }}, {}, "Ctrl+R"}});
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
		FMonaInputBindingManager Manager;
		ASSERT_TRUE(Manager.RegisterContext({"Toolbar"}));
		auto Command = Manager.RegisterCommand("Toolbar", "Play", {EKey::F5}, "Play", "Stop");
		auto List = std::make_shared<FMonaUICommandList>();
		ASSERT_TRUE(List->MapAction(Command, {.Execute = [] {}}));
		float Gap = 4;
		auto Tool = MNew<MEditorTool>({FMonaMenuEntry::FromCommand(List, Command), EEditorIcon::Play},
			MEditorTool::FArguments{}.Gap_Lambda([&] { return Gap; }));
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
		FMonaInputBindingManager Manager;
		ASSERT_TRUE(Manager.RegisterContext({"Workspace"}));
		auto Command = Manager.RegisterCommand("Workspace", "Toggle", {EKey::F5}, "Play", "Stop");
		auto List = std::make_shared<FMonaUICommandList>();
		bool Playing = false, Enabled = false, Visible = true;
		ASSERT_TRUE(List->MapAction(Command, {
			.Execute = [&] { Playing = !Playing; },
			.CanExecute = [&] { return Enabled; },
			.IsChecked = [&] { return Playing; },
			.IsVisible = [&] { return Visible; }}));
		auto Tool = MNew<MEditorTool>({FMonaMenuEntry::FromCommand(List, Command), EEditorIcon::Play},
			MEditorTool::FArguments{}.CheckedIcon(EEditorIcon::Stop));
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
		auto Bar = std::make_shared<MVerticalBox>();
		Bar->AddChild(Combo);
		auto Edit = std::make_shared<MEditableText>("Draft", [](const std::string&, EMonaTextCommit) {
			ADD_FAILURE();
			return false;
		});
		ASSERT_TRUE(Primary.SetContent(Bar));
		ASSERT_TRUE(Floating.SetContent(Edit));
		ASSERT_TRUE(Primary.SetFocus(Combo));
		ASSERT_TRUE(Primary.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
		ASSERT_TRUE(Floating.SetFocus(Edit));
		auto Before = Primary.Update();
		auto Draft = Floating.Update();
		ASSERT_TRUE(Combo->IsOpen());
		ASSERT_FALSE(Before->empty());
		const auto& Shadow = Publisher.GetSource()->Current->Values.Combo.PopupShadow;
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
		EXPECT_EQ(Primary.GetPublishedStyle()->Values.WindowBackground, Theme.Panel);
		EXPECT_EQ(Tinted->back().Color, Theme.Foreground);
		EXPECT_EQ(Tinted->back().GetText(), Before->back().GetText());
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
		auto Label = std::make_shared<MLabel>("Late");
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
