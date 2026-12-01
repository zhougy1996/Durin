#include "Viewport/TransformGizmo.h"
#include "LevelEditorTransformTargets.h"
#include "Viewport/TransformGizmoCallbacks.h"
#include "Viewport/TransformGizmoStateTarget.h"

#include "Components/SceneComponent.h"
#include "Transactions/Transactor.h"
#include "Templates/GuardValue.h"
#include "Engine/Actor.h"
#include "ILevelEditor.h"
#include "LevelEditorSelectionSet.h"
#include "Math/Operations.h"
#include "DObject/Package.h"
#include "DObject/Object.h"
#include "DObject/ObjectLifecycle.h"
#include "SceneViewProjection.h"
#include "Viewport/LevelEditorViewportClient.h"
#include "MonaImGui.h"

namespace Durin::LevelEditor
{
	namespace
	{
		// Keep the manipulator comfortably readable without letting its projected size vary with scene scale.
		constexpr float GizmoPixels = 112.0f;
		constexpr float HitRadiusPixels = 12.0f;
		constexpr double GizmoTolerance = 1.e-8;

		auto ThemeColor(MonaImGui::EUIThemeColor Color, float Alpha) -> FVector4f
		{
			const ImVec4& Value = MonaImGui::GetThemeColor(Color);
			return {Value.x, Value.y, Value.z, Alpha};
		}

		auto MixedThemeColor(MonaImGui::EUIThemeColor A, MonaImGui::EUIThemeColor B, float Alpha) -> FVector4f
		{
			FVector4f Color = (ThemeColor(A, Alpha) + ThemeColor(B, Alpha)) * 0.5f;
			Color.a = Alpha;
			return Color;
		}

		auto AxisForHandle(ETransformGizmoHandle Handle) -> FVector3
		{
			switch (Handle)
			{
			case ETransformGizmoHandle::X: return FVectorConstants::Forward;
			case ETransformGizmoHandle::Y: return FVectorConstants::Right;
			case ETransformGizmoHandle::Z: return FVectorConstants::Up;
			default: return FVectorConstants::Zero;
			}
		}

		auto ColorForHandle(ETransformGizmoHandle Handle, bool bHovered, bool bActive, float Alpha = 1.0f) -> FVector4f
		{
			if (bActive) return ThemeColor(MonaImGui::EUIThemeColor::Warning, Alpha);
			FVector4f Color;
			switch (Handle)
			{
			case ETransformGizmoHandle::X: Color = ThemeColor(MonaImGui::EUIThemeColor::AxisX, Alpha); break;
			case ETransformGizmoHandle::Y: Color = ThemeColor(MonaImGui::EUIThemeColor::AxisY, Alpha); break;
			case ETransformGizmoHandle::Z: Color = ThemeColor(MonaImGui::EUIThemeColor::AxisZ, Alpha); break;
			case ETransformGizmoHandle::XY: Color = MixedThemeColor(MonaImGui::EUIThemeColor::AxisX, MonaImGui::EUIThemeColor::AxisY, Alpha); break;
			case ETransformGizmoHandle::XZ: Color = MixedThemeColor(MonaImGui::EUIThemeColor::AxisX, MonaImGui::EUIThemeColor::AxisZ, Alpha); break;
			case ETransformGizmoHandle::YZ: Color = MixedThemeColor(MonaImGui::EUIThemeColor::AxisY, MonaImGui::EUIThemeColor::AxisZ, Alpha); break;
			default: Color = ThemeColor(MonaImGui::EUIThemeColor::ViewportText, Alpha); break;
			}
			if (bHovered) Color = Math::Min(Color * FVector4f(1.35f, 1.35f, 1.35f, 1.0f), FVector4f(1.0f));
			Color.a = Alpha;
			return Color;
		}

		auto RayPlane(const FVector3& Origin, const FVector3& Direction, const FVector3& PlanePoint, const FVector3& PlaneNormal, FVector3& Out) -> bool
		{
			const double Denominator = Math::Dot(Direction, PlaneNormal);
			if (std::abs(Denominator) <= GizmoTolerance) return false;
			const double T = Math::Dot(PlanePoint - Origin, PlaneNormal) / Denominator;
			if (!std::isfinite(T)) return false;
			Out = Origin + Direction * T;
			return true;
		}

