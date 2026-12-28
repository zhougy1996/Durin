#include <gtest/gtest.h>

#include "Application/MonaApplication.h"
#include "ApplicationCoreGlobals.h"
#include "CoreGlobals.h"
#include "MainFrameExit.h"
#include "Window/GenericWindow.h"
#include "Settings/EditorSettings.h"
#include "Widgets/MWindow.h"

namespace Durin::MainFrame
{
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
