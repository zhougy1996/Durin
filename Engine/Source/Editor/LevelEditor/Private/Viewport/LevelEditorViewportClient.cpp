#include "BufferVisualizationData.h"
#include "Misc/Paths.h"
#include "Viewport/LevelEditorViewportClient.h"
#include "DObject/ObjectLifecycle.h"
#include "Viewport/ViewportPickingService.h"
#include "Viewport/EditorPrimitiveDrawing.h"
#include "EditorStyle.h"

#include "Editor/EditorEngine.h"
#include "Transactions/Transactor.h"
#include "Transactions/Transaction.h"
#include "Workspace/LevelEditorCommands.h"
#include "EditorModeManager.h"
#include "Collision/CollisionTypes.h"
#include "Components/ActorComponent.h"
#include "Components/SceneComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Math/Operations.h"
#include "IRendererModule.h"
#include "Client/SceneViewport.h"
#include "SceneViewExtension.h"
#include "SceneView.h"
#include "SceneViewProjection.h"
#include "Math/Box.h"

namespace Durin::LevelEditor
{
	namespace
	{
		constexpr float LookSensitivity = 0.15f;
		constexpr float OrbitSensitivity = 0.2f;
		constexpr float PanSensitivity = 0.01f;
		constexpr float DollySensitivity = 0.01f;
		constexpr FReal WheelMoveStep = 1.25;
		constexpr float SpeedWheelScale = 1.2f;
		constexpr float MinMovementSpeed = 0.05f;
		constexpr float MaxMovementSpeed = 10000.0f;
		constexpr float ShiftSpeedMultiplier = 4.0f;
		constexpr float FocusDistance = 5.0f;
		constexpr float MaxNavigationDeltaSeconds = 1.0f / 30.0f;
		constexpr float MovementSmoothingRate = 24.0f;
		constexpr uint32 CollisionCircleSegments = 24;
		constexpr FVector4f CollisionBodyColor{0.1f, 0.85f, 0.35f, 0.9f};
		constexpr FVector4f CollisionHitColor{1.0f, 0.25f, 0.1f, 1.0f};

		auto FilterLookDelta(FVector2f& Pending, FVector2f Delta, float Seconds) -> FVector2f
		{
			const FVector2f Total = Pending + Delta;
			if (Seconds <= 0.f)
			{
				Pending = {};
				return Total;
			}

			// Integrate a uniform mouse delta over the frame. Bound the lag on fast turns.
			constexpr float ResponseSeconds = .016f;
			constexpr float MaxLagPixels = 1.5f;
			const float Interval = Seconds / ResponseSeconds;
			const float Weight = -std::expm1(-Interval);
			Pending = Pending * (1.f - Weight) + Delta * (Weight / Interval);
			const float LengthSquared = Math::LengthSquared(Pending);
			if (LengthSquared > MaxLagPixels * MaxLagPixels)
				Pending *= MaxLagPixels / std::sqrt(LengthSquared);
			return Total - Pending;
		}

		auto IntegrateFlyMovement(FVector3& Velocity, const FVector3& TargetVelocity, float DeltaSeconds) -> FVector3
		{
			if (DeltaSeconds <= 0.0f) return FVector3(0.0);
			const FReal Decay = std::exp(-MovementSmoothingRate * DeltaSeconds);
			const FVector3 Difference = Velocity - TargetVelocity;
			Velocity = TargetVelocity + Difference * Decay;
			return TargetVelocity * FReal(DeltaSeconds) + Difference * ((1 - Decay) / MovementSmoothingRate);
		}

		auto TransformCollisionPoint(const FMatrix& Transform, const FVector3& Point) -> FVector3
		{
			return FVector3(Transform * FVector4(Point, 1.0));
		}

		auto AddCollisionLine(FSceneView& View, const FMatrix& Transform, const FVector3& Start, const FVector3& End) -> void
		{
			SubmitXRayVisibleLine(View,
				TransformCollisionPoint(Transform, Start),
				TransformCollisionPoint(Transform, End),
				CollisionBodyColor, {.WidthPixels = 1.5f});
		}

		template<typename PointFactory>
		auto AddCollisionLoop(FSceneView& View, const FMatrix& Transform, PointFactory&& MakePoint) -> void
		{
			for (uint32 Segment = 0; Segment < CollisionCircleSegments; ++Segment)
			{
				const double StartAngle = Math::TwoPi<double>() * static_cast<double>(Segment) / CollisionCircleSegments;
				const double EndAngle = Math::TwoPi<double>() * static_cast<double>(Segment + 1) / CollisionCircleSegments;
				AddCollisionLine(View, Transform, MakePoint(StartAngle), MakePoint(EndAngle));
			}
		}