		auto DistanceToSegment(const FVector2f& Point, const FVector2f& A, const FVector2f& B) -> float
		{
			const FVector2f AB = B - A;
			const float LengthSq = Math::LengthSquared(AB);
			const float T = LengthSq > 0.001f ? std::clamp(Math::Dot(Point - A, AB) / LengthSq, 0.0f, 1.0f) : 0.0f;
			return Math::Length(Point - (A + AB * T));
		}

		auto PointInTriangle(const FVector2f& P, const FVector2f& A, const FVector2f& B, const FVector2f& C) -> bool
		{
			const auto Sign = [](const FVector2f& P1, const FVector2f& P2, const FVector2f& P3) { return (P1.x - P3.x) * (P2.y - P3.y) - (P2.x - P3.x) * (P1.y - P3.y); };
			const float D1 = Sign(P, A, B), D2 = Sign(P, B, C), D3 = Sign(P, C, A);
			return !((D1 < 0 || D2 < 0 || D3 < 0) && (D1 > 0 || D2 > 0 || D3 > 0));
		}

		auto Snap(double Value, double Step) -> double
		{
			return Step > GizmoTolerance ? std::round(Value / Step) * Step : Value;
		}

		auto RotationFromX(const FVector3& Direction) -> FQuat
		{
			const FVector3 From = FVectorConstants::Forward;
			const FVector3 To = Math::Normalize(Direction);
			const double Dot = Math::Dot(From, To);
			if (Dot > 1.0 - GizmoTolerance) return FQuatConstants::Identity;
			if (Dot < -1.0 + GizmoTolerance)
				return Math::MakeQuaternionFromAxisAngleRadians(Math::Pi<double>(), FVectorConstants::Up);
			const FVector3 Cross = Math::Cross(From, To);
			return Math::Normalize(FQuat(1.0 + Dot, Cross.x, Cross.y, Cross.z));
		}

	} // namespace

	auto MakeActorTransformGizmoTargets(const FLevelEditorSelectionSet& Selection) -> FTransformGizmoTargetSet
	{
		FTransformGizmoTargetSet Result;
		Result.CollectionLabel = "Actors";
		for (const TObjectPtr<AActor>& ActorPtr : Selection.GetSelectedActors())
		{
			AActor* Actor = ActorPtr.Get();
			if (!Actor || Actor->IsHidden() || !Actor->GetRootComponent()) continue;
			bool bSelectedAncestor = false;
			for (AActor* Parent = Actor->GetAttachParentActor(); Parent; Parent = Parent->GetAttachParentActor())
				if (Selection.IsActorSelected(Parent)) { bSelectedAncestor = true; break; }
			if (!bSelectedAncestor) Result.AddComponent(Actor->GetRootComponent());
		}
		return Result;
	}

}

namespace Durin
{
	using namespace LevelEditor;
	auto DTransformGizmo::RebuildState(const FTransformGizmoTargetSet& Targets, const FSceneView& View, DTransactor* Transactions) -> bool
	{
		FVector3 Sum(0.0);
		size_t Count = 0;
		ActiveCapabilities = ETransformGizmoCapability::All;
		for (const auto& Target : Targets.Targets)
		{
			if (Target && Target->IsValid())
			{
				Sum += Target->GetTransform().Translation;
				ActiveCapabilities = static_cast<ETransformGizmoCapability>(static_cast<uint8>(ActiveCapabilities) & static_cast<uint8>(Target->GetCapabilities()));
				++Count;
			}
		}
		if (Count == 0 || Count != Targets.Targets.size())
		{
			ActiveTarget.reset();
			WorldScale = 0.0f;
			return false;
		}
		const auto Center = Sum / static_cast<double>(Count);
		const auto& Primary = Targets.Targets.front();
		const auto Rotation = Primary->GetTransform().Rotation;
		auto* Proxy = GetActiveTarget();
		if (!Proxy || !Proxy->MatchesSelection(Targets))
		{
			Proxy = NewObject<DTransformProxy>();
			Proxy->Initialize(Targets, Center, Rotation);
			SetActiveTarget(Proxy, Transactions);
		}
		Transactor = Transactions;
		Proxy->SyncSelectionFrame(Center, Rotation);
		Pivot = Proxy->GetTransform().Translation;
		Basis = FQuatConstants::Identity;
		const ETransformGizmoSpace EffectiveSpace = GetEffectiveSpace();
		if (EffectiveSpace == ETransformGizmoSpace::Local)
			Basis = Proxy->GetTransform().Rotation;
		else if (EffectiveSpace == ETransformGizmoSpace::Parent)
			Basis = Primary->GetParentRotation();
		const ETransformGizmoCapability Required = Mode == ETransformGizmoMode::Translate ? ETransformGizmoCapability::Translate
			: Mode == ETransformGizmoMode::Rotate ? ETransformGizmoCapability::Rotate : ETransformGizmoCapability::Scale;
		if (!HasCapability(ActiveCapabilities, Required))
		{
			WorldScale = 0.0f;
			return false;
		}
		const double Distance = std::max(0.05, Math::Length(Pivot - View.ViewLocation));
		WorldScale = static_cast<float>(Distance * 2.0 * std::tan(Math::DegreesToRadians(60.0) * 0.5) * GizmoPixels / std::max(1u, View.ViewRect.Height));
		return std::isfinite(WorldScale) && WorldScale > 0.0f;
	}

