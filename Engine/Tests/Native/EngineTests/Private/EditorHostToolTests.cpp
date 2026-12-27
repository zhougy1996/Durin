#include <gtest/gtest.h>

#include "EditorToolsDock.h"
#include "Application/MonaApplication.h"
#include "ApplicationCoreGlobals.h"
#include "CoreGlobals.h"
#include "MainFrameExit.h"
#include "ProjectBrowser.h"
#include "PluginManagementWindow.h"
#include "ExportWindow.h"
#include "Json/Json.h"
#include "NativeTestEnvironmentVariable.h"
#include "Interfaces/IProjectManager.h"
#include "NativeTestSupport.h"
#include "Window/GenericWindow.h"
#include "AssetCompatibilityWindow.h"
#include "Widgets/EditorNotificationOverlay.h"
#include "Notifications/Notification.h"
#include "Editor/AssetCompatibilityAuditTestSupport.h"
#include "Editor/EditorTransactionTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "MonaImGui.h"
#include "Panels/ConsolePanelLayout.h"
#include "Settings/EditorSettings.h"
#include "Settings/EditorSettingsWindow.h"
#include "Settings/MainFrameSettings.h"
#include "Widgets/MWindow.h"
#include "Widgets/MonaWidgetRoot.h"
#include "Widgets/MControls.h"
#include "ThirdParty/ImGui/imgui_internal.h"

namespace Durin::MainFrame
{
	TEST(FProjectBrowserTests, RecentProjectsRevalidateAndRemovalOnlyChangesHistory)
	{
		const auto Dir = Testing::CreateTestFixtureDirectory("RecentProjects");
		FProjectHistory History((Dir / "History.yaml").generic_string());
		const auto Valid = (Dir / "Game.dproject").generic_string();
		const auto Missing = (Dir / "Missing.dproject").generic_string();
		const auto Invalid = (Dir / "Invalid.dproject").generic_string();
		std::ofstream(Valid) << R"({"ProjectName":"Game"})";
		std::ofstream(Invalid) << "{}";
		ASSERT_TRUE(History.Record("Invalid", Invalid));
		ASSERT_TRUE(History.Record("Missing", Missing));
		ASSERT_TRUE(History.Record("Game", Valid));

		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({620, 300}, 2));
		auto Browser = FProjectBrowser::Create(true, {}, History);
		ASSERT_TRUE(Root.SetContent(Browser));
		Root.Update();
		auto Key = [&](EKey Value) {
			Root.Dispatch({EMonaInput::KeyDown, {}, Value});
			Root.Dispatch({EMonaInput::KeyUp, {}, Value});
			Root.Update();
		};
		Browser->FocusList();
		ASSERT_TRUE(std::dynamic_pointer_cast<MListView>(Root.GetFocus()));
		Key(EKey::Home);
		Key(EKey::Enter);
		EXPECT_EQ(Browser->Tick(nullptr), Valid);
		EXPECT_FALSE(Browser->Tick(nullptr));
		Key(EKey::Down);
		Key(EKey::Enter);
		EXPECT_FALSE(Browser->Tick(nullptr));
		Key(EKey::Down);
		Key(EKey::Enter);
		EXPECT_FALSE(Browser->Tick(nullptr));
		Key(EKey::Home);
		std::ofstream(Valid) << "{}";
		Key(EKey::Enter);
		EXPECT_FALSE(Browser->Tick(nullptr));
		Root.Update();
		Key(EKey::Tab);
		auto Remove = std::dynamic_pointer_cast<MButton>(Root.GetFocus());
		ASSERT_TRUE(Remove);
		ASSERT_EQ(Remove->GetCaption(), "Remove from Recent");
		Key(EKey::Enter);
		EXPECT_FALSE(Browser->Tick(nullptr));
		ASSERT_TRUE(History.Load());
		ASSERT_EQ(History.GetEntries().size(), 2u);
		EXPECT_EQ(History.GetEntries().front().ProjectFile, Missing);
		EXPECT_TRUE(History.GetRestoreProjectFile().empty());
		EXPECT_TRUE(std::filesystem::exists(Valid));
		Key(EKey::Escape);
		EXPECT_TRUE(Browser->WantsClose());

