#include "Framework/EditorDecision.h"
#include "AssetTools/AssetImportAdapter.h"
#include "MainFrameModule.h"
#include "MainFrameExit.h"
#include "EditorHostWindows.h"
#include "Toolkits/ToolkitManager.h"
#include "ExportWindow.h"
#include "Framework/ContentConfirmation.h"
#include "Editor/EditorWindowPresentation.h"
#include "Misc/UnifiedError.h"
#include "Panels/PythonScriptPanel.h"
#include "AssetCompatibilityWindow.h"

#include "Feedback/SlowTaskDialog.h"
#include "ProjectBrowser.h"
#include "PluginManagementWindow.h"
#include "ProfilingToolService.h"
#include "Tools/TracyToolset.h"
#include "Tools/NamePoolToolset.h"
#include "Modules/ModularFeature.h"

#include "Editor/EditorEngine.h"
#include "Engine/HostStartup.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Toolkits/AssetEditor.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "Toolkits/ToolkitHost.h"
#include "Window/GenericWindow.h"
#include "DObject/WeakObjectPtr.h"
#include "Transactions/Transaction.h"
#include "Notifications/Notification.h"
#include "ContentBrowser/ContentBrowserTool.h"
#include "ContentBrowserDataSubsystem.h"
#include "ContentBrowserAssetDataSource.h"
#include "Mona.h"
#include "ILevelEditor.h"
#include "LevelEditorModule.h"
#include "Thumbnail/ThumbnailManager.h"
#include "Thumbnail/AssetThumbnailPool.h"
#include "Misc/Paths.h"
#include "Project/Project.h"
#include "Misc/Version.h"
#include "RHIGlobals.h"
#include "Profiling/Profiling.h"
#include "Settings/MainFrameSettings.h"
#include "Application/GenericApplication.h"
#include "Docking/TabManager.h"
#include "Workspace/DockSettings.h"
#include "Workspace/WorkspaceShell.h"
#include "Application/MonaApplication.h"
#include "Transactions/Transactor.h"
#include "Workspace/LevelDockProfile.h"
#include "Settings/EditorSettingsWindow.h"
#include "Settings/GameMapsSettingsPage.h"
#include "Settings/EditorSettings.h"
#include "Panels/ConsoleSession.h"
#include "Panels/MActivityHistory.h"
#include "TransactionFeedback.h"
#include "Widgets/StatusBar.h"
#include "Widgets/MonaAttribute.h"
#include "Asset/Asset.h"
#include "Asset/Load.h"
#include "AssetTools/IAssetTools.h"
#include "Import/EditorReimportHandler.h"
#include "Import/ImportDialogSupport.h"
#include "Dialogs/FileDialog.h"
#include "Misc/ContentMountPaths.h"
#include "FileHelpers.h"
#include "Asset/PackageSaveBatch.h"
#include "PackageTools.h"
#include "ObjectTools.h"
#include "AssetDeleteModel.h"
#include "DObject/Package.h"

#include "Widgets/MControls.h"
#include "Widgets/MWindow.h"
#include "Rendering/MonaRenderer.h"

namespace Durin::MainFrame
{

	namespace
	{
		struct FMainFrameViewState;
		auto CanEditContent() -> bool;
	}

	struct FMainFrameContext
	{
		std::shared_ptr<FAssetSaveBatch> Saving;
		FNotificationId SaveProgress = 0;
		FMainFrameContext()
		{
			SetAssetImportBrowserSync([this](std::span<DObject* const> Objects) {
				if (!Objects.empty()) RevealAsset(Objects.front()->GetObjectPath());
			});
			FEditorFileUtils::SetSavePrompt([](std::span<DPackage* const> Packages, const FEditorFileUtils::FPromptForCheckoutAndSaveParams& Params) {
				std::string Message = Params.Message;
				for (auto* Package : Packages) Message += "\n" + Package->GetPackagePath();
				if (!GEditor || !GEditor->GetCapabilities().bPresentWorkspace) return FEditorFileUtils::PR_Cancelled;
				const auto Result = ShowEditorDecision(Params.Title, Message, "Save", Params.bCanBeDeclined ? "Don't Save" : "");
				return Result == EEditorDecision::Primary ? FEditorFileUtils::PR_Success
					: Result == EEditorDecision::Secondary ? FEditorFileUtils::PR_Declined : FEditorFileUtils::PR_Cancelled;
			}, [](std::string_view Error) {
				using Action = FEditorFileUtils::ESaveFailureAction;
				if (!GEditor || !GEditor->GetCapabilities().bPresentWorkspace) return Action::Cancel;
				const auto Result = ShowEditorDecision("Save Failed", std::string(Error), "Retry", "Skip");
				return Result == EEditorDecision::Primary ? Action::Retry
					: Result == EEditorDecision::Secondary ? Action::Continue : Action::Cancel;
			});
			DPackageTools::SetReloadPrompt([](std::span<DPackage* const> Packages) {
				std::vector<std::string> Details;
				for (auto* Package : Packages) Details.push_back(Package->GetPackagePath());
				return FContentConfirmation::Confirm(FContentConfirmation::EAction::Reload, std::move(Details));
			});
			ObjectTools::SetDeletePrompt([](FAssetDeleteModel* Model, std::span<const std::string> Files, ObjectTools::EAllowCancelDuringDelete) {
				std::vector<std::string> Details;
				if (Model)
				{
					Details.push_back(Model->GetProgressText());
					for (const auto& Pending : Model->GetPendingDeletedAssets())
						if (auto* Object = Pending->GetObject()) Details.push_back(Object->GetObjectPath());
				}
				Details.insert(Details.end(), Files.begin(), Files.end());
				return FContentConfirmation::Confirm(FContentConfirmation::EAction::Delete, std::move(Details));
			});
			ObjectTools::SetDuplicatePrompt([](std::string_view Destination) -> std::optional<std::string> {
				const auto Result = OpenFolderDialog({.Title = "Duplicate Assets", .InitialDirectory = ContentStorage::FContentMountPaths::VirtualToPhysical(Destination),
					.bAllowUserInteraction = GEditor && GEditor->GetCapabilities().bPresentWorkspace});
				if (Result.Status != EFileDialogStatus::Selected) return {};
				const auto Directory = ContentStorage::FContentMountPaths::PhysicalToVirtualDirectory(Result.FilePath);
				return Directory.empty() ? std::nullopt : std::optional(Directory);
			});
		}
		auto SaveDockLayouts(bool Flush) -> void
		{
			auto Save = [Flush](std::optional<Dock::FTabManager>& Manager) {
				if (!Manager || (!Flush && !Manager->IsSaveDue())) return;
				if (!Manager->SavePersistentLayout())
					DURIN_WARN("Could not save {} dock layout.", Manager->GetProfile().Scope);
			};
			Save(HostDock);
			Save(LevelDock);
		}