	auto DTransformGizmo::HitTest(const FSceneView& View, const FVector2f& MousePosition) const -> ETransformGizmoHandle
	{
		FVector2f Center;
		if (!SceneViewProjection::ProjectWorldToViewport(View, Pivot, Center)) return ETransformGizmoHandle::None;
		std::array<FVector3, 3> Axes = {Basis * FVectorConstants::Forward, Basis * FVectorConstants::Right, Basis * FVectorConstants::Up};
		std::array<ETransformGizmoHandle, 3> Handles = {ETransformGizmoHandle::X, ETransformGizmoHandle::Y, ETransformGizmoHandle::Z};
		ETransformGizmoHandle Best = ETransformGizmoHandle::None;
		float BestDistance = HitRadiusPixels;
		if (Mode == ETransformGizmoMode::Rotate)
		{
			for (size_t AxisIndex = 0; AxisIndex < 3; ++AxisIndex)
			{
				FVector3 U = Axes[(AxisIndex + 1) % 3];
				FVector3 V = Axes[(AxisIndex + 2) % 3];
				FVector2f Previous;
				bool bPrevious = false;
				for (uint32 Segment = 0; Segment <= 64; ++Segment)
				{
					const double Angle = Math::TwoPi<double>() * Segment / 64.0;
					FVector2f Current;
					const bool bCurrent = SceneViewProjection::ProjectWorldToViewport(View, Pivot + (U * std::cos(Angle) + V * std::sin(Angle)) * static_cast<double>(WorldScale), Current);
					if (bPrevious && bCurrent)
					{
						const float Distance = DistanceToSegment(MousePosition, Previous, Current);
						if (Distance < BestDistance)
						{
							BestDistance = Distance;
							Best = Handles[AxisIndex];
						}
					}
					Previous = Current;
					bPrevious = bCurrent;
				}
			}
			return Best;
		}

		if (Mode == ETransformGizmoMode::Translate)
		{
			// Couples a translation plane normal with its screen-space ranking.
			struct FPlane
			{
				size_t A;
				size_t B;
				ETransformGizmoHandle Handle;
			};
			for (const FPlane Plane : {FPlane{0, 1, ETransformGizmoHandle::XY}, FPlane{0, 2, ETransformGizmoHandle::XZ}, FPlane{1, 2, ETransformGizmoHandle::YZ}})
			{
				std::array<FVector2f, 4> P;
				const FVector3 A = Axes[Plane.A] * static_cast<double>(WorldScale);
				const FVector3 B = Axes[Plane.B] * static_cast<double>(WorldScale);
				if (SceneViewProjection::ProjectWorldToViewport(View, Pivot + A * 0.22 + B * 0.22, P[0]) && SceneViewProjection::ProjectWorldToViewport(View, Pivot + A * 0.42 + B * 0.22, P[1]) && SceneViewProjection::ProjectWorldToViewport(View, Pivot + A * 0.42 + B * 0.42, P[2]) && SceneViewProjection::ProjectWorldToViewport(View, Pivot + A * 0.22 + B * 0.42, P[3]))
				{
					if (PointInTriangle(MousePosition, P[0], P[1], P[2]) || PointInTriangle(MousePosition, P[0], P[2], P[3])) return Plane.Handle;
				}
			}
		}

		if (Mode == ETransformGizmoMode::Scale && Math::Length(MousePosition - Center) <= HitRadiusPixels) return ETransformGizmoHandle::Uniform;
		for (size_t AxisIndex = 0; AxisIndex < 3; ++AxisIndex)
		{
			FVector2f End;
			if (!SceneViewProjection::ProjectWorldToViewport(View, Pivot + Axes[AxisIndex] * static_cast<double>(WorldScale), End)) continue;
			const float Distance = DistanceToSegment(MousePosition, Center, End);
			if (Distance < BestDistance)
			{
				BestDistance = Distance;
				Best = Handles[AxisIndex];
			}
		}
		return Best;
	}

