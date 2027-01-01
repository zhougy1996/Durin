#include "Framework/EditorDecision.h"
#include "AssetTools/AssetImportAdapter.h"
#include "MainFrameModule.h"
#include "MainFrameExit.h"
#include "EditorHostWindows.h"
#include "ExportWindow.h"
#include "Framework/ContentConfirmation.h"
#include "Editor/EditorWindowPresentation.h"
#include "Misc/UnifiedError.h"
#include "Logging/Logger.h"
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
#include "Toolkits/AssetEditorToolkit.h"
#include "Toolkits/ToolkitHost.h"
#include "Window/GenericWindow.h"
#include "DObject/WeakObjectPtr.h"
#include "Notifications/Notification.h"
#include "ContentBrowser/ContentBrowserTool.h"
#include "ContentBrowserDataSubsystem.h"
#include "ContentBrowserAssetDataSource.h"
#include "Mona.h"
#include "ILevelEditor.h"
#include "LevelEditorModule.h"
#include "Thumbnail/ThumbnailManager.h"
#include "Misc/Paths.h"
#include "Project/Project.h"
#include "Misc/Version.h"
#include "RHIGlobals.h"
#include "Profiling/Profiling.h"
#include "Workspace/WorkspaceShell.h"
#include "Framework/Application/SlateApplication.h"
#include "Transactions/Transactor.h"
#include "Settings/EditorSettingsWindow.h"
#include "Settings/GameMapsSettingsPage.h"
#include "Settings/EditorSettings.h"
#include "Panels/ConsoleHistory.h"
#include "Panels/ConsoleToolAdapter.h"
#include "Panels/MConsole.h"
#include "Panels/MActivityHistory.h"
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
#include "PackageTools.h"
#include "ObjectTools.h"
#include "AssetDeleteModel.h"
#include "DObject/Package.h"

#include "Framework/Commands/UICommandList.h"
#include "Widgets/MButton.h"
#include "Widgets/MLabel.h"
#include "Widgets/MWindow.h"

namespace Durin::MainFrame
{

	namespace
	{
		struct FMainFrameCommands;
	}

	struct FMainFrameContext : std::enable_shared_from_this<FMainFrameContext>
	{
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
		~FMainFrameContext()
		{
			SlowTaskDialogs.Close();
			SetAssetImportBrowserSync({});
			FEditorFileUtils::SetSavePrompt({});
			DPackageTools::SetReloadPrompt({});
			ObjectTools::SetDuplicatePrompt({});
			ObjectTools::SetDeletePrompt({});
			ProjectWindow.Close();
			AboutWindow.Close();
			ExportHost.Close();
			ExportWindow.reset();
			UpgradeWindow.Close();
			Upgrade.reset();
			PluginWindow.Close();
			PluginView.reset();
			PythonWindow.Close();
			PythonScripts.reset();
			SettingsWindow.Close();
			SettingsView.reset();
			HistoryWindow.Close();
			Shell.reset();
			Windows.Shutdown();
			StatusBar.reset();
			Commands.reset();
			if (ContentBrowserTool)
				ContentBrowserTool->StopRequestAdmission();
			// Release every UI-held FAssetThumbnail reference before renderer
			// registrations and their owning modules begin retirement.
			ContentBrowserTool.reset();
			if (auto* Editors = AssetEditors.Get()) Editors->CloseAssetEditorsForShutdown(Exit.IsApproved());
			if (LevelEditorModule)
				if (auto* AssetEditorSubsystem = AssetEditors.Get()) LevelEditorModule->ReleaseLevelEditor(*AssetEditorSubsystem);
			GetDefaultThumbnailManager().ResetSharedPool();
			ConsoleTools.reset();
			ConsoleHistory.reset();
		}

		auto RequestExit(std::string Restart = {}) -> void
		{
			if (Exit.Request(std::move(Restart))) ScheduleExit();
		}

