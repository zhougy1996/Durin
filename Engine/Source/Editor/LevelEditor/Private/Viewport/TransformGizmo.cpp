#include "Viewport/TransformGizmo.h"
#include "EditorStyle.h"
#include "Math/Operations.h"
#include "SceneView.h"
#include "SceneViewProjection.h"

namespace Durin::LevelEditor
{
	namespace
	{
		using EHandle = ETransformHandle;
		using EMode = ETransformGizmoMode;
		using FFrame = FTransformGizmoHandleFrame;
		constexpr double WidgetPixels = 112.0;
		constexpr double Offset = 0.22, Extent = 0.20;
		constexpr std::array AxisHandles{EHandle::X, EHandle::Y, EHandle::Z};
		struct FPlaneAxes { EHandle Handle; size_t A, B; };
		constexpr FPlaneAxes Planes[] = {{EHandle::XY, 0, 1}, {EHandle::XZ, 0, 2}, {EHandle::YZ, 1, 2}};

		constexpr float HitRadiusPixels = 12.0f;
		constexpr double GizmoTolerance = 1.e-8;

		auto ColorForHandle(EHandle Handle, bool bHovered, bool bActive, float Alpha = 1.0f) -> FVector4f
		{
			const auto& Style = FEditorStyle::Get().GetVisuals();
			FVector4f Color = Style.Warning;
			if (!bActive)
			{
				switch (Handle)
				{
				case EHandle::X: Color = Style.AxisX; break;
				case EHandle::Y: Color = Style.AxisY; break;
				case EHandle::Z: Color = Style.AxisZ; break;
				case EHandle::XY: Color = (Style.AxisX + Style.AxisY) * .5f; break;
				case EHandle::XZ: Color = (Style.AxisX + Style.AxisZ) * .5f; break;
				case EHandle::YZ: Color = (Style.AxisY + Style.AxisZ) * .5f; break;
				default: Color = Style.ViewportText; break;
				}
				if (bHovered) Color = Math::Min(Color * 1.35f, FVector4f(1.f));
			}
			Color.a = Alpha;
			return Color;
		}

		auto RayPlane(const FVector3& Origin, const FVector3& Direction, const FVector3& PlanePoint, const FVector3& PlaneNormal, FVector3& Out) -> bool
		{
			const double Denominator = Math::Dot(Direction, PlaneNormal);
			if (std::abs(Denominator) <= GizmoTolerance) return false;
			const double T = Math::Dot(PlanePoint - Origin, PlaneNormal) / Denominator;
			if (!std::isfinite(T) || T < 0.0) return false;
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

		FVector3 Axis(const FFrame& Frame, size_t Index)
		{
			static const std::array Directions{FVectorConstants::Forward, FVectorConstants::Right, FVectorConstants::Up};
			return Frame.Basis * Directions[Index];
		}

		FVector3 Tip(const FFrame& Frame, size_t Index)
		{
			return Frame.Pivot + Axis(Frame, Index) * double(Frame.WorldScale);
		}

		float RingDistance(const FSceneView& View, const FFrame& Frame, size_t Index, const FVector2f& Mouse)
		{
			static const auto Circle = [] {
				std::array<FVector2, 65> Samples;
				for (size_t I = 0; I < Samples.size(); ++I)
				{
					const double Angle = Math::TwoPi<double>() * I / (Samples.size() - 1);
					Samples[I] = {std::cos(Angle), std::sin(Angle)};
				}
				return Samples;
			}();
			const auto U = Axis(Frame, (Index + 1) % 3), V = Axis(Frame, (Index + 2) % 3);
			float Best = HitRadiusPixels;
			FVector2f Previous;
			bool bPrevious = false;
			for (const auto& Sample : Circle)
			{
				const auto Point = Frame.Pivot + (U * Sample.x + V * Sample.y) * double(Frame.WorldScale);
				FVector2f Current;
				const bool bCurrent = SceneViewProjection::ProjectWorldToViewport(View, Point, Current);
				if (bCurrent && bPrevious) Best = std::min(Best, DistanceToSegment(Mouse, Previous, Current));
				if (bCurrent) Previous = Current;
				bPrevious = bCurrent;
			}
			return Best;
		}
	}