		auto AppendCollisionDebug(FSceneView& View, DLevel* Level) -> void
		{
			DWorld* World = Level ? Level->GetWorld() : nullptr;
			if (!World || !World->IsCollisionDebugDrawEnabled()) return;
			const FCollisionDebugSnapshot Snapshot = World->CaptureCollisionDebugSnapshot();
			for (const FCollisionDebugBody& Body : Snapshot.Bodies)
			{
				const FMatrix Transform = Body.Transform.ToMatrix();
				for (const std::array<FVector3, 3>& Triangle : Body.TriangleSample)
				{
					AddCollisionLine(View, Transform, Triangle[0], Triangle[1]);
					AddCollisionLine(View, Transform, Triangle[1], Triangle[2]);
					AddCollisionLine(View, Transform, Triangle[2], Triangle[0]);
				}
				if (!Body.bHasPrimitiveShape) continue;
				switch (Body.Shape.GetType())
				{
				case ECollisionShapeType::Box:
					SubmitXRayVisibleWireBox(View,
						Transform
							* Math::ScaleMatrix(Body.Shape.GetBoxHalfExtent() * 2.0),
						CollisionBodyColor);
					break;
				case ECollisionShapeType::Sphere:
				{
					const double Radius = Body.Shape.GetSphereRadius();
					AddCollisionLoop(View, Transform, [Radius](double Angle) { return FVector3(std::cos(Angle) * Radius, std::sin(Angle) * Radius, 0.0); });
					AddCollisionLoop(View, Transform, [Radius](double Angle) { return FVector3(std::cos(Angle) * Radius, 0.0, std::sin(Angle) * Radius); });
					AddCollisionLoop(View, Transform, [Radius](double Angle) { return FVector3(0.0, std::cos(Angle) * Radius, std::sin(Angle) * Radius); });
					break;
				}
				case ECollisionShapeType::Capsule:
				{
					const double Radius = Body.Shape.GetCapsuleRadius();
					const double CylinderHalfHeight = Body.Shape.GetCapsuleHalfHeight() - Radius;
					for (double Z : {-CylinderHalfHeight, CylinderHalfHeight})
						AddCollisionLoop(View, Transform, [Radius, Z](double Angle) { return FVector3(std::cos(Angle) * Radius, std::sin(Angle) * Radius, Z); });
					for (uint32 Axis = 0; Axis < 2; ++Axis)
					{
						AddCollisionLoop(View, Transform, [=](double Angle) {
							const double Horizontal = std::cos(Angle) * Radius;
							const double SinAngle = std::sin(Angle);
							const double Z = SinAngle * Radius + (SinAngle >= 0.0 ? CylinderHalfHeight : -CylinderHalfHeight);
							return Axis == 0 ? FVector3(Horizontal, 0.0, Z) : FVector3(0.0, Horizontal, Z);
						});
					}
					break;
				}
				}
			}
			if (Snapshot.LastBlockingHit)
			{
				const FHitResult& Hit = *Snapshot.LastBlockingHit;
				SubmitXRayVisibleLine(View, Hit.ImpactPoint,
					Hit.ImpactPoint + Hit.ImpactNormal, CollisionHitColor,
					{.WidthPixels = 3.0f});
			}
		}

	} // namespace

	// The queued family can outlive its viewport client. Only game-thread setup touches the client.
	class FLevelEditorViewportClient::FOverlayExtension final : public ISceneViewExtension
	{
	public:
		explicit FOverlayExtension(const FLevelEditorViewportClient& InClient) : Client(&InClient) {}

		auto IsActiveThisFrame(const FSceneViewExtensionContext& Context) const -> bool override
		{
			if (!Client || !Context.Viewport || Context.Viewport->GetViewportClient() != Client) return false;
			const auto* Editor = Client->EditorOwner.Get();
			return !Editor || !Editor->IsPlaying();
		}

		void SetupView(const FSceneViewFamily&, FSceneView& View) override
		{
			if (Client) Client->AppendEditorOverlays(View);
		}

		const FLevelEditorViewportClient* Client;
	};

	FLevelEditorViewportClient::FLevelEditorViewportClient()
		: PickingService(std::make_unique<FViewportPickingService>([this] { VisualizationLevel = nullptr; }))
	{
		TransformGizmo.Reset(NewObject<DCombinedTransformGizmo>());
		TransformGizmo->Setup();
		OverlayExtension = FSceneViewExtensions::NewExtension<FOverlayExtension>(*this);
	}

	void FLevelEditorViewportClient::EndModeTransform(const DEdMode& Mode, const ILevelEditor& Editor, bool bDeactivating)
	{
		if (!TransformGizmo->IsDragging()) return;
		if (bDeactivating) TransformGizmo->CancelUpdate();
		else TransformGizmo->EndDrag(Mode.GetGizmoTargets(Editor));
		if (TransformGizmo->IsDragging()) throw std::runtime_error("Unable to end the transform gesture.");
	}

