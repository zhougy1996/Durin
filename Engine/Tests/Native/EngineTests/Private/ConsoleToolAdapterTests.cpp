#include "Panels/ConsoleToolAdapter.h"
#include "Panels/ConsoleHistory.h"
#include "Panels/MConsole.h"
#include "Widgets/MControls.h"
#include "Logging/Logger.h"
#include "Widgets/MonaWidgetRoot.h"
#include "Widgets/MWidgetDrawer.h"
#include "Widgets/MWindow.h"
#include "Editor/ModalTestHost.h"
#include "ApplicationCoreGlobals.h"
#include "Templates/GuardValue.h"
#include "Panels/ConsoleToolArguments.h"
#include "Tools/NativeToolset.h"
#include "Editor/EditorHostFixture.h"
#include "LogTestSupport.h"
#include "NativeTestSupport.h"
#include "Transactions/Transactor.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "Json/Json.h"
#include "Misc/StringHelper.h"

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
		auto FocusConsoleControl(FMonaWidgetRoot& Root, const char* Name) -> bool
		{
			const FName Target(Name);
			for (int Step = 0; Step < 20 && Root.Navigate(EMonaNavigation::Next); ++Step)
				if (Root.GetFocus() && Root.GetFocus()->GetName() == Target) return true;
			return false;
		}

		auto ActivateConsoleControl(FMonaWidgetRoot& Root, const char* Name) -> bool
		{
			if (!FocusConsoleControl(Root, Name)) return false;
			Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::Enter});
			Root.Dispatch({.Type = EMonaInput::KeyUp, .Key = EKey::Enter});
			Root.Update();
			return true;
		}

		class FConsoleToolTests : public Testing::FEditorHostFixture
		{
		protected:
			auto SetUp() -> void override
			{
				FEditorHostFixture::SetUp();
				Adapter = std::make_shared<FConsoleToolAdapter>(*Host, [History = History] { History->Clear(); }, Legacy);
				Temp = Testing::CreateTestFixtureDirectory("ConsoleTools");
			}
			auto TearDown() -> void override
			{
				Adapter.reset(); Registration.Reset(); Toolset.reset();
				FEditorHostFixture::TearDown();
				if (!Temp.empty()) Testing::RemoveTestWorkDirectory(Temp);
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
			std::shared_ptr<FConsoleHistory> History = std::make_shared<FConsoleHistory>();
			std::shared_ptr<FConsoleToolAdapter> Adapter;
			std::unique_ptr<FNativeToolset> Toolset;
			FModularFeatureRegistration Registration;
			std::filesystem::path Temp;
			FToolValue LastArguments;
			EToolSource LastSource = EToolSource::Native;
			int Calls = 0;
			bool Busy = false;
		};
	}

	TEST_F(FConsoleToolTests, LocalClearParticipatesInDiscoveryAndRejectsCollisions)
	{
		EXPECT_TRUE(Adapter->Execute("help CLEAR").Message.contains("Usage: clear"));
		EXPECT_TRUE(std::ranges::contains(Adapter->FindCompletions("ClEa"), "clear"));
		History->AddText(EConsoleRecordType::Result, "retained");
		EXPECT_FALSE(Adapter->Execute("clear extra").bSuccess);
		EXPECT_FALSE(History->GetRecords().empty());
		EXPECT_TRUE(Adapter->Execute("ClEaR").bSuccess);
		EXPECT_TRUE(History->GetRecords().empty());
		History->AddText(EConsoleRecordType::Result, "retained");
		ASSERT_NE(0u, Legacy.RegisterCommand({"CLEAR", "collision", "", [&](auto) {
			++Calls;
			return FConsoleCommandResult::Success();
		}}));
		EXPECT_TRUE(Adapter->Execute("help clear").Message.contains("[COLLISION]"));
		EXPECT_FALSE(Adapter->Execute("clear").bSuccess);
		EXPECT_FALSE(History->GetRecords().empty());
		EXPECT_EQ(Calls, 0);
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

		History->AddLogs(Logger.DrainPendingLogs());
		History->AddLogs(Logger.DrainPendingLogs());
		ASSERT_EQ(History->GetRecords().size(), 3u);
		EXPECT_EQ(History->GetUnreadCount(), 1u);
		EXPECT_EQ(std::ranges::count(History->GetRecords(), EConsoleRecordType::Warning, &FConsoleRecord::Type), 1);
		EXPECT_EQ(History->GetRecords().front().Log.Message, "[Startup] Early warning");
	}

	TEST_F(FConsoleToolTests, ConsoleInputSurvivesTransferAndOnlySubmitsExplicitly)
	{
		History->AddText(EConsoleRecordType::Result, "before clear");
		auto View = MConsole::Create(History, Adapter);
		FMonaWidgetRoot Drawer, Window;
		ASSERT_TRUE(Drawer.SetSurface({1024, 420}, 1) && Drawer.SetContent(View));
		Drawer.Update();
		View->FocusInput();
		Drawer.Update();
		const auto Field = std::dynamic_pointer_cast<MTextEntry>(Drawer.GetFocus());
		ASSERT_TRUE(Field);
		for (char C : std::string_view("clea")) Drawer.Dispatch({.Type = EMonaInput::Character, .Codepoint = uint32(C)});
		Drawer.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::Tab});
		ASSERT_EQ(Field->GetCurrentText(), "clear ");
		Drawer.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::Enter});
		EXPECT_TRUE(Field->GetCurrentText().empty());
		Drawer.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::Up});
		EXPECT_EQ(Field->GetCurrentText(), "clear ");
		Drawer.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::Down});
		EXPECT_TRUE(Field->GetCurrentText().empty());

		const std::string LongPrefix(520, 'x');
		for (char C : LongPrefix) Drawer.Dispatch({.Type = EMonaInput::Character, .Codepoint = uint32(C)});
		Drawer.Dispatch({.Type = EMonaInput::Character, .Codepoint = 0x754c});
		const std::string Draft = LongPrefix + "界";
		ASSERT_EQ(Field->GetCurrentText(), Draft);
		Drawer.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::Escape});
		ASSERT_TRUE(Drawer.SetContent(nullptr));
		EXPECT_TRUE(History->GetRecords().empty());
		ASSERT_TRUE(Window.SetSurface({960, 400}, 1) && Window.SetContent(View));
		Window.Update();
		View->FocusInput();
		Window.Update();
		ASSERT_EQ(Window.GetFocus(), Field);
		ASSERT_EQ(Field->GetCurrentText(), Draft);
		Window.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::Enter});
		const auto& Rows = History->GetRecords();
		ASSERT_FALSE(Rows.empty());
		EXPECT_EQ(Rows.front().Text, "> " + Draft);
		EXPECT_TRUE(Field->GetCurrentText().empty());
	}

	TEST_F(FConsoleToolTests, RecallStaysEditableAndSubmissionClearsBeforeDispatch)
	{
		auto View = MConsole::Create(History, Adapter);
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({900, 400}, 1) && Root.SetContent(View));
		Root.Update();
		View->FocusInput();
		Root.Update();
		const auto Field = std::dynamic_pointer_cast<MTextEntry>(Root.GetFocus());
		ASSERT_TRUE(Field);
		ASSERT_NE(0u, Legacy.RegisterCommand({"probe", "", "", [&, Field](std::span<const std::string> Args) {
			EXPECT_TRUE(Field->GetCurrentText().empty());
			if (++Calls == 2) EXPECT_TRUE(Args.size() == 1 && Args.front() == "界");
			return FConsoleCommandResult::Success();
		}}));
		for (char C : std::string_view("prob")) Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = uint32(C)});
		Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::Tab});
		Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::Enter});
		ASSERT_EQ(1, Calls);
		Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::Up});
		Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = 0x754c});
		Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::Enter, .bRepeat = true});
		EXPECT_EQ(1, Calls);
		Root.Dispatch({.Type = EMonaInput::Action, .Action = EMonaAction::Accept});
		EXPECT_EQ(2, Calls);
	}

	TEST_F(FConsoleToolTests, HiddenReceiptAppearsOnceAcrossReopening)
	{
		Register();
		auto View = MConsole::Create(History, Adapter);
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({1024, 420}, 1) && Root.SetContent(View));
		Root.Update();
		View->FocusInput();
		Root.Update();
		{
			FReplayBarrier Transaction(Host->GetTransactor());
			for (char C : std::string_view("TESTS/EC"))
				Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = uint32(C)});
			Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::Tab});
			Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::Enter});
			EXPECT_EQ(0, Calls);
		}
		ASSERT_TRUE(Root.SetContent(nullptr));
		Host->Tick(0.f, false);
		Host->Tick(0.f, false);
		for (const auto& Result : Adapter->Poll()) History->AddResult(Result);
		EXPECT_EQ(1, Calls);
		EXPECT_TRUE(Adapter->Poll().empty());
		ASSERT_TRUE(Root.SetContent(View));
		Root.Update();
		const auto Text = View->CopyText();
		ASSERT_TRUE(Text.contains("default"));
		EXPECT_EQ(Text.find("default"), Text.rfind("default"));
	}

	TEST_F(FConsoleToolTests, ConsoleFiltersAndVisibleCopySurviveRemount)
	{
		auto View = MConsole::Create(History, Adapter);
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({1024, 420}, 1) && Root.SetContent(View));
		Root.Update();
		ASSERT_TRUE(FocusConsoleControl(Root, "Search logs"));
		const std::string Query(140, 'a');
		for (char C : Query) Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = uint32(C)});
		ASSERT_TRUE(Root.SetContent(nullptr));
		ASSERT_TRUE(Root.SetContent(View));
		Root.Update();
		ASSERT_TRUE(FocusConsoleControl(Root, "Search logs"));
		const auto Search = std::dynamic_pointer_cast<MTextEntry>(Root.GetFocus());
		ASSERT_TRUE(Search);
		EXPECT_EQ(Search->GetCurrentText(), Query);
		ASSERT_TRUE(ActivateConsoleControl(Root, "Show errors and fatal records"));
		ASSERT_TRUE(Root.SetContent(nullptr));
		FPendingLogs Batch;
		auto& Warning = Batch.Records.emplace_back("Editor");
		Warning.Level = ELogLevel::Warn;
		Warning.Message = Query + " warning";
		auto& Error = Batch.Records.emplace_back(std::string(Query.size(), 'A'));
		Error.Level = ELogLevel::Error;
		Error.Message = "wanted";
		auto& Other = Batch.Records.emplace_back("Editor");
		Other.Level = ELogLevel::Error;
		Other.Message = Query.substr(0, 130) + " unrelated";
		History->AddLogs(std::move(Batch));
		EXPECT_EQ(History->GetUnreadCount(), 3u);
		ASSERT_TRUE(Root.SetContent(View));
		Root.Update();
		EXPECT_EQ(History->GetUnreadCount(), 0u);
		const auto Text = View->CopyText();
		EXPECT_TRUE(Text.contains("wanted"));
		EXPECT_FALSE(Text.contains("warning"));
		EXPECT_FALSE(Text.contains("unrelated"));
		EXPECT_TRUE(Text.contains(std::string(Query.size(), 'A')));

		ASSERT_TRUE(ActivateConsoleControl(Root, "Show errors and fatal records"));
		EXPECT_TRUE(View->CopyText().contains("warning"));
		ASSERT_TRUE(FocusConsoleControl(Root, "Search logs"));
		Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = 'z'});
		Root.Update();
		EXPECT_TRUE(View->CopyText().empty());
	}

	TEST_F(FConsoleToolTests, ConsoleKeepsScrolledRowThroughEvictionUntilFollowResumes)
	{
		ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
		TGuardValue<std::shared_ptr<FGenericApplication>> Restore(GApp, nullptr);
		Testing::FModalTestHost::FSession Application;
		auto Primary = std::make_shared<MWindow>();
		Primary->SetNativeWindow(std::make_shared<Testing::FModalTestHost::FWindow>());
		auto Area = MDrawerArea::Create(std::make_shared<MOverlay>(), std::make_shared<MLeafWidget>());
		ASSERT_TRUE(Primary->SetContent(Area));
		FMonaWidgetRoot Workspace;
		ASSERT_TRUE(Workspace.SetSurface({1024, 800}, 1) && Workspace.SetContent(Primary));
		auto View = MConsole::Create(History, Adapter);
		auto Body = std::make_shared<MWidgetDrawer>([] { return false; });
		Body->AddChild(View, FMonaBoxSize::Fill());
		ASSERT_TRUE(Area->OpenDrawer(Body));
		Workspace.Update();
		ASSERT_TRUE(View->IsMounted());
		ASSERT_TRUE(Area->DismissDrawer(false));
		ASSERT_FALSE(View->IsMounted());

		FMonaWidgetRoot Root;
		auto Append = [&](size_t Count) {
			FPendingLogs Batch;
			for (size_t I = 0; I < Count; ++I)
				Batch.Records.emplace_back("Editor").Message = std::format("Row {}", I);
			History->AddLogs(std::move(Batch));
		};
		Append(FConsoleHistory::MaxRecords);
		auto Window = std::make_shared<MWindow>();
		Window->SetNativeWindow(std::make_shared<Testing::FModalTestHost::FWindow>());
		ASSERT_TRUE(Window->SetContent(Body));
		ASSERT_TRUE(Root.SetSurface({1024, 420}, 1) && Root.SetContent(Window));
		Root.Update();
		const FVector2f Center{512, 210};
		std::shared_ptr<MListView> List;
		for (const auto& Entry : Root.GetBubblePath(Center))
			if ((List = std::dynamic_pointer_cast<MListView>(Entry.Widget))) break;
		ASSERT_TRUE(List);
		ASSERT_GT(List->GetScrollMetrics().MaxOffset(), 0.f);
		ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Wheel, .Position = Center, .WheelDelta = 5.f}));
		Root.Update();
		auto TopRow = [&] {
			const auto Index = List->GetLineAtOffset(List->GetScrollMetrics().Offset);
			return List->GetItemsSource()->GetItems().at(Index);
		};
		const auto Anchor = TopRow();
		const auto Before = List->GetScrollMetrics().Offset;
		Append(3);
		Root.Update();
		EXPECT_LT(List->GetScrollMetrics().Offset, Before);
		EXPECT_EQ(TopRow(), Anchor);
		ASSERT_TRUE(ActivateConsoleControl(Root, "Console follow"));
		EXPECT_FLOAT_EQ(List->GetScrollMetrics().Offset, List->GetScrollMetrics().MaxOffset());
		Append(2);
		Root.Update();
		EXPECT_FLOAT_EQ(List->GetScrollMetrics().Offset, List->GetScrollMetrics().MaxOffset());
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
		EXPECT_NE(std::string::npos, Adapter->Execute("help").Message.find("tests/echo"));
		int LegacyCalls = 0;
		ASSERT_NE(0u, Legacy.RegisterCommand({"TESTS/ECHO", "collision", "", [&](auto) { ++LegacyCalls; return FConsoleCommandResult::Success(); }}));
		EXPECT_FALSE(Adapter->Execute("tests/echo").bSuccess);
		EXPECT_FALSE(Adapter->Execute(R"(tests\/echo)").bSuccess);
		EXPECT_TRUE(StringUtils::ContainsInsensitive(Adapter->Execute("help tests/echo").Message, "collision"));
		const auto Matches = Adapter->FindCompletions("tests/echo");
		EXPECT_EQ(1, std::ranges::count(Matches, "tests/echo", StringUtils::FoldAscii));
		EXPECT_EQ(0, LegacyCalls); EXPECT_EQ(0, Calls);
	}

	TEST_F(FConsoleToolTests, DiscoveryAndDispatchTrackTheLiveToolset)
	{
		Register();
		EXPECT_TRUE(std::ranges::contains(Adapter->FindCompletions("TeStS/E"), "tests/echo"));
		EXPECT_TRUE(Adapter->Execute("help TESTS/ECHO").Message.contains("--text"));
		Registration.Reset();
		EXPECT_FALSE(std::ranges::contains(Adapter->FindCompletions("tests/echo"), "tests/echo"));
		EXPECT_FALSE(Adapter->Execute("tests/echo").bSuccess);
		ASSERT_NE(0u, Legacy.RegisterCommand({"tests/echo", "Legacy echo", "tests/echo", [](auto) {
			return FConsoleCommandResult::Success("legacy");
		}}));
		EXPECT_EQ("legacy", Adapter->Execute("TESTS/ECHO").Message);
		EXPECT_TRUE(Adapter->Execute("help tests/echo").Message.contains("Legacy echo"));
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
		StopHost();
		auto Results = Adapter->Poll(); ASSERT_EQ(1u, Results.size()); EXPECT_FALSE(Results.front().bSuccess);
		StartHost();
		EXPECT_FALSE(Adapter->Execute("tests/echo").bSuccess);
		EXPECT_EQ(0, Calls);
	}
}