	auto DTransformGizmo::BeginDrag(const FTransformGizmoTargetSet& Targets, const FSceneView& View, const FLevelEditorViewportInput& Input, DTransactor* Transactions) -> bool
	{
		ActiveHandle = HitTest(View, Input.MousePosition);
		if (ActiveHandle == ETransformGizmoHandle::None) return false;

		FVector3 RayOrigin, RayDirection;
		if (!SceneViewProjection::BuildViewportRay(View, Input.MousePosition, RayOrigin, RayDirection))
		{
			ActiveHandle = ETransformGizmoHandle::None;
			return false;
		}
		DragAxis = ActiveHandle == ETransformGizmoHandle::Uniform ? FVectorConstants::Zero : Math::Normalize(Basis * AxisForHandle(ActiveHandle));
		if (ActiveHandle == ETransformGizmoHandle::XY)
			DragPlaneNormal = Basis * FVectorConstants::Up;
		else if (ActiveHandle == ETransformGizmoHandle::XZ)
			DragPlaneNormal = Basis * FVectorConstants::Right;
		else if (ActiveHandle == ETransformGizmoHandle::YZ)
			DragPlaneNormal = Basis * FVectorConstants::Forward;
		else if (Mode == ETransformGizmoMode::Rotate)
			DragPlaneNormal = DragAxis;
		else if (ActiveHandle == ETransformGizmoHandle::Uniform)
			DragPlaneNormal = Math::Normalize(View.ViewLocation - Pivot);
		else
		{
			const FVector3 Side = Math::Cross(RayDirection, DragAxis);
			if (Math::LengthSquared(Side) <= GizmoTolerance)
			{
				ActiveHandle = ETransformGizmoHandle::None;
				return false;
			}
			DragPlaneNormal = Math::Normalize(Math::Cross(DragAxis, Side));
		}
		if (!RayPlane(RayOrigin, RayDirection, Pivot, DragPlaneNormal, DragStartPoint))
		{
			ActiveHandle = ETransformGizmoHandle::None;
			return false;
		}
		DragStartVector = DragStartPoint - Pivot;
		if (Math::LengthSquared(DragStartVector) > GizmoTolerance) DragStartVector = Math::Normalize(DragStartVector);
		DragStartMouseY = Input.MousePosition.y;
		auto* Proxy = GetActiveTarget();
		if (!InvokeTransformGizmoCallback("binding capture", [&] {
			if (Proxy->MatchesTargetTransforms()) return;
			const auto Frame = Proxy->GetTransform();
			Proxy = NewObject<DTransformProxy>();
			Proxy->Initialize(Targets, Frame.Translation, Frame.Rotation, Frame.Scale3D);
			Proxy->Activate(ActiveTarget);
		})) return false;
		StateTarget = NewObject<DTransformGizmoStateTarget>();
		const char* Action = Mode == ETransformGizmoMode::Translate ? "Translate" : Mode == ETransformGizmoMode::Rotate ? "Rotate" : "Scale";
		StateTarget->Initialize(Proxy, FTransformGizmoTransactionProvider(Transactions), Action);
		return StateTarget->BeginUpdate();
	}