		~FMainFrameContext()
		{
			SaveDockLayouts(true);
			SlowTaskDialogs.Close();
			SetAssetImportBrowserSync({});
			FEditorFileUtils::SetSavePrompt({});
			DPackageTools::SetReloadPrompt({});
			ObjectTools::SetDuplicatePrompt({});
			ObjectTools::SetDeletePrompt({});
			ProjectWindow.Close();
			AboutWindow.Close();
			ExportHost.Close();
			ExportWindow.Stop();
			UpgradeWindow.Close();
			AssetCompatibilityWindow.Defer();
			PluginWindow.Close();
			PluginView.reset();
			PythonWindow.Close();
			PythonScripts.reset();
			SettingsWindow.Close();
			SettingsView.reset();
			HistoryWindow.Close();
			Shell.reset();
			Windows.ResetHandlers();
			StatusBar.reset();
			View.reset();
			if (ContentBrowserTool)
				ContentBrowserTool->StopRequestAdmission();
			// Release every UI-held FAssetThumbnail reference before renderer
			// registrations and their owning modules begin retirement.
			ContentBrowserTool.reset();
			ReleaseAssetEditors();
			if (LevelEditorModule)
				if (auto* AssetEditorSubsystem = AssetEditors.Get()) LevelEditorModule->ReleaseLevelEditor(*AssetEditorSubsystem);
			GetDefaultThumbnailManager().ResetSharedPool();
			Console.reset();
		}

		auto HasModalWindow() const -> bool
		{
			return Mona::FMonaApplication::Get().GetActiveModalWindow() != nullptr;
		}

		auto PresentContentConfirmation(const std::shared_ptr<FContentConfirmation::FPrompt>& Prompt) -> bool
		{
			auto Allowed = [this] {
				return CanEditContent() && GEditor->GetCapabilities().bPresentWorkspace && !GEditor->IsShutdownRequested()
					&& !GEditor->GetTransactor()->IsActive() && !Exit.IsPending()
					&& !Saving && (!Shell || !Shell->HasDialog())
					&& AssetEditors.IsValid() && !AssetEditors.Get()->GetNextCloseToolkit();
			};
			if (!Allowed() || !Mona::FMonaApplication::IsInitialized() || !Mona::FMonaApplication::Get().CanAddModalWindow()) return false;
			auto Window = std::make_shared<MWindow>();
			Window->SetTitle(Prompt->Title);
			if (!MountEditorWindow(Window, Prompt->Content, {520, 350}, {380, 220}))
			{
				FFeedbackContext::Get().Error("Could not open " + Prompt->Title + ".");
				return false;
			}
			return FContentConfirmation::ShowModal(Prompt, Window) && Allowed();
		}

		auto RevealAsset(std::string_view Path) -> bool
		{
			if (!ContentBrowserTool || !ContentBrowserTool->RevealAsset(Path)) return false;
			bRevealContentBrowser = true;
			return true;
		}

		auto SelectedAssets() const -> std::vector<FTopLevelAssetPath>
		{
			return ContentBrowserTool ? ContentBrowserTool->GetSelectedAssets() : std::vector<FTopLevelAssetPath>{};
		}

		auto ReleaseAssetEditors() -> void
		{
			bRestoreAssetEditorsRequested = false;
			if (auto* AssetEditorSubsystem = AssetEditors.Get())
			{
				if (!EditorStateProject.empty() && EditorStateProject == FPaths::ProjectFile())
					if (!AssetEditorSubsystem->SaveEditorState()) DURIN_WARN("Could not save open asset editor state.");
				EditorStateProject.clear();
				AssetEditorSubsystem->SetToolkitHostFactory({});
				AssetEditorSubsystem->CloseAssetEditorsForShutdown(Exit.IsApproved());
			}

		}

		FSlowTaskDialogPresenter SlowTaskDialogs;
		TWeakObjectPtr<DEditorEngine> Editor;
		bool bHasProject = false;
		std::string EditorStateProject;
		bool bRestoreAssetEditorsRequested = false;
		bool bProjectBrowserRequested = false;
		FEditorToolWindow ProjectWindow;
		bool bRevealContentBrowser = false;
		FMainFrameExit Exit;
		FEditorToolWindow PluginWindow;
		std::shared_ptr<FPluginManagementWindow> PluginView;
		FEditorToolWindow AboutWindow;
		FEditorToolWindow ExportHost;
		FExportWindow ExportWindow;
		std::shared_ptr<FMainFrameSettings> MainFrameSettings;
		std::unique_ptr<FGameMapsSettingsPage> GameMapsSettings;
		FEditorHostWindows Windows;
		std::shared_ptr<FMainFrameViewState> View;
		std::shared_ptr<FStatusBarSource> StatusBar = std::make_shared<FStatusBarSource>();
		std::optional<Dock::FTabManager> HostDock;
		std::optional<Dock::FTabManager> LevelDock;
		std::shared_ptr<FWorkspaceShell> Shell;
		TWeakObjectPtr<DAssetEditorSubsystem> AssetEditors;
		std::shared_ptr<IToolkitHost> WorldHost;
		std::vector<std::shared_ptr<IToolkitHost>> StandaloneHosts;
		std::shared_ptr<FProjectBrowser> ProjectBrowser;
		FEditorToolWindow UpgradeWindow;
		FAssetCompatibilityWindow AssetCompatibilityWindow;
		FLevelEditorModule* LevelEditorModule = nullptr;
		std::unique_ptr<ContentBrowser::IContentBrowserTool> ContentBrowserTool;
		std::shared_ptr<FConsoleSession> Console;
		std::unique_ptr<FPythonScriptPanel> PythonScripts;
		FEditorToolWindow PythonWindow;
		FTransactionFeedback TransactionFeedback;
		std::shared_ptr<MActivityHistory> ActivityHistory;
		FEditorToolWindow SettingsWindow;
		std::shared_ptr<FEditorSettingsWindow> SettingsView;
		FEditorToolWindow HistoryWindow;
		FContentConfirmation Confirmation{[this](const auto& Prompt) { return PresentContentConfirmation(Prompt); }};
	};

		namespace
		{
		class FMainFrameToolkitHost final : public FNonWindowToolkitHost,
			public std::enable_shared_from_this<FMainFrameToolkitHost>
		{
		public:
			FMainFrameToolkitHost(std::weak_ptr<FMainFrameContext> InContext, EToolkitMode Mode)
				: FNonWindowToolkitHost(Mode), Context(std::move(InContext)) {}
			auto AttachToolkit(std::shared_ptr<FAssetEditorToolkit> Toolkit) -> bool override
			{
				const auto Owner = Context.lock();
				const bool bStandalone = GetToolkitMode() == EToolkitMode::Standalone;
				if (!Owner || (bStandalone && !Attached.expired())) return false;
				if (!FNonWindowToolkitHost::AttachToolkit(Toolkit)) return false;
				if (bStandalone)
				{
					Attached = Toolkit;
					Owner->StandaloneHosts.push_back(shared_from_this());
				}
				return true;
			}
			auto IsAvailable() const -> bool override
			{
				const auto Owner = Context.lock();
				return Owner && Owner->Windows.Primary && !Owner->Exit.IsPending() && FNonWindowToolkitHost::IsAvailable()
					&& (GetToolkitMode() != EToolkitMode::WorldCentric || Owner->LevelEditorModule);
			}
			auto GetStatusBarSource() const -> std::weak_ptr<const FStatusBarSource> override
			{
				if (auto Owner = Context.lock()) return Owner->StatusBar;
				return {};
			}
			auto DetachToolkit(FAssetEditorToolkit& Toolkit) -> void override
			{
				FNonWindowToolkitHost::DetachToolkit(Toolkit);
				if (Attached.lock().get() == &Toolkit)
				{
					Attached.reset();
					if (const auto Owner = Context.lock())
						std::erase_if(Owner->StandaloneHosts, [this](const auto& Host) { return Host.get() == this; });
				}
			}
		private:
			std::weak_ptr<FMainFrameContext> Context;
			std::weak_ptr<FAssetEditorToolkit> Attached;
		};

