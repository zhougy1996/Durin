#include "Panels/SceneViewportPanel.h"

#include "BufferVisualizationData.h"
#include "BufferVisualizationLayout.h"
#include "Profiling/Profiling.h"
#include "ThirdParty/ImGui/imgui_internal.h"

#include "Components/CameraComponent.h"
#include "Asset/AssetDragDrop.h"
#include "AssetRegistry/Catalog.h"
#include "Editor/EditorEngine.h"
#include "Transactions/Transaction.h"
#include "Framework/TabLayout.h"
#include "Engine/Engine.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Workspace/LevelEditorContext.h"
#include "Workspace/LevelEditorCommands.h"
#include "MonaImGuiCommands.h"
#include "Workspace/LevelEditorWorkspace.h"
#include "Math/Operations.h"
#include "Math/Vector.h"
#include "Client/SceneViewport.h"
#include "Application/MonaApplication.h"
#include "MonaImGui.h"
#include "Viewport/ViewportClosePolicy.h"
#include "SceneViewProjection.h"
#include "Viewport/LevelEditorViewportClient.h"
#include "Viewport/CameraPreviewViewportClient.h"
#include "Viewport/ViewportCameraTransform.h"
#include "Viewport/ViewportPresentation.h"
#include "Widgets/MViewport.h"
#include "Widgets/MControls.h"
#include "Viewport/MLevelViewport.h"
#include "Viewport/MLevelViewportPane.h"
#include "Widgets/MWindow.h"
#include "ContentBrowser/ContentBrowserContracts.h"
#include "Subsystems/PlacementSubsystem.h"

namespace Durin::LevelEditor
{
	namespace
	{
		auto Add(const ImVec2& A, const ImVec2& B) -> ImVec2 { return ImVec2(A.x + B.x, A.y + B.y); }

		auto ShouldRouteCancelToEditor(FLevelEditorViewportClient& Client) -> bool
		{
			if (Client.GetTransformGizmo().IsDragging() || !Client.IsCapturingBuffers()) return true;
			Client.CancelBufferCapture();
			return false;
		}

		auto TryParseFloat(std::string_view Text, float& OutValue) -> bool
		{
			const auto [End, Error] = std::from_chars(Text.data(), Text.data() + Text.size(), OutValue);
			return Error == std::errc{} && End == Text.data() + Text.size() && std::isfinite(OutValue);
		}

	} // namespace

	FSceneViewportPanel::FSceneViewportPanel(ILevelEditor& InLevelEditor, FLevelEditorContext& Context,
		const std::shared_ptr<const FLevelEditorCommands>& InCommands, std::function<bool()> FinishEdits)
		: LevelEditor(InLevelEditor)
		, EditorOwner(Context.EditorHost)
		, EditModeManager(GLevelEditorModeTools(*Context.EditorHost))
		, PlayCommands(*Context.EditorHost, InCommands->Play,
			[this, &Context, FinishEdits = std::move(FinishEdits)](FPlayRequest& Request) {
				return PreparePlayRequest(Context, FinishEdits, Request);
			},
			[&Context](std::string Error) { Context.SetError(std::move(Error)); })
	{
		ViewportClient = std::make_unique<FLevelEditorViewportClient>();
		ViewportClient->BindCommands(InCommands);
		RenderOptionsView = std::make_shared<FViewportRenderOptions>([this, &Context] {
			return FViewportRenderTarget::Resolve(Context, *ViewportClient);
		});
		ViewportClient->SetEditorOwner(Context.EditorHost);
		ViewportToolbar = std::make_unique<FViewportToolbar>();
		ViewportWidget = std::make_shared<MLevelViewport>();
		SceneViewport = FSceneViewport::CreateOffscreen(ViewportClient.get());
		ViewportWidget->SetDisplaySource(SceneViewport);
		if (EditorOwner.Get() != nullptr)
		{
			EditorOwner.Get()->SetMainSceneViewport(SceneViewport);
		}

		CameraPreviewViewportClient = std::make_unique<FCameraPreviewViewportClient>();
		CameraPreviewViewportWidget = std::make_shared<MViewport>();
		CameraPreviewSceneViewport = FSceneViewport::CreateOffscreen(CameraPreviewViewportClient.get());
		CameraPreviewViewportWidget->SetDisplaySource(CameraPreviewSceneViewport);
		if (EditorOwner.Get() != nullptr) EditorOwner.Get()->RegisterAuxiliarySceneViewport(CameraPreviewSceneViewport);
		RegisterViewportConsoleCommands();
	}

	auto FSceneViewportPanel::ActivateEditMode(std::string_view Id) -> bool
	{
		return EditModeManager.Activate(Id, LevelEditor);
	}

	void FSceneViewportPanel::EndModeTransform(const DEdMode& Mode, bool bDeactivating)
	{
		ViewportClient->EndModeTransform(Mode, LevelEditor, bDeactivating);
	}

	auto FSceneViewportPanel::CancelTransform() -> bool
	{
		if (auto* Gizmo = GetTransformGizmo())
		{
			Gizmo->CancelUpdate();
			return !Gizmo->IsDragging();
		}
		return true;
	}

	auto FSceneViewportPanel::PreparePlayRequest(
		FLevelEditorContext& Context, const std::function<bool()>& FinishEdits, FPlayRequest& Request) const -> bool
	{
		if (!Context.GetLevel() || (FinishEdits && !FinishEdits())) return false;
		Request.SourceLevel = Context.GetWorld()->GetPersistentLevel();
		if (Request.StartLocation != EPlayStartLocation::EditorCamera) return true;

		FLevelViewportCameraState Camera;
		if (!CaptureCameraState(Context.GetLevel(), Camera))
		{
			Context.SetError("The editor camera is unavailable.");
			return false;
		}
		Request.CameraLocation = Camera.Location;
		const FReal Pitch = Math::DegreesToRadians(Camera.Pitch);
		const FReal Yaw = Math::DegreesToRadians(Camera.Yaw);
		const FVector3 Forward(std::cos(Pitch) * std::cos(Yaw), std::cos(Pitch) * std::sin(Yaw), std::sin(Pitch));
		Request.CameraTarget = Request.CameraLocation + Forward;
		return true;
	}

	auto FSceneViewportPanel::RequestRenderStatisticsSnapshot() const
		-> FSceneViewportStatisticsSnapshot
	{
		return SceneViewport ? SceneViewport->RequestRenderStatisticsSnapshot() : FSceneViewportStatisticsSnapshot{};
	}

	auto FSceneViewportPanel::GetRenderGraphSnapshot() const
		-> FSceneViewportRenderGraphSnapshot
	{
		return SceneViewport ? SceneViewport->GetRenderGraphSnapshot()
			: FSceneViewportRenderGraphSnapshot{};
	}