		Browser = FProjectBrowser::Create(false, "Startup failed", History);
		ASSERT_TRUE(Root.SetContent(Browser));
		Root.Update();
		Browser->FocusList();
		Key(EKey::Escape);
		EXPECT_FALSE(Browser->WantsClose());
	}

	TEST(FProjectBrowserTests, EmptyHistoryPickerHandlesCancelErrorAndSelection)
	{
		const auto Dir = Testing::CreateTestFixtureDirectory("ProjectPicker");
		FProjectHistory History((Dir / "History.yaml").generic_string());
		auto Browser = FProjectBrowser::Create(true, {}, History);
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({620, 300}, 2));
		ASSERT_TRUE(Root.SetContent(Browser));
		Root.Update();
		Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab});
		auto Button = std::dynamic_pointer_cast<MButton>(Root.GetFocus());
		ASSERT_TRUE(Button);
		ASSERT_EQ(Button->GetCaption(), "Open Other Project...");
		auto Press = [&] {
			Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter});
			Root.Dispatch({EMonaInput::KeyUp, {}, EKey::Enter});
		};
		Press();
		EXPECT_FALSE(Browser->Tick(&Root, [](const FFileDialogRequest& Request) {
			EXPECT_NE(Request.ParentWindowHandle, nullptr);
			EXPECT_FALSE(Request.bAllowMultiple);
			EXPECT_EQ(Request.Filters.at(0).Pattern, "*.dproject");
			return FFileDialogResult{EFileDialogStatus::Cancelled};
		}));
		Press();
		EXPECT_FALSE(Browser->Tick(nullptr, [](const FFileDialogRequest&) {
			return FFileDialogResult{EFileDialogStatus::Error, {}, "Unavailable"};
		}));
		EXPECT_FALSE(Browser->WantsClose());
		auto Path = (Dir / "Game.dproject").generic_string();
		std::ofstream(Path) << R"({"ProjectName":"Game"})";
		Press();
		EXPECT_EQ(Browser->Tick(nullptr, [&](const FFileDialogRequest&) {
			return FFileDialogResult{EFileDialogStatus::Selected, Path};
		}), Path);
		ASSERT_TRUE(History.Load());
		EXPECT_TRUE(History.GetEntries().empty());
	}

	TEST(FExportWindowTests, PreviewSaveConsentAndWorkerLifetimeFollowTheNativeWindow)
	{
		const auto Dir = Testing::CreateTestFixtureDirectory("NativeExport");
		const auto Component = Dir / "ExportComponent.json";
		std::ofstream(Component) << R"({"Worker":"TestWorker","EngineRoot":"Engine","BackendMetadata":"Backend.json","Platform":"MacOS"})";
		Testing::FScopedEnvironmentVariable Override("DURIN_EXPORT_COMPONENT", Component.string().c_str());
		const auto Project = (Dir / "Test.dproject").generic_string();
		std::promise<std::string> Preview, Export;
		std::atomic<int> Started = 0, Retired = 0;
		FExportWindow Window([&](const std::filesystem::path& Worker, std::string_view Request,
			const std::function<bool()>& Cancelled, const std::function<void(std::string_view)>& Emit) {
			EXPECT_EQ(Worker, Dir / "TestWorker");
			auto& Pending = ++Started == 1 ? Preview : Export;
			Pending.set_value(std::string(Request));
			Emit(R"({"Kind":"progress","Phase":"stage","Message":"Copy","Completed":1,"Total":2})");
			while (!Cancelled()) std::this_thread::yield();
			Emit(R"({"Kind":"result","Message":"Cancelled"})");
			++Retired;
			return 130;
		});
		int Saves = 0;
		bool Allow = false;
		auto Tick = [&] { Window.Tick(Project, [&] { ++Saves; return Allow; }); };
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({620, 240}, 2));
		auto Open = [&] {
			ASSERT_TRUE(Root.SetContent(Window.Open()));
			Tick();
			Root.Update();
		};
		auto Activate = [&] {
			Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter});
			Root.Dispatch({EMonaInput::KeyUp, {}, EKey::Enter});
			Tick();
			Root.Update();
		};
		float ExportLeft = 0;
		auto Press = [&](std::string_view Label) {
			for (int I = 0; I < 12; ++I)
			{
				Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab});
				auto Button = std::dynamic_pointer_cast<MButton>(Root.GetFocus());
				if (!Button || Button->GetCaption() != Label) continue;
				const auto Bounds = Button->GetArrangedGeometry().Bounds;
				if (Label == "Export...") ExportLeft = Bounds.Min.x;
				if (Label == "Save All and Export") EXPECT_LE(Bounds.Max.x, ExportLeft);
				Activate();
				return true;
			}
			return false;
		};
		Open();
		ASSERT_TRUE(Press("Export..."));
		ASSERT_TRUE(Press("Cancel export"));
		EXPECT_EQ(Saves, 0);
		ASSERT_TRUE(Press("Export..."));
		ASSERT_TRUE(Press("Save All and Export"));
		EXPECT_EQ(Saves, 1);
		EXPECT_EQ(Started, 0);
		ASSERT_TRUE(Press("Export..."));
		Window.Close();
		Open();
		EXPECT_FALSE(Press("Save All and Export"));
		ASSERT_TRUE(Press("Preview"));
		auto First = Preview.get_future();
		ASSERT_EQ(First.wait_for(std::chrono::seconds(3)), std::future_status::ready);
		FJsonDocument Request;
		ASSERT_TRUE(Request.Parse(First.get()));
		const auto P = Request.GetRootView();
		EXPECT_TRUE(P.GetView("Preview").GetBool());
		EXPECT_EQ(P.GetView("Configuration").GetString(), "Release");
		EXPECT_EQ(P.GetView("ProjectFile").GetString(), Project);
		EXPECT_EQ(Saves, 1);
		Window.Close();
		Open();
		EXPECT_FALSE(Press("Preview"));
		ASSERT_TRUE(Press("Cancel"));
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
		while (Retired == 0 && std::chrono::steady_clock::now() < Deadline) std::this_thread::yield();
		ASSERT_EQ(Retired, 1);
		while (std::chrono::steady_clock::now() < Deadline)
		{
			Tick();
			Root.Update();
			if (Press("Export...")) break;
		}
		Allow = true;
		ASSERT_TRUE(Press("Save All and Export"));
		auto Second = Export.get_future();
		ASSERT_EQ(Second.wait_for(std::chrono::seconds(3)), std::future_status::ready);
		FJsonDocument Job;
		ASSERT_TRUE(Job.Parse(Second.get()));
		EXPECT_FALSE(Job.GetRootView().GetView("Preview").GetBool(true));
		EXPECT_EQ(Job.GetRootView().GetView("Output").GetString(), P.GetView("Output").GetString());
		EXPECT_EQ(Saves, 2);
		Window.Stop();
		EXPECT_EQ(Started, 2);
		EXPECT_EQ(Retired, 2);
	}

	TEST(FPluginManagementWindowTests, FilterRevertSaveAndRevalidateBeforeRestart)
	{
		auto& Manager = IProjectManager::Get();
		ASSERT_FALSE(Manager.GetActiveProject());
		const auto Dir = Testing::CreateTestFixtureDirectory("NativePlugins");
		const auto Write = [&](const char* Name, const char* Data) {
			const auto Path = Dir / Name;
			std::filesystem::create_directories(Path.parent_path());
			std::ofstream Stream(Path);
			Stream << Data;
			ASSERT_TRUE(Stream);
		};
		Write("Engine/Engine.dproject", R"({"ProjectName":"Engine","BaseModules":[]})");
		Write("Game/Game.dproject", R"({"ProjectName":"Game","BaseModules":[],"PluginDependencies":["Base"]})");
		Write("Game/Plugins/Base/Base.dplugin", R"({"SchemaVersion":1,"Id":"Base"})");
		Write("Game/Plugins/TestWater/TestWater.dplugin", R"({"SchemaVersion":1,"Id":"TestWater","DisplayName":"Ocean"})");
		Write("Game/Configs/Plugins.json", R"({"Plugins":{"TestWater":true}})");
		const auto Project = Dir / "Game/Game.dproject";
		ASSERT_TRUE(Manager.LoadProjectFile(Project.generic_string())) << Manager.GetLastError();
		struct FCleanup { ~FCleanup() { IProjectManager::Get().ClearCurrentProject(); } } Cleanup;
		bool Available = true;
		auto View = std::make_shared<FPluginManagementWindow>([&](FPluginManagementContext& Context, std::string& Error) {
			if (!Available) { Error = "Workspace unavailable"; return false; }
			Context.Request.EngineRoot = Dir / "Engine";
			Context.Request.ProjectFile = Project;
			Context.ActivePlugins = {"Base", "TestWater"};
			return true;
		});
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({620, 240}, 2));
		ASSERT_TRUE(Root.SetContent(View->Open()));
		Root.Update();
		const auto Tab = [&] {
			Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab});
			return Root.GetFocus();
		};
		const auto Activate = [&] {
			EXPECT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
			Root.Dispatch({EMonaInput::KeyUp, {}, EKey::Enter});
			View->Tick();
			Root.Update();
		};
		const auto Button = [&](std::string_view Caption) {
			for (int I = 0; I < 10; ++I)
				if (auto B = std::dynamic_pointer_cast<MButton>(Tab()); B && B->GetCaption() == Caption) return true;
			return false;
		};
		auto Search = std::dynamic_pointer_cast<MEditableText>(Tab());
		ASSERT_TRUE(Search);
		auto Refresh = std::dynamic_pointer_cast<MButton>(Tab());
		ASSERT_TRUE(Refresh);
		ASSERT_EQ(Refresh->GetCaption(), "Refresh");
		auto TestWater = std::dynamic_pointer_cast<MCheckBox>(Tab());
		ASSERT_TRUE(TestWater);
		EXPECT_TRUE(TestWater->IsChecked());
		Search->SetText("missing");
		View->Tick();
		EXPECT_TRUE(TestWater->IsCollapsed());
		for (auto Text : {"testwAtEr", "ocean", ""})
		{
			Search->SetText(Text);
			View->Tick();
			EXPECT_FALSE(TestWater->IsCollapsed());
		}
		Root.Update();
		ASSERT_TRUE(Root.SetFocus(TestWater));
		Activate();
		EXPECT_FALSE(TestWater->IsChecked());
		ASSERT_TRUE(Button("Cancel"));
		Activate();
		EXPECT_TRUE(TestWater->IsChecked());
		ASSERT_TRUE(Root.SetFocus(TestWater));
		Activate();
		Available = false;
		ASSERT_TRUE(Button("Refresh"));
		Activate();
		EXPECT_FALSE(TestWater->IsChecked());
		ASSERT_TRUE(Button("Save"));
		Activate();
		ASSERT_TRUE(Button("Restart editor...")) << Manager.GetLastError();
		Activate();
		const auto Restart = View->TakeRestartRequest();
		ASSERT_TRUE(Restart);
		EXPECT_EQ(*Restart, Project.generic_string());
		EXPECT_FALSE(View->TakeRestartRequest());
		FMainFrameExit Exit;
		Exit.Request(*Restart);
		EXPECT_TRUE(Exit.IsRestart());
		EXPECT_EQ(View->CheckRestartReady(), Exit.GetRestartProject());
		Write("Game/Configs/Plugins.json", R"({"Plugins":{"TestWater":true}})");
		EXPECT_FALSE(View->CheckRestartReady());
		Exit.Cancel();
		EXPECT_FALSE(Exit.IsPending());
		Available = true;
		ASSERT_TRUE(Button("Refresh"));
		Activate();
		auto Reloaded = std::dynamic_pointer_cast<MCheckBox>(Tab());
		ASSERT_TRUE(Reloaded);
		EXPECT_TRUE(Reloaded->IsChecked());
		View.reset();
		Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter});
		Root.Dispatch({EMonaInput::KeyUp, {}, EKey::Enter});
		EXPECT_TRUE(Reloaded->IsChecked());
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

	struct FEditorSettingsWindowTestAccess
	{
		static auto SearchFor(FEditorSettingsWindow& Window, const char* Text) -> void
		{
			Window.Search->SetText(Text);
			Window.Refresh();
		}
		static auto Error(FEditorSettingsWindow& Window) { return Window.Error->GetText(); }
		static auto Fields(FEditorSettingsWindow& Window) { return Window.Fields; }
		static auto Selected(FEditorSettingsWindow& Window) { return Window.SelectedPage; }
		static auto Guard(FEditorSettingsWindow& Window) { return Window.Guard(); }
		static auto CheckLayout(FEditorSettingsWindow& Window) -> void
		{
			EXPECT_GE(Window.Search->GetArrangedGeometry().GetLocalSize().y, 20);
			const auto Categories = Window.Categories->GetArrangedGeometry().Bounds;
			const auto Content = Window.Content->GetArrangedGeometry().Bounds;
			EXPECT_GT(Content.Max.x - Content.Min.x, 300);
			EXPECT_GT(Categories.Max.x, Categories.Min.x);
			EXPECT_LE(Categories.Max.x, Content.Min.x);
			EXPECT_LE(Content.Max.x, 680);
			EXPECT_LT(Content.Max.y, 420);
		}
	};

	TEST(FEditorSettingsTests, RoutesSearchAndKeepsBothPanesInsideMinimumSizeAtDifferentScales)
	{
		using Access = FEditorSettingsWindowTestAccess;
		for (const float Scale : {1.0f, 2.0f})
		{
			SCOPED_TRACE(Scale);
			int Descriptions = 0, Opens = 0;
			FEditorSettingsPageRegistration Page({
				.Id = "test.settings.routing", .Label = "Routing",
				.Keywords = "unique-routing-keyword",
				.Describe = [&](ISettingsForm& Form) { ++Descriptions; Form.Note("Test page content"); },
				.OnOpen = [&] { ++Opens; },
			});
			FMainFrameSettings Settings;
			auto Window = std::make_shared<FEditorSettingsWindow>(Settings);
			FMonaWidgetRoot Root;
			ASSERT_TRUE(Root.SetSurface({680, 420}, Scale));
			ASSERT_TRUE(Root.SetContent(Window->Open("test.settings.routing", [] {})));
			Root.Update();
			Access::CheckLayout(*Window);
			EXPECT_EQ(Opens, 1);
			Window->Refresh();
			EXPECT_EQ(Descriptions, 1);
			Access::SearchFor(*Window, " missing, UNIQUE-routing-keyword ");
			EXPECT_EQ(Descriptions, 2);
			Access::SearchFor(*Window, "no-matching-setting");
			Access::SearchFor(*Window, "unique-routing-keyword,-Routing");
			EXPECT_EQ(Descriptions, 2);
			Access::SearchFor(*Window, "-display");
			EXPECT_EQ(Descriptions, 3);
			auto Previous = Access::Guard(*Window);
			ASSERT_TRUE(Previous());
			Page = {};
			EXPECT_FALSE(Previous());
			Window->Refresh();
			EXPECT_EQ(Access::Selected(*Window), "editor.appearance");
			Window->Open("unknown.page", [] {});
			EXPECT_EQ(Access::Selected(*Window), "editor.appearance");
			Window->Open("editor.display", [] {});
			EXPECT_EQ(Access::Selected(*Window), "editor.display");
		}
	}

	TEST(FEditorSettingsTests, InvalidNumberAndFailedSavePreserveAcceptedValueAndResetUsesOwner)
	{
		using Access = FEditorSettingsWindowTestAccess;
		int Value = 30, Writes = 0;
		bool Writable = false;
		FEditorSettingsPageRegistration Page({
			.Id = "test.limits", .Label = "Limits",
			.Describe = [&](ISettingsForm& Form) {
				Form.Number("Limit", Value, 1, 120, [&](double Next) {
					++Writes;
					if (!Writable) return false;
					Value = static_cast<int>(Next);
					return true;
				}, true);
			},
			.Reset = [&] { Value = 30; return true; }
		});
		FMainFrameSettings Settings;
		auto Window = std::make_shared<FEditorSettingsWindow>(Settings);
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({680, 420}, 1));
		ASSERT_TRUE(Root.SetContent(Window->Open("test.limits", [] {})));
		auto Submit = [&](std::string_view Text) {
			Root.Update();
			for (int Step = 0; Step < 15 && !Access::Fields(*Window)->HasFocusWithin(); ++Step)
				ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}));
			ASSERT_TRUE(std::dynamic_pointer_cast<MEditableText>(Root.GetFocus()));
			ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::A, 0, EKeyModFlags::Control}));
			for (char Ch : Text)
				ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = uint32(Ch)}));
			ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
			Window->Refresh();
		};
		for (auto Bad : {"0", "121", "2.5", "nan", "8x"})
		{
			Submit(Bad);
			EXPECT_FALSE(Access::Error(*Window).empty());
		}
		EXPECT_EQ(Writes, 0);
		Submit("60");
		EXPECT_EQ(Writes, 1);
		EXPECT_EQ(Value, 30);
		EXPECT_FALSE(Access::Error(*Window).empty());
		Writable = true;
		Submit("60");
		EXPECT_EQ(Value, 60);
		EXPECT_TRUE(Access::Error(*Window).empty());
		Root.Update();
		for (int Step = 0; Step < 15 && !Access::Fields(*Window)->HasFocusWithin(); ++Step)
			ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}));
		ASSERT_TRUE(std::dynamic_pointer_cast<MButton>(Root.GetFocus()));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
		Root.Dispatch({EMonaInput::KeyUp, {}, EKey::Enter});
		EXPECT_EQ(Value, 30);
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

	TEST(FEditorSettingsTests, OpenRequestsAreConsumedOnceAndKeepProjectPageIdentity)
	{
		auto& Registry = FEditorSettingsRegistry::Get();
		Registry.RequestOpen("project.general");
		EXPECT_EQ(Registry.TakeOpenRequest(), std::optional<std::string>("project.general"));
		EXPECT_FALSE(Registry.TakeOpenRequest().has_value());
		Registry.RequestOpen();
		const auto Request = Registry.TakeOpenRequest();
		ASSERT_TRUE(Request.has_value());
		EXPECT_TRUE(Request->empty());
	}

	TEST(FEditorHostToolTests, ClipsVariableHeightConsoleRecordsWithOverscan)
	{
		const std::array<float, 5> Offsets{0.0f, 20.0f, 60.0f, 80.0f, 140.0f};
		const FConsoleVisibleRange Middle =
			ResolveConsoleVisibleRange(Offsets, 55.0f, 30.0f);
		EXPECT_EQ(Middle.Begin, 0u);
		EXPECT_EQ(Middle.End, 4u);

		const FConsoleVisibleRange Bottom =
			ResolveConsoleVisibleRange(Offsets, 120.0f, 30.0f);
		EXPECT_EQ(Bottom.Begin, 2u);
		EXPECT_EQ(Bottom.End, 4u);
		EXPECT_EQ(ResolveConsoleVisibleRange({}, 0.0f, 100.0f).End, 0u);
	}

	TEST(FEditorHostToolTests, PlacesStatusBarDirectlyBelowHostDockSpace)
	{
		ImGuiContext* Context = ImGui::CreateContext();
		ASSERT_NE(Context, nullptr);
		ImGuiIO& IO = ImGui::GetIO();
		IO.IniFilename = nullptr;
		IO.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
		IO.DisplaySize = ImVec2(1280.0f, 720.0f);
		IO.DeltaTime = 1.0f / 60.0f;
		IO.Fonts->Build();

		ImGui::NewFrame();
		ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
		ImGui::SetNextWindowSize(IO.DisplaySize);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
		ImGui::Begin("Host", nullptr,
			ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize
				| ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
		ImGui::PopStyleVar();

		const ImVec2 DockMin = ImGui::GetCursorScreenPos();
		const ImVec2 DockSize(1280.0f, 690.0f);
		const ImVec2 HostItemSpacing(ImGui::GetStyle().ItemSpacing.x, 0.0f);
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, HostItemSpacing);
		EditorToolsDock::Submit(DockSize);
		const auto* Root = ImGui::DockBuilderGetNode(ImHashStr("Durin.DockSpace.EditorHost.v3"));
		EXPECT_NE(nullptr, Root);
		if (Root) EXPECT_EQ(ImHashStr("Durin.DockClass.EditorRoot"), Root->WindowClass.ClassId);
		ImGui::PopStyleVar();

		ASSERT_TRUE(ImGui::BeginChild("StatusBar", ImVec2(0.0f, 30.0f)));
		EXPECT_FLOAT_EQ(ImGui::GetWindowPos().y, DockMin.y + DockSize.y);
		EXPECT_FLOAT_EQ(ImGui::GetWindowSize().y, 30.0f);
		ImGui::EndChild();
		ImGui::End();
		ImGui::Render();
		ImGui::DestroyContext(Context);
	}
} // namespace Durin::MainFrame