		auto LoadReimportObject(std::string_view AssetPath, FSoftObjectPath& OutPath,
			DObject*& OutObject, std::string& OutError) -> bool
		{
			std::optional<Durin::UnifiedError::FError> LoadedError;
			if (!FSoftObjectPath::TryCreate(AssetPath, OutPath))
			{
				OutError = "The selected asset path is invalid.";
				return false;
			}
			const auto Loaded = LoadObject<DObject>(OutPath, &LoadedError);
			OutObject = Loaded;
			if (!Loaded || !OutObject)
			{
				OutError = LoadedError ? LoadedError->ToString() : "The selected asset could not be loaded.";
				return false;
			}
			return true;
		}

		auto CanEditContent() -> bool
		{
			return GEditor && GEditor->GetCapabilities().bEditWorld && GEditor->CanTransact();
		}

		auto ExecuteReimport(bool bFromFile, std::string AssetPath,
			std::function<void(std::string)> ReportError) -> void
		{
			FSoftObjectPath Path;
			DObject* Object = nullptr;
			std::string Error;
			if (!LoadReimportObject(AssetPath, Path, Object, Error))
			{
				if (ReportError) ReportError(std::move(Error));
				return;
			}
			auto Completion = [ReportError](
				FReimportResult Result) mutable {
				if (Result.Interrupted()) return;
				if (!Result)
				{
					if (ReportError) ReportError(Result.Message.empty()
						? "Asset reimport failed." : std::move(Result.Message));
					return;
				}
				if (Result.SaveResult && !*Result.SaveResult && ReportError)
					ReportError("Reimport succeeded; save failed: " + (Result.SaveResult->Error ? Result.SaveResult->Error->ToString() : std::string{}));
			};
			if (!bFromFile)
			{
				if (!CanEditContent()) return;
				FReimportManager::Reimport(*Object, {}, std::move(Completion));
				return;
			}
			std::vector<std::string> Files;
			const TWeakObjectPtr<DObject> Target(Object);
			auto Parent = Mona::FMonaApplication::IsInitialized() ? Mona::FMonaApplication::Get().GetFocusedWindow() : nullptr;
			if (!SelectReimportFiles(*Object, Parent ? Parent->GetOSNativeWindowHandle() : nullptr, Files, Error))
			{
				if (!Error.empty() && ReportError) ReportError(std::move(Error));
				return;
			}
			if (!CanEditContent() || Target.Get() != Object || Object->GetObjectPath() != Path.ToString()) return;
			FReimportManager::ReimportFromFiles(
				*Object, Files, {}, std::move(Completion));
		}

		struct FMainFrameViewState
		{
			FMonaInputBindingManager Bindings;
			std::shared_ptr<FMonaUICommandList> Application;
			std::vector<FMonaUICommand> Mapped;
			using EDrawerRequest = FWorkspaceShell::EDrawerRequest;
			EDrawerRequest RequestedDrawer = EDrawerRequest::None;

			std::weak_ptr<FMainFrameContext> Host;

			explicit FMainFrameViewState(const std::shared_ptr<FMainFrameContext>& Context)
				: Application(Context->AssetEditors.Get()->GetApplicationCommands()), Host(Context)
			{
				Bindings.RegisterContext({"MainFrame"});
				auto Add = [&](const char* Id, const char* Label, std::function<void()> Execute, FMonaInputChord Chord = {},
					std::function<bool()> Enabled = {}, std::function<bool()> Checked = {}) {
					auto Command = Bindings.RegisterCommand("MainFrame", Id, Chord, Label);
					if (Application->MapAction(Command, {std::move(Execute), std::move(Enabled), false, std::move(Checked)}))
						Mapped.push_back(Command);
				};
				auto AddTool = [&](const char* Id, const char* Label, EDrawerRequest Request, auto IsShown, FMonaInputChord Chord = {}) {
					Add(Id, Label, [this, Request] { RequestedDrawer = Request; }, Chord, {}, [Weak = Host, IsShown] {
						auto Owner = Weak.lock();
						return Owner && Owner->Shell && std::invoke(IsShown, *Owner->Shell);
					});
				};
				AddTool("ContentDrawer", "Browser", EDrawerRequest::ToggleBrowser, &FWorkspaceShell::ShowsBrowserDrawer,
					{EKey::Space, EKeyModFlags::Control});
				AddTool("ConsoleDrawer", "Console", EDrawerRequest::ToggleConsole, &FWorkspaceShell::ShowsConsoleDrawer);
				Add("Export", "Export Game...", [this] { bToggleExport = true; }, {}, {}, [this] {
					auto Owner = Host.lock();
					return Owner && Owner->ExportHost.IsOpen();
				});
				Add("SaveAll", "Save All Packages", [this] { bSaveAllRequested = true; }, {}, [this] {
					auto Owner = Host.lock();
					return Owner && !Owner->Exit.IsPending() && !Owner->Saving && CanEditContent()
						&& !GEditor->GetTransactor()->IsActive();
				});
				Add("Plugins", "Plugins...", [this] { bTogglePlugins = true; }, {}, {}, [this] {
					auto Owner = Host.lock();
					return Owner && Owner->PluginWindow.IsOpen();
				});
				Add("Preferences", "Editor Preferences...", [] { FEditorSettingsRegistry::Get().RequestOpen("editor.appearance"); });
				Add("ProjectSettings", "Project Settings...", [] { FEditorSettingsRegistry::Get().RequestOpen(FGameMapsSettingsPage::PageId); });
				Add("Upgrade", "Project Asset Upgrade...", [this] { bUpgradeRequested = true; });
				AddTool("Browser", "Content Browser", EDrawerRequest::ToggleDock, &FWorkspaceShell::IsBrowserDocked);
				AddTool("Console", "Console", EDrawerRequest::ConsoleWindow, &FWorkspaceShell::ShowsConsoleWindow);
				Add("Python", "Python Scripts", [this] { bTogglePython = true; }, {}, {}, [this] {
					auto Owner = Host.lock();
					return Owner && Owner->PythonWindow.IsOpen();
				});
				Add("Activity", "Activity History", [this] { bActivityHistoryRequested = true; });
				auto& Status = *Context->StatusBar;
				Status.ContentDrawer = Command("ContentDrawer");
				Status.Console = Command("ConsoleDrawer");
				Status.Activity = Command("Activity");
				Status.Notifications = TAttribute<FNotificationManager*>::CreateLambda([Weak = Host] {
					auto Owner = Weak.lock();
					auto* Editors = Owner ? Owner->AssetEditors.Get() : nullptr;
					auto* Editor = Editors ? Editors->GetEditor() : nullptr;
					return Editor ? &Editor->GetNotificationManager() : nullptr;
				});
				Status.Unread = TAttribute<uint32>::CreateLambda([Weak = std::weak_ptr(Context->Console)] {
					auto Console = Weak.lock();
					return Console ? Console->GetUnreadImportantRecordCount() : 0u;
				});
				Add("ResetHost", "Reset Editor Layout", [this] { bResetHostDock = true; });
				Add("About", "About Durin...", [this] { bAboutRequested = true; });
			}