	auto FSceneViewportPanel::RequestRenderGraphCapture() -> void
	{
		if (SceneViewport) SceneViewport->RequestRenderGraphCapture();
	}

	FSceneViewportPanel::~FSceneViewportPanel()
	{
		try { EditModeManager.DeactivateAllModes(); }
		catch (const std::exception& Error)
		{
			EditModeManager.ForgetEditor(LevelEditor);
			DURIN_ERROR("Viewport mode shutdown failed: {}", Error.what());
		}
		for (const FConsoleCommandHandle Handle : ViewportConsoleCommandHandles)
			FConsoleCommandRegistry::Get().UnregisterCommand(Handle);
		if (EditorOwner.Get() != nullptr) EditorOwner.Get()->UnregisterAuxiliarySceneViewport(CameraPreviewSceneViewport.get());
		CameraPreviewSceneViewport.reset();
		if (EditorOwner.Get() != nullptr) EditorOwner.Get()->SetMainSceneViewport(nullptr);
		SceneViewport.reset();
	}

	auto FSceneViewportPanel::RegisterViewportConsoleCommands() -> void
	{
		auto RegisterCommand = [this](FConsoleCommandDesc Desc) {
			if (const FConsoleCommandHandle Handle = FConsoleCommandRegistry::Get().RegisterCommand(
				std::move(Desc)))
				ViewportConsoleCommandHandles.push_back(Handle);
		};
		RegisterCommand({"viewport.camera.speed", "Gets or sets the editor viewport fly speed.", "viewport.camera.speed [unitsPerSecond]", [this](std::span<const std::string> Args) {
			if (ViewportClient == nullptr || Args.size() > 1) return FConsoleCommandResult::Failure("Usage: viewport.camera.speed [unitsPerSecond]");
			if (!Args.empty())
			{
				float Speed = 0.0f;
				if (!TryParseFloat(Args[0], Speed) || Speed <= 0.0f) return FConsoleCommandResult::Failure("Fly speed must be a positive finite number.");
				ViewportClient->SetMovementSpeed(Speed);
			}
			return FConsoleCommandResult::Success(std::format("Editor viewport fly speed: {:.2f} units/s", ViewportClient->GetMovementSpeed()));
		}});
		RegisterCommand({"viewport.camera.move", "Moves the editor camera along its local forward, right, and up axes.", "viewport.camera.move <forward> [right] [up]", [this](std::span<const std::string> Args) {
			if (ViewportClient == nullptr || Args.empty() || Args.size() > 3) return FConsoleCommandResult::Failure("Usage: viewport.camera.move <forward> [right] [up]");
			FVector3 Delta(0.0);
			for (size_t Index = 0; Index < Args.size(); ++Index)
			{
				float Value = 0.0f;
				if (!TryParseFloat(Args[Index], Value)) return FConsoleCommandResult::Failure("Camera movement values must be finite numbers.");
				Delta[Index] = static_cast<FReal>(Value);
			}
			ViewportClient->MoveCameraLocal(Delta);
			const FVector3& Location = ViewportClient->GetCameraTransform().GetLocation();
			return FConsoleCommandResult::Success(std::format("Editor camera position: {:.3f} {:.3f} {:.3f}", Location.x, Location.y, Location.z));
		}});
		RegisterCommand({"viewport.camera.actor", "Aligns the editor view to a named camera actor.", "viewport.camera.actor <actor name>", [this](std::span<const std::string> Args) {
			if (!ViewportClient || !ViewportClient->GetCurrentLevel() || Args.size() != 1)
				return FConsoleCommandResult::Failure("Usage: viewport.camera.actor <actor name>");
			auto* Actor = ViewportClient->GetCurrentLevel()->FindActorByName(FName(Args.front()));
			auto* Camera = Actor ? Actor->FindComponentByClass<DCameraComponent>() : nullptr;
			if (!Camera) return FConsoleCommandResult::Failure("No camera component on the named actor.");
			ViewportClient->SetCameraPose(Camera->GetWorldLocation(), Camera->GetWorldRotation());
			if (SceneViewport) SceneViewport->RequestHistoryReset();
			return FConsoleCommandResult::Success("Aligned editor view to " + Args.front());
		}});
		RegisterCommand({"viewport.camera.position", "Gets or sets the editor camera world position.", "viewport.camera.position [x y z]", [this](std::span<const std::string> Args) {
			if (ViewportClient == nullptr || (!Args.empty() && Args.size() != 3)) return FConsoleCommandResult::Failure("Usage: viewport.camera.position [x y z]");
			if (!Args.empty())
			{
				FVector3 Location(0.0);
				for (size_t Index = 0; Index < Args.size(); ++Index)
				{
					float Value = 0.0f;
					if (!TryParseFloat(Args[Index], Value)) return FConsoleCommandResult::Failure("Camera position values must be finite numbers.");
					Location[Index] = static_cast<FReal>(Value);
				}
				ViewportClient->SetCameraLocation(Location);
				if (SceneViewport) SceneViewport->RequestHistoryReset();
			}
			const FVector3& Location = ViewportClient->GetCameraTransform().GetLocation();
			return FConsoleCommandResult::Success(std::format("Editor camera position: {:.3f} {:.3f} {:.3f}", Location.x, Location.y, Location.z));
		}});
		RegisterCommand({"viewport.specular-aa", "Gets or sets Specular AA for the editor viewport.", "viewport.specular-aa [on|off|toggle]", [this](std::span<const std::string> Args) {
			if (ViewportClient == nullptr || Args.size() > 1)
				return FConsoleCommandResult::Failure("Usage: viewport.specular-aa [on|off|toggle]");
			FSceneViewSettings Settings = ViewportClient->GetViewSettings();
			if (!Args.empty())
			{
				if (Args[0] == "on") Settings.Mode.bEnableSpecularAA = true;
				else if (Args[0] == "off") Settings.Mode.bEnableSpecularAA = false;
				else if (Args[0] == "toggle") Settings.Mode.bEnableSpecularAA = !Settings.Mode.bEnableSpecularAA;
				else return FConsoleCommandResult::Failure("Usage: viewport.specular-aa [on|off|toggle]");
				ViewportClient->SetViewSettings(Settings);
			}
			return FConsoleCommandResult::Success(std::format(
				"Editor viewport Specular AA: {}", Settings.Mode.bEnableSpecularAA ? "enabled" : "disabled"));
		}});
	}

	auto FSceneViewportPanel::CaptureCameraState(DLevel* Level, FLevelViewportCameraState& OutState) const -> bool
	{
		if (ViewportClient == nullptr || Level == nullptr || ViewportClient->GetCurrentLevel() != Level) return false;
		OutState = ViewportClient->GetCameraTransform().GetState();
		OutState.NearClip = ViewportClient->GetNearClip();
		OutState.FarClip = ViewportClient->GetFarClip();
		OutState.ViewFadeStart = ViewportClient->GetViewFadeStart();
		OutState.ViewRenderDistance = ViewportClient->GetViewRenderDistance();
		return true;
	}