	void FTransformGizmo::SetFrame(const FSceneView& View, const FTransform& Frame, const FQuat& ParentRotation)
	{
		// Durin's view space is X forward, Z up.
		const double Depth = (View.ViewProjectionMatrix * FVector4(Frame.Translation, 1.0)).w;
		const double Pixels = std::abs(View.ProjectionMatrix[2][1]) * View.ViewRect.Height;
		if (Pixels <= GizmoTolerance) return;
		const float Scale = static_cast<float>(2.0 * WidgetPixels * Depth / Pixels);
		if (!std::isfinite(Scale) || Scale <= 0.0f) return;
		const auto Basis = GetEffectiveSpace() == ETransformGizmoSpace::Local ? Frame.Rotation
			: GetEffectiveSpace() == ETransformGizmoSpace::Parent ? ParentRotation : FQuatConstants::Identity;
		Display = FFrame{Frame.Translation, Basis, Scale};
	}

	auto FTransformGizmo::HitTest(const FSceneView& View, const FVector2f& Mouse) const -> std::optional<FConstraint>
	{
		if (!Display) return {};
		const auto& Frame = *Display;
		FVector2f Center;
		if (!SceneViewProjection::ProjectWorldToViewport(View, Frame.Pivot, Center)) return {};
		if (Mode == EMode::Scale && Math::Length(Mouse - Center) <= HitRadiusPixels)
			return FConstraint{.Handle = EHandle::Uniform, .StartY = Mouse.y};

		FVector3 Origin, Ray;
		if (!SceneViewProjection::BuildViewportRay(View, Mouse, Origin, Ray)) return {};
		if (Mode == EMode::Translate)
		{
			// Test the finite square in its own plane. An edge-on plane has no pickable area.
			for (const auto& Plane : Planes)
			{
				const auto A = Axis(Frame, Plane.A), B = Axis(Frame, Plane.B);
				FConstraint Hit{Plane.Handle, Math::Cross(A, B)};
				if (std::abs(Math::Dot(View.ViewLocation - Frame.Pivot, Hit.Normal)) <= GizmoTolerance
					|| !RayPlane(Origin, Ray, Frame.Pivot, Hit.Normal, Hit.Start)) continue;
				const auto Local = (Hit.Start - Frame.Pivot) / double(Frame.WorldScale);
				const double X = Math::Dot(Local, A), Y = Math::Dot(Local, B);
				if (X >= Offset && X <= Offset + Extent && Y >= Offset && Y <= Offset + Extent) return Hit;
			}
		}

		std::optional<FConstraint> Best;
		float Distance = HitRadiusPixels;
		for (size_t I = 0; I < 3; ++I)
		{
			const auto Direction = Axis(Frame, I);
			FConstraint Hit{AxisHandles[I], Direction};
			float Candidate;
			if (Mode == EMode::Rotate)
			{
				Candidate = RingDistance(View, Frame, I, Mouse);
			}
			else
			{
				FVector2f End;
				if (!SceneViewProjection::ProjectWorldToViewport(View, Tip(Frame, I), End)
					|| Math::LengthSquared(End - Center) < 0.001f) continue;
				Candidate = DistanceToSegment(Mouse, Center, End);
				const auto Side = Math::Cross(Ray, Direction);
				if (Math::LengthSquared(Side) <= GizmoTolerance) continue;
				Hit.Normal = Math::Normalize(Math::Cross(Direction, Side));
			}
			if (Candidate >= Distance || !RayPlane(Origin, Ray, Frame.Pivot, Hit.Normal, Hit.Start)) continue;
			if (Mode == EMode::Rotate && Math::LengthSquared(Hit.Start - Frame.Pivot) <= GizmoTolerance) continue;
			Distance = Candidate;
			Best = Hit;
		}
		return Best;
	}