			~FMainFrameViewState()
			{
				for (const auto& Command : Mapped) Application->UnmapAction(Command);
			}

			auto Command(const char* Id) const -> FMonaUICommand { return Bindings.FindCommand("MainFrame", Id); }
			bool bSaveAllRequested = false;
			bool bToggleExport = false;
			bool bAboutRequested = false;
			bool bUpgradeRequested = false;
			bool bTogglePlugins = false;
			bool bTogglePython = false;
			bool bActivityHistoryRequested = false;
			bool bResetHostDock = false;
		};

		auto DockEnvironment(const MWindow& Primary) -> Dock::FEnvironment
		{
			const auto Size = Primary.GetWindowGeometryInScreen().GetLogicalSize();
			Dock::FEnvironment Env{std::max(1.f, Size.x), std::max(1.f, Size.y)};
			for (const auto& Monitor : EnumerateMonitors())
			{
				double Scale = 1;
#if defined(_WIN32)
				Scale = Monitor.DpiScale;
#endif
				Env.Displays.push_back({Monitor.DisplayId, Monitor.WorkSize.x / Scale, Monitor.WorkSize.y / Scale,
					static_cast<double>(Monitor.WorkPosition.x), static_cast<double>(Monitor.WorkPosition.y), Scale});
			}
			return Env;
		}

		auto MountWorkspace(FMainFrameContext& Context) -> bool
		{
			auto Level = Context.LevelEditorModule->FindLevelEditor(*Context.AssetEditors.Get());
			auto Owner = std::dynamic_pointer_cast<FAssetEditorToolkit>(Level);
			if (!Owner || !Context.ContentBrowserTool) return false;
			auto Shell = std::make_shared<FWorkspaceShell>(Context.Windows, *Context.LevelDock);
			auto Browser = Context.ContentBrowserTool->CreateRetainedBrowser();
			if (!Browser) return false;
			Shell->InitializeTools(Context.Console, *GEditor);
			if (!Shell->Mount(*Context.HostDock, std::move(Browser), Owner, DockEnvironment(*Context.Windows.Primary))) return false;
			Context.Shell = std::move(Shell);
			DURIN_INFO("Mounted Mona Level workspace.");
			return true;
		}

		auto MakeAboutContent(FEditorToolWindow& Host) -> std::shared_ptr<MWidget>
		{
			const auto Backend = GetActiveRHIBackend();
			const auto Name = Backend == ERHIBackend::Metal ? "Metal"
				: Backend == ERHIBackend::Vulkan ? "Vulkan" : "Unavailable";
			auto Body = std::make_shared<MVerticalBox>();
			Body->AddChild(std::make_shared<MLabel>("Durin Engine", &FMonaStyles::Heading), {}, {.Padding = {20, 16, 20, 12}});
			Body->AddChild(std::make_shared<MLabel>(std::format("Version  {}", GetEngineVersionString())), {}, {.Padding = {20, 0, 20, 6}});
			Body->AddChild(std::make_shared<MLabel>(std::format("RHI Backend  {}", Name)), {}, {.Padding = {20, 0, 20, 0}});
			Body->AddChild(MButton::Create("Close", [&Host] { Host.RequestClose(); }), FMonaBoxSize::Fill(),
				{.Padding = {20, 12, 20, 16}, .Horizontal = EMonaAlign::End, .Vertical = EMonaAlign::End});
			return Body;
		}

		auto BeginSaveAll(FMainFrameContext& Context, DEditorEngine& Editor) -> void
		{
			if (Context.Saving || Context.Exit.IsPending() || Editor.IsShutdownRequested()
				|| !CanEditContent() || Editor.GetTransactor()->IsActive()) return;
			Context.Saving = FEditorFileUtils::BeginSaveAll();
			if (!Context.Saving) return;
			Context.Saving->CanContinue = [] { return CanEditContent() && !GEditor->GetTransactor()->IsActive(); };
			Context.SaveProgress = Editor.GetNotificationManager().BeginProgress({
				.Message = "Saving packages...", .Progress = 0.f,
				.Cancel = [Weak = std::weak_ptr(Context.Saving)] {
					if (auto Batch = Weak.lock()) Batch->Cancel();
				}});
		}

		auto TickWorkspace(FMainFrameContext& Context, FMainFrameViewState& ViewState, DEditorEngine& Editor,
			DAssetEditorSubsystem& Editors, float DeltaSeconds) -> void
		{
			Editor.SetSceneCompositionWindow({});
			if (Context.Shell) Context.Shell->BeginFrame([&] { return DockEnvironment(*Context.Windows.Primary); });
			if (std::exchange(ViewState.bResetHostDock, false) && Context.HostDock)
			{
				if (Context.Shell) Context.Shell->ResetHost();
				else if (!Context.HostDock->Apply(DockEnvironment(*Context.Windows.Primary), {Dock::EAction::Reset}))
					DURIN_WARN("Could not reset the host dock layout.");
			}
			if (Context.Shell)
			{
				using ERequest = FWorkspaceShell::EDrawerRequest;
				auto Request = std::exchange(ViewState.RequestedDrawer, ERequest::None);
				if (Request == ERequest::None && ViewState.bActivityHistoryRequested) Request = ERequest::SwitchTool;
				if (std::exchange(Context.bRevealContentBrowser, false)) Request = ERequest::Reveal;
				Context.Shell->UpdateTools(Request, Editor, [&] { return DockEnvironment(*Context.Windows.Primary); });
				if (!Context.Shell->IsBrowsing()) Context.ContentBrowserTool->Tick();
				GetDefaultThumbnailManager().GetSharedPool().Tick(Editor.GetCapabilities().bRunTools);
			}

			Context.AboutWindow.SettleClose();
			if (std::exchange(ViewState.bAboutRequested, false) && !Editor.IsShutdownRequested())
			{
				auto& About = Context.AboutWindow;
				if (!About.Open("About Durin", MakeAboutContent(About), {420, 200}, {320, 180}))
					Editor.GetNotificationManager().Post({.Type = ENotificationType::Warning, .Message = "Could not open About Durin."});
			}

			if (std::exchange(ViewState.bTogglePlugins, false))
			{
				if (Context.PluginWindow.IsOpen()) Context.PluginWindow.RequestClose();
				else
				{
					Context.PluginView = std::make_shared<FPluginManagementWindow>();
					if (!Context.PluginWindow.Open("Durin - Plugins", Context.PluginView->Open()))
						Editor.GetNotificationManager().Post({.Type = ENotificationType::Warning, .Message = "Could not open Plugins."});
				}
			}
			Context.PluginWindow.SettleClose();
			if (!Context.PluginWindow.IsOpen()) Context.PluginView.reset();
			if (auto& Plugins = Context.PluginView)
			{
				if (auto Project = Plugins->TakeRestartRequest()) Context.Exit.Request(std::move(*Project));
			}

			Context.SettingsWindow.SettleClose();
			if (!Context.SettingsWindow.IsOpen()) Context.SettingsView.reset();
			if (auto Page = FEditorSettingsRegistry::Get().TakeOpenRequest())
			{
				if (!Context.SettingsView)
					Context.SettingsView = std::make_shared<FEditorSettingsWindow>(*Context.MainFrameSettings,
						PropertyEditor::FReferenceActions{
							.SelectedAssets = [&Context] { return Context.SelectedAssets(); },
							.RevealAsset = [&Context](std::string_view Path) { return Context.RevealAsset(Path); }});
				auto Body = Context.SettingsView->Open(*Page, [&Context] { Context.SettingsWindow.RequestClose(); });
				if (!Context.SettingsWindow.Open("Durin - Settings", Body))
					Editor.GetNotificationManager().Post({.Type = ENotificationType::Warning, .Message = "Could not open Settings."});
			}
			if (Context.SettingsWindow.IsOpen()) Context.SettingsView->Refresh();

			Context.HistoryWindow.SettleClose();
			if (std::exchange(ViewState.bActivityHistoryRequested, false))
			{
				if (!Context.ActivityHistory) Context.ActivityHistory = MActivityHistory::Create(Editor);
				if (!Context.HistoryWindow.Open("Durin - Activity History", Context.ActivityHistory))
				{
					DURIN_WARN("Could not mount Activity History.");
					Editor.GetNotificationManager().Post({.Type = ENotificationType::Warning,
						.Message = "Could not open Activity History.", .bRecordInHistory = false});
				}
			}
			if (Context.HistoryWindow.IsOpen()) Context.ActivityHistory->Refresh();
			const auto Closing = Editors.GetNextCloseToolkit();
			if (Context.Shell) Context.Shell->Tick(DeltaSeconds);
			if (std::exchange(ViewState.bSaveAllRequested, false) && !Closing && (!Context.Shell || !Context.Shell->HasDialog()))
				BeginSaveAll(Context, Editor);
		}