namespace Durin::MainFrame
{
	class FCanonicalResaveFeedbackTests : public FAssetCompatibilityAuditFixture {};

	struct FAssetCompatibilityWindowTestAccess
	{
		static auto Preview(FAssetCompatibilityWindow& Window, bool bHasPackage) -> void
		{
			Window.bAllowAssetWrites = true;
			FAssetCanonicalResavePlan Plan;
			Plan.RegistryRevision = GetAssetCatalogRevision();
			if (bHasPackage)
			{
				FAssetCanonicalResavePackagePlan Package;
				EXPECT_TRUE(FPackagePath::TryCreate("/AuditTests/Missing", Package.PackagePath));
				Package.Status = EAssetCanonicalResavePackageStatus::Ready;
				Plan.Packages.push_back(std::move(Package));
			}
			Window.SetPreview(std::move(Plan));
		}
		static auto InvalidatePlan(FAssetCompatibilityWindow& Window) -> void
		{
			++Window.PreviewMaintenancePlan->RegistryRevision;
		}
		static auto Begin(FAssetCompatibilityWindow& Window, bool bHasPackage) -> void
		{
			Preview(Window, bHasPackage);
			Window.BeginCanonicalResave();
		}
		static auto Cancel(FAssetCompatibilityWindow& Window) -> void
		{
			Window.bCancelMaintenance = true;
		}
		static auto Tick(FAssetCompatibilityWindow& Window) -> void { Window.TickCanonicalResave(); }
		static auto CancellationRequested(const FAssetCompatibilityWindow& Window) -> bool { return Window.bCancelMaintenance; }
		static auto IsPending(const FAssetCompatibilityWindow& Window) -> bool { return Window.PendingMaintenancePlan.has_value(); }
		static auto HasPreview(const FAssetCompatibilityWindow& Window) -> bool { return Window.PreviewMaintenancePlan.has_value(); }
		static auto Message(const FAssetCompatibilityWindow& Window) -> const std::string& { return Window.MaintenanceMessage; }
		static auto AuditState(const FAssetCompatibilityWindow& Window) -> EAssetCompatibilityAuditState { return Window.Audit.GetState(); }
		static auto AuditSerial(const FAssetCompatibilityWindow& Window) -> uint64 { return Window.Audit.GetRequestSerial(); }
	};

