#include "Panels/ConsoleToolAdapter.h"
#include "Panels/ConsoleSession.h"
#include "Logging/Logger.h"
#include "Panels/MActivityHistory.h"
#include "Widgets/MonaWidgetRoot.h"
#include "Panels/ConsoleToolArguments.h"
#include "Tools/NativeToolset.h"
#include "Editor/EditorEngineTestSupport.h"
#include "Modules/ModuleManager.h"
#include "LevelEditorSubsystem.h"
#include "DObject/Class.h"
#include "DObject/FunctionParameters.h"
#include "DObject/StrongObjectPtr.h"
#include "Engine/World.h"
#include "Engine/Level.h"
#include "NativeDObjectTestSupport.h"
#include "LogTestSupport.h"
#include "NativeTestSupport.h"
#include "Transactions/Transactor.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "Json/Json.h"
#include "Notifications/Notification.h"

#include <gtest/gtest.h>

namespace
{
	struct FReplayBarrier
	{
		explicit FReplayBarrier(Durin::DTransactor* Transactor) : Buffer(static_cast<Durin::DTransBuffer&>(*Transactor))
		{ Durin::FTransBufferTestAccess::SetHistoryBusy(Buffer, true); }
		~FReplayBarrier() { Durin::FTransBufferTestAccess::SetHistoryBusy(Buffer, false); }
		Durin::DTransBuffer& Buffer;
	};
}


namespace Durin::MainFrame
{
	namespace
	{
		auto EchoDescriptor() -> FToolDescriptor
		{
			FToolDescriptor Descriptor{.Name = "echo"};
			Descriptor.Input.Properties.emplace("text", FToolSchema(EToolValueType::String));
			Descriptor.Input.Properties.at("text").Default = "default";
			Descriptor.Output = Descriptor.Input;
			return Descriptor;
		}
		auto ResultField(const FConsoleCommandResult& Result, std::string_view Name) -> std::string
		{
			FJsonDocument Document;
			if (auto Parsed = Document.Parse(Result.Message); !Parsed) { ADD_FAILURE() << Result.Message; return {}; }
			return Document.GetRootView().GetView(Name).GetString();
		}
		class FConsoleToolTests : public testing::Test
		{
		protected:
			auto SetUp() -> void override
			{
				Testing::InitializeDObjectSystemForTests();
				Host = NewHost();
				ASSERT_TRUE(FModuleManager::Get().LoadModule("LevelEditor"));
				ASSERT_NO_THROW(Host->AddRegisteredEditorSubsystems());
				Adapter = std::make_unique<FConsoleToolAdapter>(*Host, Legacy);
				Temp = Testing::CreateTestFixtureDirectory("ConsoleTools");
			}
			auto TearDown() -> void override
			{
				Adapter.reset(); Registration.Reset(); Toolset.reset();
				for (auto& Editor : Editors) { Editor->PreExit(); MarkObjectHierarchyAsGarbage(Editor.Get()); }
				Editors.clear(); CollectGarbage(Durin::EObjectFlags::Standalone);
				Testing::RemoveTestWorkDirectory(Temp);
			}
			auto NewHost() -> DEditorEngine*
			{
				auto* Editor = NewObject<DEditorEngine>();
				Editors.emplace_back(Editor); EXPECT_NO_THROW(FEditorEngineTestAccess::StartEditor(*Editor)); return Editor;
			}
			auto Register(FToolDescriptor Descriptor = EchoDescriptor()) -> void
			{
				FToolBinding Binding{std::move(Descriptor)};
				Binding.Handler = [&](const auto& Request, const auto& Context) {
					++Calls; LastArguments = Request.Arguments; LastSource = Context.Source;
					if (Busy) return FToolResult{EToolStatus::Failed, {}, {{EToolError::Busy, "Domain busy", {}}}};
					return FToolResult{EToolStatus::Succeeded, Request.Arguments};
				};
				Toolset = std::make_unique<FNativeToolset>("tests", "Console test tools", std::vector<FToolBinding>{std::move(Binding)});
				Registration = RegisterModularFeature(*Toolset);
			}
			auto File(std::string_view Text) -> std::string
			{
				auto Path = Temp / "arguments with spaces.json";
				std::ofstream Stream(Path, std::ios::binary | std::ios::trunc);
				Stream.write(Text.data(), static_cast<std::streamsize>(Text.size())); Stream.close();
				return "\"" + Path.string() + "\"";
			}
			auto Tools() -> DEditorToolSubsystem* { return Host->GetEditorSubsystem<DEditorToolSubsystem>(); }
			FConsoleCommandRegistry Legacy;
			std::unique_ptr<FConsoleToolAdapter> Adapter;
			std::unique_ptr<FNativeToolset> Toolset;
			FModularFeatureRegistration Registration;
			std::vector<TStrongObjectPtr<DEditorEngine>> Editors;
			DEditorEngine* Host = nullptr;
			std::filesystem::path Temp;
			FToolValue LastArguments;
			EToolSource LastSource = EToolSource::Native;
			int Calls = 0;
			bool Busy = false;
		};
	}