		auto InitializeEditorWorkspaces(
			FMainFrameContext& Context, std::string& OutError) -> bool
		{
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("Startup.WorkspaceRegistration");
				FLevelEditorModule& LevelEditorModule =
					*static_cast<FLevelEditorModule*>(FModuleManager::Get().GetModule("LevelEditor"));
				Context.LevelEditorModule = &LevelEditorModule;
				if (!LevelEditorModule.InitializeLevelEditor(
					*Context.AssetEditors.Get(),
					{
						.RevealAsset = [&Context](std::string_view Path) { return Context.RevealAsset(Path); },
						.RevealDirectory = [&Context](std::string_view Path) {
							if (!Context.ContentBrowserTool || !Context.ContentBrowserTool->RevealDirectory(Path)) return false;
							Context.bRevealContentBrowser = true;
							return true;
						},
						.GetSelectedAssets = [&Context] { return Context.SelectedAssets(); },
					},
					[&Context] { Context.bProjectBrowserRequested = true; }))
				{
					Profiling::RecordStartupMilestone(Profiling::EStartupMilestone::WorkspaceRegistrationComplete);
					OutError = "Could not initialize the Level Editor workspace.";
					return false;
				}
				{
					const auto Env = DockEnvironment(*Context.Windows.Primary);
					const FFilePath Directory = FPaths::LaunchConfigsDir() + "MonaWorkspace";
					Context.HostDock.emplace(LoadDockLayout(Directory / "HostBrowser.dock", MakeHostDockProfile(), Env));
					Context.LevelDock.emplace(LoadDockLayout(Directory / "Level.dock", LevelEditor::MakeDockProfile(), Env));
				}
				ContentBrowser::FContentBrowserHostContext Services{
					.OpenAsset = [AssetEditorSubsystem = Context.AssetEditors](const std::string& Path,
						const std::string& AssetClassName) {
						auto* AssetEditors = AssetEditorSubsystem.Get();
						if (!AssetEditors) return false;
						FSoftObjectPath ObjectPath;
						if (!FSoftObjectPath::TryCreate(Path, ObjectPath)) return false;
						return AssetEditors->OpenAssets({.AssetEditors = AssetEditors, .Assets = {{ObjectPath, AssetClassName}}});
					},
					.CanMutateContent = CanEditContent,
					.QueryReimport = [](std::string_view AssetClassName) {
						const auto Actions = FReimportManager::QueryReimportActions(AssetClassName);
						return ContentBrowser::FReimportAvailability{
							Actions.bSupportsReimport, Actions.bSupportsReimportFromFile};
					},
					.Reimport = [](bool bFromFile, std::string AssetPath,
						std::function<void(std::string)> ReportError) {
						ExecuteReimport(bFromFile, std::move(AssetPath),
							std::move(ReportError));
					},
				};
				ContentBrowser::FPresentationSettings BrowserSettings;
				std::string BrowserSettingsWarning;
				if (!ContentBrowser::LoadPresentationSettings(
					BrowserSettings, &BrowserSettingsWarning)
					&& !BrowserSettingsWarning.empty())
					DURIN_WARN("{}", BrowserSettingsWarning);
				Services.AssetEditors = Context.AssetEditors;
				auto* BrowserData = GEditor->GetEditorSubsystem<DContentBrowserDataSubsystem>();
				if (!BrowserData || !BrowserData->GetActiveDataSource(FName("Asset"))
					|| !BrowserData->GetActiveDataSource(FName("File")))
				{
					OutError = "Could not initialize the Content Browser data providers.";
					return false;
				}
				Services.DataSubsystem = BrowserData;
				const auto Policy = static_cast<ContentBrowser::FContentBrowserOperationContext>(Services);
				const auto Data = Services.DataSubsystem;
				Services.FixUpRedirectors = [Data, Policy](std::span<const FTopLevelAssetPath> Paths) { auto* DataSubsystem = Data.Get(); auto* Source = DataSubsystem ? Cast<DContentBrowserAssetDataSource>(DataSubsystem->GetActiveDataSource(FName("Asset"))) : nullptr; return Source && Source->FixUpRedirectors(Paths, Policy); };
				Services.FixUpRedirectorsInFolder = [Data, Policy](std::string_view Path) { auto* DataSubsystem = Data.Get(); auto* Source = DataSubsystem ? Cast<DContentBrowserAssetDataSource>(DataSubsystem->GetActiveDataSource(FName("Asset"))) : nullptr; return Source && Source->FixUpRedirectorsInFolder(Path, Policy); };
				Services.FixUpAllRedirectors = [Data, Policy] { auto* DataSubsystem = Data.Get(); auto* Source = DataSubsystem ? Cast<DContentBrowserAssetDataSource>(DataSubsystem->GetActiveDataSource(FName("Asset"))) : nullptr; return Source && Source->FixUpAllRedirectors(Policy); };
				Context.ContentBrowserTool = ContentBrowser::CreateContentBrowserTool(
					std::move(Services),
					std::move(BrowserSettings),
					[](
						const ContentBrowser::FPresentationSettings& Settings) {
						return ContentBrowser::SavePresentationSettings(Settings);
					});
				if (!MountWorkspace(Context))
				{
					Profiling::RecordStartupMilestone(Profiling::EStartupMilestone::WorkspaceRegistrationComplete);
					OutError = "Could not mount the Mona Level Editor workspace.";
					return false;
				}
			}
			Profiling::RecordStartupMilestone(
				Profiling::EStartupMilestone::WorkspaceRegistrationComplete);
			FProjectBrowser::RecordCurrentProject();
			Context.bRestoreAssetEditorsRequested = HasCurrentProject();
			Profiling::RecordStartupMilestone(
				Profiling::EStartupMilestone::DefaultWorkspaceReady);
			return true;
		}
		auto TickAssetClose(FMainFrameContext& Context, DAssetEditorSubsystem& Editors) -> void
		{
			const auto Toolkit = Editors.GetNextCloseToolkit();
			if (!Toolkit || Context.HasModalWindow()) return;
			const auto Prompt = Toolkit->GetPendingClosePrompt();
			if (!Prompt) return;
			using Response = EAssetEditorCloseResponse;
			const auto Primary = Toolkit->GetClosePrimaryAction();
			const bool Draft = Primary == Response::Apply;
			auto Message = std::format("{} changes to \"{}\" before closing?", Draft ? "Apply draft" : "Save", Prompt->Label);
			if (!Prompt->Error.empty()) Message += "\n" + Prompt->Error;
			const auto Result = ShowEditorDecision("Close Asset Editor", Message,
				Draft ? "Apply and Close" : "Save", Draft ? "Discard Draft" : "Discard");
			const auto Choice = Result == EEditorDecision::Primary ? Primary
				: Result == EEditorDecision::Secondary ? Response::Discard : Response::Cancel;
			if (Toolkit->ResolvePendingClose(Prompt->RequestId, Choice) && Choice == Response::Cancel)
			{
				Context.Exit.Cancel();
				Toolkit->FocusWindow();
			}
		}