	TEST_F(FCanonicalResaveFeedbackTests, HostUpdatesDoNotStartAnAuditAndProjectSwitchRetiresPendingWork)
	{
		FAssetCompatibilityWindow Window;
		Window.Tick("first.dproject", true);
		const auto Serial = FAssetCompatibilityWindowTestAccess::AuditSerial(Window);
		Window.Tick("first.dproject", true);
		EXPECT_EQ(Serial, FAssetCompatibilityWindowTestAccess::AuditSerial(Window));
		EXPECT_EQ(EAssetCompatibilityAuditState::Idle, FAssetCompatibilityWindowTestAccess::AuditState(Window));
		FAssetCompatibilityWindowTestAccess::Begin(Window, true);
		Window.Tick("second.dproject", true);
		EXPECT_FALSE(FAssetCompatibilityWindowTestAccess::IsPending(Window));
		EXPECT_EQ(EAssetCompatibilityAuditState::Idle, FAssetCompatibilityWindowTestAccess::AuditState(Window));
	}

	TEST_F(FCanonicalResaveFeedbackTests, DeferringStopsPendingWritesWithoutNeedingAnotherDraw)
	{
		FAssetCompatibilityWindow Window;
		Window.Tick("project.dproject", true);
		FAssetCompatibilityWindowTestAccess::Begin(Window, true);
		Window.Defer();
		Window.Tick("project.dproject", true);
		EXPECT_FALSE(FAssetCompatibilityWindowTestAccess::IsPending(Window));
		EXPECT_NE(std::string::npos, FAssetCompatibilityWindowTestAccess::Message(Window).find("cancelled after 0"));
	}

