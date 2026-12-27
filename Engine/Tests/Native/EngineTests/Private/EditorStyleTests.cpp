#include <gtest/gtest.h>

#include "EditorStyle.h"
#include "Styling/MonaColor.h"
#include "EditorIcons.h"
#include "EditorToolbar.h"
#include "Editor/EditorWindowPresentation.h"
#include "Widgets/MClippingHorizontalBox.h"
#include "Docking/MTabButton.h"
#include "Application/GenericApplication.h"
#include "Application/MonaApplication.h"
#include "MonaTestRenderer.h"
#include "ApplicationCoreGlobals.h"
#include "CoreGlobals.h"
#include "Rendering/MonaSurfaceSubmission.h"
#include "Widgets/MControls.h"
#include "Widgets/MWindow.h"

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

	TEST(FEditorStyleTests, AppearancePresetsPublishAllRolesAtEverySettingsScale)
	{
		FEditorStyle Styles;
		for (bool Light : {false, true})
		{
			for (float Scale : {0.75f, 1.f, 1.25f, 1.5f, 2.f})
			{
				const auto Theme = FEditorTheme::ForPreferences(Light, Scale);
				EXPECT_FLOAT_EQ(Theme.Body.Size, 14 * Scale);
				EXPECT_FLOAT_EQ(Theme.Visuals.AxisX.r, Light ? 217.f / 255 : 1.f);
				EXPECT_FLOAT_EQ(Theme.Visuals.ViewportText.a, (Light ? 235.f : 200.f) / 255);
				EXPECT_FLOAT_EQ(Theme.Visuals.SelectionSecondary.a, 219.f / 255);
				EXPECT_EQ(Theme.Panel == FEditorTheme{}.Panel, !Light);
				ASSERT_TRUE(Styles.Publish(Theme));
				EXPECT_FLOAT_EQ(Styles.GetVisuals().Pixels(40.f), 40.f * Scale);
				const auto Published = Styles.GetSource()->Current;
				const auto& Roles = Published->Values;
				EXPECT_EQ(Roles.SecondaryText.Text.Foreground, Theme.SecondaryText);
				EXPECT_FLOAT_EQ(Roles.SecondaryText.Text.FontSize, 13 * Scale);
				EXPECT_FLOAT_EQ(Roles.SecondaryText.Text.LineHeight + 2 * Roles.SecondaryText.Padding, Theme.RowHeight);
				EXPECT_EQ(Roles.Folder.Normal.Tint, Theme.Folder);
				EXPECT_EQ(Roles.SharedFolder.Alternate.Tint, Theme.SharedFolder);
				EXPECT_NE(Roles.TreeRow.Inactive.Tint, Roles.TreeRow.Hovered.Tint);
				EXPECT_GT(Roles.TreeSplitter.HitWidth, Roles.TreeSplitter.Thickness);
				EXPECT_EQ(Roles.SuccessMark.Tint, Theme.Success);
				EXPECT_EQ(Roles.InfoMark.Tint, Theme.Info);
				EXPECT_EQ(Roles.WarningMark.Tint, Theme.Warning);
				EXPECT_EQ(Roles.ErrorMark.Tint, Theme.Error);
				EXPECT_EQ(Roles.ErrorText.Text.Foreground, Theme.Error);
				EXPECT_EQ(Roles.Editable.Error.Tint, Theme.Error);
				EXPECT_NE(Roles.ErrorMark.Tint, Roles.WarningMark.Tint);
				const auto& SelectedTab = Roles.Dock.Foreground.Background;
				EXPECT_EQ(SelectedTab, Roles.ToolBar);
				EXPECT_NE(SelectedTab.Tint, Roles.Dock.Well.Tint);
				ASSERT_TRUE(Styles.Publish(Theme));
				EXPECT_EQ(Styles.GetSource()->Current, Published);
			}
		}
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
		auto First = MButton::Create("Save", [] {});
		auto Last = MButton::Create("Reimport from a different source file...", [] {});
		Bar->AddCommand(First);
		Bar->AddCommand(Last);
		int Uses = 0;
		auto Menu = MMenuAnchor::CreateMenu("More", 1,
			[](size_t) { return FMonaMenuEntry{"Reimport", "Ctrl+R"}; }, [&](size_t) { ++Uses; });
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

	TEST(FEditorStyleTests, MissingArtworkKeepsCompactLabelAndCloseRemainsIndependent)
	{
		FEditorStyle Theme;
		ASSERT_TRUE(Theme.Publish({}));
		auto Bar = std::make_shared<MHorizontalBox>();
		int Opens = 0, Closes = 0;
		auto Tab = std::make_shared<MTabButton>(true, [&] { ++Opens; });
		Tab->SetContent(std::make_shared<MEllipsisLabel>("Surface_材质_0123456789_LongDocument"));
		Bar->AddChild(Tab, FMonaBoxSize::Fill());
		auto Close = std::make_shared<MTabCloseButton>([&] { ++Closes; });
		Bar->AddChild(Close, {}, {.Vertical = EMonaAlign::Center});
		auto Tool = std::make_shared<MEditorTool>(FEditorToolAction{[] { return FMonaMenuEntry{"Save", "Ctrl+S"}; }, [] {}},
			EEditorIcon::Count, EEditorIcon::Count);
		Tool->Initialize();
		Tool->Refresh(true);
		const auto Tip = Tool->GetToolTip();
		ASSERT_TRUE(Tip);
		EXPECT_EQ(Tip->Text, "Save");
		EXPECT_EQ(Tip->Shortcut, "Ctrl+S");
		Tool->Refresh(true);
		EXPECT_EQ(Tool->GetToolTip(), Tip);
		Bar->AddChild(Tool);
		FMonaWidgetRoot Root;
		Root.SetStyleSource(Theme.GetSource());
		ASSERT_TRUE(Root.SetContent(Bar));
		for (float Scale : {1.f, 1.25f, 1.5f, 2.f})
		{
			Root.SetSurface({200, 40}, Scale);
			Root.Update();
			EXPECT_GT(Tool->GetArrangedGeometry().GetLocalSize().x, 25.f);
			const auto Rect = Close->GetArrangedGeometry().Clip;
			EXPECT_GE(Rect.Max.x - Rect.Min.x, 22.f);
			const auto Point = (Rect.Min + Rect.Max) * (.5f * Scale);
			ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, Point}));
			ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, Point}));
		}
		EXPECT_EQ(Closes, 4);
		EXPECT_EQ(Opens, 0);
	}

	TEST(FEditorStyleTests, MenuKeepsFocusSkipsDisabledAndRefreshesAnOpenPopup)
	{
		FEditorStyle Publisher;
		ASSERT_TRUE(Publisher.Publish({}));
		FMonaWidgetRoot Root;
		Root.SetStyleSource(Publisher.GetSource());
		Root.SetSurface({260, 144}, 1);
		std::vector<FMonaMenuEntry> Items{{"Save", "Ctrl+S", false}, {"Play", "F5"}, {"Pause", "F6", false}, {"Step", "F7"}};
		std::vector<size_t> Calls;
		int DocumentVersion = 0;
		auto Anchor = MMenuAnchor::CreateMenu("Commands", Items.size(), [&](size_t I) { return Items.at(I); },
			[&](size_t I) { Calls.push_back(I); },
			[&] { return [&, Version = DocumentVersion] { return Version == DocumentVersion; }; });
		auto Bar = std::make_shared<MVerticalBox>();
		Bar->AddChild(Anchor);
		ASSERT_TRUE(Root.SetContent(Bar));
		ASSERT_TRUE(Root.SetFocus(Anchor));
		auto Key = [&](EKey Code) { return Root.Dispatch({EMonaInput::KeyDown, {}, Code}); };
		ASSERT_TRUE(Key(EKey::Enter));
		const auto Before = Root.Update();
		EXPECT_TRUE(Anchor->IsOpen());
		EXPECT_EQ(Root.GetFocus(), Anchor);
		Items[1] = {"Stop", "F8", true, true};
		Anchor->RefreshMenu();
		const auto After = Root.Update();
		EXPECT_NE(After, Before);
		Anchor->RefreshMenu();
		EXPECT_EQ(Root.Update(), After);
		ASSERT_TRUE(Key(EKey::Down) && Key(EKey::Enter));
		EXPECT_EQ(Calls, std::vector<size_t>{3});
		EXPECT_FALSE(Anchor->IsOpen());
		ASSERT_TRUE(Key(EKey::Enter) && Key(EKey::Escape));
		EXPECT_EQ(Root.GetFocus(), Anchor);
		ASSERT_TRUE(Key(EKey::Enter));
		Items[1].bEnabled = false;
		ASSERT_TRUE(Key(EKey::Enter));
		EXPECT_TRUE(Anchor->IsOpen());
		EXPECT_EQ(Calls.size(), 1u);
		Anchor->RefreshMenu();
		ASSERT_TRUE(Key(EKey::Enter));
		EXPECT_EQ(Calls, (std::vector<size_t>{3, 3}));
		ASSERT_TRUE(Key(EKey::Enter));
		++DocumentVersion;
		ASSERT_TRUE(Key(EKey::Enter));
		EXPECT_FALSE(Anchor->IsOpen());
		EXPECT_EQ(Calls.size(), 2u);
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

#if defined(_WIN32) || defined(__APPLE__)
	class FNativeMenuTests : public testing::Test
	{
	protected:
		std::shared_ptr<FGenericApplication> Previous;
		bool Exit = false;
		bool Initialized = false;
		auto SetUp() -> void override
		{
			ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
			if (!InitializeApplicationCore()) GTEST_SKIP() << "Desktop required";
			Initialized = true;
			Previous = GApp;
			Exit = GIsRequestingExit;
			Mona::FMonaApplication::Create();
		}
		auto TearDown() -> void override
		{
			if (!Initialized) return;
			Mona::FMonaApplication::Shutdown();
			GApp = std::move(Previous);
			GIsRequestingExit = Exit;
			ShutdownApplicationCore();
		}
	};

	TEST_F(FNativeMenuTests, CompactCommandPopupRoutesArrowsScrollAcceptAndEscape)
	{
		auto& App = Mona::FMonaApplication::Get();
		auto Window = std::make_shared<MWindow>();
		Window->SetTitle("Durin command menu test");
		Window->ReshapeWindow({100, 100}, {360, 190});
		std::vector<size_t> Calls;
		auto Menu = MMenuAnchor::CreateMenu("Commands", 24, [](size_t I) {
			return FMonaMenuEntry{std::format("Action {}", I), "F5", I != 1, I == 2};
		}, [&](size_t I) { Calls.push_back(I); });
		auto Box = std::make_shared<MVerticalBox>();
		Box->AddChild(Menu);
		ASSERT_TRUE(Window->SetContent(Box));
		Mona::FMonaSurfaceSubmission Last{};
		App.InitializeRenderer(std::make_unique<Durin::Tests::FMonaTestRenderer>([&](Mona::FMonaSurfaceSubmission Packet) { Last = std::move(Packet); }));
		ASSERT_TRUE(App.AddNativeWindow(Window, nullptr, false));
		FEditorStyle Theme;
		ASSERT_TRUE(Theme.Publish({}));
		ASSERT_TRUE(App.SetSurfaceStyleSource(Window, Theme.GetSource()));
		App.SetSurfaceDefaultFocus(Window, Menu);
		Window->ShowWindow();
		auto* Input = App.GetMessageHandler();
		const auto Native = Window->GetNativeWindow();
		Input->OnWindowFocus(Native, true);
		App.PrepareSurfaces();
		const auto Geometry = Window->GetWindowGeometryInScreen();
		const auto Arranged = Menu->GetArrangedGeometry();
		EXPECT_EQ(Arranged.SurfaceToPixels(Geometry.GetLogicalSize()), Window->GetViewportSize());
		const auto Center = (Arranged.Bounds.Min + Arranged.Bounds.Max) * .5f * Geometry.Scale;
		const auto Hit = App.LocateWindowUnderMouse(Geometry.ClientToDesktop(FVector2d(Center)));
		EXPECT_EQ(Hit.Window, Window);
		EXPECT_FALSE(Hit.Path.empty());
		Menu->RequestFocus();
		auto Key = [&](EKey Code) {
			Input->OnKeyDown(Native, Code, EKeyModFlags::None, false);
			Input->OnKeyUp(Native, Code, EKeyModFlags::None);
			App.PrepareSurfaces();
			App.SubmitSurfaces();
		};
		Key(EKey::Enter);
		ASSERT_TRUE(Menu->IsOpen());
		ASSERT_FALSE(Last.BatchData.Batches.empty());
		auto Highlight = [&]() -> std::optional<FMonaRect> {
			auto Quad = std::ranges::find(Last.BatchData.GetQuads(), FEditorTheme{}.Selection, &Mona::FMonaQuadInstance::Color);
			if (Quad == Last.BatchData.GetQuads().end()) return {};
			return Quad->Position;
		};
		const auto First = Highlight();
		ASSERT_TRUE(First);
		Key(EKey::Down);
		const auto Third = Highlight();
		ASSERT_TRUE(Third);
		EXPECT_GT(Third->Min.y, First->Min.y);
		EXPECT_LE(Third->Max.y, 1.001f);
		EXPECT_TRUE(std::ranges::any_of(Last.Resources, [](const auto& Resource) { return bool(Resource.Artwork); }));
		Key(EKey::Enter);
		EXPECT_EQ(Calls, std::vector<size_t>{2});
		EXPECT_TRUE(Menu->HasFocus());
		Key(EKey::Enter);
		Key(EKey::Up);
		const auto End = Highlight();
		ASSERT_TRUE(End);
		EXPECT_NEAR(End->Max.y, 1.f, .01f);
		Key(EKey::Enter);
		EXPECT_EQ(Calls, (std::vector<size_t>{2, 23}));
		Key(EKey::Enter);
		Key(EKey::Escape);
		EXPECT_FALSE(Menu->IsOpen());
		EXPECT_TRUE(Menu->HasFocus());
		EXPECT_EQ(Calls.size(), 2u);
		App.RequestDestroyWindow(Window);
	}

	TEST_F(FNativeMenuTests, NativeWindowReselectsArtworkAndGlyphsOnMonitorTransfer)
	{
		auto& App = Mona::FMonaApplication::Get();
		const auto Displays = EnumerateMonitors();
		const auto Other = std::ranges::find_if(Displays, [&](const auto& Display) {
			return Display.DpiScale != Displays.front().DpiScale;
		});
		if (Other == Displays.end()) GTEST_SKIP() << "Two displays at different scales required";
		const auto Brush = EditorIcon(EEditorIcon::Search);
		auto Icon = std::make_shared<MImage>(Brush);
		auto Label = std::make_shared<MLabel>("Search 搜索");
		auto Content = std::make_shared<MHorizontalBox>();
		Content->AddChild(Icon, {}, {.Vertical = EMonaAlign::Center});
		Content->AddChild(Label);
		auto Window = std::make_shared<MWindow>();
		Window->SetTitle("Durin icon scale test");
		Window->ReshapeWindow({100, 100}, {320, 160});
		ASSERT_TRUE(Window->SetContent(Content));
		Mona::FMonaSurfaceSubmission Last{};
		App.InitializeRenderer(std::make_unique<Durin::Tests::FMonaTestRenderer>([&](Mona::FMonaSurfaceSubmission Packet) { Last = std::move(Packet); }));
		ASSERT_TRUE(App.AddNativeWindow(Window, nullptr, false));
		FEditorStyle Theme;
		ASSERT_TRUE(Theme.Publish({}));
		ASSERT_TRUE(App.SetSurfaceStyleSource(Window, Theme.GetSource()));
		Window->ShowWindow();
		for (const auto* Display : {&Displays.front(), &*Other, &Displays.front(), &*Other, &Displays.front()})
		{
			const float Scale = Display->DpiScale;
			SCOPED_TRACE(Scale);
			const auto Pos = Display->WorkPosition;
			Window->ReshapeWindow({float(Pos.x + 80), float(Pos.y + 100)}, FVector2f{240, 90} * Scale);
			App.PollEvents();
			Last = {};
			App.PrepareSurfaces();
			App.SubmitSurfaces();
			EXPECT_FLOAT_EQ(Icon->GetArrangedGeometry().PixelScale, Scale);
			EXPECT_EQ(Icon->GetCachedDesiredSize(), FVector2f(16.f));
			ASSERT_EQ(Last.BatchData.Batches.size(), 1u);
			EXPECT_EQ(Last.ResourceFor(Last.BatchData.Batches.front().Image).Artwork, Brush.IconSource->Resolve(Scale));
			const auto Mask = Last.ResourceFor(Last.BatchData.Batches.back().Mask).Text;
			ASSERT_TRUE(Mask);
			const auto Revision = Mask->Revision;
			App.PrepareSurfaces();
			App.SubmitSurfaces();
			ASSERT_EQ(Last.BatchData.Batches.size(), 1u);
			EXPECT_EQ(Last.ResourceFor(Last.BatchData.Batches.back().Mask).Text, Mask);
			EXPECT_EQ(Mask->Revision, Revision);
		}
		App.RequestDestroyWindow(Window);
	}
#endif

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
		auto Combo = MComboBox::Create("Window", {"Viewport", "Details"}, [](size_t) { ADD_FAILURE(); });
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
		EXPECT_EQ(std::ranges::count(*Before, Shadow.Image, &FMonaDrawElement::Artwork), 9);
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
		EXPECT_EQ(Tinted->back().Text, Before->back().Text);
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
