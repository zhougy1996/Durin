#include "Panels/SceneViewportPanel.h"

#include "BufferVisualizationData.h"
#include "BufferVisualizationLayout.h"
#include "Profiling/Profiling.h"

#include "Components/CameraComponent.h"
#include "AssetRegistry/Catalog.h"
#include "Editor/EditorEngine.h"
#include "Transactions/Transaction.h"
#include "Engine/Engine.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Workspace/LevelEditorContext.h"
#include "Workspace/LevelEditorCommands.h"
#include "Math/Operations.h"
#include "Math/Vector.h"
#include "Client/SceneViewport.h"
#include "Application/MonaApplication.h"
#include "SceneViewProjection.h"
#include "Viewport/LevelEditorViewportClient.h"
#include "Viewport/CameraPreviewViewportClient.h"
#include "Viewport/ViewportCameraTransform.h"
#include "Viewport/ViewportPresentation.h"
#include "Viewport/ViewportRenderOptions.h"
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
		ViewportWidget = std::make_shared<MLevelViewport>();
		SceneViewport = FSceneViewport::CreateOffscreen(ViewportClient.get());
		ViewportWidget->SetDisplaySource(SceneViewport);
		if (EditorOwner.Get() != nullptr)
		{
			EditorOwner.Get()->SetMainSceneViewport(SceneViewport);
		}

		CameraPreviewViewportClient = std::make_unique<FCameraPreviewViewportClient>();
		CameraPreviewViewportWidget = std::make_shared<MCameraPreview>();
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
		if (!ViewportWidget || !ViewportWidget->IsMounted() || ViewportClient == nullptr || SceneViewport == nullptr || Context.GetLevel() == nullptr || Context.IsReadOnly()) return;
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

	auto FSceneViewportPanel::Content() -> std::shared_ptr<MWidget>
	{
		if (!Pane)
		{
			Pane = std::make_shared<MLevelViewportPane>();
			Pane->Build(ViewportWidget, CameraPreviewViewportWidget, ViewportClient->GetCommands(), ViewportClient->GetGizmoActions(), RenderOptionsView);
		}
		return Pane;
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

	auto FSceneViewportPanel::InvalidatePresentation() -> void
	{
		for (const auto& View : {SceneViewport, CameraPreviewSceneViewport})
			View->SetSceneGeneration(View->GetSceneGeneration());
	}

	auto FSceneViewportPanel::Focus() -> void
	{
		if (ViewportWidget->IsMounted()) ViewportWidget->RequestFocus();
	}

	auto FSceneViewportPanel::Tick(FLevelEditorContext& Context) -> void
	{
		auto* Editor = Context.EditorHost;
		if (!Editor || !Pane) return;
		std::shared_ptr<MWidget> Parent = ViewportWidget;
		while (Parent && !Parent->IsWindow()) Parent = Parent->GetParent();
		auto Window = std::dynamic_pointer_cast<MWindow>(Parent);
		const bool Presented = Window && ViewportWidget->IsMounted() && !Window->IsMinimized()
			&& !ViewportWidget->IsEffectivelyCollapsed();
		if (!Presented && !DisplayWindow) return;
		const bool Visible = Presented && Context.GetLevel();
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
		Pane->ContextMenu.Refresh(Context, Visible && !Editor->IsPlaying());
		if (Pane->TakeStatisticsToggle() && Visible) bShowStatistics = !bShowStatistics;
		if (Pane->TakeDetailsRequest() && Visible && OpenRenderingDiagnostics) OpenRenderingDiagnostics();
		if (Pane->ShowStatistics(Visible && bShowStatistics))
		{
			const auto Snapshot = RequestRenderStatisticsSnapshot();
			Pane->UpdateStatistics(Snapshot.bAvailable ? &Snapshot.Statistics : nullptr, GetStableEditorFrameTimeMilliseconds());
		}
		if (!Visible)
		{
			Pane->Refresh(false, Context.GetLevel() ? "" : "Open a level to start editing", 0, false);
			Pane->SetCamera({}, 0);
			Pane->GetBuffers().SetCollapsed(true);
			ViewportWidget->SetPlayState(MLevelViewport::EPlayState::Editing);
			if (DisplayWindow) CancelTransform();
			DisplayWindow.reset();
			ViewportWidget->Reset();
			ViewportClient->ResetNavigation();
			CameraPreviewViewportClient->SetCamera(nullptr);
			if (!Editor->IsPlayingInNewWindow()) Editor->UpdateEmbeddedPlayMouseTarget(nullptr, false, false);
			return;
		}
		if (!DisplayWindow || DisplayWindow->lock() != Window)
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
		Input.bFocused &= Window->GetNativeWindow()->IsFocused();
		const auto Size = ViewportWidget->GetArrangedGeometry().GetLocalSize();
		UpdateCameraPreview(Context);
		auto* Camera = CameraPreviewViewportClient->GetCamera();
		const float Aspect = Camera && Size.y > 0 ? Camera->ResolveAspectRatio(Size.x / Size.y) : 0;
		Pane->SetCamera(Camera && Camera->GetOwner() ? Camera->GetOwner()->GetActorLabel() : "Camera Preview", Aspect);
		using EPlayState = MLevelViewport::EPlayState;
		ViewportWidget->SetPlayState(!Editor->IsPlaying() ? EPlayState::Editing :
			Editor->IsPlaySessionPaused() ? EPlayState::Paused : EPlayState::Running);
		Pane->Refresh(!Context.IsReadOnly(), Editor->IsPlaying() ? (Editor->IsPlaySessionPaused() ? "Paused" :
			Editor->IsPlayingInNewWindow() ? "Playing in new window" : "Playing") :
			ViewportClient->IsFlyNavigating() ? std::format("Fly speed  {:.2f} units/s", ViewportClient->GetMovementSpeed()) :
			!ViewportClient->GetPartitionLabel().empty() ? ViewportClient->GetPartitionLabel() :
			std::format("{} x {}", int(Input.ViewportSize.x), int(Input.ViewportSize.y)),
			GetStableEditorFramesPerSecond());
		if (Context.IsReadOnly())
		{
			Pane->GetBuffers().SetCollapsed(true);
			if (!Editor->IsPlayingInNewWindow())
				Editor->UpdateEmbeddedPlayMouseTarget(Window->GetNativeWindow(), Input.bFocused,
					Input.bHovered && Input.bLeftMousePressed);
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
		ApplyInput(Context, std::move(Input));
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

	auto FSceneViewportPanel::ApplyInput(FLevelEditorContext& Context, FLevelEditorViewportInput Input) -> void
	{
		DTransactor* Transactions = Context.EditorHost != nullptr ? Context.EditorHost->GetTransactor() : nullptr;
		const auto MenuPoint = ViewportWidget->TakeContextClick();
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
		const auto Hovered = Pane->GetBuffers().Update(*ViewportClient, Display, Position, Input.bHovered);
		if (bInspect)
		{
			const auto& Settings = ViewportClient->GetViewSettings();
			const FIntPoint Mouse{int32(Position.x), int32(Position.y)};
			if (bOverview)
			{
				const auto& Slots = GetBufferVisualizationData().GetOverviewMaterials();
				for (size_t I = 0; I < Slots.size(); ++I)
				{
					if (Slots[I].IsNone()) continue;
					const auto Tile = GetBufferVisualizationTileRect({0, 0, ViewWidth, ViewHeight}, I);
					const auto Label = Pane->GetBuffers().LabelHeight(I);
					if (auto Pixel = GetBufferVisualizationPixel(Tile, SceneView.ViewRect, Mouse, 2, Label <= Tile.Height ? Label : 0))
						ViewportClient->InspectBuffer(Slots[I], *Pixel);
				}
			}
			else if (auto Pixel = GetBufferVisualizationPixel(SceneView.ViewRect, SceneView.ViewRect, Mouse))
				ViewportClient->InspectBuffer(Settings.CurrentBufferVisualizationMode, *Pixel);
		}
		if (bOverview)
		{
			if (!Hovered.IsNone() && Input.bLeftMouseDoubleClicked && !Input.bAlt && !Input.bWantTextInput)
				ViewportClient->ChangeBufferVisualizationMode(Hovered);
			return;
		}
		if (MenuPoint && Input.bFocused && !ViewportClient->GetTransformGizmo().IsDragging())
		{
			const auto Geometry = ViewportWidget->GetArrangedGeometry();
			const auto Pixel = Geometry.SurfaceToPixels(Geometry.SurfaceToLocal(*MenuPoint));
			Pane->ContextMenu.Open(Context, ViewportClient->GetCommands(), ViewportWidget, *MenuPoint,
				ViewportClient->PickViewport(Context.GetLevel(), SceneView, Pixel));
			return;
		}
		if (!ViewportClient->GetTransformGizmo().IsDragging() && Input.bHovered)
			ViewportClient->UpdateHoveredVisualizationWithView(Context.GetLevel(), SceneView, Input.MousePosition);
		else if (!Input.bHovered)
			ViewportClient->UpdateHoveredVisualization(nullptr, {}, {});
		Input.bRequestSelection = Input.bHovered && Input.bLeftMousePressed && !Input.bAlt && !Input.bWantTextInput;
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
} // namespace Durin::LevelEditor