	TEST_F(FCanonicalResaveFeedbackTests, OpeningUpgradeWindowDoesNotStartAnAudit)
	{
		FAssetCompatibilityWindow Window;
		Window.Tick("project.dproject", true);
		const auto Serial = FAssetCompatibilityWindowTestAccess::AuditSerial(Window);
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({620, 240}, 2));
		bool Closed = false;
		auto Body = Window.Open({}, [&] { Closed = true; });
		ASSERT_TRUE(Root.SetContent(Body));
		Root.Update();
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}));
		auto Check = std::dynamic_pointer_cast<MButton>(Root.GetFocus());
		ASSERT_TRUE(Check);
		EXPECT_EQ(Check->GetCaption(), "Check Project Assets");
		EXPECT_GE(Check->GetArrangedGeometry().GetLocalSize().y, 20);
		EXPECT_EQ(Serial, FAssetCompatibilityWindowTestAccess::AuditSerial(Window));
		EXPECT_EQ(EAssetCompatibilityAuditState::Idle, FAssetCompatibilityWindowTestAccess::AuditState(Window));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}));
		Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter});
		Root.Dispatch({EMonaInput::KeyUp, {}, EKey::Enter});
		ASSERT_TRUE(Closed);
		Window.Defer();
		ASSERT_TRUE(Root.SetFocus(Check));
		Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter});
		Root.Dispatch({EMonaInput::KeyUp, {}, EKey::Enter});
		Window.Tick("project.dproject", true);
		EXPECT_EQ(Serial, FAssetCompatibilityWindowTestAccess::AuditSerial(Window));
		EXPECT_NE(Body, Window.Open({}, [] {}));
	}

	TEST_F(FCanonicalResaveFeedbackTests, NativePreviewNeedsConfirmationAndRechecksPermissionBeforeWriting)
	{
		using Access = FAssetCompatibilityWindowTestAccess;
		FAssetCompatibilityWindow Window;
		Window.Tick("first.dproject", true);
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({840, 460}, 1));
		ASSERT_TRUE(Root.SetContent(Window.Open({}, [] {})));
		Access::Preview(Window, true);
		auto Update = [&](bool Allow) {
			Window.Tick("first.dproject", Allow);
			Root.Update();
		};
		auto Press = [&](std::string_view Caption) {
			for (int I = 0; I < 12; ++I)
			{
				Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab});
				auto Button = std::dynamic_pointer_cast<MButton>(Root.GetFocus());
				if (!Button || Button->GetCaption() != Caption) continue;
				Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter});
				Root.Dispatch({EMonaInput::KeyUp, {}, EKey::Enter});
				return true;
			}
			return false;
		};
		Update(true);
		EXPECT_FALSE(Press("Apply"));
		ASSERT_TRUE(Press("Apply..."));
		Update(true);
		ASSERT_TRUE(Press("Cancel"));
		Update(true);
		EXPECT_TRUE(Access::HasPreview(Window));
		EXPECT_FALSE(Access::IsPending(Window));
		ASSERT_TRUE(Press("Apply..."));
		Update(true);
		ASSERT_TRUE(Press("Apply"));
		Update(false);
		EXPECT_FALSE(Access::IsPending(Window));
		EXPECT_TRUE(Access::HasPreview(Window));
		EXPECT_FALSE(Press("Apply..."));
		Update(true);
		ASSERT_TRUE(Press("Apply..."));
		Update(true);
		ASSERT_TRUE(Press("Apply"));
		Update(true);
		ASSERT_TRUE(Access::IsPending(Window));
		ASSERT_TRUE(Press("Cancel Upgrade"));
		Update(true);
		EXPECT_FALSE(Access::IsPending(Window));
		EXPECT_NE(Access::Message(Window).find("cancelled after 0"), std::string::npos);
		Access::Preview(Window, true);
		Access::InvalidatePlan(Window);
		Update(true);
		EXPECT_FALSE(Press("Apply..."));
		ASSERT_TRUE(Press("Discard Plan"));
		Update(true);
		EXPECT_FALSE(Access::HasPreview(Window));
	}

	TEST_F(FCanonicalResaveFeedbackTests, CancelStopsBeforeTheNextPackageIsApplied)
	{
		FAssetCompatibilityWindow Window;
		FAssetCompatibilityWindowTestAccess::Begin(Window, true);
		ASSERT_TRUE(FAssetCompatibilityWindowTestAccess::IsPending(Window));
		EXPECT_FALSE(FAssetCompatibilityWindowTestAccess::HasPreview(Window));
		FAssetCompatibilityWindowTestAccess::Cancel(Window);
		FAssetCompatibilityWindowTestAccess::Tick(Window);
		EXPECT_FALSE(FAssetCompatibilityWindowTestAccess::IsPending(Window));
		EXPECT_NE(FAssetCompatibilityWindowTestAccess::Message(Window).find("cancelled after 0"), std::string::npos);
	}

	TEST_F(FCanonicalResaveFeedbackTests, FailedRevalidationStopsWritesAndEmptyPlansCannotStart)
	{
		FAssetCompatibilityWindow Window;
		FAssetCompatibilityWindowTestAccess::Begin(Window, true);
		FAssetCompatibilityWindowTestAccess::Tick(Window);
		EXPECT_FALSE(FAssetCompatibilityWindowTestAccess::IsPending(Window));
		EXPECT_NE(FAssetCompatibilityWindowTestAccess::Message(Window).find("stopped after 0"), std::string::npos);
		FAssetCompatibilityWindowTestAccess::Begin(Window, false);
		FAssetCompatibilityWindowTestAccess::Tick(Window);
		EXPECT_TRUE(FAssetCompatibilityWindowTestAccess::HasPreview(Window));
		EXPECT_FALSE(FAssetCompatibilityWindowTestAccess::IsPending(Window));
	}

	TEST_F(FCanonicalResaveFeedbackTests, ProjectChangeClearsPendingBatchAndCancellation)
	{
		FAssetCompatibilityWindow Window;
		FAssetCompatibilityWindowTestAccess::Begin(Window, true);
		FAssetCompatibilityWindowTestAccess::Cancel(Window);
		Window.ProjectChanged();
		EXPECT_FALSE(FAssetCompatibilityWindowTestAccess::IsPending(Window));
		EXPECT_FALSE(FAssetCompatibilityWindowTestAccess::CancellationRequested(Window));
	}
}