		auto PrepareDocuments(const std::vector<std::shared_ptr<FAssetEditorToolkit>>& Toolkits) -> bool
		{
			bool Ready = true;
			for (const auto& Toolkit : Toolkits) Ready = Toolkit->PrepareForExit() && Ready;
			return Ready;
		}

		auto SaveDocuments(const std::vector<std::shared_ptr<FAssetEditorToolkit>>& Toolkits) -> bool
		{
			bool Saved = true;
			for (const auto& Toolkit : Toolkits) Saved = Toolkit->SaveForExit() && Saved;
			return Saved && DEditorLoadingAndSavingUtils::SaveDirtyPackages(true, true);
		}

		auto TickProjectBrowser(FMainFrameContext& Context, DEditorEngine& Editor, DAssetEditorSubsystem& Editors) -> void
		{
			const bool Startup = !Context.bHasProject || Editor.GetStartupState() == EHostStartupState::Failed;
			auto& Host = Context.ProjectWindow;
			auto& Browser = Context.ProjectBrowser;
			Host.SettleClose();
			if (!Startup && !Host.IsOpen()) Browser.reset();
			const bool Requested = std::exchange(Context.bProjectBrowserRequested, false);
			if (Context.Exit.IsPending() || Editor.IsShutdownRequested()) return;
			if (Startup && !Browser)
			{
				Browser = FProjectBrowser::Create(false, Editor.GetStartupError());
				if (!Context.Windows.Primary->SetContent(Browser))
				{
					DURIN_ERROR("Could not mount startup project browser.");
					Context.Exit.Request();
					return;
				}
				Context.Windows.Primary->GetNativeWindow()->Focus();
				Browser->FocusList();
			}
			else if (!Startup && Requested)
			{
				if (!Browser) Browser = FProjectBrowser::Create(true, Editor.GetStartupError());
				if (Host.Open("Durin - Open Project", Browser, {840, 520}, {620, 300})) Browser->FocusList();
				else
				{
					Browser.reset();
					Editor.GetNotificationManager().Post({.Type = ENotificationType::Warning, .Message = "Could not open Project Browser."});
				}
			}
			if (!Browser) return;
			if (Browser->WantsClose()) Host.RequestClose();
			else if (auto Path = Browser->Tick(Startup ? Context.Windows.Primary->GetNativeWindow()->GetOSNativeWindowHandle()
				: Host.GetNativeHandle()))
			{
				const auto* Current = GetCurrentProject();
				if (!Startup && Current && Current->ProjectFile == *Path) Host.RequestClose();
				else if ((!Startup && !Editor.GetCapabilities().bEditWorld) || !Context.Exit.RequestProjectSwitch(Editors, *Path))
					Browser->SetError("Finish the pending operation or stop Play before switching projects.");
				else if (!Startup) Host.RequestClose();
			}
			Host.SettleClose();
			if (!Startup && !Host.IsOpen()) Browser.reset();
		}

		auto ProcessExit(FMainFrameContext& Context) -> void
		{
			if (!Context.Exit.IsPending() || Context.Saving) return;
			if (Context.HasModalWindow()) return;
			auto* Editors = Context.AssetEditors.Get();
			if (Editors && Editors->GetNextCloseToolkit()) return;
			const auto Toolkits = Editors ? FToolkitManager::Get().GetToolkits(Editors) : std::vector<std::shared_ptr<FAssetEditorToolkit>>{};
			const auto CompleteExit = [&] {
				if (Context.Exit.IsRestart() && !Context.Exit.IsProjectSwitch() && (!Context.PluginView ||
					Context.PluginView->CheckRestartReady() != Context.Exit.GetRestartProject()))
				{
					Context.Exit.Cancel();
					return;
				}
				if (auto Error = Context.Exit.Approve(); !Error.empty())
				{
					if (Context.ProjectBrowser) Context.ProjectBrowser->SetError(Error);
					else Context.Editor.Get()->GetNotificationManager().Post({.Type = ENotificationType::Warning, .Message = Error});
				}
			};
			const bool bPrepared = PrepareDocuments(Toolkits);
			// Packages remain engine-owned even after their last editor view closes.
			const auto DirtyPackages = FEditorFileUtils::GetDirtyPackages(true, true);
			std::vector<FAssetEditorUnsavedChange> UnsavedChanges;
			for (const auto& Toolkit : Toolkits)
			{
				auto Changes = Toolkit->GetUnsavedChanges();
				UnsavedChanges.insert(UnsavedChanges.end(), std::make_move_iterator(Changes.begin()), std::make_move_iterator(Changes.end()));
			}
			const bool bDirty = !DirtyPackages.empty() || !UnsavedChanges.empty();
			if (bPrepared && !bDirty && !Context.Exit.bSaveFailed)
			{
				CompleteExit();
				return;
			}
			std::string Message = !Context.Exit.IsRestart() ? "Save all changes before exiting?" : "Save all changes before restarting?";
			if (Context.Exit.IsProjectSwitch()) Message = "Save all changes before opening " + Context.Exit.GetRestartProject() + "?";
			for (const auto& Change : UnsavedChanges) Message += "\n" + Change.Label;
			for (auto* Package : DirtyPackages)
			{
				const bool bAlreadyListed = std::ranges::any_of(UnsavedChanges, [&](const auto& Change) {
					FSoftObjectPath AssetPath;
					return FSoftObjectPath::TryCreate(Change.ResourcePath, AssetPath)
						&& AssetPath.GetPackagePath().ToString() == Package->GetPackagePath();
				});
				if (!bAlreadyListed) Message += "\n" + Package->GetPackagePath();
			}
			if (!bPrepared) Message += "\nFinish the pending editor operation before exiting.";
			if (Context.Exit.bSaveFailed) Message += "\nSome changes could not be saved. Resolve the error and retry, or cancel exit.";
			const auto Result = ShowEditorDecision("Exit Editor", Message,
				!bPrepared ? "" : Context.Exit.IsRestart() ? "Save All and Restart" : "Save All and Exit",
				!bPrepared ? "" : Context.Exit.IsRestart() ? "Restart Without Saving" : "Exit Without Saving");
			if (Result == EEditorDecision::Cancel) return Context.Exit.Cancel();
			// Discard authorizes teardown only. Never roll back live documents before approval.
			bool bExit = Result == EEditorDecision::Secondary && PrepareDocuments(Toolkits);
			if (Result == EEditorDecision::Primary)
			{
				bExit = SaveDocuments(Toolkits);
				Context.Exit.bSaveFailed = !bExit;
			}
			if (bExit) CompleteExit();
		}

