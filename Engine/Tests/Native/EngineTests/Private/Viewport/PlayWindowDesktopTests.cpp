#include "SceneViewportResourceFixture.h"
#include "Framework/Application/SlateApplication.h"
#include "ApplicationCoreGlobals.h"
#include "Client/SceneViewport.h"
#include "Editor/EditorActorSubsystemTestSupport.h"
#include "Editor/PlayWorldCommands.h"
#include "Rendering/MonaRHIRenderer.h"
#include "Widgets/MWindow.h"
#include "NativeAssetEnvironment.h"
#include "NativeTaskEnvironment.h"
#include "NativeTestEnvironments.h"

namespace Durin::Testing
{
	static TTestEnvironments<FTaskEnvironment, FAssetEnvironment> Environments;
}

namespace Durin
{
	TEST_F(FSceneViewportResourceTests, PlayWindowFailureAndCloseLeaveEditorRegistered)
	{
		ASSERT_FALSE(Mona::FSlateApplication::IsInitialized());
		ASSERT_TRUE(InitializeApplicationCore());
		struct FRestoreApplication
		{
			std::shared_ptr<FGenericApplication> Previous = GApp;
			bool bPreviousExit = GIsRequestingExit;
			~FRestoreApplication()
			{
				Mona::FSlateApplication::Shutdown();
				GApp = std::move(Previous);
				GIsRequestingExit = bPreviousExit;
				ShutdownApplicationCore();
			}
		} Restore;
		Mona::FSlateApplication::Create();
		auto& Application = Mona::FSlateApplication::Get();
		Application.InitializeRenderer(std::make_unique<Mona::FMonaRHIRenderer>());
		Tests::FActorEditorFixture Fixture;
		auto* Editor = Fixture.GetEditor();
		auto* World = Fixture.GetWorld();
		auto Previous = FSceneViewport::CreateOffscreen(nullptr);
		FEditorEngineTestAccess::SetStartupViewport(*Editor, Previous);
		const FPlayRequest Request{.SourceLevel = World->GetPersistentLevel(),
			.Destination = EPlayDestination::NewWindow, .GameMode = nullptr};
		std::string Error;
		EXPECT_FALSE(Editor->StartPlaySession(Request, &Error));
		EXPECT_EQ(Error, "Play viewport creation failed.");
		EXPECT_EQ(Editor->GetWorld(), World);
		EXPECT_EQ(Editor->GetMainSceneViewport(), Previous);
		EXPECT_TRUE(World->GetCurrentLevel());
		Application.DestroyWindowsImmediately();
		FMonaInputBindingManager Registry;
		FPlayWorldBindings Play(Registry);
		FPlayWorldCommands Commands(*Editor, Play, [&](FPlayRequest& Out) {
			Out = Request;
			return true;
		}, [](std::string Message) { ADD_FAILURE() << Message; });
		ASSERT_TRUE(Registry.SetActiveChord(Play.Pause, {EKey::F9}));
		RHI.bAllowWindow = true;
		ASSERT_TRUE(Editor->StartPlaySession(Request, &Error)) << Error;
		ASSERT_TRUE(Editor->IsPlayingInNewWindow());
		ASSERT_TRUE(Editor->GetMainSceneViewport()->IsWindowBacked());
		EXPECT_TRUE(World->GetCurrentLevel());
		ASSERT_EQ(Application.GetWindows().size(), 1u);
		auto* Input = Application.GetMessageHandler();
		EXPECT_EQ(Commands.GetBindings().Pause->ActiveChord.Key, EKey::F6);
		const auto First = Application.GetWindows().front()->GetNativeWindow();
		Input->OnWindowFocus(First, true);
		EXPECT_TRUE(Input->OnKeyDown(First, EKey::F6, EKeyModFlags::None, false));
		EXPECT_TRUE(Editor->IsPlaySessionPaused());
		Input->OnKeyUp(First, EKey::F6, EKeyModFlags::None);
		Application.RequestDestroyWindow(Application.GetWindows().front());
		Application.DestroyWindowsImmediately();
		Editor->Tick(0.01f, false);
		EXPECT_FALSE(Editor->IsPlaying());
		EXPECT_EQ(Editor->GetWorld(), World);
		EXPECT_EQ(Editor->GetMainSceneViewport(), Previous);
		EXPECT_TRUE(World->GetCurrentLevel());
		EXPECT_EQ(Commands.GetBindings().Pause->ActiveChord.Key, EKey::F9);
	}
}