namespace Durin::MainFrame
{
	TEST(FNotificationPresentationTests, HistoryNotificationsShowResultsWithoutActions)
	{
		class FHistoryTestChange final : public FCommandChange
		{
		public:
			explicit FHistoryTestChange(int& InValue) : Value(InValue) {}
			auto Apply(Durin::DObject*) -> void override { ++Value; }
			auto Revert(Durin::DObject*) -> void override { --Value; }
			auto ToString() const -> std::string override { return "Edit test value"; }
		private:
			int& Value;
		};

		int Value = 0;
		Durin::Testing::InitializeDObjectSystemForTests();
		Durin::Tests::FTestTransactorOwner History;
		FNotificationManager Notifications;
		FEditorNotificationOverlay Overlay;
		Overlay.Tick(Notifications, *History);

		auto ExpectNotice = [&](std::string_view Message, ENotificationType Type) {
			Notifications.Tick(0);
			const auto& Entries = Notifications.GetHistory();
			const auto Notice = std::ranges::find(Entries, Message, &FNotification::Message);
			ASSERT_NE(Notice, Entries.end());
			EXPECT_EQ(Notice->Type, Type);
			EXPECT_FALSE(Notice->Action);
			EXPECT_FALSE(Notifications.InvokeAction(Notice->Id));
		};
		ASSERT_NE(Durin::Tests::RecordTestEdit(*History, std::make_unique<FHistoryTestChange>(Value)), 0u);
		ExpectNotice("Edit test value", ENotificationType::Success);
		ASSERT_TRUE(History->Undo());
		ExpectNotice("Undid Edit test value", ENotificationType::Info);
		EXPECT_EQ(Value, 0);
		ASSERT_TRUE(History->Redo());
		ExpectNotice("Redid Edit test value", ENotificationType::Success);
		EXPECT_EQ(Value, 1);
	}