	TEST_F(FConsoleToolTests, ConsumesPendingStartupLogsAndReportsOverflowOnce)
	{
		FLogger Logger;
		ASSERT_TRUE(Logger.Initialize({.ConsoleLevel = ELogLevel::Fatal, .FileLevel = ELogLevel::Fatal,
			.PendingLogCapacity = 2, .LogDirectory = Temp}));
		Logger.Log(ELogLevel::Info, std::source_location::current(), "Launch", "Evicted");
		Logger.Log(ELogLevel::Warn, std::source_location::current(), "Launch", "[Startup] Early warning");
		Logger.Log(ELogLevel::Info, std::source_location::current(), "Launch", "Ready");
		ASSERT_TRUE(Testing::WaitForLogDispatch());

		FConsoleSession Session(*Host, Logger);
		Session.Tick(0.f);
		Session.Tick(0.f);
		ASSERT_EQ(Session.GetRecords().size(), 3u);
		EXPECT_EQ(Session.GetUnreadImportantRecordCount(), 1u);
		EXPECT_EQ(std::ranges::count(Session.GetRecords(), EConsoleRecordType::Warning, &FConsoleRecord::Type), 1);
		Session.SetFilter("startup", ELogLevel::Trace);
		EXPECT_EQ(Session.GetVisible().size(), 1u);
		const auto Text = Session.CopyText();
		EXPECT_TRUE(Text.contains("Early warning"));
		EXPECT_FALSE(Text.contains("Ready"));
	}

	TEST_F(FConsoleToolTests, EditorConsumesHiddenConsoleReceiptOnce)
	{
		Register();
		FConsoleSession Session(*Host, FLogger::Get());
		{
			FReplayBarrier Transaction(Host->GetTransactor());
			Session.ExecuteCommand("tests/echo");
			EXPECT_EQ(0, Calls);
		}
		Host->Tick(0.f, false);
		Host->Tick(0.f, false);
		Host->Tick(0.f, false);
		EXPECT_EQ(1, Calls);
		EXPECT_EQ(1, std::ranges::count_if(Session.GetRecords(), [](const auto& Record) {
			return Record.Type == EConsoleRecordType::Result && Record.Text.contains("default");
		}));
	}

	TEST(FConsolePresentationTests, HiddenSourceRemainsSearchableAndCopyable)
	{
		FConsoleRecord Record;
		Record.Log = FLogRecord("Renderer");
		Record.Log.Message = "[ShaderCache] Loaded";
		EXPECT_TRUE(Record.Matches(ELogLevel::Info, "renderer"));
		const auto Text = FormatConsoleRecord(Record);
		EXPECT_TRUE(Text.contains("ShaderCache"));
		EXPECT_TRUE(Text.contains("Renderer"));
		EXPECT_TRUE(Text.ends_with("Loaded"));
	}

	TEST_F(FConsoleToolTests, IssueFilterCountsSearchMatchesAndCopiesOnlyVisibleRecords)
	{
		FConsoleSession Session(*Host, FLogger::Get());
		Session.Clear();
		Session.ExecuteCommand("missing_console_test_command");
		Session.SetFilter("missing_console_test_command", ELogLevel::Fatal);
		ASSERT_EQ(Session.GetErrorCount(), 1u);
		EXPECT_EQ(Session.GetWarningCount(), 0u);
		Session.SetIssueFilter(EConsoleIssue::Error);
		ASSERT_EQ(Session.GetVisible().size(), 1u);
		EXPECT_FALSE(Session.CopyText().contains("> missing_console_test_command"));
		EXPECT_TRUE(Session.CopyText().contains("missing_console_test_command"));
		Session.SetIssueFilter(EConsoleIssue::Warning);
		EXPECT_TRUE(Session.CopyText().empty());
		EXPECT_EQ(Session.GetErrorCount(), 1u);
		Session.SetIssueFilter(EConsoleIssue::None);
		EXPECT_EQ(Session.GetMinimum(), ELogLevel::Fatal);
		EXPECT_EQ(Session.GetVisible().size(), 2u);
		Session.SetFilter("no_match_for_console_test", ELogLevel::Debug);
		EXPECT_EQ(Session.GetErrorCount(), 0u);
	}