	FLevelEditorViewportClient::~FLevelEditorViewportClient()
	{
		CancelBufferCapture();
		OverlayExtension->Client = nullptr;
		FSceneViewExtensions::UnregisterExtension(OverlayExtension);
		TransformGizmo->Shutdown();
	}
	auto FLevelEditorViewportClient::BindCommands(const std::shared_ptr<const FLevelEditorCommands>& InCommands) -> void
	{
		Commands = InCommands;
		GizmoActions.reset();
		if (!InCommands) return;
		GizmoActions = std::make_shared<FMonaUICommandList>();
		const TWeakObjectPtr<DCombinedTransformGizmo> Target(TransformGizmo.Get());
		auto Bind = [&](const FMonaUICommand& Command, ETransformGizmoMode Mode) {
			GizmoActions->MapAction(Command, {
				.Execute = [Target, Mode] { if (auto* Gizmo = Target.Get()) Gizmo->SetMode(Mode); },
				.CanExecute = [Target] {
					auto* Gizmo = Target.Get();
					return !GUndo && Gizmo && !Gizmo->IsDragging();
				},
				.IsChecked = [Target, Mode] {
					auto* Gizmo = Target.Get();
					return Gizmo && Gizmo->GetMode() == Mode;
				}});
		};
		Bind(InCommands->Translate, ETransformGizmoMode::Translate);
		Bind(InCommands->Rotate, ETransformGizmoMode::Rotate);
		Bind(InCommands->Scale, ETransformGizmoMode::Scale);
	}

	auto FLevelEditorViewportClient::TryGizmoCommand(const FMonaUICommand& Command) -> bool
	{
		return GizmoActions && GizmoActions->TryExecuteAction(Command);
	}

	auto FLevelEditorViewportClient::SetEditorOwner(DEditorEngine* Editor) -> void { EditorOwner = Editor; }

	auto FLevelEditorViewportClient::CalcSceneViewInitOptions(uint32 Width, uint32 Height, FSceneViewInitOptions& OutView) const -> bool
	{
		if (!FillCameraOptions(Width, Height, OutView)) return false;
		if (const auto* Editor = EditorOwner.Get()) OutView.PostProcessWorld = Editor->GetEditorWorld();
		if (OutView.UnconstrainedViewRect == FSceneViewRect{}) OutView.UnconstrainedViewRect = {0, 0, Width, Height};
		return true;
	}

	auto FLevelEditorViewportClient::BuildViewMatrices(uint32 Width, uint32 Height, FSceneView& OutView) const -> bool
	{
		FSceneViewFamily Family;
		FSceneViewInitOptions Options(Family);
		if (!FillCameraOptions(Width, Height, Options)) return false;
		OutView = FSceneView(std::move(Options));
		OutView.SetViewRectangle({0, 0, Width, Height});
		return true;
	}

	auto FLevelEditorViewportClient::FillCameraOptions(uint32 Width, uint32 Height, FSceneViewInitOptions& OutView) const -> bool
	{
		if ((EditorOwner.Get() && EditorOwner.Get()->IsPlaying()) || Width == 0 || Height == 0) return false;
		const float AspectRatio = Height > 0 ? static_cast<float>(Width) / static_cast<float>(Height) : 1.0f;
		OutView.ViewMatrix = CameraTransform.GetViewMatrix();
		if (!SceneViewProjection::BuildPerspectiveProjection(FieldOfViewDegrees,
			AspectRatio, NearClip, FarClip, OutView.ProjectionMatrix)) return false;
		OutView.ViewLocation = CameraTransform.GetLocation();
		OutView.NearClipDistance = NearClip;
		OutView.FarClipDistance = FarClip;
		OutView.ViewFadeStart = ViewFadeStart;
		OutView.ViewRenderDistance = ViewRenderDistance;
		const auto& Style = FEditorStyle::Get().GetVisuals();
		const auto& GridColor = Style.ViewportText;
		const auto& AxisXColor = Style.AxisX;
		const auto& AxisYColor = Style.AxisY;
		OutView.EditorGrid = {
			.bVisible = bShowGrid,
			.Height = 0.0,
			.FadeDistance = static_cast<float>(OutView.ViewRenderDistance),
			.MinorColor = {GridColor.x, GridColor.y, GridColor.z, GridColor.w * 0.14f},
			.MajorColor = {GridColor.x, GridColor.y, GridColor.z, GridColor.w * 0.32f},
			.AxisXColor = {AxisXColor.x, AxisXColor.y, AxisXColor.z, AxisXColor.w * 0.82f},
			.AxisYColor = {AxisYColor.x, AxisYColor.y, AxisYColor.z, AxisYColor.w * 0.82f},
		};
		return true;
	}

	auto FLevelEditorViewportClient::ChangeBufferVisualizationMode(FName Name) -> bool
	{
		auto Settings = GetViewSettings();
		auto& Data = GetBufferVisualizationData();
		if (!Data.Initialize() || !Data.SetVisualizationTarget(Settings, Name.ToString())) return false;
		CancelBufferCapture();
		SetViewSettings(Settings);
		return true;
	}