		auto ScheduleExit() -> void
		{
			if (!Exit.IsPending() || !Editor.IsValid() || Editor.Get()->IsSaveAllInProgress()) return;
			Mona::FSlateApplication::Get().Defer([Weak = weak_from_this()] {
				if (const auto Owner = Weak.lock()) Owner->ConfirmExit();
			});
		}

		auto ConfirmExit() -> void
		{
			auto* Host = Editor.Get();
			if (!Exit.IsPending() || !Host || Host->IsShutdownRequested() || Host->IsSaveAllInProgress()) return;
			auto* Editors = AssetEditors.Get();
			std::string Message = Exit.IsRestart() ? "Save changes before restarting?" : "Save changes before exiting?";
			if (Exit.IsProjectSwitch()) Message = "Save changes before opening " + Exit.GetRestartProject() + "?";
			if (!Editors || !Editors->PromptToSaveChanges(std::move(Message))) return Exit.Cancel();

			if (PluginView && !PluginView->ConfirmLeave()) return Exit.Cancel();
			if (Exit.IsRestart() && !Exit.IsProjectSwitch() && (!PluginView ||
				PluginView->CheckRestartReady() != Exit.GetRestartProject())) return Exit.Cancel();
			if (SettingsView && !SettingsView->ConfirmLeave()) return Exit.Cancel();
			if (auto Error = Exit.Approve(); !Error.empty())
			{
				if (ProjectBrowser) ProjectBrowser->SetError(Error);
				else Host->GetNotificationManager().Post({.Type = ENotificationType::Warning, .Message = Error});
			}
		}

		auto CanWriteContent() const -> bool
		{
			const auto* Host = Editor.Get();
			return Host && Host->GetCapabilities().bEditWorld && Host->CanTransact()
				&& !Host->GetTransactor()->IsActive() && !Host->IsSaveAllInProgress()
				&& !Exit.IsPending() && (!Shell || !Shell->HasDialog())
				&& AssetEditors.IsValid();
		}

		auto PresentContentConfirmation(const std::shared_ptr<FContentConfirmation::FPrompt>& Prompt) -> bool
		{
			if (!CanWriteContent() || !Mona::FSlateApplication::IsInitialized() || !Mona::FSlateApplication::Get().CanAddModalWindow()) return false;
			auto Window = MNew<MWindow>({});
			Window->SetTitle(Prompt->Title);
			if (!MountEditorWindow(Window, Prompt->Content, {520, 350}, {380, 220}))
			{
				FFeedbackContext::Get().Error("Could not open " + Prompt->Title + ".");
				return false;
			}
			return FContentConfirmation::ShowModal(Prompt, Window) && CanWriteContent();
		}

		auto OpenProjectBrowser() -> void
		{
			auto* Host = Editor.Get();
			if (!Host || Host->IsShutdownRequested() || Exit.IsPending()) return;
			const bool Startup = !bHasProject || Host->GetStartupState() == EHostStartupState::Failed;
			if (!ProjectBrowser)
			{
				std::function<void()> Close;
				if (!Startup) Close = [Weak = weak_from_this()] {
					if (auto Owner = Weak.lock()) Owner->ProjectWindow.RequestClose();
				};
				ProjectBrowser = FProjectBrowser::Create([Weak = weak_from_this(), Startup](std::string Path) {
					auto Owner = Weak.lock();
					if (!Owner || !Owner->ProjectBrowser || Owner->Exit.IsPending()) return;
					auto* Engine = Owner->Editor.Get();
					auto* Editors = Owner->AssetEditors.Get();
					if (!Engine || !Editors || Engine->IsShutdownRequested()) return;
					const auto* Current = GetCurrentProject();
					if (!Startup && Current && Current->ProjectFile == Path) Owner->ProjectWindow.RequestClose();
					else if ((!Startup && !Engine->GetCapabilities().bEditWorld) || !Owner->Exit.RequestProjectSwitch(std::move(Path)))
						Owner->ProjectBrowser->SetError("Finish the pending operation or stop Play before switching projects.");
					else
					{
						if (!Startup) Owner->ProjectWindow.RequestClose();
						Owner->ScheduleExit();
					}
				}, Host->GetStartupError(), std::move(Close));
			}
			if (Startup)
			{
				if (!Windows.Primary->SetContent(ProjectBrowser))
				{
					DURIN_ERROR("Could not mount startup project browser.");
					RequestExit();
					return;
				}
				Windows.Primary->GetNativeWindow()->Focus();
			}
			else if (!ProjectWindow.Open("Durin - Open Project", ProjectBrowser, {840, 520}, {620, 300}))
				return OpenFailed("Project Browser");
			ProjectBrowser->FocusList();
		}