	TEST_F(FConsoleToolTests, CompletingProgressDuringCancelPressCannotInvokeReplacementAction)
	{
		auto& Manager = Host->GetNotificationManager();
		const auto Id = Manager.BeginProgress({.Message = "Building",
			.Action = FNotificationAction{"Open", {}, [&] { ++Calls; }}, .Cancel = [&] { ++Calls; }});
		Host->Tick(0.f, false);
		auto Toasts = MActivityToasts::Create(*Host);
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({420, 240}, 1) && Root.SetContent(Toasts));
		Root.Update();
		ASSERT_TRUE(Root.Navigate(EMonaNavigation::Next));
		ASSERT_TRUE(Root.GetFocus());
		ASSERT_EQ(FName("ActivityAction"), Root.GetFocus()->GetName());
		const auto Bounds = Root.GetFocus()->GetArrangedGeometry().Bounds;
		const auto Point = (Bounds.Min + Bounds.Max) * .5f;
		ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, Point}));
		ASSERT_TRUE(Root.GetCapture());
		Manager.CompleteProgress(Id);
		Host->Tick(0.f, false);
		Root.Update();
		Root.Dispatch({EMonaInput::Up, Point});
		EXPECT_FALSE(Root.GetCapture());
		EXPECT_EQ(0, Calls);
		EXPECT_TRUE(Manager.InvokeAction(Id));
		EXPECT_EQ(1, Calls);
	}

	TEST_F(FConsoleToolTests, ToastLimitPrefersProgressAndIgnoresHistoryOnlyRecords)
	{
		auto& Manager = Host->GetNotificationManager();
		const auto Progress = Manager.BeginProgress({.Message = "Working"});
		for (int I = 0; I < 6; ++I) Manager.Post({.Message = std::to_string(I)});
		Manager.Post({.Message = "Hidden", .Presentation = ENotificationPresentation::HistoryOnly});
		Host->Tick(0.f, false);
		const auto Visible = MActivityToasts::VisibleToasts(Manager);
		ASSERT_EQ(5u, Visible.size());
		EXPECT_EQ(Progress, Visible.front().Id);
		EXPECT_EQ("5", Visible[1].Message);
		EXPECT_EQ("2", Visible.back().Message);
		Manager.Dismiss(Progress);
		Host->Tick(0.f, false);
		EXPECT_EQ("5", MActivityToasts::VisibleToasts(Manager).front().Message);
		EXPECT_EQ(8u, Manager.GetHistory().size());
	}

	TEST_F(FConsoleToolTests, NotificationSubsystemUsesFrameDeltaWithoutMainFrame)
	{
		auto& Notifications = Host->GetNotificationManager();
		const auto Id = Notifications.Post({.Message = "Headless notification", .DurationSeconds = 1.0f});
		Host->Tick(0.0f, false);
		const auto Find = [&] {
			return std::ranges::find(Notifications.GetNotifications(), Id, &FNotification::Id);
		};
		ASSERT_NE(Notifications.GetNotifications().end(), Find());
		Host->Tick(0.25f, false);
		ASSERT_NE(Notifications.GetNotifications().end(), Find());
		ASSERT_TRUE(Find()->RemainingSeconds);
		EXPECT_FLOAT_EQ(0.75f, *Find()->RemainingSeconds);
		Host->Tick(0.8f, false);
		EXPECT_EQ(Notifications.GetNotifications().end(), Find());
	}

	TEST_F(FConsoleToolTests, TracyToolsAreDiscoverableAndStatusUsesStructuredConsoleOutput)
	{
		ASSERT_TRUE(FModuleManager::Get().LoadModule("MainFrame"));
		EXPECT_EQ((std::vector<std::string>{"editor.tracy/launch", "editor.tracy/open_capture",
			"editor.tracy/status"}), Adapter->FindCompletions("editor.tracy/"));
		const auto Help = Adapter->Execute("help editor.tracy/open_capture");
		ASSERT_TRUE(Help.bSuccess);
		EXPECT_NE(std::string::npos, Help.Message.find("--path"));
		const auto Result = Adapter->Execute("editor.tracy/status");
		ASSERT_TRUE(Result.bSuccess) << Result.Message;
		FJsonDocument Output;
		ASSERT_TRUE(Output.Parse(Result.Message));
		EXPECT_FALSE(Output.GetRootView().GetView("message").GetString().empty());
		EXPECT_FALSE(Adapter->Execute("editor.tracy/status --unknown true").bSuccess);
		EXPECT_FALSE(Adapter->Execute("editor.tracy/open_capture").bSuccess);
		EXPECT_FALSE(Adapter->Execute("editor.tracy/open_capture --path ''").bSuccess);
		const auto Missing = Adapter->Execute("editor.tracy/open_capture --path 'missing.tracy'");
		EXPECT_FALSE(Missing.bSuccess);
		EXPECT_NE(std::string::npos, Missing.Message.find("does not exist or is not a .tracy file"));
	}

	TEST_F(FConsoleToolTests, NamePoolStatsAreDiscoverableAndCallableWithoutArguments)
	{
		ASSERT_TRUE(FModuleManager::Get().LoadModule("MainFrame"));
		EXPECT_EQ((std::vector<std::string>{"core.namepool/stats"}), Adapter->FindCompletions("core.namepool/"));
		const auto Help = Adapter->Execute("help core.namepool/stats");
		ASSERT_TRUE(Help.bSuccess);
		EXPECT_TRUE(Help.Message.contains("name_count"));
		auto Descriptor = Tools()->DescribeTool({"core.namepool", "stats"});
		ASSERT_TRUE(Descriptor);
		EXPECT_EQ(EToolEffect::ReadOnly, Descriptor->Effects);
		EXPECT_EQ(EToolRetryPolicy::Idempotent, Descriptor->RetryPolicy);
		const auto Result = Adapter->Execute("core.namepool/stats");
		ASSERT_TRUE(Result.bSuccess) << Result.Message;
		FJsonDocument Output;
		ASSERT_TRUE(Output.Parse(Result.Message));
		const auto Root = Output.GetRootView();
		EXPECT_EQ(Descriptor->Output.Properties.size(), 3u);
		EXPECT_GT(Root.GetView("name_count").GetUInt(), 0u);
		EXPECT_GT(Root.GetView("used_bytes").GetUInt(), 0u);
		EXPECT_LE(Root.GetView("used_bytes").GetUInt(), Root.GetView("allocated_bytes").GetUInt());
		EXPECT_FALSE(Adapter->Execute("core.namepool/stats --unknown true").bSuccess);
		EXPECT_FALSE(Adapter->Execute("core.namepool/stats unexpected").bSuccess);
	}

	TEST_F(FConsoleToolTests, ParsesTypedScalarsDefaultsAndPathsWithoutLegacyEscaping)
	{
		auto Descriptor = EchoDescriptor();
		Descriptor.Input.Properties.emplace("enabled", FToolSchema(EToolValueType::Boolean));
		Descriptor.Input.Properties.emplace("count", FToolSchema(EToolValueType::Integer));
		Descriptor.Input.Properties.emplace("id", FToolSchema(EToolValueType::UnsignedInteger));
		Descriptor.Input.Properties.emplace("ratio", FToolSchema(EToolValueType::Number));
		Descriptor.Output = Descriptor.Input; Register(Descriptor);
		auto Result = Adapter->Execute(R"(tests/echo --enabled true --count -9 --id 18446744073709551615 --ratio 1.25 --text 'C:\Temp\a b.txt')");
		ASSERT_TRUE(Result.bSuccess) << Result.Message;
		const auto& Object = std::get<FToolValue::FObject>(LastArguments.Data);
		EXPECT_EQ(FToolValue(uint64{18446744073709551615ull}), Object.at("id"));
		EXPECT_EQ(FToolValue(R"(C:\Temp\a b.txt)"), Object.at("text"));
		EXPECT_EQ(EToolSource::Console, LastSource);
		FJsonDocument Output; ASSERT_TRUE(Output.Parse(Result.Message));
		EXPECT_EQ(uint64{18446744073709551615ull}, Output.GetRootView().GetView("id").GetUInt());
		EXPECT_TRUE(Adapter->Execute("tests/echo").bSuccess);
		EXPECT_EQ(FToolValue("default"), std::get<FToolValue::FObject>(LastArguments.Data).at("text"));
	}

	TEST_F(FConsoleToolTests, RejectsInvalidOptionsEnumsNumbersAndInlineContainersWithoutExecution)
	{
		auto Descriptor = EchoDescriptor();
		Descriptor.Input.Properties.at("text").Enum = {"a", "b"}; Descriptor.Input.Properties.at("text").Default = "a";
		Descriptor.Input.Properties.emplace("enabled", FToolSchema(EToolValueType::Boolean));
		Descriptor.Input.Properties.emplace("count", FToolSchema(EToolValueType::Integer));
		Descriptor.Input.Properties.emplace("id", FToolSchema(EToolValueType::UnsignedInteger));
		Descriptor.Input.Properties.emplace("ratio", FToolSchema(EToolValueType::Number));
		FToolSchema Array(EToolValueType::Array); Array.Items = std::make_unique<FToolSchema>(EToolValueType::Integer);
		Descriptor.Input.Properties.emplace("items", std::move(Array)); Descriptor.Output = Descriptor.Input; Register(Descriptor);
		for (const auto* Input : {"--enabled yes", "--count 2x", "--count 9223372036854775808", "--id -1", "--ratio nan", "--ratio inf",
			"--unknown 1", "--count 1 --count 2", "--text c", "--items [1]", "--text", "--text 'unterminated"})
			EXPECT_FALSE(Adapter->Execute(std::string("tests/echo ") + Input).bSuccess) << Input;
		EXPECT_FALSE(Adapter->Execute("TESTS/ECHO").bSuccess);
		EXPECT_FALSE(Adapter->Execute(R"(tests/echo\)").bSuccess);
		EXPECT_FALSE(Adapter->Execute(R"(tests\/echo)").bSuccess);
		EXPECT_EQ(0, Calls);
	}

	TEST_F(FConsoleToolTests, StructuredQuotesEscapeOnlyTheirDelimiterAndBackslash)
	{
		auto Tokens = TokenizeToolText(R"(tests/echo --text "a\"b\\c" --other 'd\'e\\f')");
		ASSERT_TRUE(Tokens);
		EXPECT_EQ((std::vector<std::string>{"tests/echo", "--text", R"(a"b\c)", "--other", R"(d'e\f)"}), *Tokens);
		Tokens = TokenizeToolText("tests/echo --text \"\" trailing\\"); ASSERT_TRUE(Tokens);
		EXPECT_EQ("", (*Tokens)[2]); EXPECT_EQ("trailing\\", (*Tokens)[3]);
	}

	TEST_F(FConsoleToolTests, LoadsBoundedOwnedNestedJsonWithExactIntegerTypes)
	{
		auto Descriptor = EchoDescriptor();
		FToolSchema Nested(EToolValueType::Object); Nested.Properties.emplace("id", FToolSchema(EToolValueType::UnsignedInteger));
		FToolSchema Array(EToolValueType::Array); Array.Items = std::make_unique<FToolSchema>(EToolValueType::Integer);
		Nested.Properties.emplace("values", std::move(Array));
		Descriptor.Input.Properties.emplace("nested", std::move(Nested)); Descriptor.Output = Descriptor.Input; Register(Descriptor);
		auto Result = Adapter->Execute("tests/echo --args-file " + File(R"({"nested":{"id":18446744073709551615,"values":[-1,9223372036854775807]},"text":"quoted \\\" value"})"));
		ASSERT_TRUE(Result.bSuccess) << Result.Message;
		const auto& NestedObject = std::get<FToolValue::FObject>(std::get<FToolValue::FObject>(LastArguments.Data).at("nested").Data);
		EXPECT_EQ(FToolValue(uint64{18446744073709551615ull}), NestedObject.at("id"));
		EXPECT_EQ(FToolValue(int64{9223372036854775807ll}), std::get<FToolValue::FArray>(NestedObject.at("values").Data)[1]);
		EXPECT_EQ(1, Calls);
	}

	TEST_F(FConsoleToolTests, RejectsMixedInvalidDuplicateUnknownAndOversizedJsonFiles)
	{
		Register();
		for (auto Text : {R"({"text":"a","text":"b"})", R"({"unknown":1})", R"({"text":null})", "[]", "{", "{\"text\":\"\xff\"}"})
			EXPECT_FALSE(Adapter->Execute("tests/echo --args-file " + File(Text)).bSuccess) << Text;
		EXPECT_FALSE(Adapter->Execute("tests/echo --args-file " + File("{}") + " --text x").bSuccess);
		EXPECT_FALSE(Adapter->Execute("tests/echo --text x --args-file " + File("{}")).bSuccess);
		EXPECT_FALSE(Adapter->Execute("tests/echo --args-file " + File(std::string(MaxConsoleToolTextBytes + 1, ' '))).bSuccess);
		EXPECT_FALSE(Adapter->Execute("tests/echo --args-file " + File(R"({"text":1})")).bSuccess);
		EXPECT_FALSE(Adapter->Execute("tests/echo --text " + std::string(MaxConsoleToolTextBytes, 'x')).bSuccess);
		EXPECT_EQ(0, Calls);
	}

	TEST_F(FConsoleToolTests, RejectsJsonNumericOverflowRatherThanRoundingIntegers)
	{
		auto Descriptor = EchoDescriptor(); Descriptor.Input.Properties.emplace("count", FToolSchema(EToolValueType::Integer));
		Descriptor.Input.Properties.emplace("id", FToolSchema(EToolValueType::UnsignedInteger)); Descriptor.Output = Descriptor.Input; Register(Descriptor);
		for (auto Text : {R"({"count":9223372036854775808})", R"({"count":1.5})", R"({"id":-1})", R"({"id":18446744073709551616})"})
			EXPECT_FALSE(Adapter->Execute("tests/echo --args-file " + File(Text)).bSuccess) << Text;
		EXPECT_EQ(0, Calls);
	}

	TEST_F(FConsoleToolTests, MergesHelpAndCompletionAndFailsClosedOnNameCollisions)
	{
		Register();
		auto Matches = Adapter->FindCompletions("tests/"); EXPECT_EQ((std::vector<std::string>{"tests/echo"}), Matches);
		EXPECT_NE(std::string::npos, Adapter->Execute("help tests/echo").Message.find("--text"));
		EXPECT_NE(std::string::npos, Adapter->Execute("help").Message.find("editor.pie/pause"));
		int LegacyCalls = 0;
		ASSERT_NE(0u, Legacy.RegisterCommand({"TESTS/ECHO", "collision", "", [&](auto) { ++LegacyCalls; return FConsoleCommandResult::Success(); }}));
		EXPECT_FALSE(Adapter->Execute("tests/echo").bSuccess);
		EXPECT_FALSE(Adapter->Execute(R"(tests\/echo)").bSuccess);
		EXPECT_NE(std::string::npos, Adapter->Execute("help tests/echo").Message.find("[COLLISION]"));
		ASSERT_NE(0u, Legacy.RegisterCommand({"editor.pie/status", "collision", "", [&](auto) { ++LegacyCalls; return FConsoleCommandResult::Success(); }}));
		EXPECT_FALSE(Adapter->Execute("editor.pie/status").bSuccess);
		EXPECT_EQ(0, LegacyCalls); EXPECT_EQ(0, Calls);
	}

	TEST_F(FConsoleToolTests, LeavesLegacyArgumentsInTheirOriginalParser)
	{
		ASSERT_NE(0u, Legacy.RegisterCommand({"legacy.echo", "Legacy", "legacy.echo <args>", [](std::span<const std::string> Args) {
			std::string Text; for (const auto& Arg : Args) Text += "[" + Arg + "]";
			return FConsoleCommandResult::Success(Text);
		}}));
		for (const auto* Line : {R"(legacy.echo "hello world" C:\Temp\x)", R"(legacy.echo 'a\'b')", R"(legacy.echo trailing\)", "legacy.echo \"unterminated"})
		{
			auto Expected = Legacy.Execute(Line), Actual = Adapter->Execute(Line);
			EXPECT_EQ(Expected.bSuccess, Actual.bSuccess); EXPECT_EQ(Expected.Message, Actual.Message);
		}
	}

	TEST_F(FConsoleToolTests, PIECallsUseTheAdmittingEditorAndRejectRemovedCompatibilityCommands)
	{
		auto* Other = NewObject<DEditorEngine>();
		Editors.emplace_back(Other);
		EXPECT_EQ(Host, GEditor);
		EXPECT_FALSE(Other->ActivateEditor());
		for (const auto* Removed : {"pie.status", "pie.play", "pie.stop", "pie.pause", "pie.pause toggle", "editor.pie/toggle_pause"})
			EXPECT_FALSE(Adapter->Execute(Removed).bSuccess) << Removed;
		EXPECT_TRUE(Adapter->FindCompletions("pie.").empty());
		EXPECT_FALSE(Tools()->DescribeTool({"editor.pie", "toggle_pause"}));
		auto Set = Tools()->DescribeToolset("editor.pie"); ASSERT_TRUE(Set);
		ASSERT_EQ(4u, Set->Descriptor.Tools.size());
		auto Native = Tools()->CallNow({{"editor.pie", "status"}, 1});
		auto Console = Adapter->Execute("editor.pie/status"); ASSERT_TRUE(Console.bSuccess);
		EXPECT_EQ(FormatConsoleToolResult(Native).Message, Console.Message);
		EXPECT_EQ("stopped", ResultField(Console, "state"));
		EXPECT_FALSE(Adapter->Execute("editor.pie/stop").bSuccess);
		EXPECT_FALSE(Adapter->Execute("editor.pie/pause --paused true").bSuccess);
		EXPECT_FALSE(Adapter->Execute("editor.pie/play").bSuccess);
		FEditorEngineTestAccess::SetState(*Host, EPlayState::Playing);
		EXPECT_FALSE(Adapter->Execute("editor.pie/pause").bSuccess);
		EXPECT_TRUE(Adapter->Execute("editor.pie/pause --paused true").bSuccess);
		EXPECT_TRUE(Host->IsPlaySessionPaused()); EXPECT_FALSE(Other->IsPlaying());
		EXPECT_TRUE(Adapter->Execute("editor.pie/pause --paused false").bSuccess);
		EXPECT_FALSE(Host->IsPlaySessionPaused());
		EXPECT_TRUE(Adapter->Execute("editor.pie/pause --paused true").bSuccess);
		EXPECT_TRUE(Adapter->Execute("editor.pie/pause --paused true").bSuccess);
		EXPECT_TRUE(Host->IsPlaySessionPaused());
		FEditorEngineTestAccess::SetState(*Host, EPlayState::Stopped);
	}

	TEST_F(FConsoleToolTests, QueuedExplicitPauseStatesPublishStructuredReceipts)
	{
		FEditorEngineTestAccess::SetState(*Host, EPlayState::Playing);
		{
			FReplayBarrier Transaction(Host->GetTransactor());
			EXPECT_FALSE(Tools()->CanCallNow());
			EXPECT_NE(std::string::npos, Adapter->Execute("editor.pie/pause --paused true").Message.find("Queued invocation"));
			EXPECT_NE(std::string::npos, Adapter->Execute("editor.pie/pause --paused false").Message.find("Queued invocation"));
			EXPECT_TRUE(Adapter->Poll().empty());
			Host->SetPlaySessionPaused(true);
		}
		EXPECT_TRUE(Tools()->CanCallNow());
		for (int I = 0; I < 3; ++I) Tools()->TickTools();
		auto Results = Adapter->Poll(); ASSERT_EQ(2u, Results.size());
		EXPECT_TRUE(Results[0].bSuccess); EXPECT_TRUE(Results[1].bSuccess);
		EXPECT_NE(std::string::npos, Results[0].Message.find("paused"));
		EXPECT_NE(std::string::npos, Results[1].Message.find("playing"));
		EXPECT_FALSE(Host->IsPlaySessionPaused()); EXPECT_TRUE(Adapter->Poll().empty());
		FEditorEngineTestAccess::SetState(*Host, EPlayState::Stopped);
	}

	TEST_F(FConsoleToolTests, DoesNotRetryAProviderBusyFailure)
	{
		Register(); Busy = true;
		EXPECT_FALSE(Adapter->Execute("tests/echo").bSuccess);
		Tools()->TickTools(); EXPECT_TRUE(Adapter->Poll().empty()); EXPECT_EQ(1, Calls);
		{
			FReplayBarrier Transaction(Host->GetTransactor());
			EXPECT_TRUE(Adapter->Execute("tests/echo").bSuccess);
		}
		Tools()->TickTools();
		auto Results = Adapter->Poll(); ASSERT_EQ(1u, Results.size());
		EXPECT_FALSE(Results.front().bSuccess); EXPECT_EQ(2, Calls);
	}

	TEST_F(FConsoleToolTests, AdapterDestructionCancelsQueuedWork)
	{
		Register();
		{
			FReplayBarrier Transaction(Host->GetTransactor());
			EXPECT_TRUE(Adapter->Execute("tests/echo").bSuccess); Adapter.reset();
		}
		Tools()->TickTools(); EXPECT_EQ(0, Calls);
	}

	TEST_F(FConsoleToolTests, ShutdownSettlesPendingReceiptsAndDetachedAdapterSurvivesHostGC)
	{
		Register();
		{
			FReplayBarrier Transaction(Host->GetTransactor());
			EXPECT_TRUE(Adapter->Execute("tests/echo").bSuccess);
		}
		Host->PreExit(); MarkObjectHierarchyAsGarbage(Host); Editors.clear(); CollectGarbage(Durin::EObjectFlags::Standalone);
		auto Results = Adapter->Poll(); ASSERT_EQ(1u, Results.size()); EXPECT_FALSE(Results.front().bSuccess);
		(void)NewHost();
		EXPECT_FALSE(Adapter->Execute("editor.pie/status").bSuccess); EXPECT_EQ(0, Calls);
	}

	TEST_F(FConsoleToolTests, PIEStartPauseStopShareNativeDomainServicesWithoutRendering)
	{
		auto* World = NewObject<DWorld>(Host, "ConsoleEditorWorld");
		ASSERT_TRUE(World->InitWorld({.Type = EWorldType::Editor}));
		auto* Level = World->GetPersistentLevel();
		ASSERT_NE(Level, nullptr);
		FEditorEngineTestAccess::SetEditorWorld(*Host, World);
		auto Started = Adapter->Execute("editor.pie/play"); ASSERT_TRUE(Started.bSuccess) << Started.Message;
		EXPECT_EQ("Play session started.", ResultField(Started, "message")); EXPECT_TRUE(Host->IsPlaying());
		EXPECT_FALSE(Adapter->Execute("editor.pie/play").bSuccess);
		EXPECT_TRUE(Adapter->Execute("editor.pie/pause --paused true").bSuccess); EXPECT_TRUE(Host->GetPlayWorld()->IsPaused());
		EXPECT_EQ("paused", ResultField(Adapter->Execute("editor.pie/status"), "state"));
		const auto Stop = Adapter->Execute("editor.pie/stop");
		EXPECT_TRUE(Stop.bSuccess);
		EXPECT_EQ("paused", ResultField(Stop, "state"));
		EXPECT_TRUE(Host->IsPlaying());
		Host->Tick(0.0f, false);
		EXPECT_FALSE(Host->IsPlaying());
		FEditorEngineTestAccess::SetEditorWorld(*Host, nullptr);
	}
	TEST_F(FConsoleToolTests, ReflectedPIERequestsAndQueriesShareEngineStateWithoutResultWrappers)
	{
		auto* Levels = Host->GetEditorSubsystem<DLevelEditorSubsystem>(); ASSERT_NE(nullptr, Levels);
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
		EXPECT_FALSE(Adapter->Execute("editor.pie/play").bSuccess);
		EXPECT_FALSE(InvokeBool("SetPlaySessionPaused", true));
		InvokeRequest("EditorRequestEndPlay");
		EXPECT_FALSE(InvokeBool("IsInPlayInEditor"));

		auto* World = NewObject<DWorld>(Host, "ReflectedEditorWorld");
		ASSERT_TRUE(World->InitWorld({.Type = EWorldType::Editor}));
		auto* Level = World->GetPersistentLevel();
		ASSERT_NE(Level, nullptr);
		FEditorEngineTestAccess::SetEditorWorld(*Host, World);
		InvokeRequest("EditorRequestBeginPlay");
		ASSERT_TRUE(InvokeBool("IsInPlayInEditor"));
		const auto* PlayWorld = Host->GetPlayWorld();
		InvokeRequest("EditorRequestBeginPlay");
		EXPECT_EQ(PlayWorld, Host->GetPlayWorld());
		EXPECT_EQ("playing", ResultField(Adapter->Execute("editor.pie/status"), "state"));
		EXPECT_TRUE(InvokeBool("SetPlaySessionPaused", true));
		EXPECT_TRUE(InvokeBool("IsPlaySessionPaused"));
		EXPECT_TRUE(Host->GetPlayWorld()->IsPaused());
		EXPECT_TRUE(InvokeBool("SetPlaySessionPaused", true));
		EXPECT_TRUE(Adapter->Execute("editor.pie/pause --paused false").bSuccess);
		EXPECT_FALSE(InvokeBool("IsPlaySessionPaused"));
		InvokeRequest("EditorRequestEndPlay");
		EXPECT_TRUE(InvokeBool("IsInPlayInEditor"));
		Host->Tick(0.0f, false);
		EXPECT_FALSE(InvokeBool("IsInPlayInEditor"));
		EXPECT_EQ("stopped", ResultField(Adapter->Execute("editor.pie/status"), "state"));
		InvokeRequest("EditorRequestEndPlay"); // Repeated end requests are harmless.
		EXPECT_EQ(Levels, Host->GetEditorSubsystem<DLevelEditorSubsystem>());
		InvokeRequest("EditorRequestBeginPlay");
		EXPECT_TRUE(InvokeBool("IsInPlayInEditor"));
		InvokeRequest("EditorRequestEndPlay");
	}
	TEST_F(FConsoleToolTests, LevelEditorPublishesPlayServicesIntoAnExistingHost)
	{
		const auto Providers = FSubsystemRegistration::GetRegistrations(DEditorSubsystem::StaticClass());
		const auto Count = std::ranges::count_if(Providers, [](const auto& Entry) {
			return Entry.Type == DLevelEditorSubsystem::StaticClass()
				&& Entry.Provider == FName("LevelEditor");
		});
		EXPECT_EQ(1, Count);
		ASSERT_NE(nullptr, Host->GetEditorSubsystem<DLevelEditorSubsystem>());
		auto PIE = Tools()->DescribeToolset("editor.pie"); ASSERT_TRUE(PIE);
		EXPECT_EQ(4u, PIE->Descriptor.Tools.size());
		EXPECT_TRUE(Adapter->Execute("editor.pie/status").bSuccess);
	}
	TEST_F(FConsoleToolTests, LevelEditorPlayServiceIsHostBoundAndRejectsWrongThreadAndRetirement)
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
		Host->PreExit();
		EXPECT_FALSE(Levels->IsInPlayInEditor());
		EXPECT_FALSE(Levels->IsPlaySessionPaused());
		Levels->EditorRequestBeginPlay();
		Levels->EditorRequestEndPlay();
		EXPECT_FALSE(Levels->SetPlaySessionPaused(false));
		auto* Other = NewHost();
		EXPECT_NE(Levels.Get(), Other->GetEditorSubsystem<DLevelEditorSubsystem>());
		FEditorEngineTestAccess::SetState(*Other, EPlayState::Playing);
		Levels->EditorRequestEndPlay(); // A retained retired service cannot control a later host.
		EXPECT_TRUE(Other->GetEditorSubsystem<DLevelEditorSubsystem>()->IsInPlayInEditor());
		FEditorEngineTestAccess::SetState(*Other, EPlayState::Stopped);
	}
}