	TEST(FNotificationPresentationTests, UnknownProgressHasNoFabricatedPercentage)
	{
		ImGuiContext* Context = ImGui::CreateContext();
		struct FCleanup { ImGuiContext* Context; ~FCleanup() { ImGui::DestroyContext(Context); } } Cleanup{Context};
		auto& IO = ImGui::GetIO();
		IO.IniFilename = nullptr;
		IO.DisplaySize = ImVec2(1000, 700);
		IO.DeltaTime = 1.0f / 60.0f;
		IO.Fonts->Build();
		FNotificationManager Manager;
		const auto Id = Manager.BeginProgress({.Message = "Loading"});
		Manager.Tick(0);
		FEditorNotificationOverlay Overlay;
		auto Frame = [&]() {
			ImGui::NewFrame();
			Context->LogBuffer.clear();
			ImGui::LogToBuffer();
			Overlay.DrawToasts(Manager);
			const std::string Text = Context->LogBuffer.c_str();
			ImGui::LogFinish();
			ImGui::Render();
			return Text;
		};
		Frame();
		EXPECT_EQ(Frame().find('%'), std::string::npos);
		Manager.UpdateProgress(Id, 0.42f);
		Manager.Tick(0);
		EXPECT_NE(Frame().find("42%"), std::string::npos);
	}