		auto RequestSettings(std::string Page) -> void
		{
			Mona::FSlateApplication::Get().Defer([Weak = weak_from_this(), Page = std::move(Page)] {
				auto Owner = Weak.lock();
				if (!Owner || !Owner->CanOpenTools()) return;
				if (!Owner->SettingsView)
					Owner->SettingsView = std::make_shared<FEditorSettingsWindow>(Owner->Windows.Settings,
						PropertyEditor::FReferenceActions{
							.SelectedAssets = [Host = Owner.get()] { return Host->SelectedAssets(); },
							.RevealAsset = [Host = Owner.get()](std::string_view Path) { return Host->RevealAsset(Path); }});
				auto Body = Owner->SettingsView->Open(Page, [Host = Owner.get()] { Host->SettingsWindow.RequestClose(); });
				if (!Body) return;
				const char* Title = Owner->SettingsView->IsProject() ? "Durin - Project Settings" : "Durin - Editor Preferences";
				if (!Owner->SettingsWindow.Open(Title, Body, {900, 560}, {620, 320})) Owner->OpenFailed("Settings");
			});
		}

		auto CanOpenTools() const -> bool
		{
			auto* Host = Editor.Get();
			return bHasProject && Host && !Exit.IsPending() && !Host->IsShutdownRequested()
				&& Host->GetStartupState() != EHostStartupState::Failed;
		}

		auto OpenFailed(std::string_view Name) -> void
		{
			Editor.Get()->GetNotificationManager().Post({.Type = ENotificationType::Warning,
				.Message = std::format("Could not open {}.", Name)});
		}

		auto OpenPython() -> void
		{
			if (!PythonWindow.Open("Durin - Python Scripts", PythonScripts->GetContent())) OpenFailed("Python Scripts");
		}

		auto OpenActivityHistory() -> void
		{
			auto* Owner = Editor.Get();
			if (!Owner || Owner->IsShutdownRequested()) return;
			if (!ActivityHistory) ActivityHistory = MNew<MActivityHistory>({*Owner});
			if (!HistoryWindow.Open("Durin - Activity Log", ActivityHistory))
				Owner->GetNotificationManager().Post({.Type = ENotificationType::Warning,
					.Message = "Could not open Activity Log.", .bRecordInHistory = false});
		}

		auto RevealBrowser() -> void
		{
			Mona::FSlateApplication::Get().Defer([Weak = std::weak_ptr(Shell)] {
				if (auto Workspace = Weak.lock()) Workspace->RevealBrowser();
			});
		}

		auto RevealAsset(std::string_view Path) -> bool
		{
			if (!ContentBrowserTool || !ContentBrowserTool->RevealAsset(Path)) return false;
			RevealBrowser();
			return true;
		}

		auto SelectedAssets() const -> std::vector<FTopLevelAssetPath>
		{
			return ContentBrowserTool ? ContentBrowserTool->GetSelectedAssets() : std::vector<FTopLevelAssetPath>{};
		}