	auto FLevelEditorViewportClient::IsBufferVisualizationModeSelected(FName Name) const -> bool
	{
		const auto& Settings = GetViewSettings();
		if (!Settings.bVisualizeBuffer) return false;
		if (Name.IsNone()) return Settings.CurrentBufferVisualizationMode.IsNone();
		const auto* Entry = GetBufferVisualizationData().GetRecord(Name);
		return Entry && Entry->Name == Settings.CurrentBufferVisualizationMode;
	}

	auto FLevelEditorViewportClient::GetCurrentBufferVisualizationModeDisplayName() const -> std::string_view
	{
		const auto& Settings = GetViewSettings();
		return Settings.bVisualizeBuffer
			? GetBufferVisualizationData().GetMaterialDisplayName(Settings.CurrentBufferVisualizationMode)
			: std::string_view{};
	}

	void FLevelEditorViewportClient::ExportBuffers(EBufferCaptureOutput Output)
	{
		if (PendingCapture) return;
		FBufferCaptureRequest Request;
		Request.Output = Output;
		Request.Directory = std::filesystem::path(FPaths::LaunchSavedDir()) / "BufferVisualization";
		const auto Name = GetViewSettings().CurrentBufferVisualizationMode;
		if (!Name.IsNone()) Request.Targets.push_back(Name);
		else
			for (auto Slot : GetBufferVisualizationData().GetOverviewMaterials())
				if (!Slot.IsNone()) Request.Targets.push_back(Slot);
		PendingCapture = std::make_shared<FBufferVisualizationCapture>(std::move(Request));
		CaptureStatus = "Exporting buffers...";
	}

	auto FLevelEditorViewportClient::InspectBuffer(FName Name, FIntPoint Pixel) -> std::shared_ptr<FBufferVisualizationCapture>
	{
		if (PendingCapture) return {};
		if (const auto* Entry = GetBufferVisualizationData().GetRecord(Name))
			Name = Entry->InspectionTarget;
		PendingCapture = std::make_shared<FBufferVisualizationCapture>(FBufferCaptureRequest{.Targets = {Name}, .Pixel = Pixel});
		CaptureStatus = "Reading pixel...";
		return PendingCapture;
	}

	void FLevelEditorViewportClient::CancelBufferCapture()
	{
		if (PendingCapture) PendingCapture->Cancel();
		PendingCapture.reset();
		CaptureStatus.clear();
	}

	void FLevelEditorViewportClient::UpdateBufferCapture(uint32 Width, uint32 Height)
	{
		const FIntPoint Extent{int32(Width), int32(Height)};
		if ((CaptureExtent.x && Extent != CaptureExtent) || !GetViewSettings().bVisualizeBuffer)
			CancelBufferCapture();
		CaptureExtent = Extent;
		if (!PendingCapture) return;
		const auto State = PendingCapture->GetState();
		if (State == EBufferCaptureState::Requested || State == EBufferCaptureState::Processing)
			return;
		const auto& Request = PendingCapture->Request;
		const auto& Result = PendingCapture->GetResult();
		if (State == EBufferCaptureState::Failed) CaptureStatus = Result.Error;
		else if (State == EBufferCaptureState::Canceled) CaptureStatus = "Capture canceled";
		else if (!Request.Pixel)
			CaptureStatus = std::format("Frame {} | {} buffers saved to {}", Result.Frame, Result.Images.size(), Request.Directory.string());
		else
		{
			const auto& Image = Result.Images.front();
			FVector4f Value;
			std::memcpy(&Value, Image.Pixels.data(), sizeof(Value));
			const auto* Entry = GetBufferVisualizationData().GetRecord(Image.Name);
			if (Entry) Value = Entry->DecodePixel(Value);
			const auto Text = Entry && !Entry->Units.empty()
				? std::format("{:.6g}, {:.6g}, {:.6g} {}", Value.x, Value.y, Value.z, Entry->Units)
				: std::format("{:.6g}, {:.6g}, {:.6g}, {:.6g} RGBA", Value.x, Value.y, Value.z, Value.w);
			const auto Range = GetViewSettings().BufferVisualizationRange;
			CaptureStatus = std::format("{} ({}, {}) | {} | display [{:g}, {:g}] | frame {}",
				Image.Name.ToString(), Request.Pixel->x, Request.Pixel->y, Text, Range.x, Range.y, Result.Frame);
		}
		PendingCapture.reset();
	}

	void FLevelEditorViewportClient::ExitBufferVisualization()
	{
		auto Settings = GetViewSettings();
		CancelBufferCapture();
		Settings.bVisualizeBuffer = false;
		Settings.CurrentBufferVisualizationMode = {};
		SetViewSettings(Settings);
	}