	TEST(FNotificationPresentationTests, StatusBarExposesProgressCancellationWithoutAnAction)
	{
		ImGuiContext* Context = ImGui::CreateContext();
		struct FCleanup { ImGuiContext* Context; ~FCleanup() { ImGui::DestroyContext(Context); } } Cleanup{Context};
		auto& IO = ImGui::GetIO();
		IO.IniFilename = nullptr;
		IO.DisplaySize = ImVec2(1200, 700);
		IO.DeltaTime = 1.0f / 60.0f;
		IO.Fonts->Build();
		FNotificationManager Manager;
		int Cancellations = 0;
		Manager.BeginProgress({.Message = "Importing textures", .Cancel = [&] { ++Cancellations; },
			.Presentation = ENotificationPresentation::StatusBar});
		Manager.Tick(0);
		FEditorNotificationOverlay Overlay;
		ImVec2 CancelPosition;
		auto Frame = [&]() {
			ImGui::NewFrame();
			ImGui::SetNextWindowSize(ImVec2(1100, 100));
			ImGui::Begin("StatusHost");
			Overlay.DrawStatusBar(Manager, EEditorStatusBarAction::None, 0);
			bool bFound = false;
			for (int Index = 0; Index < Context->Tables.GetMapSize(); ++Index)
			{
				const auto* Table = Context->Tables.GetByIndex(Index);
				if (!Table || Table->ColumnsCount != 5) continue;
				bFound = true;
				EXPECT_GT(Table->Columns[3].WidthGiven, 0);
				CancelPosition = ImVec2((Table->Columns[3].WorkMinX + Table->Columns[3].WorkMaxX) * 0.5f,
					Table->OuterRect.Min.y + ImGui::GetFrameHeight() * 0.5f);
			}
			EXPECT_TRUE(bFound);
			ImGui::End();
			ImGui::Render();
		};
		Frame(); Frame();
		IO.AddMousePosEvent(CancelPosition.x, CancelPosition.y);
		Frame();
		IO.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
		Frame();
		IO.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
		Frame();
		EXPECT_EQ(Cancellations, 1);
		ASSERT_TRUE(Manager.GetStatusNotification());
		EXPECT_TRUE(Manager.GetStatusNotification()->bCancelRequested);
		Frame();
		EXPECT_EQ(Cancellations, 1);
	}
}