		FSlowTaskDialogPresenter SlowTaskDialogs;
		TWeakObjectPtr<DEditorEngine> Editor;
		bool bHasProject = false;
		FEditorToolWindow ProjectWindow;
		FMainFrameExit Exit;
		FEditorToolWindow PluginWindow;
		std::shared_ptr<FPluginManagementWindow> PluginView;
		FEditorToolWindow AboutWindow;
		FEditorToolWindow ExportHost;
		std::unique_ptr<FExportWindow> ExportWindow;
		std::unique_ptr<FGameMapsSettingsPage> GameMapsSettings;
		FEditorHostWindows Windows;
		std::shared_ptr<FMainFrameCommands> Commands;
		std::shared_ptr<FStatusBarSource> StatusBar = std::make_shared<FStatusBarSource>();
		std::shared_ptr<FWorkspaceShell> Shell;
		TWeakObjectPtr<DAssetEditorSubsystem> AssetEditors;
		std::shared_ptr<IToolkitHost> WorldHost;
		std::vector<std::shared_ptr<IToolkitHost>> StandaloneHosts;
		std::shared_ptr<FProjectBrowser> ProjectBrowser;
		FEditorToolWindow UpgradeWindow;
		std::unique_ptr<FAssetCompatibilityWindow> Upgrade;
		FLevelEditorModule* LevelEditorModule = nullptr;
		std::unique_ptr<ContentBrowser::IContentBrowserTool> ContentBrowserTool;
		std::shared_ptr<FConsoleHistory> ConsoleHistory = std::make_shared<FConsoleHistory>();
		std::shared_ptr<FConsoleToolAdapter> ConsoleTools;
		std::unique_ptr<FPythonScriptPanel> PythonScripts;
		FEditorToolWindow PythonWindow;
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
			auto Parent = Mona::FSlateApplication::IsInitialized() ? Mona::FSlateApplication::Get().GetFocusedWindow() : nullptr;
			if (!SelectReimportFiles(*Object, Parent ? Parent->GetOSNativeWindowHandle() : nullptr, Files, Error))
			{
				if (!Error.empty() && ReportError) ReportError(std::move(Error));
				return;
			}
			if (!CanEditContent() || Target.Get() != Object || Object->GetObjectPath() != Path.ToString()) return;
			FReimportManager::ReimportFromFiles(
				*Object, Files, {}, std::move(Completion));
		}

		auto MountWorkspace(FMainFrameContext& Context) -> bool
		{
			auto Level = Context.LevelEditorModule->FindLevelEditor(*Context.AssetEditors.Get());
			auto Owner = std::dynamic_pointer_cast<FAssetEditorToolkit>(Level);
			if (!Owner || !Context.ContentBrowserTool) return false;
			auto Shell = std::make_shared<FWorkspaceShell>(Context.Windows);
			auto Browser = Context.ContentBrowserTool->CreateRetainedBrowser();
			if (!Browser) return false;
			Shell->InitializeTools(MNew<MConsole>({Context.ConsoleHistory, Context.ConsoleTools}), *Context.Editor.Get());
			if (!Shell->Mount(std::move(Browser), Owner)) return false;
			Context.Shell = std::move(Shell);
			GetDefaultThumbnailManager().GetSharedPool();
			DURIN_INFO("Mounted Mona Level workspace.");
			return true;
		}

		auto MakeAboutContent(FEditorToolWindow& Host) -> std::shared_ptr<MWidget>
		{
			const auto Backend = GetActiveRHIBackend();
			const auto Name = Backend == ERHIBackend::Metal ? "Metal"
				: Backend == ERHIBackend::Vulkan ? "Vulkan" : "Unavailable";
			auto Body = MNew<MVerticalBox>({});
			Body->AddSlot({.Content = MNew<MLabel>({.Text = "Durin Engine", .Role = "Heading"}), .Layout = {.Padding = {20, 16, 20, 12}}});
			Body->AddSlot({.Content = MNew<MLabel>({.Text = std::format("Version  {}", GetEngineVersionString())}), .Layout = {.Padding = {20, 0, 20, 6}}});
			Body->AddSlot({.Content = MNew<MLabel>({.Text = std::format("RHI Backend  {}", Name)}), .Layout = {.Padding = {20, 0, 20, 0}}});
			Body->AddSlot({.Content = MNew<MButton>({.Caption = "Close", .OnClick = [&Host] { Host.RequestClose(); }}), .Placement = FMonaBoxSize::Fill(),
				.Layout = {.Padding = {20, 12, 20, 16}, .Horizontal = EMonaAlign::End, .Vertical = EMonaAlign::End}});
			return Body;
		}