		auto ObserveMainWindowState(FMainFrameSettings& Settings, const MWindow& RootWindow) -> void
		{
			const bool bMaximized = RootWindow.IsMaximized();
			const auto* Renderer = Mona::FMonaApplication::Get().GetRenderer();
			const bool bVSync = !Renderer || Renderer->GetPresentationPolicyOverride()
				.value_or(EViewportPresentationPolicy::FramePaced) != EViewportPresentationPolicy::Unsynchronized;
			if (bMaximized == Settings.IsWindowMaximized() && bVSync == Settings.IsVSyncEnabled()) return;
			Settings.SetWindowMaximized(bMaximized);
			Settings.SetVSyncEnabled(bVSync);
			Settings.Save();
		}
	}

} // namespace Durin::MainFrame

namespace Durin
{
	using namespace MainFrame;

	IMPLEMENT_MODULE(FMainFrameModule, MainFrame)

	struct MainFrame::FMainFrameToolsetState
	{
		std::unique_ptr<FNativeToolset> Tracy;
		FModularFeatureRegistration TracyRegistration;
		std::unique_ptr<FNativeToolset> NamePool;
		FModularFeatureRegistration NamePoolRegistration;
	};

	auto FMainFrameModule::StartupModule() -> void
	{
		Toolsets = std::make_shared<FMainFrameToolsetState>();
		Toolsets->Tracy = CreateTracyToolset(std::make_shared<FProfilingToolService>(FPaths::RootDir()));
		Toolsets->TracyRegistration = RegisterModularFeature(*Toolsets->Tracy);
		Toolsets->NamePool = CreateNamePoolToolset();
		Toolsets->NamePoolRegistration = RegisterModularFeature(*Toolsets->NamePool);
	}

	auto FMainFrameModule::ShutdownModule() -> void
	{
		DestroyMainFrame();
		Toolsets->NamePoolRegistration.Reset();
		Toolsets->TracyRegistration.Reset();
		Toolsets.reset();
	}

	auto FMainFrameModule::CreateDefaultMainFrame(
		DEditorEngine& Editor, std::shared_ptr<MWindow> StartupWindow) -> bool
	{
		check(MainFrameContext == nullptr);
		check(StartupWindow != nullptr);
		check(StartupWindow->GetNativeWindow() != nullptr);
		// Reserve a small entry-storage floor before workspace bootstrap creates names.
		ReserveNamePoolBlocks(4);
		MainFrameContext = std::make_shared<FMainFrameContext>();
		FMainFrameContext& Context = *MainFrameContext;
		Context.Editor = &Editor;
		Context.bHasProject = HasCurrentProject();
		Context.MainFrameSettings = std::make_shared<FMainFrameSettings>();
		Context.MainFrameSettings->Load();
		ApplyDisplaySettings(*Context.MainFrameSettings, &Editor);
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Startup.NativeViewport");
			const auto& Settings = *Context.MainFrameSettings;
			if (!Context.Windows.Initialize(std::move(StartupWindow), GetCurrentProject()
					? std::format("Durin - {}", GetCurrentProject()->Name) : "Durin - Project Browser",
				{Settings.GetWindowWidth(), Settings.GetWindowHeight()}, Settings.IsWindowMaximized()))
			{
				DURIN_ERROR("Editor window presentation initialization failed.");
				return false;
			}
		}
		Context.AssetEditors = Editor.GetEditorSubsystem<DAssetEditorSubsystem>();
		ApplyAppearanceSettings(*Context.MainFrameSettings);
		Context.GameMapsSettings = std::make_unique<FGameMapsSettingsPage>(Editor);
		check(Context.AssetEditors.IsValid());
		Context.AssetEditors.Get()->SetToolkitHostFactory([Weak = std::weak_ptr<FMainFrameContext>(MainFrameContext)](const FAssetOpenArgs& Args) {
			const auto Owner = Weak.lock();
			if (!Owner) return std::shared_ptr<IToolkitHost>{};
			if (Args.ToolkitMode == EToolkitMode::WorldCentric)
			{
				if (!Owner->WorldHost) Owner->WorldHost = std::make_shared<FMainFrameToolkitHost>(Weak, Args.ToolkitMode);
				return Owner->WorldHost;
			}
			return std::shared_ptr<IToolkitHost>(std::make_shared<FMainFrameToolkitHost>(Weak, Args.ToolkitMode));
		});
		Context.Console = std::make_shared<FConsoleSession>(Editor);
		Context.PythonScripts = std::make_unique<FPythonScriptPanel>(Editor);
		Context.TransactionFeedback.Bind(Editor.GetNotificationManager(), *Editor.GetTransactor());

