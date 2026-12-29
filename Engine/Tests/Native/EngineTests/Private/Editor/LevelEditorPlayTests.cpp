#include "EditorHostFixture.h"
#include "LevelEditorSubsystem.h"
#include "DObject/Class.h"
#include "DObject/FunctionParameters.h"
#include "Engine/World.h"
#include "Modules/ModuleManager.h"
#include "Tools/EditorToolSubsystem.h"

namespace Durin
{
	class FLevelEditorPlayTests : public Testing::FEditorHostFixture
	{
	protected:
		auto SetUp() -> void override
		{
			FEditorHostFixture::SetUp();
			ASSERT_TRUE(FModuleManager::Get().LoadModule("LevelEditor"));
			Host->AddRegisteredEditorSubsystems();
			ASSERT_TRUE(Host->GetEditorSubsystem<DLevelEditorSubsystem>());
		}
	};

	TEST_F(FLevelEditorPlayTests, ToolsControlTheEditorPlayWorld)
	{
		auto* Tools = Host->GetEditorSubsystem<DEditorToolSubsystem>();
		ASSERT_TRUE(Tools);
		auto* World = NewObject<DWorld>(Host.Get(), "PlayTestWorld");
		ASSERT_TRUE(World->InitWorld({.Type = EWorldType::Editor}));
		FEditorEngineTestAccess::SetEditorWorld(*Host, World);
		ASSERT_EQ(Tools->CallNow({{"editor.pie", "play"}}).Status, EToolStatus::Succeeded);
		ASSERT_TRUE(Host->GetPlayWorld());
		EXPECT_NE(Tools->CallNow({{"editor.pie", "pause"}}).Status, EToolStatus::Succeeded);
		FToolRequest Pause{{"editor.pie", "pause"}, 1, FToolValue::FObject{{"paused", true}}};
		ASSERT_EQ(Tools->CallNow(Pause).Status, EToolStatus::Succeeded);
		EXPECT_TRUE(Host->GetPlayWorld()->IsPaused());
		const auto Status = Tools->CallNow({{"editor.pie", "status"}});
		ASSERT_EQ(Status.Status, EToolStatus::Succeeded);
		EXPECT_EQ(std::get<FToolValue::FObject>(Status.Data.Data).at("state"), FToolValue("paused"));
		ASSERT_EQ(Tools->CallNow({{"editor.pie", "stop"}}).Status, EToolStatus::Succeeded);
		Host->Tick(0.f, false);
		EXPECT_FALSE(Host->IsPlaying());
		FEditorEngineTestAccess::SetEditorWorld(*Host, nullptr);
	}

	TEST_F(FLevelEditorPlayTests, ReflectedRequestsAndQueriesControlPlayState)
	{
		auto* Levels = Host->GetEditorSubsystem<DLevelEditorSubsystem>();
		auto InvokeRequest = [&](const char* Name) {
			const auto* Function = Levels->GetClass()->FindFunctionByName(Name);
			ASSERT_NE(nullptr, Function);
			FFunctionParameterBuffer Parameters(*Function);
			Levels->ProcessEvent(Function, Parameters.GetView().data());
		};
		auto InvokeBool = [&](const char* Name, std::optional<bool> Paused = {}) -> bool {
			const auto* Function = Levels->GetClass()->FindFunctionByName(Name);
			EXPECT_NE(nullptr, Function);
			if (!Function) return false;
			FFunctionParameterBuffer Parameters(*Function);
			if (Paused) Parameters.GetParameter<bool>(0) = *Paused;
			Levels->ProcessEvent(Function, Parameters.GetView().data());
			return Parameters.GetReturnValue<bool>();
		};
		EXPECT_FALSE(InvokeBool("IsInPlayInEditor"));
		InvokeRequest("EditorRequestBeginPlay"); // No editor World: the request has no effect.
		EXPECT_FALSE(InvokeBool("IsInPlayInEditor"));
		EXPECT_FALSE(InvokeBool("SetPlaySessionPaused", true));
		InvokeRequest("EditorRequestEndPlay");
		EXPECT_FALSE(InvokeBool("IsInPlayInEditor"));

		auto* World = NewObject<DWorld>(Host.Get(), "ReflectedEditorWorld");
		ASSERT_TRUE(World->InitWorld({.Type = EWorldType::Editor}));
		FEditorEngineTestAccess::SetEditorWorld(*Host, World);
		InvokeRequest("EditorRequestBeginPlay");
		ASSERT_TRUE(InvokeBool("IsInPlayInEditor"));
		ASSERT_TRUE(Host->GetPlayWorld());
		EXPECT_TRUE(InvokeBool("SetPlaySessionPaused", true));
		EXPECT_TRUE(InvokeBool("IsPlaySessionPaused"));
		EXPECT_TRUE(Host->GetPlayWorld()->IsPaused());
		EXPECT_TRUE(InvokeBool("SetPlaySessionPaused", true));
		EXPECT_TRUE(InvokeBool("SetPlaySessionPaused", false));
		EXPECT_FALSE(InvokeBool("IsPlaySessionPaused"));
		InvokeRequest("EditorRequestEndPlay");
		EXPECT_TRUE(InvokeBool("IsInPlayInEditor"));
		Host->Tick(0.0f, false);
		EXPECT_FALSE(InvokeBool("IsInPlayInEditor"));
		InvokeRequest("EditorRequestEndPlay"); // Repeated end requests are harmless.
		FEditorEngineTestAccess::SetEditorWorld(*Host, nullptr);
	}

	TEST_F(FLevelEditorPlayTests, LevelEditorPlayServiceIsHostBoundAndRejectsWrongThreadAndRetirement)
	{
		TStrongObjectPtr<DLevelEditorSubsystem> Levels(Host->GetEditorSubsystem<DLevelEditorSubsystem>());
		ASSERT_TRUE(Levels);
		FEditorEngineTestAccess::SetState(*Host, EPlayState::Playing);
		EXPECT_TRUE(Levels->SetPlaySessionPaused(true));
		auto* Service = Levels.Get(); // The owning strong reference stays on GameThread until join.
		const auto WrongThread = std::async(std::launch::async, [Service] {
			Service->EditorRequestBeginPlay();
			Service->EditorRequestEndPlay();
			return std::array{Service->IsInPlayInEditor(), Service->IsPlaySessionPaused(), Service->SetPlaySessionPaused(false)};
		}).get();
		for (bool Result : WrongThread) EXPECT_FALSE(Result);
		EXPECT_TRUE(Host->IsPlaySessionPaused());
		FEditorEngineTestAccess::SetState(*Host, EPlayState::Stopped);
		StopHost();
		EXPECT_FALSE(Levels->IsInPlayInEditor());
		EXPECT_FALSE(Levels->IsPlaySessionPaused());
		Levels->EditorRequestBeginPlay();
		Levels->EditorRequestEndPlay();
		EXPECT_FALSE(Levels->SetPlaySessionPaused(false));
		StartHost();
		auto* Other = Host.Get();
		EXPECT_NE(Levels.Get(), Other->GetEditorSubsystem<DLevelEditorSubsystem>());
		FEditorEngineTestAccess::SetState(*Other, EPlayState::Playing);
		Levels->EditorRequestEndPlay(); // A retained retired service cannot control a later host.
		EXPECT_TRUE(Other->GetEditorSubsystem<DLevelEditorSubsystem>()->IsInPlayInEditor());
		FEditorEngineTestAccess::SetState(*Other, EPlayState::Stopped);
	}
}
