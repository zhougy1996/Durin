#include <gtest/gtest.h>

#include "Application/MonaApplication.h"
#include "ApplicationCoreGlobals.h"
#include "CoreGlobals.h"
#include "MainFrameExit.h"
#include "AssetCompatibilityWindow.h"
#include "ExportWindow.h"
#include "Editor/EditorEngine.h"
#include "DObject/StrongObjectPtr.h"
#include "Widgets/MonaWidgetRoot.h"
#include "Widgets/MControls.h"
#include "Window/GenericWindow.h"
#include "Settings/EditorSettings.h"
#include "Widgets/MWindow.h"

namespace Durin::MainFrame
{
	namespace
	{
		auto FindButton(FMonaWidgetRoot& Root, std::string_view Caption) -> std::shared_ptr<MButton>
		{
			for (float Y = 6; Y < 540; Y += 12)
				for (float X = 6; X < 960; X += 24)
					for (const auto& Entry : Root.GetBubblePath({X, Y}))
						if (auto Button = std::dynamic_pointer_cast<MButton>(Entry.Widget); Button && Button->GetCaption() == Caption)
							return Button;
			return {};
		}
	}

	TEST(FMainFrameWindowTests, ExportTracksSavePermissionAndRetiresClosedControls)
	{
		TStrongObjectPtr<DEditorEngine> Editor(NewObject<DEditorEngine>());
		bool Allowed = true;
		FExportWindow Window(*Editor, [&] { return Allowed; }, [] { return false; });
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({960, 540}, 1));
		ASSERT_TRUE(Root.SetContent(Window.Open()));
		Root.Update();
		auto Export = FindButton(Root, "Export...");
		ASSERT_TRUE(Export);
		EXPECT_TRUE(Export->IsEnabled());
		Allowed = false;
		Root.Update();
		EXPECT_FALSE(Export->IsEnabled());
		Window.Close();
		Allowed = true;
		Root.Update();
		EXPECT_FALSE(Export->IsEnabled());
		ASSERT_TRUE(Root.SetContent(Window.Open()));
		Root.Update();
		auto Reopened = FindButton(Root, "Export...");
		ASSERT_TRUE(Reopened);
		EXPECT_NE(Export, Reopened);
		EXPECT_TRUE(Reopened->IsEnabled());
	}

	TEST(FMainFrameWindowTests, CompatibilityStartsOnResultsWithoutApplicationQueue)
	{
		TStrongObjectPtr<DEditorEngine> Editor(NewObject<DEditorEngine>());
		FAssetCompatibilityWindow Window(*Editor, [] { return true; });
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({960, 540}, 1));
		ASSERT_TRUE(Root.SetContent(Window.Open({}, {})));
		Root.Update();
		EXPECT_TRUE(FindButton(Root, "Check Project Assets"));
		EXPECT_FALSE(FindButton(Root, "Cancel Check"));
		EXPECT_FALSE(FindButton(Root, "Apply"));
		Window.Close();
	}

	TEST(FMainFrameExitTests, PrimaryCloseCanBeCancelledThenApprovedWithIndependentWindows)
	{
		ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
		struct FRestore
		{
			std::shared_ptr<FGenericApplication> Previous = GApp;
			bool bExit = GIsRequestingExit;
			~FRestore()
			{
				Mona::FMonaApplication::Shutdown();
				GApp = std::move(Previous);
				GIsRequestingExit = bExit;
			}
		} Restore;
		GIsRequestingExit = false;
		Mona::FMonaApplication::Create();
		auto& App = Mona::FMonaApplication::Get();
		FMainFrameExit Exit;
		auto Primary = std::make_shared<MWindow>();
		auto Asset = std::make_shared<MWindow>();
		Primary->SetNativeWindow(std::make_shared<FGenericWindow>());
		Asset->SetNativeWindow(std::make_shared<FGenericWindow>());
		ASSERT_TRUE(App.AddWindow(Primary, false));
		ASSERT_TRUE(App.AddWindow(Asset, false));
		Primary->SetCloseRequestHandler([&] { Exit.Request(); });
		App.OnWindowCloseRequested(Primary->GetNativeWindow());
		ASSERT_TRUE(Exit.IsPending());
		Exit.Cancel();
		Exit.Approve();
		EXPECT_FALSE(IsEngineExitRequested());
		EXPECT_FALSE(Exit.IsApproved());

		App.OnWindowCloseRequested(Primary->GetNativeWindow());
		EXPECT_FALSE(IsEngineExitRequested());
		Exit.Approve();
		EXPECT_TRUE(Exit.IsApproved());
		EXPECT_TRUE(IsEngineExitRequested());
		App.FlushPendingWindowDestroys();
		EXPECT_EQ(App.GetWindows().size(), 2u);
	}

	TEST(FEditorSettingsTests, ScopedRegistrationRejectsDuplicatesAndTransfersOwnership)
	{
		auto& Registry = FEditorSettingsRegistry::Get();
		const auto HasPage = [&](std::string_view Id) {
			return std::ranges::any_of(Registry.GetPages(), [&](const auto& Page) { return Page.Id == Id; });
		};
		{
			FEditorSettingsPageRegistration First({.Id = "test.settings.first", .Label = "First", .Describe = [](ISettingsForm&) {}});
			ASSERT_TRUE(First.IsValid());
			FEditorSettingsPageRegistration Duplicate({.Id = "test.settings.first", .Label = "Duplicate", .Describe = [](ISettingsForm&) {}});
			EXPECT_FALSE(Duplicate.IsValid());
			FEditorSettingsPageRegistration Moved(std::move(First));
			EXPECT_FALSE(First.IsValid());
			EXPECT_TRUE(HasPage("test.settings.first"));
			FEditorSettingsPageRegistration Second({.Id = "test.settings.second", .Label = "Second", .Describe = [](ISettingsForm&) {}});
			Second = std::move(Moved);
			EXPECT_FALSE(HasPage("test.settings.second"));
			EXPECT_TRUE(HasPage("test.settings.first"));
		}
		EXPECT_FALSE(HasPage("test.settings.first"));
	}
}