		const std::weak_ptr<FMainFrameContext> WeakContext =
			MainFrameContext;
		Context.Windows.Primary->SetCloseRequestHandler([WeakContext] {
			if (const auto Context = WeakContext.lock())
			{
				const auto* Editors = Context->AssetEditors.Get();
				if (!Editors || !Editors->GetNextCloseToolkit()) Context->Exit.Request();
			}
		});
		Context.Windows.Primary->SetCommandSource([WeakContext]() -> std::shared_ptr<const FMonaUICommandList> {
			auto Owner = WeakContext.lock();
			if (!Owner || Owner->Exit.IsPending() || (Owner->Shell && Owner->Shell->HasDialog()) || !Owner->LevelEditorModule
				|| !Owner->AssetEditors.IsValid() || !GEditor || !GEditor->GetCapabilities().bPresentWorkspace) return {};
			auto* Editors = Owner->AssetEditors.Get();
			auto Active = Editors->GetActiveAssetToolkit();
			return Active ? Active->GetHistoryCommands().Actions : Editors->GetApplicationCommands();
		});
		Context.View = std::make_shared<FMainFrameViewState>(MainFrameContext);
		Profiling::RecordStartupMilestone(Profiling::EStartupMilestone::NativeViewportReady);
		Profiling::ArmEditorShellFirstPresent();
		Context.Windows.Primary->ShowWindow();
		return true;
	}

	auto FMainFrameModule::DestroyMainFrame() -> void
	{
		if (!MainFrameContext) return;
		MainFrameContext.reset();
	}

	auto FMainFrameModule::LoadWorkspaceModules() -> bool
	{
		Profiling::RecordStartupMilestone(Profiling::EStartupMilestone::WorkspaceRegistrationBegin);
		DURIN_PROFILE_CPU_ZONE_NAMED("Startup.WorkspaceModules");
		for (const auto* Name : {"ContentBrowserData", "ContentBrowserAssetDataSource", "ContentBrowserFileDataSource", "ContentBrowser", "LevelEditor", "MaterialEditor", "TextureEditor", "StaticMeshEditor"})
			if (!FModuleManager::Get().LoadModule(Name))
			{
				DURIN_ERROR("Workspace module '{}' could not start.", Name);
				return false;
			}
		return true;
	}

	auto FMainFrameModule::InitializeWorkspaces(std::string& OutError) -> bool
	{
		OutError.clear();
		check(MainFrameContext);
		return InitializeEditorWorkspaces(*MainFrameContext, OutError);
	}

	auto FMainFrameModule::TickMainFrame(float DeltaSeconds) -> void
	{
		const auto Context = MainFrameContext;
		if (!Context) return;
		auto* Editor = Context->Editor.Get();
		if (!Editor) return;
		if (const auto& Batch = Context->Saving)
		{
			auto& Notifications = Editor->GetNotificationManager();
			const auto Id = Context->SaveProgress;
			if (!Batch->Tick())
				Notifications.UpdateProgress(Id, float(Batch->NumCompleted()) / float(Batch->NumPackages()),
					std::format("Saving packages ({}/{})", Batch->NumCompleted(), Batch->NumPackages()));
			else
			{
				const auto Report = Batch->Finish();
				const auto Saved = std::ranges::count_if(Report.Outcomes,
					[](const auto& Row) { return IsPackageSaveCommitted(Row.Result); });
				const auto Summary = std::format("Saved {} of {} packages.", Saved, Report.Outcomes.size());
				if (const auto* Failure = Report.FirstFailure())
					Notifications.FailProgress(Id, Summary + " " + Failure->Path.ToString() + ": " + Failure->Result.Error->ToString());
				else if (Batch->IsCanceled()) Notifications.CancelProgress(Id, Summary);
				else Notifications.CompleteProgress(Id, Summary);
				Context->Saving.reset();
			}
		}
		if (!Context->bHasProject || Editor->GetStartupState() == EHostStartupState::Failed)
		{
			Context->SlowTaskDialogs.Close();
			if (Context->StatusBar) Context->StatusBar->SlowTask.reset();
			if (auto* Editors = Context->AssetEditors.Get()) TickProjectBrowser(*Context, *Editor, *Editors);
			ProcessExit(*Context);
			return;
		}
		if (std::exchange(Context->bRestoreAssetEditorsRequested, false))
		{
			Context->EditorStateProject = FPaths::ProjectFile();
			if (!Context->AssetEditors.Get()->LoadEditorState()) Editor->GetNotificationManager().Post({
				.Type = ENotificationType::Warning, .Message = "Some asset editors could not be restored."});
		}
		auto VisibleTask = Context->SlowTaskDialogs.Tick(FFeedbackContext::Get());
		if (Context->StatusBar) Context->StatusBar->SlowTask = std::move(VisibleTask);
		ObserveMainWindowState(*Context->MainFrameSettings, *Context->Windows.Primary);
		Context->Console->Tick();
		auto& Export = Context->ExportWindow;
		auto& ExportHost = Context->ExportHost;
		if (Context->View && std::exchange(Context->View->bToggleExport, false) && !Editor->IsShutdownRequested())
		{
			if (ExportHost.IsOpen()) ExportHost.RequestClose();
			else if (!ExportHost.Open("Durin - Export Game", Export.Open()))
				Editor->GetNotificationManager().Post({.Type = ENotificationType::Warning, .Message = "Could not open Export Game."});
		}
		ExportHost.SettleClose();
		if (!ExportHost.IsOpen()) Export.Close();
		std::function<bool()> SaveForExport;
		if (auto* Editors = Context->AssetEditors.Get(); Editors && ExportHost.IsOpen() && !Editors->GetNextCloseToolkit()
			&& !Context->Exit.IsPending() && !Editor->IsShutdownRequested() && CanEditContent())
		{
			SaveForExport = [Editors] {
				const auto Toolkits = FToolkitManager::Get().GetToolkits(Editors);
				return PrepareDocuments(Toolkits) && SaveDocuments(Toolkits);
			};
		}
		Export.Tick(FPaths::ProjectFile(), SaveForExport);

		auto& Upgrade = Context->AssetCompatibilityWindow;
		auto& Host = Context->UpgradeWindow;
		if (Host.IsOpen())
		{
			Host.SettleClose();
			if (!Host.IsOpen()) Upgrade.Defer();
		}
		Upgrade.Tick(FPaths::ProjectFile(), !Editor->IsShutdownRequested() && !Context->Exit.IsPending()
			&& Editor->GetCapabilities().bEditWorld && Editor->CanTransact());
		if (Context->View && std::exchange(Context->View->bUpgradeRequested, false) && !Editor->IsShutdownRequested())
		{
			auto Body = Upgrade.Open([Owner = Context.get()](const FPackagePath& Path) {
				if (Owner->RevealAsset(Path.ToString())) Owner->ContentBrowserTool->RequestFocus();
			}, [&Host] { Host.RequestClose(); });
			if (!Host.Open("Durin - Project Asset Upgrade", Body))
			{
				Upgrade.Defer();
				Editor->GetNotificationManager().Post({.Type = ENotificationType::Warning, .Message = "Could not open Project Asset Upgrade."});
			}
		}
		if (auto* Editors = Context->AssetEditors.Get(); Editors && Context->View)
		{
			TickProjectBrowser(*Context, *Editor, *Editors);
			TickWorkspace(*Context, *Context->View, *Editor, *Editors, DeltaSeconds);
			Context->SaveDockLayouts(false);
			if (Context->ContentBrowserTool && !Editor->IsShutdownRequested())
				Context->ContentBrowserTool->DispatchHostPresenters(CanEditContent());
			if (Editor->IsShutdownRequested()) return;
			TickAssetClose(*Context, *Editors);
			ProcessExit(*Context);
		}
		auto& Python = *Context->PythonScripts;
		auto& Window = Context->PythonWindow;
		const bool Toggle = Context->View && std::exchange(Context->View->bTogglePython, false);
		Python.Tick();
		const bool Reveal = Python.TakeOpenRequest();
		const bool Open = Reveal || (Toggle && !Window.IsOpen());
		if (Toggle && !Open) Window.RequestClose();
		Window.SettleClose();
		if (!Window.IsOpen()) Python.ReleaseContent();
		if (Open && !Editor->IsShutdownRequested())
		{
			if (!Window.Open("Durin - Python Scripts", Python.GetContent()))
				Editor->GetNotificationManager().Post({.Type = ENotificationType::Warning, .Message = "Could not open Python Scripts."});
		}
		Context->TransactionFeedback.Bind(Editor->GetNotificationManager(), *Editor->GetTransactor());
	}

} // namespace Durin