		auto FrameAction(std::weak_ptr<FMainFrameContext> Weak, auto Execute)
		{
			return [Weak, Execute] {
				Mona::FSlateApplication::Get().Defer([Weak, Execute] {
					if (auto Owner = Weak.lock(); Owner && Owner->CanOpenTools()) std::invoke(Execute, *Owner);
				});
			};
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
							Context.RevealBrowser();
							return true;
						},
						.GetSelectedAssets = [&Context] { return Context.SelectedAssets(); },
					},
					FrameAction(Context.weak_from_this(), &FMainFrameContext::OpenProjectBrowser)))
				{
					Profiling::RecordStartupMilestone(Profiling::EStartupMilestone::WorkspaceRegistrationComplete);
					OutError = "Could not initialize the Level Editor workspace.";
					return false;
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
			Profiling::RecordStartupMilestone(
				Profiling::EStartupMilestone::DefaultWorkspaceReady);
			return true;
		}
		struct FMainFrameCommands
		{
			FInputBindingManager Bindings;
			std::shared_ptr<FUICommandList> Application;
			std::vector<std::shared_ptr<const FUICommandInfo>> Mapped;

			explicit FMainFrameCommands(const std::shared_ptr<FMainFrameContext>& Context)
				: Application(Context->AssetEditors.Get()->GetApplicationCommands())
			{
				const auto Host = std::weak_ptr(Context);
				Bindings.RegisterContext({"MainFrame"});
				auto Add = [&](const char* Id, const char* Label, std::function<void()> Execute, FInputChord Chord = {},
					std::function<bool()> Enabled = {}, std::function<bool()> Checked = {}) {
					auto Command = Bindings.RegisterCommand("MainFrame", Id, Chord, Label);
					if (Application->TryMapAction(Command, {std::move(Execute), std::move(Enabled), false, std::move(Checked)}))
						Mapped.push_back(Command);
				};
				auto AddTool = [&](const char* Id, const char* Label, auto Execute, auto IsShown, FInputChord Chord = {}) {
					Add(Id, Label, FrameAction(Host, [Execute](FMainFrameContext& Owner) {
						if (Owner.Shell) std::invoke(Execute, *Owner.Shell);
					}), Chord, {}, [Weak = Host, IsShown] {
						auto Owner = Weak.lock();
						return Owner && Owner->Shell && std::invoke(IsShown, *Owner->Shell);
					});
				};
				AddTool("ContentDrawer", "Content Browser", &FWorkspaceShell::ToggleBrowserDrawer, &FWorkspaceShell::ShowsBrowserDrawer,
					{EKey::Space, EKeyModFlags::Control});
				AddTool("ConsoleDrawer", "Console", &FWorkspaceShell::ToggleConsoleDrawer, &FWorkspaceShell::ShowsConsoleDrawer);
				auto Toggle = [&](const char* Id, const char* Label, auto Window, auto Open) {
					Add(Id, Label, FrameAction(Host, [Window, Open](FMainFrameContext& Owner) {
						auto& Tool = Owner.*Window;
						if (Tool.IsOpen()) Tool.RequestClose();
						else std::invoke(Open, Owner);
					}), {}, {}, [Weak = Host, Window] {
						auto Owner = Weak.lock();
						return Owner && ((*Owner).*Window).IsOpen();
					});
				};
				Toggle("Export", "Export Game...", &FMainFrameContext::ExportHost, [](FMainFrameContext& Owner) {
					if (!Owner.ExportWindow)
						Owner.ExportWindow = std::make_unique<FExportWindow>(*Owner.Editor.Get(),
							[&Owner] { return Owner.CanWriteContent(); }, [&Owner] {
								return Owner.AssetEditors.Get()->SaveAllEditedAssets();
							});
					if (!Owner.ExportHost.Open("Durin - Export Game", Owner.ExportWindow->Open(), {780, 520}, {600, 390})) Owner.OpenFailed("Export Game");
				});
				Add("SaveAll", "Save All Packages", FrameAction(Host, [](FMainFrameContext& Owner) {
					if (Owner.CanWriteContent()) Owner.Editor.Get()->SaveAllPackages();
				}), {}, [Weak = Host] {
					auto Owner = Weak.lock();
					return Owner && Owner->CanWriteContent();
				});
				Toggle("Plugins", "Plugins...", &FMainFrameContext::PluginWindow, [](FMainFrameContext& Owner) {
					Owner.PluginView = std::make_shared<FPluginManagementWindow>();
					auto Body = Owner.PluginView->Open([&Owner](std::string Project) { Owner.RequestExit(std::move(Project)); });
					if (!Owner.PluginWindow.Open("Durin - Plugins", Body, {940, 560}, {700, 360})) Owner.OpenFailed("Plugins");
				});
				Add("Preferences", "Editor Preferences...", [] { FEditorSettingsRegistry::Get().RequestOpen("editor.appearance"); });
				Add("ProjectSettings", "Project Settings...", [] { FEditorSettingsRegistry::Get().RequestOpen(FGameMapsSettingsPage::PageId); });
				Add("Upgrade", "Project Asset Upgrade...", FrameAction(Host, [](FMainFrameContext& Owner) {
					if (!Owner.Upgrade)
						Owner.Upgrade = std::make_unique<FAssetCompatibilityWindow>(*Owner.Editor.Get(),
							[&Owner] { return Owner.CanWriteContent(); });
					auto Body = Owner.Upgrade->Open([&Owner](const FPackagePath& Path) {
						Owner.RevealAsset(Path.ToString());
					}, [&Owner] { Owner.UpgradeWindow.RequestClose(); });
					if (!Owner.UpgradeWindow.Open("Durin - Project Asset Upgrade", Body)) Owner.OpenFailed("Project Asset Upgrade");
				}));
				AddTool("Browser", "Content Browser", &FWorkspaceShell::ToggleBrowserDock, &FWorkspaceShell::IsBrowserDocked);
				AddTool("Console", "Console", &FWorkspaceShell::OpenConsoleWindow, &FWorkspaceShell::ShowsConsoleWindow);
				Toggle("Python", "Python Scripts", &FMainFrameContext::PythonWindow, &FMainFrameContext::OpenPython);
				Add("Activity", "Activity Log", FrameAction(Host, &FMainFrameContext::OpenActivityHistory));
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
				Status.Unread = TAttribute<uint32>::CreateLambda([Weak = std::weak_ptr(Context->ConsoleHistory)] {
					auto Console = Weak.lock();
					return Console ? Console->GetUnreadCount() : 0u;
				});
				Add("ResetHost", "Main Workspace", FrameAction(Host, [](FMainFrameContext& Owner) {
					if (Owner.Shell) Owner.Shell->ResetHostLayout();
				}));
				Add("About", "About Durin...", FrameAction(Host, [](FMainFrameContext& Owner) {
					auto& About = Owner.AboutWindow;
					if (!About.Open("About Durin", MakeAboutContent(About), {420, 200}, {320, 180})) Owner.OpenFailed("About Durin");
				}));
			}

			~FMainFrameCommands()
			{
				for (const auto& Command : Mapped) Application->UnmapAction(Command);
			}

			auto Command(const char* Id) const -> std::shared_ptr<const FUICommandInfo> { return Bindings.FindCommand("MainFrame", Id); }
		};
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
		MainFrameContext = std::make_shared<FMainFrameContext>();
		FMainFrameContext& Context = *MainFrameContext;
		Context.Editor = &Editor;
		Editor.OnSaveAllFinished.AddSP(MainFrameContext, &FMainFrameContext::ScheduleExit);
		Context.bHasProject = HasCurrentProject();
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Startup.NativeViewport");
			if (!Context.Windows.Initialize(std::move(StartupWindow), GetCurrentProject()
					? std::format("Durin - {}", GetCurrentProject()->Name) : "Durin - Project Browser", Editor))
			{
				DURIN_ERROR("Editor window presentation initialization failed.");
				return false;
			}
		}
		Context.AssetEditors = Editor.GetEditorSubsystem<DAssetEditorSubsystem>();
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
		Context.ConsoleTools = std::make_shared<FConsoleToolAdapter>(Editor, [History = Context.ConsoleHistory] { History->Clear(); });
		FEditorSettingsRegistry::Get().OnOpenRequested.AddSP(MainFrameContext, &FMainFrameContext::RequestSettings);
		Context.PythonScripts = std::make_unique<FPythonScriptPanel>(Editor,
			FrameAction(MainFrameContext, &FMainFrameContext::OpenPython));
		Context.UpgradeWindow.OnClosed = [&Context] { Context.Upgrade->Close(); };
		Context.PluginWindow.CanClose = [&Context] { return !Context.PluginView || Context.PluginView->ConfirmLeave(); };
		Context.PluginWindow.OnClosed = [&Context] { Context.PluginView.reset(); };
		Context.SettingsWindow.CanClose = [&Context] { return !Context.SettingsView || Context.SettingsView->ConfirmLeave(); };
		Context.SettingsWindow.OnClosed = [&Context] { Context.SettingsView.reset(); };
		Context.ProjectWindow.OnClosed = [&Context] { Context.ProjectBrowser.reset(); };
		Context.ExportHost.OnClosed = [&Context] { Context.ExportWindow->Close(); };
		Context.PythonWindow.OnClosed = [&Context] { Context.PythonScripts->ReleaseContent(); };

		const std::weak_ptr<FMainFrameContext> WeakContext =
			MainFrameContext;
		Context.Windows.Primary->SetCloseRequestHandler([WeakContext] {
			if (const auto Context = WeakContext.lock()) Context->RequestExit();
		});
		Context.Windows.Primary->SetCommandSource([WeakContext]() -> std::shared_ptr<const FUICommandList> {
			auto Owner = WeakContext.lock();
			if (!Owner || Owner->Exit.IsPending() || (Owner->Shell && Owner->Shell->HasDialog()) || !Owner->LevelEditorModule
				|| !Owner->AssetEditors.IsValid() || !GEditor || !GEditor->GetCapabilities().bPresentWorkspace) return {};
			auto* Editors = Owner->AssetEditors.Get();
			auto Active = Editors->GetActiveAssetToolkit();
			return Active ? Active->GetHistoryCommands().Actions : Editors->GetApplicationCommands();
		});
		Context.Commands = std::make_shared<FMainFrameCommands>(MainFrameContext);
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
		for (const auto* Name : {"AssetTools", "ContentBrowserData", "ContentBrowserAssetDataSource", "ContentBrowserFileDataSource", "ContentBrowser", "LevelEditor", "MaterialEditor", "TextureEditor", "StaticMeshEditor"})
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
		if (Context->ConsoleTools)
		{
			for (const auto& Result : Context->ConsoleTools->Poll()) Context->ConsoleHistory->AddResult(Result);
			Context->ConsoleHistory->AddLogs(FLogger::Get().DrainPendingLogs());
		}
		if (!Context->bHasProject || Editor->GetStartupState() == EHostStartupState::Failed)
		{
			Context->SlowTaskDialogs.Close();
			if (Context->StatusBar) Context->StatusBar->SlowTask.reset();
			if (!Context->ProjectBrowser) Context->OpenProjectBrowser();
			return;
		}
		auto VisibleTask = Context->SlowTaskDialogs.Tick(FFeedbackContext::Get());
		if (Context->StatusBar) Context->StatusBar->SlowTask = std::move(VisibleTask);
		if (Context->Shell && Context->AssetEditors.IsValid()) Context->Shell->Tick(DeltaSeconds);
	}

} // namespace Durin
