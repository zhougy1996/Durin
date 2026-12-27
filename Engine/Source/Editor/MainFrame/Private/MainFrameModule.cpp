#include "AssetTools/AssetImportAdapter.h"
#include "MainFrameModule.h"
#include "MainFrameExit.h"
#include "EditorHostWindows.h"
#include "AssetDefinition/AssetDefinition.h"
#include "AssetDefinition/AssetDefinitionRegistry.h"
#include "Toolkits/ToolkitManager.h"
#include "ExportWindow.h"
#include "Misc/UnifiedError.h"
#include "Panels/PythonScriptPanel.h"
#include "ThirdParty/ImGui/imgui_internal.h"
#include "AssetCompatibilityWindow.h"

#include "EditorBranding.h"
#include "Feedback/SlowTaskWidget.h"
#include "ProjectBrowser.h"
#include "PluginManagementWindow.h"
#include "ProfilingToolService.h"
#include "Tools/TracyToolset.h"
#include "Tools/NamePoolToolset.h"
#include "Modules/ModularFeature.h"

#include "Framework/TabLayout.h"
#include "Editor/EditorEngine.h"
#include "Engine/HostStartup.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Toolkits/AssetEditor.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "Toolkits/ToolkitHost.h"
#include "Viewport/ViewportClosePolicy.h"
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
#include "Icons/FontAwesomeIcons.h"
#include "MonaImGui.h"
#include "MonaImGuiCommands.h"
#include "Misc/Paths.h"
#include "Project/Project.h"
#include "Misc/Version.h"
#include "RHIGlobals.h"
#include "Profiling/Profiling.h"
#include "Settings/MainFrameSettings.h"
#include "Application/GenericApplication.h"
#include "Workspace/DockSettings.h"
#include "Workspace/WorkspaceShell.h"
#include "Workspace/WorkspaceTransition.h"
#include "Application/MonaApplication.h"
#include "Transactions/Transactor.h"
#include "Workspace/LevelDockProfile.h"
#include "Settings/EditorSettingsWindow.h"
#include "Settings/GameMapsSettingsPage.h"
#include "Settings/EditorSettings.h"
#include "Panels/ConsolePanel.h"
#include "Panels/MActivityHistory.h"
#include "Widgets/EditorNotificationOverlay.h"
#include "Widgets/StatusBar.h"
#include "Asset/Asset.h"
#include "Asset/Load.h"
#include "AssetTools/IAssetTools.h"
#include "Import/EditorReimportHandler.h"
#include "Import/ImportDialogSupport.h"
#include "Dialogs/FileDialog.h"
#include "Dialogs/MessageDialog.h"
#include "Misc/ContentMountPaths.h"
#include "FileHelpers.h"
#include "Asset/PackageSaveBatch.h"
#include "PackageTools.h"
#include "ObjectTools.h"
#include "AssetDeleteModel.h"
#include "DObject/Package.h"

#include "Widgets/MWindow.h"
#include "Rendering/MonaRenderer.h"

namespace Durin::MainFrame
{

	namespace { struct FMainFrameViewState; }