	auto DTransformGizmo::ComputeDragFrame(const FSceneView& View, const FLevelEditorViewportInput& Input) -> std::optional<FTransform>
	{
		FVector3 RayOrigin, RayDirection, Current;
		if (!SceneViewProjection::BuildViewportRay(View, Input.MousePosition, RayOrigin, RayDirection) || !RayPlane(RayOrigin, RayDirection, Pivot, DragPlaneNormal, Current)) return std::nullopt;
		const bool bSnap = SnapSettings.bEnabled || Input.bCtrl;
		if (Mode == ETransformGizmoMode::Translate)
		{
			FVector3 Delta = Current - DragStartPoint;
			if (ActiveHandle == ETransformGizmoHandle::X || ActiveHandle == ETransformGizmoHandle::Y || ActiveHandle == ETransformGizmoHandle::Z) Delta = DragAxis * Math::Dot(Delta, DragAxis);
			if (bSnap)
			{
				const std::array<FVector3, 3> Axes = {Basis * FVectorConstants::Forward, Basis * FVectorConstants::Right, Basis * FVectorConstants::Up};
				FVector3 Snapped(0.0);
				for (const FVector3& Axis : Axes)
					Snapped += Axis * Snap(Math::Dot(Delta, Axis), SnapSettings.Translation);
				Delta = Snapped;
			}
			auto Frame = GetActiveTarget()->InitialFrame;
			Frame.Translation += Delta;
			return Frame;
		}
		else if (Mode == ETransformGizmoMode::Rotate)
		{
			FVector3 Vector = Current - Pivot;
			if (Math::LengthSquared(Vector) <= GizmoTolerance) return std::nullopt;
			Vector = Math::Normalize(Vector);
			double Angle = std::atan2(Math::Dot(DragAxis, Math::Cross(DragStartVector, Vector)), Math::Dot(DragStartVector, Vector));
			if (bSnap) Angle = Math::DegreesToRadians(Snap(Math::RadiansToDegrees(Angle), SnapSettings.RotationDegrees));
			auto Frame = GetActiveTarget()->InitialFrame;
			Frame.Rotation = Math::Normalize(Math::MakeQuaternionFromAxisAngleRadians(Angle, DragAxis) * Frame.Rotation);
			return Frame;
		}
		else
		{
			double Factor = ActiveHandle == ETransformGizmoHandle::Uniform ? 1.0 + static_cast<double>(DragStartMouseY - Input.MousePosition.y) / GizmoPixels : 1.0 + Math::Dot(Current - DragStartPoint, DragAxis) / std::max(0.001f, WorldScale);
			if (bSnap) Factor = 1.0 + Snap(Factor - 1.0, SnapSettings.Scale);
			Factor = std::max(0.001, Factor);
			FVector3 Factors(1.0);
			if (ActiveHandle == ETransformGizmoHandle::Uniform)
				Factors = FVector3(Factor);
			else if (ActiveHandle == ETransformGizmoHandle::X)
				Factors.x = Factor;
			else if (ActiveHandle == ETransformGizmoHandle::Y)
				Factors.y = Factor;
			else if (ActiveHandle == ETransformGizmoHandle::Z)
				Factors.z = Factor;
			auto Frame = GetActiveTarget()->InitialFrame;
			Frame.Scale3D *= Factors;
			return Frame;
		}
	}

	void DTransformGizmo::SetActiveTarget(DTransformProxy* Target, DTransactor* Transactions)
	{
		if (Target == GetActiveTarget() && Transactions == Transactor.Get()) return;
		CancelUpdate();
		if (IsDragging()) return;
		ActiveTarget.reset();
		Transactor = Transactions;
		HoveredHandle = ETransformGizmoHandle::None;
		WorldScale = 0.0f;
		if (Target)
		{
			ActiveTarget = std::make_shared<TStrongObjectPtr<DTransformProxy>>();
			Target->Activate(ActiveTarget);
		}
	}

	bool DTransformGizmo::Update(const FSceneView& View, const FLevelEditorViewportInput& Input)
	{
		auto* Proxy = GetActiveTarget();
		const auto Selection = Proxy ? Proxy->GetSelection() : FTransformGizmoTargetSet{};
		return Update(Selection, View, Input, Transactor.Get());
	}