	auto FSceneViewportPanel::PrepareForLevelChange(std::string& Error) -> bool
	{
		// End edits while their original world and target policies are still valid.
		try { EditModeManager.DeactivateAllModes(&LevelEditor); }
		catch (const std::exception& Exception) { Error = Exception.what(); return false; }
		if (ViewportClient)
		{
			ViewportClient->GetTransformGizmo().CancelUpdate();
			if (ViewportClient->GetTransformGizmo().IsDragging())
			{
				Error = "Unable to restore the transform gesture before changing levels.";
				return false;
			}
			ViewportClient->GetTransformGizmo().SetActiveTarget(nullptr);
			ViewportClient->SetSelectedActors({}, nullptr);
			ViewportClient->SetSelectedComponent(nullptr, {});
		}
		if (CameraPreviewViewportClient) CameraPreviewViewportClient->SetCamera(nullptr);
		return true;
	}

	auto FSceneViewportPanel::RestoreCameraState(DLevel* Level, const FLevelViewportCameraState* State) -> void
	{
		if (ViewportClient != nullptr) ViewportClient->InitializeForLevel(Level, State);
		if (SceneViewport) SceneViewport->RequestHistoryReset();
	}

	auto FSceneViewportPanel::FinalizeViewportFrame(FLevelEditorContext& Context) -> void
	{
		if (!ViewportWidget || (!IsOpen() && !ViewportWidget->IsMounted()) || ViewportClient == nullptr || SceneViewport == nullptr || Context.GetLevel() == nullptr || Context.IsReadOnly()) return;
		if (ViewportClient->GetCurrentLevel() != Context.GetLevel())
		{
			SceneViewport->RequestHistoryReset();
			ViewportClient->InitializeForLevel(Context.GetLevel());
		}
		ViewportClient->SetSelectedActors(Context.GetSelectedActors(), Context.GetPrimarySelectedActor());
		ViewportClient->SetSelectedComponent(Context.GetSelectedComponent(), Context.ElementSelection.GetElements());
		ViewportClient->UpdatePartitionPreview();
	}

	auto FSceneViewportPanel::GetTransformGizmo() -> DCombinedTransformGizmo*
	{
		return ViewportClient ? &ViewportClient->GetTransformGizmo() : nullptr;
	}

	auto FSceneViewportPanel::GetTransformGizmo() const -> const DCombinedTransformGizmo*
	{
		return ViewportClient ? &ViewportClient->GetTransformGizmo() : nullptr;
	}

	auto FSceneViewportPanel::IsOcclusionCullingEnabled() const -> bool
	{
		return !ViewportClient || ViewportClient->GetViewSettings().Mode.bEnableOcclusionCulling;
	}

	auto FSceneViewportPanel::SetOcclusionCullingEnabled(bool bEnabled) -> void
	{
		auto Apply = [bEnabled](FViewportClient* Client) {
			if (!Client) return;
			auto Settings = Client->GetViewSettings();
			Settings.Mode.bEnableOcclusionCulling = bEnabled;
			Client->SetViewSettings(Settings);
		};
		Apply(ViewportClient.get());
		if (auto* Editor = EditorOwner.Get())
			Apply(Editor->GetPlayViewportRenderSettingsClient());
	}

	auto FSceneViewportPanel::IsGridVisible() const -> bool
	{
		return ViewportClient != nullptr && ViewportClient->IsGridVisible();
	}

	auto FSceneViewportPanel::SetGridVisible(bool bVisible) -> void
	{
		if (ViewportClient != nullptr) ViewportClient->SetGridVisible(bVisible);
	}

	auto FSceneViewportPanel::GetCameraMovementSpeed() const -> float
	{
		return ViewportClient != nullptr ? ViewportClient->GetMovementSpeed() : 5.0f;
	}

	auto FSceneViewportPanel::SetCameraMovementSpeed(float Speed) -> void
	{
		if (ViewportClient != nullptr) ViewportClient->SetMovementSpeed(Speed);
	}

	auto FSceneViewportPanel::FocusActor(const AActor* Actor) -> void
	{
		if (ViewportClient != nullptr) ViewportClient->FocusActor(Actor);
		if (Actor != nullptr && SceneViewport)
			SceneViewport->RequestHistoryReset();
	}

	auto FSceneViewportPanel::RetainedContent() -> std::shared_ptr<MWidget>
	{
		if (!Retained)
		{
			Retained = std::make_shared<MLevelViewportPane>();
			Retained->Build(ViewportWidget, CameraPreviewViewportWidget, ViewportClient->GetCommands(), ViewportClient->GetGizmoActions(), RenderOptionsView);
		}
		return Retained;
	}

	auto FSceneViewportPanel::PlaceAssets(FLevelEditorContext& Context, std::vector<FAssetData> Assets,
		FVector2f Size, FVector2f Position) -> void
	{
		if (Assets.empty() || !Context.GetLevel() || Context.IsReadOnly()) return;
		auto* Placement = Context.EditorHost ? Context.EditorHost->GetEditorSubsystem<DPlacementSubsystem>() : nullptr;
		if (!Placement) return Context.SetError("The placement subsystem is unavailable.");
		FTransform Transform;
		FSceneView View;
		uint32 Width = 0, Height = 0;
		FVector3 Origin, Direction;
		if (FLevelEditorViewportClient::ResolveViewportExtent(Size, Width, Height)
			&& ViewportClient->BuildViewMatrices(Width, Height, View)
			&& SceneViewProjection::BuildViewportRay(View, Position, Origin, Direction))
			Transform.Translation = Origin + Direction * 5.0;
		std::vector<FAssetPlacementInfo> Infos;
		for (auto& Asset : Assets) Infos.push_back({std::move(Asset), Context.GetLevel(), {Context.IsReadOnly()}, Transform});
		std::string Error;
		std::vector<AActor*> Selection;
		for (const auto& Placed : Placement->PlaceAssets(Infos, &Error))
			if (auto* Actor = Placed.Get()) Selection.push_back(Actor);
		if (!Selection.empty()) Context.GetMutableSelectionSet().SetSelectedActors(Selection);
		if (!Error.empty()) Context.SetError(std::move(Error));
	}

	auto FSceneViewportPanel::ChangeHost(bool Retain) -> void
	{
		ViewportWidget->TakePlacement(0);
		if (Retained) Retained->SetCollapsed(!Retain);
		ViewportWidget->Reset();
		ViewportClient->ResetNavigation();
		DisplayWindow.reset();
		if (!Retain)
		{
			InvalidatePresentation();
			RequestInitialPresentation();
		}
	}