	auto FLevelEditorViewportClient::ResolveViewportExtent(const FVector2f& ViewportSize, uint32& OutWidth, uint32& OutHeight) -> bool
	{
		if (ViewportSize.x <= 0.0f || ViewportSize.y <= 0.0f) return false;
		OutWidth = static_cast<uint32>(FMath::Max(8, FMath::CeilToInt(ViewportSize.x)));
		OutHeight = static_cast<uint32>(FMath::Max(8, FMath::CeilToInt(ViewportSize.y)));
		return true;
	}

	auto FLevelEditorViewportClient::CalcSceneViewFamily(uint32 Width, uint32 Height, const FSceneViewport* Viewport, FSceneViewFamily& Family) const -> bool
	{
		if (!FViewportClient::CalcSceneViewFamily(Width, Height, Viewport, Family)) return false;
		Family.Options.bEnableGPUCulling = bGPUInstanceCulling;
		if (Viewport && PendingCapture && PendingCapture->GetState() == EBufferCaptureState::Requested)
			Family.GetViews().back().Settings.BufferCapture = PendingCapture;
		// Standalone camera queries have no viewport submission or extension selection.
		if (!Viewport) AppendEditorOverlays(Family.GetViews().back());
		return true;
	}

	auto FLevelEditorViewportClient::AppendEditorOverlays(FSceneView& View) const -> void
	{
		if (View.Settings.bVisualizeBuffer) return;
		View.SetViewRectangle(View.UnconstrainedViewRect);
		CollectVisualizations(CurrentLevel, View);
		AppendCollisionDebug(View, CurrentLevel);
		AppendSelectionBounds(View);
		if (bShowPartitionPreview) PartitionPreview.Draw(View);
		Visualizations.AppendToView(View, HoveredVisualization.Actor ? &HoveredVisualization : nullptr);
		TransformGizmo->AppendOverlayPrimitives(View);
	}

	auto FLevelEditorViewportClient::CollectVisualizations(DLevel* Level, const FSceneView& View) const -> void
	{
		Visualizations = {};
		PopulateEditorOverlays(Level, View, Visualizations);
		VisualizationLevel = Level;
		VisualizationRect = View.ViewRect;
		VisualizationProjection = View.ViewProjectionMatrix;
	}

	auto FLevelEditorViewportClient::GetInteractionVisualizations(DLevel* Level, const FSceneView& View) const -> const FEditorVisualizationCollector&
	{
		if (VisualizationLevel.Get() != Level || VisualizationRect != View.ViewRect || VisualizationProjection != View.ViewProjectionMatrix)
			CollectVisualizations(Level, View);
		return Visualizations;
	}

	auto FLevelEditorViewportClient::PopulateEditorOverlays(DLevel* Level, const FSceneView& View, FEditorVisualizationCollector& Collector) const -> void
	{
		if (!Level) return;
		const auto& Registry = FLevelEditorCustomizationRegistry::Get();
		for (const TObjectPtr<AActor>& ActorPtr : Level->GetActors())
		{
			AActor* Actor = ActorPtr.Get();
			if (!Actor || Actor->IsHidden()) continue;
			const bool bSelected = std::ranges::any_of(SelectedActors, [Actor](const TObjectPtr<AActor>& Entry) { return Entry.Get() == Actor; });
			const bool bPrimarySelection = PrimarySelectedActor.Get() == Actor;
			const FEditorVisualizationContext ActorContext{
				.View = View,
				.Level = Level,
				.bSelected = bSelected,
				.bPrimarySelection = bPrimarySelection,
			};
			if (const std::shared_ptr<IActorEditorVisualizer> Visualizer = Registry.FindActorVisualizer(Actor->GetClass()))
				Visualizer->DrawVisualization(Actor, ActorContext, Collector);
			for (const TObjectPtr<DActorComponent>& ComponentPtr : Actor->GetComponents())
			{
				DActorComponent* Component = ComponentPtr.Get();
				if (!Component) continue;
				const std::shared_ptr<IComponentEditorVisualizer> Visualizer = Registry.FindComponentVisualizer(Component->GetClass());
				if (!Visualizer) continue;
				const FEditorVisualizationContext Context{
					.View = View,
					.Level = Level,
					.bSelected = bSelected,
					.bPrimarySelection = bPrimarySelection,
					.bComponentSelected = SelectedComponent.Get() == Component,
					.SelectedSubElements = SelectedComponent.Get() == Component ? std::span<const FEditorSubElementSelection>(SelectedSubElements) : std::span<const FEditorSubElementSelection>{},
				};
				Visualizer->DrawVisualization(Component, Context, Collector);
			}
		}
	}

	auto FLevelEditorViewportClient::SetSelectedComponent(DActorComponent* Component, const std::vector<FEditorSubElementSelection>& Elements) -> void
	{
		if (SelectedComponent.Get() == Component && SelectedSubElements == Elements) return;
		PickingService->InvalidateHitProxies();
		SelectedComponent = Component;
		SelectedSubElements = Elements;
	}