	DTransformProxy* DTransformGizmo::GetActiveTarget() const
	{
		return ActiveTarget ? ActiveTarget->Get() : nullptr;
	}

	auto DTransformGizmo::ClearDrag() -> void
	{
		StateTarget.Reset();
		ActiveHandle = ETransformGizmoHandle::None;
	}

	DTransformGizmo::~DTransformGizmo()
	{
		if (IsDragging()) CancelUpdate();
	}

	auto DTransformGizmo::CancelUpdate() -> void
	{
		if (!IsDragging()) return;
		if (StateTarget)
		{
			StateTarget->RequestCancel();
			if (bUpdating) return;
			const TGuardValue Guard(bUpdating, true);
			StateTarget->CancelUpdate();
			if (StateTarget->IsCancelPending()) return;
		}
		ClearDrag();
	}

	auto DTransformGizmo::Update(ILevelEditor& Editor, const FSceneView& View, const FLevelEditorViewportInput& Input, DTransactor* Transactions) -> bool
	{
		const auto* Selection = Editor.GetSelectionSet();
		if (!Selection) return false;
		const bool bSucceeded = Update(MakeActorTransformGizmoTargets(*Selection), View, Input, Transactions);
		if (!bSucceeded) Editor.ReportEditError("Unable to apply or restore the transform gesture.");
		return bSucceeded;
	}

	auto DTransformGizmo::Update(const FTransformGizmoTargetSet& Targets, const FSceneView& View, const FLevelEditorViewportInput& Input, DTransactor* Transactions) -> bool
	{
		if (bUpdating) return true;
		bool bReady = false;
		const auto RefreshSelection = [&] {
			return InvokeTransformGizmoCallback("selection refresh", [&] { bReady = RebuildState(Targets, View, Transactions); });
		};
		if (IsDragging())
		{
			auto* Proxy = GetActiveTarget();
			bool bMatches = false;
			const auto CheckSelection = [&] {
				const TGuardValue Guard(bUpdating, true);
				return InvokeTransformGizmoCallback("selection validation", [&] { bMatches = Proxy->MatchesSelection(Targets); })
					&& bMatches && StateTarget->CanContinueWith(Transactions);
			};
			if (Input.bCancel || !Proxy || !StateTarget->CanContinueWith(Transactions) || !CheckSelection())
			{
				CancelUpdate();
				return IsDragging() ? GUndo != nullptr : RefreshSelection();
			}
			const bool bFinishing = !Input.bLeftMouseDown;
			bool bSucceeded = true;
			{
				const TGuardValue Guard(bUpdating, true);
				if (bFinishing) bSucceeded = StateTarget->EndUpdate();
				else if (const auto Frame = ComputeDragFrame(View, Input))
				{
					bSucceeded = InvokeTransformGizmoCallback("set transform", [&] { Proxy->SetTransform(*Frame); })
						&& StateTarget->CanContinueWith(Transactions) && CheckSelection();
				}
			}
			if (!bSucceeded) { CancelUpdate(); return false; }
			if (bFinishing)
			{
				ClearDrag();
				return RefreshSelection();
			}
			return true;
		}
		if (GUndo || (Transactions && ResolveEditorTransactor(true).value_or(nullptr) != Transactions))
		{
			HoveredHandle = ETransformGizmoHandle::None;
			return true;
		}
		if (Input.bFocused && Input.bHovered && !Input.bWantTextInput)
		{
			if (Input.bModeTranslate) Mode = ETransformGizmoMode::Translate;
			if (Input.bModeRotate) Mode = ETransformGizmoMode::Rotate;
			if (Input.bModeScale) Mode = ETransformGizmoMode::Scale;
		}
		if (!RefreshSelection()) return false;
		if (!bReady)
		{
			HoveredHandle = ETransformGizmoHandle::None;
			return true;
		}
		HoveredHandle = Input.bHovered ? HitTest(View, Input.MousePosition) : ETransformGizmoHandle::None;
		if (!Input.bLeftMousePressed || HoveredHandle == ETransformGizmoHandle::None) return true;
		{
			const TGuardValue Guard(bUpdating, true);
			if (BeginDrag(Targets, View, Input, Transactions)) return true;
		}
		CancelUpdate();
		return false;
	}