	struct FMainFrameContext
	{
		std::shared_ptr<FAssetSaveBatch> Saving;
		FNotificationId SaveProgress = 0;
		FMainFrameContext()
		{
			SetAssetImportBrowserSync([this](std::span<DObject* const> Objects) {
				if (ContentBrowserTool && !Objects.empty() && ContentBrowserTool->RevealAsset(Objects.front()->GetObjectPath())) bRevealContentBrowser = true;
			});
			FEditorFileUtils::SetSavePrompt([](std::span<DPackage* const> Packages, const FEditorFileUtils::FPromptForCheckoutAndSaveParams& Params) {
				std::string Message = Params.Message;
				for (auto* Package : Packages) Message += "\n" + Package->GetPackagePath();
				const auto Result = ShowMessageDialog(Params.Title, Message, Params.bCanBeDeclined, GEditor && GEditor->GetCapabilities().bPresentWorkspace);
				return Result == EMessageDialogResult::Yes ? FEditorFileUtils::PR_Success
					: Result == EMessageDialogResult::No ? FEditorFileUtils::PR_Declined : FEditorFileUtils::PR_Cancelled;
			}, [](std::string_view Error) {
				using Action = FEditorFileUtils::ESaveFailureAction;
				const auto Result = ShowMessageDialog("Save Failed", std::string(Error) +
					"\n\nRetry this package? Choose No to skip it or Cancel to stop saving.",
					true, GEditor && GEditor->GetCapabilities().bPresentWorkspace);
				return Result == EMessageDialogResult::Yes ? Action::Retry
					: Result == EMessageDialogResult::No ? Action::Continue : Action::Cancel;
			});
			DPackageTools::SetReloadPrompt([](std::span<DPackage* const> Packages) {
				std::string Message = "Discard unsaved changes and reload these packages?";
				for (auto* Package : Packages) Message += "\n" + Package->GetPackagePath();
				return ShowMessageDialog("Reload Packages", Message, false, GEditor && GEditor->GetCapabilities().bPresentWorkspace) == EMessageDialogResult::Yes;
			});
			ObjectTools::SetDeletePrompt([](FAssetDeleteModel* Model, std::span<const std::string> Files, ObjectTools::EAllowCancelDuringDelete AllowCancel) {
				std::string Message = "Permanently delete the selected content? This cannot be undone.";
				if (Model) Message += "\n" + Model->GetProgressText();
				if (Model) for (const auto& Pending : Model->GetPendingDeletedAssets()) if (auto* Object = Pending->GetObject()) Message += "\n" + Object->GetObjectPath();
				for (const auto& File : Files) Message += "\n" + File;
				return ShowMessageDialog("Delete Content", Message, AllowCancel == ObjectTools::EAllowCancelDuringDelete::AllowCancel,
					GEditor && GEditor->GetCapabilities().bPresentWorkspace) == EMessageDialogResult::Yes;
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
			SetAssetImportBrowserSync({});
			FEditorFileUtils::SetSavePrompt({});
			DPackageTools::SetReloadPrompt({});
			ObjectTools::SetDuplicatePrompt({});
			ObjectTools::SetDeletePrompt({});
            ExportWindow.Stop();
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
			Activity.reset();
			Console.reset();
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
		bool bProjectBrowserOpen = false;
		bool bRevealContentBrowser = false;
		FMainFrameExit Exit;
		bool bHideToolsRequested = false;
		bool bToolsModal = false;
		bool bToolsDragging = false;
        FPluginManagementWindow PluginWindow;
        FExportWindow ExportWindow;
		std::shared_ptr<FMainFrameSettings> MainFrameSettings;
		std::unique_ptr<FGameMapsSettingsPage> GameMapsSettings;
		FEditorHostWindows Windows;
		std::shared_ptr<FMainFrameViewState> View;
		std::shared_ptr<FStatusBarState> StatusBar = std::make_shared<FStatusBarState>();
		FHostDockPolicy HostPolicy;
		std::optional<FDockSettings> HostDock;
		std::optional<FDockSettings> LevelDock;
		std::shared_ptr<FWorkspaceShell> Shell;
		FWorkspaceTransition Transition;
		bool bSwitchRequested = false;
		TWeakObjectPtr<DAssetEditorSubsystem> AssetEditors;
		std::shared_ptr<IToolkitHost> WorldHost;
		std::vector<std::shared_ptr<IToolkitHost>> StandaloneHosts;
		std::shared_ptr<FProjectBrowser> ProjectBrowser;
		std::unique_ptr<FEditorBrandTexture> BrandTexture;
		std::shared_ptr<FAssetCompatibilityWindow> AssetCompatibilityWindow;
		FLevelEditorModule* LevelEditorModule = nullptr;
		std::unique_ptr<ContentBrowser::IContentBrowserTool> ContentBrowserTool;
		std::shared_ptr<FConsolePanel> Console;
		std::unique_ptr<FPythonScriptPanel> PythonScripts;
		std::unique_ptr<FEditorNotificationOverlay> Activity;
		std::shared_ptr<MActivityHistory> ActivityHistory;
		FEditorToolWindow HistoryWindow;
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
				return Owner && Owner->Windows.Tools && !Owner->Exit.IsPending() && FNonWindowToolkitHost::IsAvailable()
					&& (GetToolkitMode() != EToolkitMode::WorldCentric || Owner->LevelEditorModule);
			}
			auto GetStatusBarState() const -> std::weak_ptr<const FStatusBarState> override
			{
				if (auto Owner = Context.lock()) return Owner->StatusBar;
				return {};
			}
			auto OnRootWindowShown(uint32 Id) -> void override
			{
				if (GetToolkitMode() != EToolkitMode::Standalone || ViewportId == Id) return;
				ClosePolicy.Reset();
				ViewportId = Id;
				// A docked asset shares the main window's application close policy.
				if (Id == ImGui::GetMainViewport()->ID) return;
				ClosePolicy = MonaImGui::RegisterViewportClosePolicy(Id, [Weak = weak_from_this()] {
					const auto Self = Weak.lock();
					return !Self || Self->RequestClose();
				});
			}
			auto DetachToolkit(FAssetEditorToolkit& Toolkit) -> void override
			{
				FNonWindowToolkitHost::DetachToolkit(Toolkit);
				if (Attached.lock().get() == &Toolkit)
				{
					ClosePolicy.Reset();
					ViewportId = 0;
					Attached.reset();
					if (const auto Owner = Context.lock())
						std::erase_if(Owner->StandaloneHosts, [this](const auto& Host) { return Host.get() == this; });
				}
			}
			auto FocusToolkit(FAssetEditorToolkit&) -> void override
			{
				if (const auto Owner = Context.lock(); Owner && Owner->Windows.Tools)
				{
					if (Owner->Windows.Tools != Owner->Windows.Primary) Owner->Windows.RevealTools();
					else if (GetToolkitMode() == EToolkitMode::WorldCentric)
						Owner->Windows.Tools->GetNativeWindow()->Focus();
				}
				if (const auto Window = MonaImGui::GetWindowForViewport(ViewportId))
					if (const auto Native = Window->GetNativeWindow()) Native->Focus();
			}
		private:
			std::weak_ptr<FMainFrameContext> Context;
			MonaImGui::FViewportClosePolicyRegistration ClosePolicy;
			uint32 ViewportId = 0;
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

		auto SelectReimportFiles(DObject& Object, std::vector<std::string>& OutFiles,
			std::string& OutError) -> bool
		{
			const auto Dialogs = FReimportManager::GetSourceFileDialogs(Object, OutError);
			if (Dialogs.empty()) return false;
			for (const auto& Dialog : Dialogs)
			{
				FFileDialogRequest Request;
				Request.Title = Dialog.Title;
				Request.Filters = {{Dialog.FilterName, Dialog.Pattern}};
				const auto Selection = OpenFileDialog(Request);
				if (Selection.Status == EFileDialogStatus::Cancelled) return false;
				if (Selection.Status == EFileDialogStatus::Error)
				{
					OutError = Selection.ErrorMessage;
					return false;
				}
				OutFiles.push_back(Selection.FilePath);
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
			if (!SelectReimportFiles(*Object, Files, Error))
			{
				if (!Error.empty() && ReportError) ReportError(std::move(Error));
				return;
			}
			if (!CanEditContent()) return;
			FReimportManager::ReimportFromFiles(
				*Object, Files, {}, std::move(Completion));
		}

		enum class EMainFrameDrawerTool : uint8
		{
			ContentBrowser,
			Console,
		};

		struct FMainFrameViewState
		{
			FMonaInputBindingManager Bindings;
			std::shared_ptr<FMonaUICommandList> Application;
			std::vector<FMonaUICommand> Mapped;
			std::optional<EMainFrameDrawerTool> RequestedDrawer;
			std::weak_ptr<FAssetEditorToolkit> MenuOwner;
			FMonaUICommandList::FGuard MenuCurrent;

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
				if (Context->Windows.Tools != Context->Windows.Primary)
					Add("SwitchWorkspace", "Use ImGui Workspace", [this] {
						if (auto Owner = Host.lock()) Owner->bSwitchRequested = true;
					}, {}, [this] {
						auto Owner = Host.lock();
						return Owner && Owner->LevelDock && !Owner->Transition.IsPending() && GEditor && !GEditor->IsPlaying();
					});
				Add("ContentDrawer", "Content Drawer", [this] { RequestedDrawer = EMainFrameDrawerTool::ContentBrowser; },
					{EKey::Space, EKeyModFlags::Control}, {}, [this] {
						return bRetainedBrowser ? bRetainedBrowserVisible && !bRetainedBrowserDocked :
							Drawer.IsOpen() && DrawerTool == EMainFrameDrawerTool::ContentBrowser;
					});
				Add("ConsoleDrawer", "Console", [this] { RequestedDrawer = EMainFrameDrawerTool::Console; }, {}, {},
					[this] { return bConsoleDrawer || (Drawer.IsOpen() && DrawerTool == EMainFrameDrawerTool::Console); });
				Add("Export", "Export Game...", [this] { bExportOpen = !bExportOpen; }, {}, {}, [this] { return bExportOpen; });
				Add("SaveAll", "Save All Packages", [this] {
					auto Owner = Host.lock();
					if (!Owner || Owner->Saving || !GEditor) return;
					Owner->Saving = FEditorFileUtils::BeginSaveAll();
					if (Owner->Saving)
						Owner->SaveProgress = GEditor->GetNotificationManager().BeginProgress({
							.Message = "Saving packages...", .Progress = 0.f,
							.Cancel = [Weak = std::weak_ptr(Owner->Saving)] {
								if (auto Batch = Weak.lock()) Batch->Cancel();
							}});
				}, {}, [this] {
					auto Owner = Host.lock();
					return Owner && !Owner->Saving && !Owner->Exit.IsPending() && GEditor
						&& GEditor->GetCapabilities().bEditWorld && GEditor->CanTransact();
				});
				Add("Plugins", "Plugins...", [this] { bPluginsOpen = !bPluginsOpen; }, {}, {}, [this] { return bPluginsOpen; });
				Add("Preferences", "Editor Preferences...", [] { FEditorSettingsRegistry::Get().RequestOpen("editor.appearance"); });
				Add("ProjectSettings", "Project Settings...", [] { FEditorSettingsRegistry::Get().RequestOpen(FGameMapsSettingsPage::PageId); });
				Add("Upgrade", "Project Asset Upgrade...", [this] { bAssetUpgradeOpen = true; });
				Add("Browser", "Content Browser", [this] {
					if (bRetainedBrowser) bToggleDock = true;
					else bContentBrowserOpen = !bContentBrowserOpen;
				}, {}, {}, [this] { return bRetainedBrowser ? bRetainedBrowserDocked : bContentBrowserOpen; });
				Add("Console", "Console", [this] {
					if (bRetainedConsole) bConsoleWindowRequested = true;
					else bConsoleOpen = !bConsoleOpen;
				}, {}, {}, [this] { return bConsoleOpen || bConsoleWindow; });
				Add("Python", "Python Scripts", [this] { bPythonOpen = !bPythonOpen; }, {}, {}, [this] { return bPythonOpen; });
				Add("Activity", "Activity History", [this] { bActivityHistoryRequested = true; });
				auto& Status = *Context->StatusBar;
				Status.ContentDrawer = Command("ContentDrawer");
				Status.Console = Command("ConsoleDrawer");
				Status.Activity = Command("Activity");
				Status.Invoke = [Weak = Host](FStatusBarAction Action) {
					auto Owner = Weak.lock();
					auto* Editors = Owner ? Owner->AssetEditors.Get() : nullptr;
					if (auto* Editor = Editors ? Editors->GetEditor() : nullptr)
						Action.Execute(Editor->GetNotificationManager(), FFeedbackContext::Get());
				};
				Add("ResetHost", "Reset Editor Layout", [this] { bResetHostDock = bResetMainFrameLayoutRequested = true; });
				Add("About", "About Durin...", [this] { bAboutDialogOpen = true; });
			}

			~FMainFrameViewState()
			{
				for (const auto& Command : Mapped) Application->UnmapAction(Command);
			}

			auto Command(const char* Id) const -> FMonaUICommand { return Bindings.FindCommand("MainFrame", Id); }
			auto Item(const char* Id, const char* Override = nullptr) const -> void
			{
				const auto Action = Command(Id);
				if (Action) MonaImGui::CommandMenuItem(Override ? Override : Action->GetLabel().c_str(), *Application,
					Action, {}, Application->IsActionChecked(Action));
			}

			auto CaptureMenu(const std::shared_ptr<FAssetEditorToolkit>& Active) -> std::shared_ptr<FAssetEditorToolkit>
			{
				if (ImGui::IsWindowAppearing())
				{
					MenuOwner = Active;
					MenuCurrent = Active ? Active->CaptureCommandTarget() : FMonaUICommandList::FGuard{};
				}
				return MenuCurrent && MenuCurrent() ? MenuOwner.lock() : nullptr;
			}
            bool bExportOpen=false;
			bool bAboutDialogOpen = false;
			FEditorSettingsWindow SettingsWindow;
			bool bAssetUpgradeOpen = false;
            bool bPluginsOpen = false;
			bool bContentBrowserOpen = false;
			bool bRetainedBrowser = false;
			bool bRetainedBrowserVisible = false;
			bool bRetainedBrowserDocked = false;
			bool bToggleDock = false;
			bool bFocusContentBrowser = false;
			bool bRetainedConsole = false;
			bool bConsoleWindowRequested = false;
			bool bConsoleDrawer = false;
			bool bConsoleWindow = false;
			bool bConsoleOpen = false;
			bool bPythonOpen = false;
			bool bActivityHistoryRequested = false;
			bool bResetMainFrameLayoutRequested = false;
			bool bResetHostDock = false;
			std::string ResetDockScope;
			EMainFrameDrawerTool DrawerTool = EMainFrameDrawerTool::ContentBrowser;
			MonaImGui::FBottomDrawerState Drawer;
		};
		constexpr float EditorTitleBarHeight = 44.0f;
		constexpr float EditorTitleBarBrandHeight = 22.0f;
		constexpr float EditorTitleBarBrandSlotWidth = 30.0f;
		constexpr float EditorCaptionButtonWidth = 46.0f;
		constexpr float EditorTitleBarGap = 10.0f;
		constexpr float EditorTitleBarMenuGap = 28.0f;
		constexpr float EditorTitleBarTitleGap = 12.0f;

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

		auto BeginWorkspaceFrame(FMainFrameContext& Context) -> std::weak_ptr<IRetainedWorkspace>
		{
			auto* Editors = Context.AssetEditors.Get();
			if (!Context.LevelEditorModule || !Editors || !GEditor || GEditor->IsShutdownRequested()) return {};
			auto Level = Context.LevelEditorModule->FindLevelEditor(*Editors);
			auto Owner = std::dynamic_pointer_cast<FAssetEditorToolkit>(Level);
			auto Session = std::dynamic_pointer_cast<IRetainedWorkspace>(Level);
			const bool Requested = std::exchange(Context.bSwitchRequested, false);
			auto& Switch = Context.Transition;
			if (!Owner || !Session || (Context.Shell && !Context.Shell->Owns(Owner)))
			{
				Context.Shell.reset();
				Switch = FWorkspaceTransition(Switch.IsRetained());
			}
			if (!Session || !Owner || !Context.HostDock || !Context.LevelDock) return Session;

			auto Mount = [&] {
				auto Shell = std::make_shared<FWorkspaceShell>(Context.Windows, *Context.LevelDock);
				std::shared_ptr<ContentBrowser::IRetainedBrowser> Browser;
				if (Context.HostPolicy.UsesRetainedBrowser())
				{
					if (!Context.ContentBrowserTool) return false;
					Browser = Context.ContentBrowserTool->CreateRetainedBrowser();
					if (!Browser) return false;
				}
				Shell->InitializeTools(Browser ? Context.Console : nullptr, *GEditor);
				if (!Shell->Mount(*Context.HostDock, std::move(Browser), Owner, DockEnvironment(*Context.Windows.Primary))) return false;
				Context.Shell = std::move(Shell);
				DURIN_INFO("Mounted Mona Level workspace.");
				return true;
			};
			if (!Context.Shell && Switch.IsRetained())
			{
				if (!Mount())
				{
					Switch = FWorkspaceTransition(false);
					Context.Windows.RevealTools();
					DURIN_WARN("Level workspace mount failed. Using Editor Tools.");
				}
				else if (const auto Active = Editors->GetActiveAssetToolkit(); !Context.bProjectBrowserOpen
					&& (Active == Owner || (Active && Active->UsesNativeWindow())))
				{
					// Yield the loading window to Level through the usual close vetoes.
					Context.bHideToolsRequested = true;
				}
			}

			auto Safe = [&] {
				auto& App = Mona::FMonaApplication::Get();
				return !Context.Exit.IsPending() && !Context.bProjectBrowserOpen && !Editors->GetNextCloseToolkit()
					&& (!Context.HostPolicy.UsesRetainedBrowser() ||
						(Context.ContentBrowserTool && Context.ContentBrowserTool->CanChangePresenter()))
					&& !GEditor->IsPlaying() && !App.IsDragDropping() && !App.GetPointerCaptureWindow()
					&& !Context.bToolsDragging && !Context.bToolsModal && Owner->IsEditorOpen();
			};
			auto Idle = [&] { return Safe() && GEditor->CanTransact() && !GEditor->GetTransactor()->IsActive(); };
			if (Switch.IsPending())
			{
				const auto Status = GEditor->GetWorld() ? Session->QueryHostPresentation() : EScenePresentationState::Presented;
				const auto Result = Switch.Resolve(Idle(), GEditor->GetSceneGeneration(), Status);
				if (Result != FWorkspaceTransition::EResult::Wait)
				{
					if (Switch.IsRetained())
					{
						Session->PresentRetained(true);
						Context.Shell->FocusViewport();
					}
					else
					{
						Context.Shell.reset();
						Context.Windows.RevealTools();
					}
					DURIN_INFO("Workspace switch {}. Active host: {}.",
						Result == FWorkspaceTransition::EResult::Commit ? "committed" : "rolled back",
						Switch.IsRetained() ? "Mona" : "ImGui");
				}
			}
			else if (Requested)
			{
				auto Refuse = [](const char* Reason) {
					DURIN_WARN("Workspace switch refused. {}", Reason);
					GEditor->GetNotificationManager().Post({.Type = ENotificationType::Warning, .Message = Reason});
				};
				if (!Safe() || !Session->PrepareHostChange() || !Editors->ActivateAssetToolkit(*Owner)
					|| !Idle())
					Refuse("Finish the current edit, play session or dialog before changing workspace.");
				else if (!Switch.IsRetained() && !Mount())
					Refuse("Could not mount Mona. Close any companion panels and retry.");
				else
				{
					if (Switch.IsRetained())
					{
						Context.Windows.RevealTools();
						Session->PresentRetained(false);
					}
					else Context.Shell->FocusViewport();
					Switch.Begin(GEditor->GetSceneGeneration());
				}
			}
			if (Context.Shell && !Switch.IsPending()) Context.Shell->BeginFrame([&] { return DockEnvironment(*Context.Windows.Primary); });
			return Session;
		}

		auto TickWorkspace(FMainFrameContext& Context, FMainFrameViewState& ViewState, DEditorEngine& Editor,
			DAssetEditorSubsystem& Editors) -> void
		{
			Editor.SetSceneCompositionWindow({});
			auto Workspace = BeginWorkspaceFrame(Context);
			if (std::exchange(ViewState.bResetHostDock, false) && Context.HostDock)
			{
				if (Context.Shell && Context.Shell->HasBrowser()) Context.Shell->ResetHost();
				else if (!Context.HostDock->Commit(DockEnvironment(*Context.Windows.Primary), {Dock::EAction::Reset}))
					DURIN_WARN("Could not reset the host dock layout.");
			}
			if (const auto Scope = std::exchange(ViewState.ResetDockScope, std::string{});
				Context.LevelDock && Scope == Context.LevelDock->GetScope())
			{
				if (Context.Shell) Context.Shell->Request({Dock::EAction::Reset});
				else if (!Context.LevelDock->Commit(DockEnvironment(*Context.Windows.Primary), {Dock::EAction::Reset}))
					DURIN_WARN("Could not reset the Level dock layout.");
			}
			// Native close can arrive during dispatch. Settle only at the UI boundary.
			if (std::exchange(Context.bHideToolsRequested, false) && !Context.Exit.IsPending()
				&& !Context.Transition.IsPending() && !Editor.IsPlaying() && !Editors.GetNextCloseToolkit() && !Context.bToolsModal && !Context.bToolsDragging)
			{
				auto Active = Editors.GetActiveAssetToolkit();
				const bool NativeActive = Active && Active->UsesNativeWindow();
				if (!Active || NativeActive || Active->RequestDeactivate())
				{
					Context.Windows.HideTools();
					if (!NativeActive) Context.Windows.Primary->GetNativeWindow()->Focus();
				}
			}
			// Service the shared controller even when Editor Tools will skip its ImGui frame.
			const bool HadRetainedBrowser = ViewState.bRetainedBrowser;
			const bool HadRetainedConsole = ViewState.bRetainedConsole;
			ViewState.bRetainedConsole = Context.Shell && Context.Shell->HasConsole();
			ViewState.bRetainedBrowser = Context.Shell && Context.Shell->HasBrowser();
			if (ViewState.bRetainedBrowser)
			{
				using ERequest = FWorkspaceShell::EBrowserRequest;
				auto Request = ERequest::None;
				if (!HadRetainedConsole && ViewState.bRetainedConsole && ViewState.Drawer.IsOpen() &&
					ViewState.DrawerTool == EMainFrameDrawerTool::Console)
				{
					ViewState.Drawer.Reset();
					Request = ERequest::ToggleConsole;
				}
				if (ViewState.RequestedDrawer == EMainFrameDrawerTool::ContentBrowser)
				{
					ViewState.RequestedDrawer.reset();
					Request = ERequest::ToggleDrawer;
				}
				else if (ViewState.bRetainedConsole && ViewState.RequestedDrawer == EMainFrameDrawerTool::Console)
				{
					ViewState.RequestedDrawer.reset();
					if (Context.Shell->ShowsConsoleWindow()) ViewState.bConsoleWindowRequested = true;
					else Request = ERequest::ToggleConsole;
				}
				else if (ViewState.RequestedDrawer || ViewState.bActivityHistoryRequested) Request = ERequest::SwitchTool;
				if (ViewState.bRetainedConsole && std::exchange(ViewState.bConsoleOpen, false))
					ViewState.bConsoleWindowRequested = true;
				if (ViewState.bConsoleWindowRequested) Request = ERequest::SwitchTool;
				if (std::exchange(ViewState.bToggleDock, false)) Request = ERequest::ToggleDock;
				if (std::exchange(ViewState.bContentBrowserOpen, false) || (!HadRetainedBrowser &&
					ViewState.Drawer.IsOpen() && ViewState.DrawerTool == EMainFrameDrawerTool::ContentBrowser))
					Request = ERequest::Reveal;
				if (std::exchange(Context.bRevealContentBrowser, false)) Request = ERequest::Reveal;
				if ((Request != ERequest::None && Request != ERequest::SwitchTool) ||
					(!HadRetainedBrowser && ViewState.DrawerTool == EMainFrameDrawerTool::ContentBrowser)) ViewState.Drawer.Reset();
				Context.Shell->UpdateBrowser(Request, [&] { return DockEnvironment(*Context.Windows.Primary); });
				ViewState.bRetainedBrowserVisible = Context.Shell->IsBrowsing();
				ViewState.bRetainedBrowserDocked = Context.Shell->IsDocked();
				if (!ViewState.bRetainedBrowserVisible) Context.ContentBrowserTool->TickWhenHidden();
				GetDefaultThumbnailManager().GetSharedPool().Tick(Editor.GetCapabilities().bRunTools);
			}
			else if (HadRetainedBrowser)
			{
				if (ViewState.bRetainedBrowserVisible != std::exchange(ViewState.bToggleDock, false)) Context.bRevealContentBrowser = true;
				ViewState.bRetainedBrowserVisible = ViewState.bRetainedBrowserDocked = false;
			}
			if (Context.Shell) Context.Shell->UpdateTools(ViewState.bConsoleWindowRequested);

			// History belongs to the editor session, including a single-window ImGui launch.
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
			ViewState.bConsoleDrawer = Context.Shell && Context.Shell->ShowsConsoleDrawer();
			ViewState.bConsoleWindow = Context.Shell && Context.Shell->ShowsConsoleWindow();
			const bool FallbackConsole = std::exchange(ViewState.bConsoleWindowRequested, false);
			if (FallbackConsole) ViewState.bConsoleOpen = true;
			// Decide visibility before the immediate backend samples its windows.
			const auto& Tools = Context.Windows.Tools;
			const bool Hidden = !Tools->GetNativeWindow()->IsVisible() || Tools->IsMinimized();
			const auto Closing = Editors.GetNextCloseToolkit();
			if (FallbackConsole || ViewState.RequestedDrawer || Context.bRevealContentBrowser
				|| (Hidden && Closing && !Closing->UsesNativeWindow()))
			{
				if (Hidden && ViewState.RequestedDrawer) ViewState.Drawer.Reset();
				Context.Windows.RevealTools();
			}
			if (!Tools->GetNativeWindow()->IsVisible() && !ViewState.bRetainedBrowser && Context.ContentBrowserTool)
				Context.ContentBrowserTool->TickWhenHidden();
			if (Context.Shell) Context.Shell->Refresh();
			else if (auto Session = Workspace.lock()) Session->UpdatePanels();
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
						.RevealAsset = [&Context](std::string_view Path) {
							if (!Context.ContentBrowserTool || !Context.ContentBrowserTool->RevealAsset(Path)) return false;
							Context.bRevealContentBrowser = true;
							return true;
						},
						.RevealDirectory = [&Context](std::string_view Path) {
							if (!Context.ContentBrowserTool || !Context.ContentBrowserTool->RevealDirectory(Path)) return false;
							Context.bRevealContentBrowser = true;
							return true;
						},
						.GetSelectedAssets = [&Context] {
							return Context.ContentBrowserTool ? Context.ContentBrowserTool->GetSelectedAssets()
								: std::vector<FTopLevelAssetPath>{};
						},
					},
					[&Context] { Context.bProjectBrowserOpen = true; }))
				{
					Profiling::RecordStartupMilestone(Profiling::EStartupMilestone::WorkspaceRegistrationComplete);
					OutError = "Could not initialize the Level Editor workspace.";
					return false;
				}
				if (Context.Windows.Tools != Context.Windows.Primary)
				{
					const auto Env = DockEnvironment(*Context.Windows.Primary);
					const FFilePath Directory = FPaths::LaunchConfigsDir() + "MonaWorkspace";
					Context.HostPolicy = FHostDockPolicy(std::getenv("DURIN_MONA_CONTENT_BROWSER"));
					Context.HostDock.emplace(Directory / Context.HostPolicy.FileName(), Context.HostPolicy.MakeProfile(), Env);
					Context.LevelDock.emplace(Directory / "Level.dock", LevelEditor::MakeDockProfile(), Env);
					for (auto* Settings : {&*Context.HostDock, &*Context.LevelDock})
						if (Settings->IsProtected())
							DURIN_WARN("Using default {} layout. Original dock file preserved.", Settings->GetScope());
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
				Services.RevealTools = [&Context] { Context.Windows.RevealTools(); };
				Services.ChooseMoveDirectory = [](std::string_view Initial) -> std::optional<std::string> {
					if (!CanEditContent()) return {};
					const auto Result = OpenFolderDialog({.Title = "Move Content", .InitialDirectory = std::string(Initial),
						.bAllowUserInteraction = GEditor->GetCapabilities().bPresentWorkspace});
					if (Result.Status != EFileDialogStatus::Selected) return {};
					return Result.FilePath;
				};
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
			}
			Profiling::RecordStartupMilestone(
				Profiling::EStartupMilestone::WorkspaceRegistrationComplete);
			if (const auto* Project = GetCurrentProject(); Project && Project->bRecordInteractiveHistory)
				Context.ProjectBrowser->RecordCurrentProject();
			Context.bRestoreAssetEditorsRequested = HasCurrentProject();
			Profiling::RecordStartupMilestone(
				Profiling::EStartupMilestone::DefaultWorkspaceReady);
			return true;
		}
		auto TickNativeClose(FMainFrameContext& Context, DAssetEditorSubsystem& Editors) -> void
		{
			const auto Toolkit = Editors.GetNextCloseToolkit();
			if (!Toolkit || !Toolkit->UsesNativeWindow()) return;
			const auto Prompt = Toolkit->GetPendingClosePrompt();
			if (!Prompt) return;
			Toolkit->FocusWindow();
			auto Message = "Save changes to " + Prompt->Label + " before closing?\nYes saves changes. No discards them.";
			if (!Prompt->Error.empty()) Message += "\n" + Prompt->Error;
			const auto Owner = Toolkit->GetNativeHandle();
			const auto Result = ShowMessageDialog("Close Asset Editor", Message, true, Owner != nullptr, Owner);
			using Response = EAssetEditorCloseResponse;
			const auto Choice = Result == EMessageDialogResult::Yes ? Response::Save
				: Result == EMessageDialogResult::No ? Response::Discard : Response::Cancel;
			if (Toolkit->ResolvePendingClose(Prompt->RequestId, Choice) && Choice == Response::Cancel)
			{
				Context.Exit.Cancel();
				Toolkit->FocusWindow();
			}
		}