	auto FLevelEditorViewportClient::SetSelectedActors(const std::vector<TObjectPtr<AActor>>& Actors, AActor* PrimaryActor) -> void
	{
		if (SelectedActors == Actors && PrimarySelectedActor.Get() == PrimaryActor) return;
		PickingService->InvalidateHitProxies();
		PartitionPreview = {};
		PreviewTransaction.reset();
		SelectedActors = Actors;
		PrimarySelectedActor = PrimaryActor;
	}

	void FLevelEditorViewportClient::UpdatePartitionPreview()
	{
		const auto* World = CurrentLevel ? CurrentLevel->GetWorld() : nullptr;
		const auto* Editor = EditorOwner.Get();
		const auto* History = Editor ? Editor->GetTransactor() : nullptr;
		// Avoid serializing the map every frame or inspecting an unfinished edit during a drag.
		if (!bShowPartitionPreview || SelectedActors.empty() || !World || !World->GetWorldPartition()
			|| (History && History->IsActive()))
		{
			PartitionPreview = {};
			PreviewTransaction.reset();
			return;
		}
		const size_t Cursor = History ? History->GetQueueLength() - History->GetUndoCount() : 0;
		const auto* Last = Cursor ? History->GetTransaction(Cursor - 1) : nullptr;
		const auto Id = Last ? Last->GetId() : 0;
		if (PreviewTransaction == Id) return;
		PartitionPreview = FWorldPartitionPreview::Build(*World, SelectedActors);
		PreviewTransaction = Id;
	}

	auto FLevelEditorViewportClient::FocusActor(const AActor* Actor) -> void
	{
		if (Actor == nullptr) return;
		if (const DSceneComponent* RootComponent = Actor->GetRootComponent())
		{
			CameraTransform.Focus(RootComponent->GetWorldLocation(), FocusDistance);
		}
	}

	auto FLevelEditorViewportClient::FocusLocation(const FVector3& WorldLocation) -> void
	{
		CameraTransform.Focus(WorldLocation, FocusDistance);
	}

	auto FLevelEditorViewportClient::SetGridVisible(bool bVisible) -> void
	{
		if (bShowGrid == bVisible) return;
		bShowGrid = bVisible;
	}

	auto FLevelEditorViewportClient::SetClipDistances(float InNearClip,
		float InFarClip) -> void
	{
		if (!std::isfinite(InNearClip) || !std::isfinite(InFarClip)) return;
		double ClampedNear = 0.0;
		double ClampedFar = 0.0;
		SceneViewProjection::ClampPerspectiveClipRange(InNearClip, InFarClip, ClampedNear, ClampedFar);
		NearClip = static_cast<float>(ClampedNear);
		FarClip = static_cast<float>(ClampedFar);
		SetViewDistance(ViewFadeStart, ViewRenderDistance);
	}

	auto FLevelEditorViewportClient::SetViewDistance(float InFadeStart,
		float InRenderDistance) -> void
	{
		if (!std::isfinite(InFadeStart) || !std::isfinite(InRenderDistance)) return;
		double ClampedFadeStart = 0.0;
		double ClampedRenderDistance = 0.0;
		SceneViewProjection::ClampViewDistances(FarClip, InFadeStart, InRenderDistance,
			ClampedFadeStart, ClampedRenderDistance);
		ViewRenderDistance = static_cast<float>(ClampedRenderDistance);
		ViewFadeStart = static_cast<float>(ClampedFadeStart);
	}

	auto FLevelEditorViewportClient::ResetViewDistances() -> void
	{
		NearClip = DefaultNearClip;
		FarClip = DefaultFarClip;
		ViewFadeStart = DefaultViewFadeStart;
		ViewRenderDistance = DefaultViewRenderDistance;
	}

	auto FLevelEditorViewportClient::SetMovementSpeed(float Speed) -> void
	{
		if (!std::isfinite(Speed)) return;
		MovementSpeed = std::clamp(Speed, MinMovementSpeed, MaxMovementSpeed);
	}

	auto FLevelEditorViewportClient::SetCameraPose(const FVector3& Location, const FQuat& Rotation) -> void
	{
		CameraTransform.SetFromTransform(Location, Rotation);
		ResetFlyMotion();
	}

	auto FLevelEditorViewportClient::SetCameraLocation(const FVector3& WorldLocation) -> void
	{
		if (!Math::IsFinite(WorldLocation)) return;
		FLevelViewportCameraState State = CameraTransform.GetState();
		const FVector3 Delta = WorldLocation - State.Location;
		State.Location = WorldLocation;
		State.OrbitPivot += Delta;
		CameraTransform.SetState(State);
		ResetFlyMotion();
	}