	auto FSceneViewportPanel::InvalidatePresentation() -> void
	{
		for (const auto& View : {SceneViewport, CameraPreviewSceneViewport})
			View->SetSceneGeneration(View->GetSceneGeneration());
	}

	auto FSceneViewportPanel::QueryHostPresentation(uint64 Generation) const -> EScenePresentationState
	{
		const auto Window = DisplayWindow.lock();
		return Window ? SceneViewport->QueryPresentation(Generation, Window.get()) : EScenePresentationState::Pending;
	}

	auto FSceneViewportPanel::FocusRetained() -> void
	{
		if (ViewportWidget->IsMounted()) ViewportWidget->RequestFocus();
	}

	auto FSceneViewportPanel::UpdateRetained(FLevelEditorContext& Context) -> void
	{
		auto* Editor = Context.EditorHost;
		if (!Editor) return;
		std::shared_ptr<MWidget> Parent = ViewportWidget;
		while (Parent && !Parent->IsWindow()) Parent = Parent->GetParent();
		auto Window = std::dynamic_pointer_cast<MWindow>(Parent);
		const bool Visible = Window && ViewportWidget->IsMounted() && !Window->IsMinimized() && Context.GetLevel();
		if (auto Drop = ViewportWidget->TakePlacement(Visible && !Context.IsReadOnly() ? Editor->GetSceneGeneration() : 0))
		{
			std::vector<FAssetData> Assets;
			// A source can disappear after pointer release but before the scene refresh.
			for (const auto& Path : Drop->Paths)
			{
				auto Entry = FindAssetExact(Path);
				if (!Entry || Entry.Asset->IsRedirector())
				{
					Context.SetError("A dragged asset is no longer available for placement.");
					Assets.clear();
					break;
				}
				Assets.push_back(std::move(*Entry.Asset));
			}
			PlaceAssets(Context, std::move(Assets), Drop->Size, Drop->Position);
		}
		if (Retained)
		{
			if (Retained->TakeStatisticsToggle() && Visible) bShowStatistics = !bShowStatistics;
			if (Retained->TakeDetailsRequest() && Visible && OpenRenderingDiagnostics) OpenRenderingDiagnostics();
			if (Retained->ShowStatistics(Visible && bShowStatistics))
			{
				const auto Snapshot = RequestRenderStatisticsSnapshot();
				Retained->UpdateStatistics(Snapshot.bAvailable ? &Snapshot.Statistics : nullptr, GetStableEditorFrameTimeMilliseconds());
			}
		}
		if (!Visible)
		{
			if (Retained)
			{
				Retained->Refresh(false, Context.GetLevel() ? "" : "Open a level to start editing", 0, false);
				Retained->SetCamera({}, 0);
				Retained->GetBuffers().SetCollapsed(true);
			}
			ViewportWidget->SetPlayState(MLevelViewport::EPlayState::Editing);
			if (!DisplayWindow.expired()) CancelTransform();
			DisplayWindow.reset();
			bViewportFocused = bViewportHovered = false;
			ViewportWidget->Reset();
			ViewportClient->ResetNavigation();
			CameraPreviewViewportClient->SetCamera(nullptr);
			if (!Editor->IsPlayingInNewWindow()) Editor->UpdateEmbeddedPlayMouseTarget(nullptr, false, false);
			return;
		}
		bInitialPresentationRequested = false;
		if (DisplayWindow.lock() != Window)
		{
			// A late present from the previous host must not admit this placement,
			// even if the user drags back before a new frame has been published.
			DisplayWindow = Window;
			InvalidatePresentation();
			ViewportClient->ResetNavigation();
			CancelTransform();
			DURIN_INFO("Level display mounted at scale {}.", Window->GetWindowGeometryInScreen().Scale);
		}
		if (!Editor->IsPlayingInNewWindow()) Editor->SetSceneCompositionWindow(Window);
		FinalizeViewportFrame(Context);
		auto Input = ViewportWidget->Sample();
		bViewportFocused = Input.bFocused && Window->GetNativeWindow()->IsFocused();
		bViewportHovered = Input.bHovered;
		Input.bFocused = bViewportFocused;
		const auto Size = ViewportWidget->GetArrangedGeometry().GetLocalSize();
		UpdateCameraPreview(Context);
		auto* Camera = CameraPreviewViewportClient->GetCamera();
		const float Aspect = Camera && Size.y > 0 ? Camera->ResolveAspectRatio(Size.x / Size.y) : 0;
		Retained->SetCamera(Camera && Camera->GetOwner() ? Camera->GetOwner()->GetActorLabel() : "Camera Preview", Aspect);
		using EPlayState = MLevelViewport::EPlayState;
		ViewportWidget->SetPlayState(!Editor->IsPlaying() ? EPlayState::Editing :
			Editor->IsPlaySessionPaused() ? EPlayState::Paused : EPlayState::Running);
		Retained->Refresh(!Context.IsReadOnly(), Editor->IsPlaying() ? (Editor->IsPlaySessionPaused() ? "Paused" :
			Editor->IsPlayingInNewWindow() ? "Playing in new window" : "Playing") :
			ViewportClient->IsFlyNavigating() ? std::format("Fly speed  {:.2f} units/s", ViewportClient->GetMovementSpeed()) :
			!ViewportClient->GetPartitionLabel().empty() ? ViewportClient->GetPartitionLabel() :
			std::format("{} x {}", int(Input.ViewportSize.x), int(Input.ViewportSize.y)),
			GetStableEditorFramesPerSecond());
		if (Context.IsReadOnly())
		{
			Retained->GetBuffers().SetCollapsed(true);
			if (!Editor->IsPlayingInNewWindow())
				Editor->UpdateEmbeddedPlayMouseTarget(Window->GetNativeWindow(), bViewportFocused,
					bViewportHovered && Input.bLeftMousePressed);
			ViewportClient->ResetNavigation();
			ViewportClient->SetSelectedActors({}, nullptr);
			return;
		}
		if (Input.ViewportSize.x <= 0 || Input.ViewportSize.y <= 0) return;
		if (auto Commands = ViewportClient->GetCommands())
		{
			auto Pressed = [&](const FMonaUICommand& Command) {
				return Command->ActiveChord.Mods == Input.GetKeyModifiers()
					&& std::ranges::contains(Input.PressedKeys, Command->ActiveChord.Key);
			};
			// Focus loss also resets navigation. Only an explicit command cancels a capture.
			Input.bCancel |= Pressed(Commands->Cancel) && ShouldRouteCancelToEditor(*ViewportClient);
			if (Input.bFocused && !Input.bRightMouseDown && !Input.bMiddleMouseDown && !GUndo)
				Input.bFocusSelection = Pressed(Commands->FocusSelection);
			else Input.PressedKeys.clear();
		}
		ApplyInput(Context, std::move(Input), false, false, {});
	}