		auto DrawAssetEditorCloseConfirmation(FMainFrameContext& Context) -> void
		{
			auto* Editors = Context.AssetEditors.Get();
			auto Toolkit = Editors ? Editors->GetNextCloseToolkit() : nullptr;
			if (Toolkit && Toolkit->UsesNativeWindow()) Toolkit.reset();
			FAssetEditorToolkit::DrawCloseConfirmation(Toolkit, [&Context] { Context.Exit.Cancel(); });
		}

		auto ProcessExit(FMainFrameContext& Context, bool Native) -> void
		{
			if (Context.Saving || !Context.Exit.IsPending() || Native != (Context.Shell && !Context.Exit.IsRestart())) return;
			auto* Editors = Context.AssetEditors.Get();
			if (Editors && Editors->GetNextCloseToolkit()) return;
			const auto Toolkits = Editors ? FToolkitManager::Get().GetToolkits(Editors) : std::vector<std::shared_ptr<FAssetEditorToolkit>>{};
			const auto Prepare = [&] {
				bool Ready = true;
				for (const auto& Toolkit : Toolkits) Ready = Toolkit->PrepareForExit() && Ready;
				return Ready;
			};
			const auto CompleteExit = [&] {
				if (Context.Exit.IsRestart())
				{
					std::string Error;
					if (!Context.PluginWindow.CheckRestartReady(Error))
					{
						Context.PluginWindow.Report(Error);
						Context.Exit.Cancel();
						return;
					}
				}
				Context.Exit.Approve();
			};
			const bool bPrepared = Prepare();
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
			bool Save = false, Discard = false, Cancel = false;
			if (Native)
			{
				auto* Owner = Context.Windows.Primary->GetNativeWindow()->GetOSNativeWindowHandle();
				if (bPrepared) Message += "\nYes saves all changes. No exits without saving.";
				const auto Result = ShowMessageDialog("Exit Editor", Message, bPrepared, Owner != nullptr, Owner);
				Save = bPrepared && Result == EMessageDialogResult::Yes;
				Discard = bPrepared && Result == EMessageDialogResult::No;
				Cancel = !Save && !Discard;
			}
			else
			{
				constexpr auto Id = "Exit Editor###Durin.Editor.ExitConfirmation";
				ImGui::OpenPopup(Id);
				if (!ImGui::BeginPopupModal(Id, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) return;
				ImGui::TextWrapped("%s", Message.c_str());
				ImGui::BeginDisabled(!bPrepared);
				Save = ImGui::Button(!Context.Exit.IsRestart() ? "Save All and Exit" : "Save All and Restart");
				ImGui::SameLine();
				Discard = ImGui::Button(!Context.Exit.IsRestart() ? "Exit Without Saving" : "Restart Without Saving");
				ImGui::EndDisabled();
				ImGui::SameLine();
				Cancel = ImGui::Button("Cancel");
			}
			// Discard authorizes teardown only. Never roll back live documents before approval.
			bool bExit = Discard && Prepare();
			if (Save)
			{
				bExit = true;
				for (const auto& Toolkit : Toolkits) bExit = Toolkit->SaveForExit() && bExit;
				if (bExit) bExit = DEditorLoadingAndSavingUtils::SaveDirtyPackages(true, true);
				Context.Exit.bSaveFailed = !bExit;
			}
			if (Cancel) Context.Exit.Cancel();
			if (!Native)
			{
				if (Cancel || bExit) ImGui::CloseCurrentPopup();
				ImGui::EndPopup();
			}
			if (bExit) CompleteExit();
		}

		auto DrawLoadingState() -> void
		{
			ImGuiViewport* Viewport = ImGui::GetMainViewport();
			ImGui::SetNextWindowPos(Viewport->WorkPos);
			ImGui::SetNextWindowSize(Viewport->WorkSize);
			ImGui::SetNextWindowViewport(Viewport->ID);
			const ImGuiWindowFlags Flags = ImGuiWindowFlags_NoDocking
				| ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoTitleBar
				| ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize
				| ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBringToFrontOnFocus
				| ImGuiWindowFlags_NoNavFocus;
			ImGui::Begin("###Durin.Editor.LoadingHost", nullptr, Flags);
			const char* Message = "Loading project workspace...";
			FSlowTaskSnapshot Feedback{.Title = "Starting editor...", .Message = Message};
			const ImVec2 ContentOrigin = ImGui::GetCursorPos();
			const ImVec2 Available = ImGui::GetContentRegionAvail();
			const float ContentWidth = MonaImGui::ScaleUI(360.0f);
			const float ContentHeight = MonaImGui::ScaleUI(100.0f);
			ImGui::SetCursorPos({ContentOrigin.x + std::max(0.0f, (Available.x - ContentWidth) * 0.5f),
				ContentOrigin.y + std::max(0.0f, (Available.y - ContentHeight) * 0.5f)});
			DrawSlowTaskProgress(Feedback, false, false);
			ImGui::End();
		}

		auto BuildDefaultMainFrameLayout(
			ImGuiID DockSpaceId,
			const ImVec2& DockSpaceSize
		) -> void
		{
			ImGui::DockBuilderRemoveNode(DockSpaceId);
			ImGui::DockBuilderAddNode(DockSpaceId, ImGuiDockNodeFlags_DockSpace | ImGuiDockNodeFlags_NoWindowMenuButton);
			ImGui::DockBuilderSetNodeSize(DockSpaceId, DockSpaceSize);
			if (ImGuiDockNode* DockSpaceNode = ImGui::DockBuilderGetNode(DockSpaceId))
				DockSpaceNode->WindowClass = TabLayout::MakeRootWindowClass();
			ImGuiID CenterDockId = DockSpaceId;
			ImGuiID ToolDockId = 0;
			ImGui::DockBuilderSplitNode(
				DockSpaceId, ImGuiDir_Down, 0.28f, &ToolDockId, &CenterDockId);
			ImGui::DockBuilderDockWindow(
				"Content Browser###Durin.EditorHost.ContentBrowser", ToolDockId);
			const auto LevelWindowName = TabLayout::MakeRootWindowName("Level Editor", "LevelEditor");
			ImGui::DockBuilderDockWindow(LevelWindowName.c_str(), CenterDockId);
			ImGui::DockBuilderFinish(DockSpaceId);
		}

		auto DrawAboutDialog(bool& bOpen) -> void
		{
			if (!bOpen) return;
			ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
			ImGui::SetNextWindowSize(ImVec2(MonaImGui::ScaleUI(420.0f), MonaImGui::ScaleUI(200.0f)), ImGuiCond_Appearing);
			const ImGuiWindowFlags Flags = ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings |
				ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
			if (!ImGui::Begin("About Durin###Durin.About", &bOpen, Flags))
			{
				ImGui::End();
				return;
			}

			ImGui::Text("Durin Engine");
			ImGui::Separator();
			ImGui::TextDisabled("Version");
			ImGui::SameLine(MonaImGui::ScaleUI(90.0f));
			ImGui::Text("%s", GetEngineVersionString().data());
			ImGui::TextDisabled("RHI Backend");
			ImGui::SameLine(MonaImGui::ScaleUI(90.0f));
			const auto Backend = GetActiveRHIBackend();
			ImGui::TextUnformatted(Backend == ERHIBackend::Metal ? "Metal"
				: Backend == ERHIBackend::Vulkan ? "Vulkan" : "Unavailable");
			ImGui::Spacing();
			ImGui::SetCursorPosX(ImGui::GetWindowContentRegionMax().x - MonaImGui::ScaleUI(82.0f));
			if (ImGui::Button("Close", ImVec2(MonaImGui::ScaleUI(82.0f), 0.0f))) bOpen = false;
			ImGui::End();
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

		auto DrawToolsMenu(FMainFrameViewState& View) -> void
		{
			if (!ImGui::BeginMenu("Tools")) return;
			View.Item("Project Asset Upgrade...", "Upgrade");
			ImGui::EndMenu();
		}

		auto DrawOpenEditorsMenu(DAssetEditorSubsystem& AssetEditors) -> void
		{
			if (!ImGui::BeginMenu("Editors")) return;
			bool bLevelOpen = false;
			for (const auto& Toolkit : FToolkitManager::Get().GetToolkits(&AssetEditors))
			{
				const auto Name = Toolkit->GetEditorName().ToString();
				bLevelOpen |= Name == "LevelEditor";
				const auto Label = Name + " - " + Toolkit->GetEditorDisplayName()
					+ (Toolkit->GetOpenMethod() == EAssetOpenMethod::View ? " (View)" : "")
					+ (Toolkit->GetInstanceKey().empty() ? "" : " [" + std::string(Toolkit->GetInstanceKey()) + "]");
				if (ImGui::MenuItem(Label.c_str(), nullptr, AssetEditors.GetActiveAssetToolkit() == Toolkit)) Toolkit->FocusWindow();
			}
			if (!bLevelOpen && ImGui::MenuItem("Level Editor"))
				static_cast<FLevelEditorModule*>(FModuleManager::Get().GetModule("LevelEditor"))->GetOrCreateLevelEditor(AssetEditors);
			ImGui::EndMenu();
		}

		auto DrawWorkspaceMenus(
			DAssetEditorSubsystem& AssetEditors,
			const std::shared_ptr<FAssetEditorToolkit>& ActiveWorkspace,
			FMainFrameViewState& ViewState) -> void
		{
			if (ImGui::BeginMenu("File"))
			{
				const auto Owner = ViewState.CaptureMenu(ActiveWorkspace);
				ViewState.Item("Export");
				if (Owner)
				{
					const auto& Commands = Owner->GetHistoryCommands();
					MonaImGui::CommandMenuItem("Save Current", *Commands.Actions, Commands.Save, ViewState.MenuCurrent);
				}
				else ImGui::MenuItem("Save Current", nullptr, false, false);
				ViewState.Item("SaveAll");
				ImGui::Separator();
				if (Owner && ViewState.MenuCurrent()) Owner->DrawFileMenu();
				if (ImGui::BeginMenu("Recent Assets"))
				{
					for (const auto& Target : AssetEditors.GetRecentAssets())
						if (ImGui::MenuItem(Target.AssetPath.ToString().c_str()))
						{
							const auto* Definition = FAssetDefinitionRegistry::Get().GetAssetDefinitionForClass(Target.AssetClassName);
							if (!Definition) continue;
							TStrongObjectPtr<const DAssetDefinition> DefinitionLifetime(Definition);
							FAssetActivateArgs Args{.AssetEditors = &AssetEditors, .Assets = {Target}};
							Args.Assets = Definition->PrepareToActivateAssets(Args);
							if (Args.Assets.empty()) continue;
							if (!AssetEditors.OpenAssets({.AssetEditors = &AssetEditors, .Assets = std::move(Args.Assets)}))
								if (auto* Editor = AssetEditors.GetEditor()) Editor->GetNotificationManager().Post({.Type = ENotificationType::Warning,
									.Message = "The recent asset could not be opened.", .Details = Target.AssetPath.ToString()});
						}
					ImGui::EndMenu();
				}
				ImGui::EndMenu();
			}
			if (ImGui::BeginMenu("Edit"))
			{
				const auto Owner = ViewState.CaptureMenu(ActiveWorkspace);
				const auto UndoDescription = Owner ? Owner->GetUndoDescription() : std::string{};
				const auto RedoDescription = Owner ? Owner->GetRedoDescription() : std::string{};
				const std::string UndoLabel = UndoDescription.empty() ? "Undo" : std::format("Undo {}", UndoDescription);
				const std::string RedoLabel = RedoDescription.empty() ? "Redo" : std::format("Redo {}", RedoDescription);
				if (Owner)
				{
					const auto& History = Owner->GetHistoryCommands();
					MonaImGui::CommandMenuItem(UndoLabel.c_str(), *History.Actions, History.Undo, ViewState.MenuCurrent);
					MonaImGui::CommandMenuItem(RedoLabel.c_str(), *History.Actions, History.Redo, ViewState.MenuCurrent);
				}
				else
				{
					ImGui::MenuItem("Undo", nullptr, false, false);
					ImGui::MenuItem("Redo", nullptr, false, false);
				}
				ImGui::Separator();
				ViewState.Item("Plugins");
				ViewState.Item("Preferences");
				ViewState.Item("ProjectSettings");
				if (Owner && ViewState.MenuCurrent()) Owner->DrawEditMenu();
				ImGui::EndMenu();
			}
			DrawToolsMenu(ViewState);
			if (ImGui::BeginMenu("Window"))
			{
				if (auto Host = ViewState.Host.lock(); Host && Host->LevelDock)
					ViewState.Item("SwitchWorkspace", Host->Shell ? nullptr : "Use Mona Workspace");
				DrawOpenEditorsMenu(AssetEditors);
				ImGui::Separator();
				ViewState.Item("Browser");
				ViewState.Item("ContentDrawer");
				ViewState.Item("Console");
				ViewState.Item("Python");
				ViewState.Item("Activity");
				if (const auto Owner = ViewState.CaptureMenu(ActiveWorkspace))
				{
					ImGui::Separator();
					Owner->DrawWindowMenu();
					if (ImGui::MenuItem("Reset Active Editor Layout") && ViewState.MenuCurrent())
					{
						ViewState.ResetDockScope = Owner->GetToolkitId().GetValue();
						Owner->ResetLayout();
						if (auto Base = std::dynamic_pointer_cast<FBaseAssetToolkit>(Owner)) Base->ResetPanels();
					}
				}
				ImGui::Separator();
				ViewState.Item("ResetHost");
				ImGui::EndMenu();
			}
			if (ImGui::BeginMenu("Help"))
			{
				ViewState.Item("About");
				ImGui::EndMenu();
			}
		}

		auto DrawCustomEditorTitleBar(
			DAssetEditorSubsystem& AssetEditors,
			MWindow& RootWindow,
			const FRHITexture* BrandTexture,
			bool bDrawWorkspaceMenus,
			FMainFrameViewState& ViewState) -> void
		{
			const float BarHeight = MonaImGui::ScaleUI(EditorTitleBarHeight);
			const float ButtonWidth = MonaImGui::ScaleUI(EditorCaptionButtonWidth);
			const float VerticalPadding = std::max(0.0f, (BarHeight - ImGui::GetFontSize()) * 0.5f);
			ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(MonaImGui::ScaleUI(EditorTitleBarGap), VerticalPadding));
			if (!ImGui::BeginMainMenuBar())
			{
				ImGui::PopStyleVar();
				return;
			}

			ImGuiViewport* Viewport = ImGui::GetMainViewport();
			ImDrawList* DrawList = ImGui::GetWindowDrawList();
			const ImVec2 BarMin = ImGui::GetWindowPos();
			const ImVec2 BarMax(BarMin.x + ImGui::GetWindowWidth(), BarMin.y + ImGui::GetWindowHeight());
			const FWindowTitleBarPlatformMetrics PlatformMetrics = RootWindow.GetTitleBarPlatformMetrics();
			const float NativeControlEndX = BarMin.x + static_cast<float>(PlatformMetrics.NativeControlExclusion.MaxX);
			const float CaptionStartX = PlatformMetrics.bNativeWindowControls
				? BarMax.x : BarMax.x - ButtonWidth * 3.0f;
			if (PlatformMetrics.bNativeWindowControls && ImGui::GetCursorScreenPos().x < NativeControlEndX)
			{
				ImGui::SetCursorScreenPos({NativeControlEndX, ImGui::GetCursorScreenPos().y});
			}
			const float BrandHeight = MonaImGui::ScaleUI(EditorTitleBarBrandHeight);
			const float BrandWidth = BrandHeight;
			const float BrandSlotWidth = MonaImGui::ScaleUI(EditorTitleBarBrandSlotWidth);
			const ImVec2 BrandSlotMin = ImGui::GetCursorScreenPos();
			const ImVec2 BrandMin(
				std::round(BrandSlotMin.x),
				std::round(BarMin.y + (BarMax.y - BarMin.y - BrandHeight) * 0.5f));
			DrawEditorBrandMark(DrawList, BrandTexture, BrandMin, BrandHeight);
			ImGui::Dummy(ImVec2(BrandSlotWidth, 0.0f));
			ImGui::SameLine(0.0f, 0.0f);

			const std::string WindowTitle = RootWindow.GetTitle();
			const float RequiredMenuWidth = bDrawWorkspaceMenus ? MonaImGui::ScaleUI(265.0f) : 0.0f;
			const float MenuGap = MonaImGui::ScaleUI(EditorTitleBarMenuGap);
			const float AvailableTitleWidth = CaptionStartX - ImGui::GetCursorScreenPos().x
				- RequiredMenuWidth - MonaImGui::ScaleUI(56.0f) - MenuGap;
			bool bDrewTitle = false;
			if (AvailableTitleWidth >= MonaImGui::ScaleUI(148.0f))
			{
				const ImVec2 TitleCursor = ImGui::GetCursorScreenPos();
				constexpr std::string_view BrandName = "Durin";
				const bool bHasBrandPrefix = WindowTitle.starts_with(BrandName);
				std::string_view ProjectName = bHasBrandPrefix
					? std::string_view(WindowTitle).substr(BrandName.size()) : std::string_view(WindowTitle);
				if (ProjectName.starts_with(" - ")) ProjectName.remove_prefix(3);
				else
				{
					while (!ProjectName.empty() && (ProjectName.front() == ' ' || ProjectName.front() == '-'))
						ProjectName.remove_prefix(1);
				}
				ImFont* BrandFont = MonaImGui::GetMediumUIFont();
				ImFont* BodyFont = ImGui::GetFont();
				const float FontSize = ImGui::GetFontSize();
				const float BrandFontSize = MonaImGui::QuantizeDynamicFontSize(FontSize * 0.95f);
				const float ProjectFontSize = MonaImGui::QuantizeDynamicFontSize(FontSize * 0.9f);
				const ImVec2 TitlePosition(
					TitleCursor.x,
					std::round(BarMin.y + (BarMax.y - BarMin.y - FontSize) * 0.5f));
				const float BrandBaselineOffset = BodyFont->GetFontBaked(FontSize)->Ascent
					- BrandFont->GetFontBaked(BrandFontSize)->Ascent;
				const float ProjectBaselineOffset = BodyFont->GetFontBaked(FontSize)->Ascent
					- BodyFont->GetFontBaked(ProjectFontSize)->Ascent;
				const float BrandWidth = BrandFont->CalcTextSizeA(
					BrandFontSize, FLT_MAX, 0.0f, BrandName.data(), BrandName.data() + BrandName.size()).x;
				const float TitleGap = MonaImGui::ScaleUI(EditorTitleBarTitleGap);
				const float ProjectOffset = BrandWidth + TitleGap * 2.0f + 1.0f;
				const float ProjectWidth = ProjectName.empty() ? 0.0f : BodyFont->CalcTextSizeA(
					ProjectFontSize, FLT_MAX, 0.0f, ProjectName.data(), ProjectName.data() + ProjectName.size()).x;
				const float TitleWidth = ProjectName.empty() ? BrandWidth : ProjectOffset + ProjectWidth;
				const float DrawWidth = std::min(TitleWidth, AvailableTitleWidth);
				const ImVec4 ClipRect(
					TitlePosition.x, BarMin.y, TitlePosition.x + DrawWidth, BarMax.y);
				const ImU32 TitleColor = ImGui::GetColorU32(ImGuiCol_Text);
				DrawList->AddText(
					BrandFont, BrandFontSize, TitlePosition + ImVec2(0.0f, BrandBaselineOffset), TitleColor,
					BrandName.data(), BrandName.data() + BrandName.size(), 0.0f, &ClipRect);
				if (!ProjectName.empty())
				{
					const float SeparatorX = TitlePosition.x + BrandWidth + TitleGap;
					if (SeparatorX < ClipRect.z)
					{
						const float SeparatorHalfHeight = MonaImGui::ScaleUI(8.0f);
						const float SeparatorCenterY = std::round((BarMin.y + BarMax.y) * 0.5f);
						DrawList->AddLine(
							{SeparatorX, SeparatorCenterY - SeparatorHalfHeight},
							{SeparatorX, SeparatorCenterY + SeparatorHalfHeight},
							ImGui::GetColorU32(ImGuiCol_Separator));
					}
					DrawList->AddText(
						BodyFont, ProjectFontSize,
						TitlePosition + ImVec2(ProjectOffset, ProjectBaselineOffset),
						ImGui::GetColorU32(ImGuiCol_TextDisabled), ProjectName.data(),
						ProjectName.data() + ProjectName.size(), 0.0f, &ClipRect);
				}
				ImGui::Dummy(ImVec2(DrawWidth, 0.0f));
				ImGui::SameLine(0.0f, 0.0f);
				bDrewTitle = true;
			}
			if (bDrewTitle)
			{
				ImGui::Dummy(ImVec2(MenuGap, 0.0f));
				ImGui::SameLine(0.0f, 0.0f);
			}

			const float FirstMenuX = ImGui::GetCursorScreenPos().x;
			std::shared_ptr<FAssetEditorToolkit> ActiveWorkspace;
			ActiveWorkspace = AssetEditors.GetActiveAssetToolkit();
			if (bDrawWorkspaceMenus)
			{
				DrawWorkspaceMenus(
					AssetEditors, ActiveWorkspace, ViewState);
			}
			const float MenuEndX = ImGui::GetCursorScreenPos().x;

			const FWindowTitleBarInteractionState Interaction = RootWindow.GetTitleBarInteractionState();
			const ImU32 TextColor = ImGui::GetColorU32(
				Interaction.bFocused ? ImGuiCol_Text : ImGuiCol_TextDisabled);
			const auto DrawCaptionButton = [&](int32 Index, EWindowTitleBarHitTest Part) {
				const ImVec2 Min(CaptionStartX + ButtonWidth * static_cast<float>(Index), BarMin.y);
				const ImVec2 Max(Min.x + ButtonWidth, BarMax.y);
				const bool bHovered = Interaction.HoveredPart == Part;
				const bool bPressed = Interaction.PressedPart == Part;
				if (bHovered || bPressed)
				{
					const ImU32 Background = Part == EWindowTitleBarHitTest::Close
						? MonaImGui::GetThemeColorU32(MonaImGui::EUIThemeColor::Error)
						: ImGui::GetColorU32(bPressed ? ImGuiCol_ButtonActive : ImGuiCol_ButtonHovered);
					DrawList->AddRectFilled(Min, Max, Background);
				}
				const ImVec2 Center((Min.x + Max.x) * 0.5f, (Min.y + Max.y) * 0.5f);
				const float Radius = MonaImGui::ScaleUI(5.0f);
				if (Part == EWindowTitleBarHitTest::Minimize)
					DrawList->AddLine({Center.x - Radius, Center.y + Radius * 0.45f}, {Center.x + Radius, Center.y + Radius * 0.45f}, TextColor, 1.0f);
				else if (Part == EWindowTitleBarHitTest::Maximize)
				{
					if (Interaction.bMaximized)
					{
						DrawList->AddRect({Center.x - Radius + 2.0f, Center.y - Radius}, {Center.x + Radius, Center.y + Radius - 2.0f}, TextColor);
						DrawList->AddRect({Center.x - Radius, Center.y - Radius + 2.0f}, {Center.x + Radius - 2.0f, Center.y + Radius}, TextColor);
					}
					else DrawList->AddRect({Center.x - Radius, Center.y - Radius}, {Center.x + Radius, Center.y + Radius}, TextColor);
				}
				else
				{
					DrawList->AddLine({Center.x - Radius, Center.y - Radius}, {Center.x + Radius, Center.y + Radius}, TextColor, 1.0f);
					DrawList->AddLine({Center.x + Radius, Center.y - Radius}, {Center.x - Radius, Center.y + Radius}, TextColor, 1.0f);
				}
			};
			if (!PlatformMetrics.bNativeWindowControls)
			{
				DrawCaptionButton(0, EWindowTitleBarHitTest::Minimize);
				DrawCaptionButton(1, EWindowTitleBarHitTest::Maximize);
				DrawCaptionButton(2, EWindowTitleBarHitTest::Close);
			}
			DrawList->AddLine(
				{BarMin.x, BarMax.y - 1.0f}, {BarMax.x, BarMax.y - 1.0f},
				ImGui::GetColorU32(ImGuiCol_Separator));

			static uint64 LayoutGeneration = 1;
			const auto ToClientX = [&](float ScreenX) { return static_cast<int32>(std::round(ScreenX - Viewport->Pos.x)); };
			const int32 ClientHeight = static_cast<int32>(std::round(BarMax.y - Viewport->Pos.y));
			FWindowTitleBarLayout Layout;
			Layout.Generation = ++LayoutGeneration;
			Layout.bValid = true;
			Layout.Height = ClientHeight;
			Layout.MinimumWindowWidth = static_cast<int32>(std::ceil(MonaImGui::ScaleUI(640.0f)));
			const int32 LeadingDragX = PlatformMetrics.bNativeWindowControls
				? PlatformMetrics.NativeControlExclusion.MaxX : 0;
			if (ToClientX(FirstMenuX) > LeadingDragX)
				Layout.DragRegions.push_back({LeadingDragX, 0, ToClientX(FirstMenuX), ClientHeight});
			if (CaptionStartX > MenuEndX) Layout.DragRegions.push_back({ToClientX(MenuEndX), 0, ToClientX(CaptionStartX), ClientHeight});
			if (!PlatformMetrics.bNativeWindowControls)
			{
				Layout.MinimizeRegion = {ToClientX(CaptionStartX), 0, ToClientX(CaptionStartX + ButtonWidth), ClientHeight};
				Layout.MaximizeRegion = {ToClientX(CaptionStartX + ButtonWidth), 0, ToClientX(CaptionStartX + ButtonWidth * 2.0f), ClientHeight};
				Layout.CloseRegion = {ToClientX(CaptionStartX + ButtonWidth * 2.0f), 0, ToClientX(BarMax.x), ClientHeight};
			}
			RootWindow.PublishTitleBarLayout(Layout);

			ImGui::EndMainMenuBar();
			ImGui::PopStyleVar();
		}

		auto DrawMainFrame(
			DAssetEditorSubsystem& AssetEditors,
			FMainFrameSettings& MainFrameSettings,
			MWindow& RootWindow,
			FMainFrameViewState& ViewState,
			FAssetCompatibilityWindow& AssetCompatibilityWindow,
			ContentBrowser::IContentBrowserTool& ContentBrowserTool,
			FConsolePanel& Console,
			FPythonScriptPanel& PythonScripts,
			FEditorNotificationOverlay& Activity
		) -> void
		{
			ImGuiViewport* Viewport = ImGui::GetMainViewport();
			ImGui::SetNextWindowPos(Viewport->WorkPos);
			ImGui::SetNextWindowSize(Viewport->WorkSize);
			ImGui::SetNextWindowViewport(Viewport->ID);
			ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
			ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
			ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
			const bool bCustomTitleBar = RootWindow.GetEffectiveWindowDecorationMode() == EWindowDecorationMode::CustomTitleBar;
			const ImGuiWindowFlags MainFrameFlags = ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings |
				ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize |
				ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus |
				(bCustomTitleBar ? ImGuiWindowFlags_None : ImGuiWindowFlags_MenuBar);
			ImGui::Begin("###Durin.Editor.WorkspaceHost", nullptr, MainFrameFlags);
			ImGui::PopStyleVar(3);

			std::shared_ptr<FAssetEditorToolkit> ActiveWorkspace;
			ActiveWorkspace = AssetEditors.GetActiveAssetToolkit();
			const auto Actions = ActiveWorkspace ? ActiveWorkspace->GetHistoryCommands().Actions : ViewState.Application;
			const auto Current = Actions->CaptureTarget();
			if (!bCustomTitleBar && ImGui::BeginMenuBar())
			{
				DrawWorkspaceMenus(
					AssetEditors, ActiveWorkspace, ViewState);
				ImGui::EndMenuBar();
			}
			DrawAboutDialog(ViewState.bAboutDialogOpen);
			ViewState.SettingsWindow.Draw(MainFrameSettings, RootWindow);
			AssetCompatibilityWindow.Draw(ViewState.bAssetUpgradeOpen,
				[&ContentBrowserTool, &ViewState](const FPackagePath& Path) {
					ViewState.bContentBrowserOpen = true;
					(void)ContentBrowserTool.RevealAsset(Path.ToString());
					(void)ContentBrowserTool.RequestFocus();
				});
			ImVec2 DockSpaceSize = ImGui::GetContentRegionAvail();
			if (GEditor)
				DockSpaceSize.y = std::max(
					0.0f, DockSpaceSize.y - Activity.GetStatusBarHeight());
			const ImVec2 DrawerAnchorMin = ImGui::GetCursorScreenPos();
			const ImVec2 DrawerAnchorMax = DrawerAnchorMin + DockSpaceSize;
			const ImGuiID DockSpaceId = TabLayout::MakeMainFrameDockSpaceId(TabLayout::MainFrameLayoutVersion);
			const bool bNeedsDefaultLayout = ImGui::DockBuilderGetNode(DockSpaceId) == nullptr;
			if (bNeedsDefaultLayout || ViewState.bResetMainFrameLayoutRequested)
			{
				// DockBuilder must finish before DockSpace submission so the new tree retains this frame's host window.
				BuildDefaultMainFrameLayout(DockSpaceId, DockSpaceSize);
				ViewState.bContentBrowserOpen = false;
				ViewState.bConsoleOpen = false;
				ViewState.Drawer.Reset();
				ViewState.DrawerTool = EMainFrameDrawerTool::ContentBrowser;
				ViewState.bResetMainFrameLayoutRequested = false;
			}
			const ImVec2 MainFrameItemSpacing(
				ImGui::GetStyle().ItemSpacing.x, 0.0f);
			ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, MainFrameItemSpacing);
			TabLayout::SubmitMainFrameDockSpace(TabLayout::MainFrameLayoutVersion,
				DockSpaceSize, ImGuiDockNodeFlags_NoWindowMenuButton);
			ImGui::PopStyleVar();

			bool bBrowserSubmitted = false;
			bool bConsoleSubmitted = false;
			if (std::exchange(ViewState.bFocusContentBrowser, false))
			{
				ViewState.bContentBrowserOpen = true;
				ContentBrowserTool.RequestFocus();
				ImGui::SetNextWindowFocus();
			}
			const bool bAllowAssetMutation = CanEditContent();
			if (!ViewState.bRetainedBrowser && ViewState.bContentBrowserOpen)
			{
				const bool bVisible = ImGui::Begin(
					"Content Browser###Durin.EditorHost.ContentBrowser",
					&ViewState.bContentBrowserOpen);
				if (bVisible)
				{
					ContentBrowserTool.DrawContents(bAllowAssetMutation);
					bBrowserSubmitted = true;
				}
				ImGui::End();
			}

			if (ViewState.bConsoleOpen)
			{
				const bool bVisible = ImGui::Begin(
					"Console###Durin.EditorHost.Console", &ViewState.bConsoleOpen);
				if (bVisible)
				{
					Console.DrawContents();
					bConsoleSubmitted = true;
				}
				ImGui::End();
			}

			if (GEditor)
			{
				EEditorStatusBarAction Selected = EEditorStatusBarAction::None;
				if (ViewState.Application->IsActionChecked(ViewState.Command("ContentDrawer")))
					Selected = EEditorStatusBarAction::ContentBrowser;
				else if (ViewState.Application->IsActionChecked(ViewState.Command("ConsoleDrawer")))
					Selected = EEditorStatusBarAction::Console;
				const EEditorStatusBarAction Action = Activity.DrawStatusBar(
					GEditor->GetNotificationManager(), Selected,
					Console.GetUnreadImportantRecordCount());
				const auto ToggleDrawer = [&](EMainFrameDrawerTool Tool) {
					const bool bDocked = Tool == EMainFrameDrawerTool::Console
						? ViewState.bConsoleOpen : ViewState.bContentBrowserOpen;
					if (bDocked)
					{
						ImGui::SetWindowFocus(Tool == EMainFrameDrawerTool::Console
							? "Console###Durin.EditorHost.Console"
							: "Content Browser###Durin.EditorHost.ContentBrowser");
						if (Tool == EMainFrameDrawerTool::Console) Console.RequestInputFocus();
						else ContentBrowserTool.RequestFocus();
						return;
					}
					if (ViewState.Drawer.IsOpen() && ViewState.DrawerTool == Tool)
						ViewState.Drawer.Close();
					else
					{
						ViewState.DrawerTool = Tool;
						ViewState.Drawer.Open();
						if (Tool == EMainFrameDrawerTool::Console)
						{
							Console.RequestInputFocus();
							Console.RequestScrollToLatest();
						}
						else ContentBrowserTool.RequestFocus();
					}
				};
				switch (Action)
				{
				case EEditorStatusBarAction::ContentBrowser:
					ViewState.Application->TryExecuteAction(ViewState.Command("ContentDrawer")); break;
				case EEditorStatusBarAction::Console:
					ViewState.Application->TryExecuteAction(ViewState.Command("ConsoleDrawer")); break;
				case EEditorStatusBarAction::ActivityHistory:
					ViewState.Application->TryExecuteAction(ViewState.Command("Activity")); break;
				case EEditorStatusBarAction::None: break;
				}
				// Reappearing toolkit windows take focus later in this frame. Let them
				// restore their tabs before opening a drawer that dismisses on focus loss.
				if (!ImGui::IsWindowAppearing() &&
					(!ViewState.bRetainedBrowser || ViewState.RequestedDrawer != EMainFrameDrawerTool::ContentBrowser) &&
					(!ViewState.bRetainedConsole || ViewState.RequestedDrawer != EMainFrameDrawerTool::Console))
					if (auto Tool = std::exchange(ViewState.RequestedDrawer, std::nullopt)) ToggleDrawer(*Tool);
			}

			if (ViewState.Drawer.IsOpen() || ViewState.Drawer.IsVisible())
			{
				const MonaImGui::FBottomDrawerConfig Config{
					.Id = "Editor Bottom Drawer###Durin.EditorHost.BottomDrawer",
					.AnchorMin = DrawerAnchorMin,
					.AnchorMax = DrawerAnchorMax,
					.bDismissOnFocusLoss = true,
					.bDismissWhenDragLeavesBounds = true,
				};
				const ImVec2 DrawerPadding(
					ImGui::GetStyle().WindowPadding.x, 0.0f);
				ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, DrawerPadding);
				const bool bDrawerVisible = MonaImGui::BeginBottomDrawer(Config, ViewState.Drawer);
				ImGui::PopStyleVar();
				if (bDrawerVisible)
				{
					const bool bConsole = ViewState.DrawerTool == EMainFrameDrawerTool::Console;
					ImGui::AlignTextToFramePadding();
					ImGui::TextUnformatted(bConsole ? "Console" : "Content Browser");
					const char* DockLabel = "Dock in Layout";
					const float DockButtonWidth = ImGui::CalcTextSize(DockLabel).x
						+ ImGui::GetStyle().FramePadding.x * 2.0f;
					const float CloseButtonWidth = ImGui::GetFrameHeight();
					ImGui::SameLine(std::max(ImGui::GetCursorPosX(),
						ImGui::GetWindowContentRegionMax().x - DockButtonWidth
							- ImGui::GetStyle().ItemSpacing.x - CloseButtonWidth));
					const bool bDock = ImGui::Button(DockLabel);
					ImGui::SameLine();
					const bool bClose = ImGui::Button(
						Icons::Close, ImVec2(CloseButtonWidth, 0.0f));
					if (ImGui::IsItemHovered()) ImGui::SetTooltip("Close drawer");
					ImGui::Separator();
					const ImVec2 DrawerWindowPos = ImGui::GetWindowPos();
					const ImVec2 DrawerWindowSize = ImGui::GetWindowSize();
					const ImVec2 ContentPos = ImGui::GetCursorScreenPos();
					const float ContentHeight = std::max(
						0.0f, DrawerWindowPos.y + DrawerWindowSize.y - ContentPos.y);
					const bool bDrawContent = ImGui::BeginChild(
						"##EditorBottomDrawerContent", ImVec2(0.0f, ContentHeight),
						ImGuiChildFlags_None,
						ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
					if (bDrawContent && bConsole && !bConsoleSubmitted)
					{
						Console.DrawContents();
						bConsoleSubmitted = true;
					}
					else if (bDrawContent && !bConsole && !bBrowserSubmitted)
					{
						ContentBrowserTool.DrawContents(bAllowAssetMutation);
						bBrowserSubmitted = true;
					}
					ImGui::EndChild();
					MonaImGui::EndBottomDrawer(ViewState.Drawer);
					if (bClose) ViewState.Drawer.Close();
					if (bDock)
					{
						if (bConsole) ViewState.bConsoleOpen = true;
						else ViewState.bContentBrowserOpen = true;
						ViewState.Drawer.Reset();
					}
				}
			}
			if (!bBrowserSubmitted && !ViewState.bRetainedBrowser) ContentBrowserTool.TickWhenHidden();
			ContentBrowserTool.DispatchHostPresenters(ContentBrowser::EHostPhase::Draw, bAllowAssetMutation);

			for (const auto& Toolkit : FToolkitManager::Get().GetToolkits(&AssetEditors))
			{
				if (!Toolkit->DrawToolkit(Toolkit == ActiveWorkspace) || !MonaImGui::HasCommandFocus()) continue;
				if (!AssetEditors.ActivateAssetToolkit(*Toolkit))
					if (auto Previous = AssetEditors.GetActiveAssetToolkit()) Previous->FocusWindow();
			}
			// Focused panels claim local chords before workspace and application fallback.
			if ((!Current || Current()) && MonaImGui::HasCommandFocus()) MonaImGui::RouteCommands(*Actions);
			PythonScripts.Draw(ViewState.bPythonOpen);
			if (GEditor)
				Activity.DrawToasts(GEditor->GetNotificationManager());

			ImGui::End();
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
		MonaImGui::SetColorTheme(Context.MainFrameSettings->GetColorTheme());
		MonaImGui::SetGlobalUIScale(Context.MainFrameSettings->GetUIScale());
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
		Context.ProjectBrowser = std::make_shared<FProjectBrowser>();
		Context.BrandTexture = std::make_unique<FEditorBrandTexture>();
		std::string BrandTextureError;
		if (!Context.BrandTexture->Load(BrandTextureError))
			DURIN_WARN("Could not load the editor branding texture: {}", BrandTextureError);
		Context.AssetCompatibilityWindow =
			std::make_shared<FAssetCompatibilityWindow>();
		Context.Console = std::make_shared<FConsolePanel>(Editor);
		Context.PythonScripts = std::make_unique<FPythonScriptPanel>(Editor);
		Context.Activity = std::make_unique<FEditorNotificationOverlay>();
		Context.Activity->Tick(Editor.GetNotificationManager(), *Editor.GetTransactor());

		const std::weak_ptr<FMainFrameContext> WeakContext =
			MainFrameContext;
		Context.Windows.Primary->SetCloseRequestHandler([WeakContext] {
			if (const auto Context = WeakContext.lock())
			{
				if (!Context->Shell) Context->Windows.RevealTools();
				const auto* Editors = Context->AssetEditors.Get();
				if (!Editors || !Editors->GetNextCloseToolkit()) Context->Exit.Request();
			}
		});
		if (Context.Windows.Tools != Context.Windows.Primary)
		{
			Context.Windows.Tools->SetCloseRequestHandler([WeakContext] {
				if (const auto Context = WeakContext.lock()) Context->bHideToolsRequested = true;
			});
		}
		Context.ProjectBrowser->SetOpenProject([WeakContext](
			std::string_view ProjectFile, std::string& OutError) {
			const std::shared_ptr<FMainFrameContext> Context =
				WeakContext.lock();
			if (!Context)
			{
				OutError = "The editor main frame is unavailable.";
				return false;
			}
			const FProjectInfo* CurrentProject = GetCurrentProject();
			if (CurrentProject
				&& CurrentProject->ProjectFile == NormalizeProjectFile(ProjectFile))
			{
				Context->bProjectBrowserOpen = false;
				return true;
			}
			if (Context->LevelEditorModule)
			{
				if (!Context->LevelEditorModule->RequestOpenProject(
					*Context->AssetEditors.Get(), 					std::string(ProjectFile)))
				{
					OutError = "The Level Editor workspace is unavailable.";
					return false;
				}
				Context->bProjectBrowserOpen = false;
				return true;
			}
			RelaunchEditorForProject(ProjectFile);
			OutError.clear();
			return true;
		});
		Context.ProjectBrowser->SetClose([WeakContext] {
			if (const std::shared_ptr<FMainFrameContext> Context =
					WeakContext.lock())
				Context->bProjectBrowserOpen = false;
		});

		if (Context.Windows.Primary != Context.Windows.Tools)
			Context.Windows.Primary->SetCommandSource([WeakContext]() -> std::shared_ptr<const FMonaUICommandList> {
				auto Owner = WeakContext.lock();
				if (!Owner || Owner->Exit.IsPending() || Owner->bProjectBrowserOpen || !Owner->LevelEditorModule
					|| !Owner->AssetEditors.IsValid() || !GEditor || !GEditor->GetCapabilities().bPresentWorkspace) return {};
				auto* Editors = Owner->AssetEditors.Get();
				auto Active = Editors->GetActiveAssetToolkit();
				return Active ? Active->GetHistoryCommands().Actions : Editors->GetApplicationCommands();
			});
		Context.View = std::make_shared<FMainFrameViewState>(MainFrameContext);
		auto DrawImmediate = [WeakContext]() {
			auto* Editor = GEditor;
			if (!Editor) return;
			if (Editor->IsShutdownRequested()) return;
			const std::shared_ptr<FMainFrameContext> Context =
				WeakContext.lock();
			if (!Context) return;
			auto& ViewState = *Context->View;
			const bool bReadyWorkspace = Editor->GetCapabilities().bPresentWorkspace
				&& Context->bHasProject && Context->LevelEditorModule
				&& Context->ContentBrowserTool;
			const FRHITexture* BrandTexture = Context->BrandTexture->UpdateAndGetTexture();
			if (Context->Windows.Tools->GetEffectiveWindowDecorationMode() == EWindowDecorationMode::CustomTitleBar)
			{
				DrawCustomEditorTitleBar(
					*Context->AssetEditors.Get(),
					*Context->Windows.Tools,
					BrandTexture,
					bReadyWorkspace && !Context->bProjectBrowserOpen,
					ViewState);
			}
			if (bReadyWorkspace && !Context->bProjectBrowserOpen)
			{
				ViewState.bFocusContentBrowser = std::exchange(Context->bRevealContentBrowser, false);
				DrawMainFrame(
					*Context->AssetEditors.Get(),
					*Context->MainFrameSettings,
					*Context->Windows.Tools,
					ViewState,
					*Context->AssetCompatibilityWindow,
					*Context->ContentBrowserTool,
					*Context->Console,
					*Context->PythonScripts,
					*Context->Activity);
				if (!ViewState.bRetainedBrowser) GetDefaultThumbnailManager().GetSharedPool().Tick(Editor->GetCapabilities().bRunTools);
				Context->SlowTaskDialogs.Draw(FFeedbackContext::Get());
                    Context->ExportWindow.Draw(ViewState.bExportOpen,Context->AssetEditors.Get());
				Context->PluginWindow.Draw(ViewState.bPluginsOpen, [&] {
					if (const auto* Project = GetCurrentProject()) Context->Exit.Request(Project->ProjectFile);
				});
				DrawAssetEditorCloseConfirmation(*Context);
				ProcessExit(*Context, false);
				return;
			}
			if (Context->bProjectBrowserOpen || !Context->bHasProject
				|| Editor->GetStartupState() == EHostStartupState::Failed)
			{
				Context->ProjectBrowser->Draw(
					BrandTexture, bReadyWorkspace && Context->bProjectBrowserOpen, Editor->GetStartupError());
				Context->SlowTaskDialogs.Draw(FFeedbackContext::Get());
				DrawAssetEditorCloseConfirmation(*Context);
				ProcessExit(*Context, false);
				return;
			}
			DrawLoadingState();
			Context->SlowTaskDialogs.Draw(FFeedbackContext::Get());
			DrawAssetEditorCloseConfirmation(*Context);
			ProcessExit(*Context, false);
		};
		if (!Context.Windows.SetToolsDrawCallback([WeakContext, Draw = std::move(DrawImmediate)] {
			Draw();
			if (const auto Host = WeakContext.lock())
			{
				Host->bToolsModal = ImGui::GetTopMostPopupModal() != nullptr;
				Host->bToolsDragging = ImGui::GetDragDropPayload() != nullptr;
			}
		})) return false;

		Profiling::RecordStartupMilestone(Profiling::EStartupMilestone::NativeViewportReady);
		Profiling::ArmEditorShellFirstPresent();
		Context.Windows.Show();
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
		if (std::exchange(Context->bRestoreAssetEditorsRequested, false))
		{
			Context->EditorStateProject = FPaths::ProjectFile();
			if (!Context->AssetEditors.Get()->LoadEditorState()) Editor->GetNotificationManager().Post({
				.Type = ENotificationType::Warning, .Message = "Some asset editors could not be restored."});
		}
		ObserveMainWindowState(*Context->MainFrameSettings, *Context->Windows.Primary);
		Context->Console->Tick();
		Context->AssetCompatibilityWindow->Tick(FPaths::ProjectFile(), Editor->GetCapabilities().bEditWorld && Editor->CanTransact());
		if (auto* Editors = Context->AssetEditors.Get(); Editors && Context->View)
		{
			Context->StatusBar->Update(Editor->GetNotificationManager(), FFeedbackContext::Get(), Context->Console->GetUnreadImportantRecordCount());
			TickWorkspace(*Context, *Context->View, *Editor, *Editors);
			if (Context->ContentBrowserTool && !Editor->IsShutdownRequested())
				Context->ContentBrowserTool->DispatchHostPresenters(ContentBrowser::EHostPhase::Tick, CanEditContent());
			if (Editor->IsShutdownRequested()) return;
			TickNativeClose(*Context, *Editors);
			ProcessExit(*Context, true);
		}
		Context->PythonScripts->Tick();
		Context->Activity->Tick(Editor->GetNotificationManager(), *Editor->GetTransactor());
	}

} // namespace Durin