	auto FLevelEditorViewportClient::MoveCameraLocal(const FVector3& LocalDelta) -> void
	{
		if (!Math::IsFinite(LocalDelta)) return;
		CameraTransform.MoveLocal(LocalDelta);
		ResetFlyMotion();
	}

	auto FLevelEditorViewportClient::AppendSelectionBounds(FSceneView& View) const -> void
	{
		const auto& Style = FEditorStyle::Get().GetVisuals();
		for (const TObjectPtr<AActor>& ActorPtr : SelectedActors)
		{
			const AActor* Actor = ActorPtr.Get();
			if (Actor == nullptr || Actor->IsHidden()) continue;
			const bool bPrimary = Actor == PrimarySelectedActor.Get();
			const auto Color = bPrimary ? Style.SelectionPrimary : Style.SelectionSecondary;
			for (const TObjectPtr<DActorComponent>& ComponentPtr : Actor->GetComponents())
			{
				const auto* Component = Cast<DStaticMeshComponent>(ComponentPtr.Get());
				if (!Component) continue;
				const FBox Bounds = Component->GetLocalBounds();
				if (!Bounds.bIsValid) continue;
				const FVector3 Center = Bounds.GetCenter();
				const FVector3 Size = Bounds.Max - Bounds.Min;
				const FMatrix BoundsToLocal = Math::TranslationMatrix(Center) * Math::ScaleMatrix(Size);
				SubmitXRayVisibleWireBox(View,
					Component->GetRenderMatrix() * BoundsToLocal, Color);
			}
		}
	}

	auto FLevelEditorViewportClient::Update(DLevel* Level, AActor* SelectedActor, const FLevelEditorViewportInput& Input) -> void
	{
		if (Level != CurrentLevel) InitializeForLevel(Level);
		if (!Input.bFocused)
		{
			ResetNavigation();
			return;
		}

		// The image received the press. A fast drag can leave its bounds before the first sample.
		if (Input.bRightMousePressed) bRightMouseNavigation = true;
		if (Input.bLeftMousePressed && Input.bHovered && Input.bAlt && !TransformGizmo->IsDragging()) bOrbitNavigation = true;
		if (Input.bMiddleMousePressed && Input.bHovered) bPanNavigation = true;
		// Consume moves queued before button-up even when the entire drag fits in one frame.
		const bool FlyInput = bRightMouseNavigation && !Input.bAlt;
		if (!Input.bRightMouseDown) bRightMouseNavigation = false;
		bFlyNavigation = FlyInput && Input.bRightMouseDown;
		if (!Input.bLeftMouseDown || !Input.bAlt) bOrbitNavigation = false;
		if (!Input.bMiddleMouseDown) bPanNavigation = false;

		if (FlyInput)
		{
			const float DeltaSeconds = bFlyNavigation ? std::clamp(Input.DeltaSeconds, 0.0f, MaxNavigationDeltaSeconds) : 0.f;
			const auto Motion = FilterLookDelta(PendingLookPixels, Input.MouseDelta, DeltaSeconds);
			const FVector2f LookDelta{Motion.x * LookSensitivity, -Motion.y * LookSensitivity};
			if (Input.MouseWheel != 0.0f)
			{
				MovementSpeed = std::clamp(MovementSpeed * std::pow(SpeedWheelScale, Input.MouseWheel), MinMovementSpeed, MaxMovementSpeed);
			}
			FVector3 TargetMovementVelocity(0.0);
			if (!Input.bWantTextInput)
			{
				FVector3 Direction(0.0f);
				Direction.x = static_cast<float>(Input.bMoveForward) - static_cast<float>(Input.bMoveBackward);
				Direction.y = static_cast<float>(Input.bMoveRight) - static_cast<float>(Input.bMoveLeft);
				Direction.z = static_cast<float>(Input.bMoveUp) - static_cast<float>(Input.bMoveDown);
				if (Math::LengthSquared(Direction) > 0.0f)
				{
					Direction = Math::Normalize(Direction);
					const float Speed = MovementSpeed * (Input.bShift ? ShiftSpeedMultiplier : 1.0f);
					TargetMovementVelocity = Direction * static_cast<FReal>(Speed);
				}
			}
			const FVector3 MovementDelta = IntegrateFlyMovement(FlyMovementVelocity, TargetMovementVelocity, DeltaSeconds);
			CameraTransform.Rotate(LookDelta.x * 0.5f, LookDelta.y * 0.5f);
			CameraTransform.MoveLocal(MovementDelta);
			CameraTransform.Rotate(LookDelta.x * 0.5f, LookDelta.y * 0.5f);
		}
		else if (bRightMouseNavigation)
		{
			if (Input.MouseDelta.y != 0.0f)
			{
				const float Scale = static_cast<float>(std::max(1.0, CameraTransform.GetOrbitDistance())) * DollySensitivity;
				CameraTransform.Dolly(-Input.MouseDelta.y * Scale);
			}
		}
		else if (bOrbitNavigation)
		{
			CameraTransform.Orbit(Input.MouseDelta.x * OrbitSensitivity, -Input.MouseDelta.y * OrbitSensitivity);
		}
		else if (bPanNavigation)
		{
			const float Scale = static_cast<float>(std::max(1.0, CameraTransform.GetOrbitDistance())) * PanSensitivity;
			CameraTransform.Pan(-Input.MouseDelta.x * Scale, Input.MouseDelta.y * Scale);
		}
		else if (Input.bHovered && Input.MouseWheel != 0.0f)
		{
			CameraTransform.MoveAlongView(Input.MouseWheel * WheelMoveStep);
		}

		if (!bFlyNavigation) ResetFlyMotion();
		if (!Input.bWantTextInput && Input.bFocusSelection) FocusActor(SelectedActor);
	}