	auto FSceneViewportPanel::Draw(FLevelEditorContext& Context) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("LevelEditor.SceneViewport");
		if (std::exchange(bInitialPresentationRequested, false))
		{
			ImGui::SetNextWindowFocus();
			ImGui::SetNextWindowCollapsed(false, ImGuiCond_Always);
			ImGui::SetNextWindowViewport(ImGui::GetMainViewport()->ID);
		}
		const bool bPlayingInNewWindow = Context.EditorHost && Context.EditorHost->IsPlayingInNewWindow();
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
		const bool bPanelVisible = TabLayout::BeginDockablePanel(
			Workspace::Type,
			"Scene Viewport",
			"SceneViewport",
			GetOpenPtr(),
			ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse
		);
		ImGui::PopStyleVar();
		if (!bPanelVisible)
		{
			if (Context.EditorHost && !bPlayingInNewWindow) Context.EditorHost->UpdateEmbeddedPlayMouseTarget(nullptr, false, false);
			if (ViewportClient != nullptr) ViewportClient->ResetNavigation();
			if (CameraPreviewViewportClient != nullptr) CameraPreviewViewportClient->SetCamera(nullptr);
			bViewportHovered = false;
			bViewportFocused = false;
			ImGui::End();
			return;
		}

		if (Context.GetLevel() == nullptr)
		{
			if (Context.EditorHost && !bPlayingInNewWindow) Context.EditorHost->UpdateEmbeddedPlayMouseTarget(nullptr, false, false);
			if (ViewportClient != nullptr) ViewportClient->ResetNavigation();
			if (CameraPreviewViewportClient != nullptr) CameraPreviewViewportClient->SetCamera(nullptr);
			bViewportHovered = false;
			bViewportFocused = false;
			ImGui::TextDisabled("No level is open. Open a Level asset from Content Browser.");
			ImGui::End();
			return;
		}
		UpdateViewportSize();
		if (ViewportClient != nullptr) ViewportClient->SetSelectedActors(Context.GetSelectedActors(), Context.GetPrimarySelectedActor());
		UpdateCameraPreview(Context);
		if (ViewportWidget != nullptr)
		{
			ViewportWidget->DrawImmediate();
			if (ViewportWidget->WasTextureDrawn())
			{
				if (Context.EditorHost && !bPlayingInNewWindow)
				{
					const auto Window = MonaImGui::GetWindowForViewport(ImGui::GetWindowViewport()->ID);
					DisplayWindow = Window;
					Context.EditorHost->SetSceneCompositionWindow(Window);
				}
				const ImVec2 VpMin = ImGui::GetItemRectMin();
				const ImVec2 VpMax = ImGui::GetItemRectMax();
				const bool bViewportImageHovered = ImGui::IsItemHovered();
				const bool bViewportImageHoveredAllowBlocked =
					ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByPopup);
				const FViewportStatisticsOverlayLayout InitialStatisticsLayout =
					CalculateViewportStatisticsOverlayLayout(
						VpMin, VpMax, bShowStatistics);
				const bool bStatisticsInitiallyHovered =
					InitialStatisticsLayout.Contains(ImGui::GetMousePos());
				if (!Context.IsReadOnly() && !bStatisticsInitiallyHovered
					&& ImGui::BeginDragDropTarget())
				{
					std::vector<FAssetData> Assets;
					if (const auto* Payload = ImGui::AcceptDragDropPayload(ContentBrowser::ContentItemsDragPayloadType);
						Payload && Payload->IsDelivery() && Payload->DataSize == sizeof(uint64))
						Assets = ContentBrowser::GetDraggedAssets(*static_cast<const uint64*>(Payload->Data));
					else if (const auto* Single = ImGui::AcceptDragDropPayload(AssetDragDropPayloadType);
						Single && Single->IsDelivery() && Single->DataSize == sizeof(FAssetDragDropPayload))
					{
						const auto& Asset = *static_cast<const FAssetDragDropPayload*>(Single->Data);
						if (auto Data = GetDraggedAssetData(Asset.AssetPath.data(), Asset.AssetClassName.data()))
							Assets.push_back(std::move(*Data));
						else Context.SetError("Dropped asset path is invalid.");
					}
					const auto Mouse = ImGui::GetMousePos();
					PlaceAssets(Context, std::move(Assets), {VpMax.x - VpMin.x, VpMax.y - VpMin.y}, {Mouse.x - VpMin.x, Mouse.y - VpMin.y});
					ImGui::EndDragDropTarget();
				}
				EditModeManager.Synchronize(LevelEditor);
				FViewportClient* RenderSettingsClient = bPlayingInNewWindow && Context.EditorHost
					? Context.EditorHost->GetPlayViewportRenderSettingsClient()
					: ViewportClient.get();
				const FViewportToolbarLayout ToolbarLayout = ViewportToolbar->CalculateLayout(
					RenderSettingsClient, bPlayingInNewWindow,
					&EditModeManager, VpMin, VpMax);
				const FViewportStatisticsOverlayLayout StatisticsLayout =
					CalculateViewportStatisticsOverlayLayout(
						VpMin, VpMax, bShowStatistics);
				const bool bStatisticsHovered =
					StatisticsLayout.Contains(ImGui::GetMousePos());
				bViewportHovered = bViewportImageHovered && !bStatisticsHovered;
				const bool bToolbarHovered = ImGui::IsMouseHoveringRect(ToolbarLayout.BackgroundMin, ToolbarLayout.BackgroundMax)
					|| ImGui::IsMouseHoveringRect(ToolbarLayout.PlayBackgroundMin, ToolbarLayout.PlayBackgroundMax)
					|| bStatisticsHovered;
				const bool bPopupOpen = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId);
				const bool bRightMousePressed = ImGui::IsMouseClicked(ImGuiMouseButton_Right);
				const bool bNavigationMousePressed = bRightMousePressed || ImGui::IsMouseClicked(ImGuiMouseButton_Middle) || (ImGui::GetIO().KeyAlt && ImGui::IsMouseClicked(ImGuiMouseButton_Left));
				const bool bPopupDismissRightPressHovered = bRightMousePressed
					&& ImGui::GetTopMostPopupModal() == nullptr
					&& bViewportImageHoveredAllowBlocked
					&& !bStatisticsHovered;
				if ((bViewportHovered && bNavigationMousePressed) || bPopupDismissRightPressHovered)
				{
					ImGui::SetWindowFocus();
					bViewportHovered = true;
				}
				bViewportFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
				if (Context.EditorHost && Context.IsReadOnly() && !bPlayingInNewWindow)
				{
					std::shared_ptr<FGenericWindow> HostWindow;
					FGenericWindow* HostWindowRaw = static_cast<FGenericWindow*>(ImGui::GetWindowViewport()->PlatformHandle);
					for (const std::shared_ptr<MWindow>& Window : Mona::FMonaApplication::Get().GetWindows())
					{
						if (Window && Window->GetNativeWindow().get() == HostWindowRaw)
						{
							HostWindow = Window->GetNativeWindow();
							break;
						}
					}
					const bool bCaptureClicked = bViewportHovered && !bToolbarHovered && !bPopupOpen
						&& ImGui::IsMouseClicked(ImGuiMouseButton_Left);
					Context.EditorHost->UpdateEmbeddedPlayMouseTarget(HostWindow, bViewportFocused, bCaptureClicked);
				}
				if (Context.IsReadOnly())
				{
					if (ViewportClient) ViewportClient->ResetNavigation();
					ViewportClient->SetSelectedActors({}, nullptr);
				}
				else UpdateViewportInput(Context, ToolbarLayout);
				if (Context.EditorHost && Context.EditorHost->IsPlaying())
				{
					DrawViewportPlayStateBorder(VpMin, VpMax, Context.EditorHost->IsPlaySessionPaused());
				}
				ViewportToolbar->Draw(
					Context, LevelEditor, ViewportClient.get(), RenderSettingsClient, &EditModeManager,
					PlayCommands, ToolbarLayout);
				DrawCameraPreview(VpMin, VpMax);
				if (ShouldDrawViewportOrientationOverlay(
					Context.EditorHost && Context.EditorHost->IsPlaying(), bPlayingInNewWindow))
				{
					DrawViewportOrientationOverlay(ViewportClient.get(), VpMin, VpMax);
				}
				DrawViewportStatusOverlay(ViewportClient.get(), VpMin, VpMax);
				bool bOpenDetails = false;
				DrawViewportStatisticsOverlay(
					VpMin, VpMax, SceneViewport.get(), bShowStatistics,
					&bOpenDetails);
				if (bOpenDetails && OpenRenderingDiagnostics)
					OpenRenderingDiagnostics();
				if (Context.IsReadOnly())
				{
					ImDrawList* DrawList = ImGui::GetWindowDrawList();
					const char* Status = bPlayingInNewWindow ? "PLAYING IN NEW WINDOW"
						: Context.EditorHost && Context.EditorHost->IsPlaySessionPaused() ? "PLAY PAUSED"
						: Context.EditorHost && !Context.EditorHost->IsPlayMouseCaptured() ? "CLICK TO CAPTURE MOUSE"
						: "PLAYING";
					const ImVec2 TextSize = ImGui::CalcTextSize(Status);
					const ImVec2 Padding(MonaImGui::ScaleUI(8.0f), MonaImGui::ScaleUI(4.0f));
					const ImVec2 BadgeSize(TextSize.x + Padding.x * 2.0f, TextSize.y + Padding.y * 2.0f);
					const ImVec2 BadgeMin((VpMin.x + VpMax.x - BadgeSize.x) * 0.5f, VpMax.y - BadgeSize.y - MonaImGui::ScaleUI(10.0f));
					const ImVec2 BadgeMax = Add(BadgeMin, BadgeSize);
					ImVec4 BadgeColor = ImGui::GetStyleColorVec4(ImGuiCol_PopupBg);
					BadgeColor.w = 0.88f;
					DrawList->AddRectFilled(BadgeMin, BadgeMax, ImGui::GetColorU32(BadgeColor), BadgeMax.y - BadgeMin.y);
					DrawList->AddRect(BadgeMin, BadgeMax, ImGui::GetColorU32(ImGuiCol_CheckMark), BadgeMax.y - BadgeMin.y);
					DrawList->AddText(Add(BadgeMin, Padding), ImGui::GetColorU32(ImGuiCol_CheckMark), Status);
				}
			}
		}
		if (ViewportWidget == nullptr || !ViewportWidget->WasTextureDrawn())
		{
			if (Context.EditorHost && !bPlayingInNewWindow) Context.EditorHost->UpdateEmbeddedPlayMouseTarget(nullptr, false, false);
			if (ViewportClient != nullptr) ViewportClient->ResetNavigation();
			bViewportHovered = false;
			bViewportFocused = false;
			ImGui::TextDisabled("Viewport initializing...");
		}
		ImGui::End();
	}

	auto FSceneViewportPanel::UpdateCameraPreview(FLevelEditorContext& Context) -> void
	{
		DCameraComponent* Camera = nullptr;
		if (!Context.IsReadOnly() && !(Context.EditorHost && Context.EditorHost->IsPlaying()))
		{
			if (AActor* SelectedActor = Context.GetPrimarySelectedActor())
			{
				Camera = SelectedActor->FindComponentByClass<DCameraComponent>();
			}
		}
		if (CameraPreviewViewportClient != nullptr)
		{
			if (CameraPreviewViewportClient->GetCamera() != Camera
				&& CameraPreviewSceneViewport)
				CameraPreviewSceneViewport->RequestHistoryReset();
			CameraPreviewViewportClient->SetCamera(Camera);
		}
	}

	auto FSceneViewportPanel::DrawCameraPreview(const ImVec2& ViewportMin, const ImVec2& ViewportMax) -> void
	{
		if (CameraPreviewViewportClient == nullptr || CameraPreviewViewportClient->GetCamera() == nullptr || CameraPreviewViewportWidget == nullptr) return;

		const float ViewportWidth = ViewportMax.x - ViewportMin.x;
		const float ViewportHeight = ViewportMax.y - ViewportMin.y;
		const float Padding = MonaImGui::ScaleUI(12.0f);
		const float HeaderHeight = MonaImGui::ScaleUI(24.0f);
		const DCameraComponent* Camera = CameraPreviewViewportClient->GetCamera();
		const float MainViewportAspectRatio = ViewportHeight > 0.0f ? ViewportWidth / ViewportHeight : 16.0f / 9.0f;
		const float PreviewAspectRatio = Camera->ResolveAspectRatio(MainViewportAspectRatio);
		const float PreviewWidth = FMath::Clamp(ViewportWidth * 0.28f, MonaImGui::ScaleUI(220.0f), MonaImGui::ScaleUI(360.0f));
		const float PreviewHeight = PreviewWidth / PreviewAspectRatio;
		if (PreviewWidth + Padding * 2.0f > ViewportWidth || PreviewHeight + HeaderHeight + Padding * 2.0f > ViewportHeight) return;

		const ImVec2 ImageMin(ViewportMax.x - Padding - PreviewWidth, ViewportMax.y - Padding - PreviewHeight);
		const ImVec2 ImageMax(ImageMin.x + PreviewWidth, ImageMin.y + PreviewHeight);
		const ImVec2 HeaderMin(ImageMin.x, ImageMin.y - HeaderHeight);
		const ImVec2 HeaderMax(ImageMax.x, ImageMin.y);
		const ImVec2 SavedCursor = ImGui::GetCursorScreenPos();
		CameraPreviewViewportWidget->SetDesiredSize({PreviewWidth, PreviewHeight});
		ImGui::SetCursorScreenPos(ImageMin);
		ImGui::PushClipRect(ViewportMin, ViewportMax, true);
		CameraPreviewViewportWidget->DrawImmediate();
		ImGui::PopClipRect();
		ImGui::SetCursorScreenPos(SavedCursor);

		ImDrawList* DrawList = ImGui::GetWindowDrawList();
		ImVec4 HeaderColor = ImGui::GetStyleColorVec4(ImGuiCol_PopupBg);
		HeaderColor.w = 0.94f;
		DrawList->AddRectFilled(HeaderMin, HeaderMax, ImGui::GetColorU32(HeaderColor), MonaImGui::ScaleUI(5.0f), ImDrawFlags_RoundCornersTop);
		DrawList->AddRect(HeaderMin, ImageMax, ImGui::GetColorU32(ImGuiCol_Border), MonaImGui::ScaleUI(5.0f));
		const char* Label = "Camera Preview";
		const ImVec2 LabelSize = ImGui::CalcTextSize(Label);
		DrawList->AddText(ImVec2(HeaderMin.x + MonaImGui::ScaleUI(8.0f), HeaderMin.y + (HeaderHeight - LabelSize.y) * 0.5f), ImGui::GetColorU32(ImGuiCol_Text), Label);
	}

	static auto DrawBufferOverview(const FLevelEditorViewportClient& Client, FSceneViewRect Rect,
		ImVec2 Origin, ImVec2 Size, bool bHovered) -> FName
	{
		auto& Data = GetBufferVisualizationData();
		const auto Slots = Data.GetOverviewMaterials();
		auto* List = ImGui::GetWindowDrawList();
		const auto Point = [&](uint32 X, uint32 Y) {
			return ImVec2(Origin.x + Size.x * X / Rect.Width, Origin.y + Size.y * Y / Rect.Height);
		};
		FName Hovered;
		auto Settings = Client.GetViewSettings();
		for (size_t I = 0; I < Slots.size(); ++I)
		{
			if (Slots[I].IsNone()) continue;
			const auto Tile = GetBufferVisualizationTileRect(Rect, I);
			if (!Tile.Width || !Tile.Height) continue;
			const auto Min = Point(Tile.X, Tile.Y);
			const auto Max = Point(Tile.X + Tile.Width, Tile.Y + Tile.Height);
			const bool bSelected = bHovered && ImGui::IsMouseHoveringRect(Min, Max);
			Settings.CurrentBufferVisualizationMode = Slots[I];
			const auto Reason = Data.GetUnavailableReason(Settings);
			if (bSelected)
			{
				Hovered = Slots[I];
				List->AddRect(Min, Max, IM_COL32(255, 220, 0, 255), 0.f, 0, 2.f);
				if (!Reason.empty()) ImGui::SetTooltip("%s", Reason.data());
			}
			if (Max.y - Min.y < ImGui::GetFontSize() + 6.f) continue;
			const auto Label = Data.GetMaterialDisplayName(Slots[I]);
			const ImVec2 Pos(Min.x + 5.f, Max.y - ImGui::GetFontSize() - 4.f);
			List->PushClipRect(Min, Max, true);
			List->AddText(ImVec2(Pos.x + 1, Pos.y + 1), IM_COL32_BLACK, Label.data(), Label.data() + Label.size());
			List->AddText(Pos, Reason.empty() ? IM_COL32_WHITE : IM_COL32(255, 180, 0, 255),
				Label.data(), Label.data() + Label.size());
			List->PopClipRect();
		}
		return Hovered;
	}

	auto FSceneViewportPanel::UpdateViewportInput(FLevelEditorContext& Context, const FViewportToolbarLayout& ToolbarLayout) -> void
	{
		if (ViewportClient == nullptr) return;
		const ImGuiIO& IO = ImGui::GetIO();
		FLevelEditorViewportInput Input;
		Input.DeltaSeconds = IO.DeltaTime;
		Input.MouseDelta = {IO.MouseDelta.x, IO.MouseDelta.y};
		Input.MouseWheel = IO.MouseWheel;
		Input.bHovered = bViewportHovered;
		Input.bFocused = bViewportFocused;
		Input.bWantTextInput = IO.WantTextInput;
		Input.bAlt = IO.KeyAlt;
		Input.bShift = IO.KeyShift;
		Input.bCtrl = IO.KeyCtrl;
		Input.bSuper = IO.KeySuper;
		Input.bLeftMouseDown = ImGui::IsMouseDown(ImGuiMouseButton_Left);
		Input.bMiddleMouseDown = ImGui::IsMouseDown(ImGuiMouseButton_Middle);
		Input.bRightMouseDown = ImGui::IsMouseDown(ImGuiMouseButton_Right);
		Input.bLeftMousePressed = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
		Input.bLeftMouseDoubleClicked = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
		Input.bMiddleMousePressed = ImGui::IsMouseClicked(ImGuiMouseButton_Middle);
		Input.bRightMousePressed = ImGui::IsMouseClicked(ImGuiMouseButton_Right);
		Input.bMoveForward = ImGui::IsKeyDown(ImGuiKey_W);
		Input.bMoveBackward = ImGui::IsKeyDown(ImGuiKey_S);
		Input.bMoveLeft = ImGui::IsKeyDown(ImGuiKey_A);
		Input.bMoveRight = ImGui::IsKeyDown(ImGuiKey_D);
		Input.bMoveDown = ImGui::IsKeyDown(ImGuiKey_Q);
		Input.bMoveUp = ImGui::IsKeyDown(ImGuiKey_E);
		const bool bPopupOpen = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
		const bool bDragging = ViewportClient->GetTransformGizmo().IsDragging();
		if (auto Commands = ViewportClient->GetCommands(); Commands && !Input.bWantTextInput && !bPopupOpen)
		{
			Input.bCancel = (Input.bFocused || bDragging) && MonaImGui::IsCommandPressed(Commands->Cancel)
				&& ShouldRouteCancelToEditor(*ViewportClient);
			if (Input.bFocused && !bDragging && !GUndo && !Input.bRightMouseDown && !Input.bMiddleMouseDown && !Input.bAlt)
			{
				Input.bFocusSelection = MonaImGui::IsCommandPressed(Commands->FocusSelection);
				if (Input.bHovered) Input.PressedKeys = MonaImGui::GetPressedKeys();
			}
		}
		const ImVec2 ViewportMin = ImGui::GetItemRectMin();
		const ImVec2 ViewportMax = ImGui::GetItemRectMax();
		const ImVec2 MousePosition = ImGui::GetMousePos();
		Input.MousePosition = {MousePosition.x - ViewportMin.x, MousePosition.y - ViewportMin.y};
		Input.ViewportSize = {ViewportMax.x - ViewportMin.x, ViewportMax.y - ViewportMin.y};
		const bool bToolbarHovered = ImGui::IsMouseHoveringRect(ToolbarLayout.BackgroundMin, ToolbarLayout.BackgroundMax)
			|| ImGui::IsMouseHoveringRect(ToolbarLayout.PlayBackgroundMin, ToolbarLayout.PlayBackgroundMax);
		if (bToolbarHovered || bPopupOpen) Input.bLeftMousePressed = false;
		ApplyInput(Context, std::move(Input), true, bToolbarHovered || bPopupOpen, {ViewportMin.x, ViewportMin.y});
	}

	auto FSceneViewportPanel::ApplyInput(FLevelEditorContext& Context, FLevelEditorViewportInput Input,
		bool bImmediate, bool bBlocked, FVector2f Origin) -> void
	{
		DTransactor* Transactions = Context.EditorHost != nullptr ? Context.EditorHost->GetTransactor() : nullptr;
		// Let the handle claim an Alt press before camera navigation starts orbiting.
		const bool bOverview = ViewportClient->IsBufferVisualizationModeSelected({});
		const bool bInspect = ViewportClient->GetViewSettings().bVisualizeBuffer && Input.bCtrl && Input.bLeftMousePressed
			&& Input.bHovered && !Input.bAlt && !Input.bWantTextInput;
		if (bInspect) Input.bLeftMousePressed = false;
		const bool bRouteAltPress = !bOverview && Input.bAlt && Input.bLeftMousePressed;
		// Select mode frames component targets. Do not frame their owning Actor first.
		auto* ActorToFrame = Context.ElementSelection.GetElements().empty() ? Context.GetPrimarySelectedActor() : nullptr;
		if (!bRouteAltPress) ViewportClient->Update(Context.GetLevel(), ActorToFrame, Input);
		if (Input.bFocusSelection && !Input.bWantTextInput
			&& Context.GetPrimarySelectedActor() != nullptr && SceneViewport)
			SceneViewport->RequestHistoryReset();
		uint32 ViewWidth = 0;
		uint32 ViewHeight = 0;
		FSceneView SceneView;
		if (!FLevelEditorViewportClient::ResolveViewportExtent(Input.ViewportSize, ViewWidth, ViewHeight)
			|| !ViewportClient->BuildViewMatrices(ViewWidth, ViewHeight, SceneView)) return;
		ViewportClient->UpdateBufferCapture(ViewWidth, ViewHeight);
		const FSceneViewRect Display{0, 0, ViewWidth, ViewHeight};
		const FVector2f Position{Input.MousePosition.x * ViewWidth / Input.ViewportSize.x,
			Input.MousePosition.y * ViewHeight / Input.ViewportSize.y};
		FName Hovered;
		if (!bImmediate) Hovered = Retained->GetBuffers().Update(*ViewportClient, Display, Position, Input.bHovered && !bBlocked);
		if (bInspect)
		{
			const auto& Settings = ViewportClient->GetViewSettings();
			const FIntPoint Mouse{int32(Position.x), int32(Position.y)};
			if (bOverview)
			{
				const auto Slots = GetBufferVisualizationData().GetOverviewMaterials();
				for (size_t I = 0; I < Slots.size(); ++I)
				{
					if (Slots[I].IsNone()) continue;
					const auto Tile = GetBufferVisualizationTileRect({0, 0, ViewWidth, ViewHeight}, I);
					const auto Label = bImmediate ? uint32(std::ceil((ImGui::GetFontSize() + 6.f) * ViewHeight / Input.ViewportSize.y))
						: Retained->GetBuffers().LabelHeight(I);
					if (auto Pixel = GetBufferVisualizationPixel(Tile, SceneView.ViewRect, Mouse, 2, Label <= Tile.Height ? Label : 0))
						ViewportClient->InspectBuffer(Slots[I], *Pixel);
				}
			}
			else if (auto Pixel = GetBufferVisualizationPixel(SceneView.ViewRect, SceneView.ViewRect, Mouse))
				ViewportClient->InspectBuffer(Settings.CurrentBufferVisualizationMode, *Pixel);
		}
		if (bOverview)
		{
			if (bImmediate) Hovered = DrawBufferOverview(*ViewportClient, Display,
				{Origin.x, Origin.y}, {Input.ViewportSize.x, Input.ViewportSize.y}, Input.bHovered && !bBlocked);
			if (!Hovered.IsNone() && Input.bLeftMouseDoubleClicked && !Input.bAlt && !Input.bWantTextInput)
				ViewportClient->ChangeBufferVisualizationMode(Hovered);
			return;
		}
		if (!ViewportClient->GetTransformGizmo().IsDragging() && Input.bHovered)
			ViewportClient->UpdateHoveredVisualizationWithView(Context.GetLevel(), SceneView, Input.MousePosition);
		else if (!Input.bHovered)
			ViewportClient->UpdateHoveredVisualization(nullptr, {}, {});
		Input.bRequestSelection = Input.bHovered && Input.bLeftMousePressed && !Input.bAlt && !Input.bWantTextInput && !bBlocked;
		if (Input.bRequestSelection && bImmediate) ImGui::SetWindowFocus();
		EditModeManager.Tick(LevelEditor, *ViewportClient, SceneView, Input, Transactions);
		if (bRouteAltPress) ViewportClient->Update(Context.GetLevel(), nullptr, Input);
		if (ViewportClient->GetTransformGizmo().IsDragging())
		{
			Input.bLeftMousePressed = false;
			Input.bMiddleMousePressed = false;
			Input.bRightMousePressed = false;
			Input.bMiddleMouseDown = false;
			Input.bRightMouseDown = false;
			Input.MouseWheel = 0.0f;
		}
		ViewportClient->SetSelectedActors(Context.GetSelectedActors(), Context.GetPrimarySelectedActor());
		ViewportClient->SetSelectedComponent(Context.GetSelectedComponent(), Context.ElementSelection.GetElements());
	}

	auto FSceneViewportPanel::UpdateViewportSize() -> void
	{
		ImVec2 AvailableSize = ImGui::GetContentRegionAvail();
		AvailableSize.x = FMath::Max(8.0f, AvailableSize.x);
		AvailableSize.y = FMath::Max(8.0f, AvailableSize.y);
		if (ViewportWidget != nullptr)
		{
			ViewportWidget->SetDesiredSize({AvailableSize.x, AvailableSize.y});
		}
	}
} // namespace Durin::LevelEditor