	auto DTransformGizmo::AppendOverlayPrimitives(FSceneView& View) const -> void
	{
		auto* Proxy = GetActiveTarget();
		if (!Proxy || WorldScale <= 0.0f) return;
		const auto& DisplayPivot = Proxy->GetTransform().Translation;
		const auto& DisplayBasis = GetEffectiveSpace() == ETransformGizmoSpace::Local ? Proxy->GetTransform().Rotation : Basis;
		const std::array<FVector3, 3> Axes = {DisplayBasis * FVectorConstants::Forward, DisplayBasis * FVectorConstants::Right, DisplayBasis * FVectorConstants::Up};
		const std::array<ETransformGizmoHandle, 3> Handles = {ETransformGizmoHandle::X, ETransformGizmoHandle::Y, ETransformGizmoHandle::Z};
		auto Add = [&](EViewOverlayShape Shape, const FMatrix& Matrix, ETransformGizmoHandle Handle, float Alpha = 1.0f) {
			View.OverlayPrimitives.push_back({Shape, Matrix, ColorForHandle(Handle, HoveredHandle == Handle, ActiveHandle == Handle, Alpha)});
		};
		if (Mode == ETransformGizmoMode::Rotate)
		{
			for (size_t Index = 0; Index < 3; ++Index)
			{
				const FQuat Rotation = RotationFromX(Axes[Index]);
				FMatrix Matrix = Math::TranslationMatrix(DisplayPivot) * Math::RotationMatrix(Rotation)
					* Math::ScaleMatrix(FVector3(WorldScale));
				Add(EViewOverlayShape::Ring, Matrix, Handles[Index]);
			}
			return;
		}
		for (size_t Index = 0; Index < 3; ++Index)
		{
			const FQuat Rotation = RotationFromX(Axes[Index]);
			FMatrix Matrix = Math::TranslationMatrix(DisplayPivot) * Math::RotationMatrix(Rotation)
				* Math::ScaleMatrix(FVector3(WorldScale));
			Add(Mode == ETransformGizmoMode::Translate ? EViewOverlayShape::Arrow : EViewOverlayShape::Axis, Matrix, Handles[Index]);
			if (Mode == ETransformGizmoMode::Scale)
			{
				FMatrix Box = Math::TranslationMatrix(DisplayPivot + Axes[Index] * static_cast<double>(WorldScale))
					* Math::ScaleMatrix(FVector3(WorldScale * 0.11f));
				Add(EViewOverlayShape::Box, Box, Handles[Index]);
			}
		}
		if (Mode == ETransformGizmoMode::Translate)
		{
			// Couples a translation plane normal with its screen-space ranking.
			struct FPlane
			{
				size_t A;
				size_t B;
				ETransformGizmoHandle Handle;
			};
			for (const FPlane Plane : {FPlane{0, 1, ETransformGizmoHandle::XY}, FPlane{0, 2, ETransformGizmoHandle::XZ}, FPlane{1, 2, ETransformGizmoHandle::YZ}})
			{
				const FVector3 A = Axes[Plane.A], B = Axes[Plane.B], N = Math::Normalize(Math::Cross(A, B));
				FMatrix Matrix(1.0);
				Matrix[0] = FVector4(A * static_cast<double>(WorldScale * 0.2f), 0.0);
				Matrix[1] = FVector4(B * static_cast<double>(WorldScale * 0.2f), 0.0);
				Matrix[2] = FVector4(N * static_cast<double>(WorldScale * 0.01f), 0.0);
				Matrix[3] = FVector4(DisplayPivot + (A + B) * static_cast<double>(WorldScale * 0.22f), 1.0);
				Add(EViewOverlayShape::Plane, Matrix, Plane.Handle, 0.36f);
			}
		}
		else
		{
			FMatrix Box = Math::TranslationMatrix(DisplayPivot) * Math::ScaleMatrix(FVector3(WorldScale * 0.13f));
			Add(EViewOverlayShape::Box, Box, ETransformGizmoHandle::Uniform);
		}
	}
} // namespace Durin::LevelEditor