	auto FLevelEditorViewportClient::BuildPickingRay(const FVector2f& ViewportPosition, const FVector2f& ViewportSize, FVector3& OutOrigin, FVector3& OutDirection) const -> bool
	{
		uint32 Width = 0;
		uint32 Height = 0;
		if (!ResolveViewportExtent(ViewportSize, Width, Height)) return false;
		FSceneView View;
		if (!BuildViewMatrices(Width, Height, View)) return false;
		return SceneViewProjection::BuildViewportRay(View, ViewportPosition, OutOrigin, OutDirection);
	}

	auto FLevelEditorViewportClient::PickViewport(DLevel* Level, const FSceneView& View,
		const FVector2f& ViewportPosition, EViewportPickLayer Layers) -> FViewportPickResult
	{
		if (Level != CurrentLevel) InitializeForLevel(Level);
		return PickingService->Pick({
			.Level = Level,
			.View = View,
			.ViewportPosition = ViewportPosition,
			.Layers = Layers,
		}, [&]() -> const FEditorVisualizationCollector& {
			return GetInteractionVisualizations(Level, View);
		});
	}

	auto FLevelEditorViewportClient::SetPickingBackendForTesting(std::unique_ptr<IViewportPickingBackend> Backend) -> void
	{
		PickingService->SetBackendForTesting(std::move(Backend));
	}


	auto FLevelEditorViewportClient::UpdateHoveredVisualization(DLevel* Level, const FVector2f& ViewportPosition, const FVector2f& ViewportSize) -> void
	{
		uint32 Width = 0;
		uint32 Height = 0;
		if (!Level || !ResolveViewportExtent(ViewportSize, Width, Height))
		{
			UpdateHoveredVisualizationWithView(nullptr, FSceneView{}, {});
			return;
		}
		FSceneView View;
		if (!BuildViewMatrices(Width, Height, View)) return;
		UpdateHoveredVisualizationWithView(Level, View, ViewportPosition);
	}

	auto FLevelEditorViewportClient::UpdateHoveredVisualizationWithView(DLevel* Level, const FSceneView& View, const FVector2f& ViewportPosition) -> void
	{
		HoveredVisualization = {};
		if (Level)
			HoveredVisualization = GetInteractionVisualizations(Level, View).HitTest(View, ViewportPosition);
	}

	auto FLevelEditorViewportClient::ProjectWorldToViewport(const FVector3& WorldPosition, const FVector2f& ViewportSize, FVector2f& OutPosition) const -> bool
	{
		uint32 Width = 0;
		uint32 Height = 0;
		if (!ResolveViewportExtent(ViewportSize, Width, Height)) return false;
		FSceneView View;
		if (!BuildViewMatrices(Width, Height, View)) return false;
		return SceneViewProjection::ProjectWorldToViewport(View, WorldPosition, OutPosition);
	}

	auto FLevelEditorViewportClient::ResetNavigation() -> void
	{
		bRightMouseNavigation = false;
		bFlyNavigation = false;
		bOrbitNavigation = false;
		bPanNavigation = false;
		ResetFlyMotion();
	}

	auto FLevelEditorViewportClient::ResetFlyMotion() -> void
	{
		PendingLookPixels = {};
		FlyMovementVelocity = FVector3(0.0);
	}

	auto FLevelEditorViewportClient::InitializeForLevel(DLevel* Level, const FLevelViewportCameraState* SavedState) -> void
	{
		PartitionPreview = {};
		PreviewTransaction.reset();
		CurrentLevel = Level;
		PickingService->SetLevel(Level);
		ResetNavigation();
		HoveredVisualization = {};
		Visualizations = {};
		VisualizationLevel = nullptr;
		ResetViewDistances();
		if (SavedState != nullptr)
		{
			CameraTransform.SetState(*SavedState);
			SetClipDistances(SavedState->NearClip, SavedState->FarClip);
			SetViewDistance(SavedState->ViewFadeStart, SavedState->ViewRenderDistance);
		}
		else
			CameraTransform.Reset();
	}

} // namespace Durin::LevelEditor