	bool FTransformGizmo::Drag(const FSceneView& View, const FVector2f& Mouse, bool bSnap)
	{
		const auto& Frame = *Display;
		const auto& Hit = Active->Constraint;
		auto Next = Active->Initial;
		bSnap |= SnapSettings.bEnabled;
		const auto ScaleFactor = [&](double Delta) {
			return std::max(0.001, 1.0 + (bSnap ? Snap(Delta, SnapSettings.Scale) : Delta));
		};
		if (Hit.Handle == EHandle::Uniform)
		{
			Next.Scale3D *= ScaleFactor((Hit.StartY - Mouse.y) / WidgetPixels);
		}
		else
		{
			FVector3 Origin, Ray, Point;
			if (!SceneViewProjection::BuildViewportRay(View, Mouse, Origin, Ray)
				|| !RayPlane(Origin, Ray, Active->Initial.Translation, Hit.Normal, Point)) return false;
			if (Mode == EMode::Rotate)
			{
				const auto From = Hit.Start - Active->Initial.Translation, To = Point - Active->Initial.Translation;
				if (Math::LengthSquared(To) <= GizmoTolerance) return false;
				double Angle = std::atan2(Math::Dot(Hit.Normal, Math::Cross(From, To)), Math::Dot(From, To));
				if (bSnap) Angle = Math::DegreesToRadians(Snap(Math::RadiansToDegrees(Angle), SnapSettings.RotationDegrees));
				Next.Rotation = Math::Normalize(Math::MakeQuaternionFromAxisAngleRadians(Angle, Hit.Normal) * Next.Rotation);
			}
			else
			{
				const auto ApplyAxis = [&](size_t I) {
					const auto Direction = Axis(Frame, I);
					const double Distance = Math::Dot(Point - Hit.Start, Direction);
					if (Mode == EMode::Scale) Next.Scale3D[I] *= ScaleFactor(Distance / Frame.WorldScale);
					else Next.Translation += Direction * (bSnap ? Snap(Distance, SnapSettings.Translation) : Distance);
				};
				for (size_t I = 0; I < 3; ++I)
					if ((static_cast<uint8>(Hit.Handle) & static_cast<uint8>(AxisHandles[I])) != 0) ApplyAxis(I);
			}
		}
		auto& Current = Active->Current;
		if (Next.Translation == Current.Translation && Next.Rotation == Current.Rotation && Next.Scale3D == Current.Scale3D) return false;
		Current = Next;
		Display->Pivot = Next.Translation;
		if (GetEffectiveSpace() == ETransformGizmoSpace::Local) Display->Basis = Next.Rotation;
		return true;
	}

	void FTransformGizmo::AppendOverlayPrimitives(FSceneView& View) const
	{
		if (!Display) return;
		const auto& Frame = *Display;
		const auto Color = [&](EHandle Handle, float Alpha = 1.0f) {
			return ColorForHandle(Handle, Hovered == Handle, Active && Active->Constraint.Handle == Handle, Alpha);
		};
		const double Scale = Frame.WorldScale;
		const auto Shape = Mode == EMode::Rotate ? EViewOverlayShape::Ring
			: Mode == EMode::Scale ? EViewOverlayShape::Axis : EViewOverlayShape::Arrow;
		for (size_t I = 0; I < 3; ++I)
		{
			const auto Matrix = Math::TranslationMatrix(Frame.Pivot) * Math::RotationMatrix(RotationFromX(Axis(Frame, I)))
				* Math::ScaleMatrix(FVector3(Scale));
			View.OverlayPrimitives.push_back({Shape, Matrix, Color(AxisHandles[I])});
			if (Mode == EMode::Scale)
			{
				const auto Box = Math::TranslationMatrix(Tip(Frame, I)) * Math::ScaleMatrix(FVector3(Scale * 0.11));
				View.OverlayPrimitives.push_back({EViewOverlayShape::Box, Box, Color(AxisHandles[I])});
			}
		}
		if (Mode == EMode::Scale)
		{
			const auto Box = Math::TranslationMatrix(Frame.Pivot) * Math::ScaleMatrix(FVector3(Scale * 0.13));
			View.OverlayPrimitives.push_back({EViewOverlayShape::Box, Box, Color(EHandle::Uniform)});
		}
		if (Mode != EMode::Translate) return;
		for (const auto& Plane : Planes)
		{
			const auto A = Axis(Frame, Plane.A), B = Axis(Frame, Plane.B);
			FMatrix Matrix(1.0);
			Matrix[0] = FVector4(A * (Scale * Extent), 0.0);
			Matrix[1] = FVector4(B * (Scale * Extent), 0.0);
			Matrix[2] = FVector4(Math::Cross(A, B) * (Scale * 0.01), 0.0);
			Matrix[3] = FVector4(Frame.Pivot + (A + B) * (Scale * Offset), 1.0);
			View.OverlayPrimitives.push_back({EViewOverlayShape::Plane, Matrix, Color(Plane.Handle, 0.36f)});
		}
	}
}
