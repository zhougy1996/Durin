#include "Viewport/TransformGizmoHandles.h"
#include "Math/Operations.h"
#include "MonaImGui.h"
#include "SceneViewProjection.h"

namespace Durin::LevelEditor
{
	namespace
	{
		enum class ETransformGizmoHandle : uint8
		{
			X, Y, Z, XY, XZ, YZ, Uniform
		};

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


		using FFrame = FTransformGizmoHandleFrame;
		using FSnap = FTransformGizmoSnapSettings;
		using EHandle = ETransformGizmoHandle;
		constexpr std::array AxisHandles{EHandle::X, EHandle::Y, EHandle::Z};

		FVector3 Axis(const FFrame& Frame, size_t Index)
		{
			static const std::array Directions{FVectorConstants::Forward, FVectorConstants::Right, FVectorConstants::Up};
			return Frame.Basis * Directions[Index];
		}

		std::optional<FGizmoInputHit> NearHandle(float Distance)
		{
			if (Distance < HitRadiusPixels) return FGizmoInputHit{Distance};
			return {};
		}

		class FPlanarDrag : public FTransformHandleBehavior
		{
		public:
			FPlanarDrag(const FFrame& InFrame, EHandle InHandle) : Frame(InFrame), Handle(InHandle) {}

			bool BeginDrag(const FSceneView& View, const FVector2f& Position) override
			{
				FVector3 Origin, Direction;
				if (!SceneViewProjection::BuildViewportRay(View, Position, Origin, Direction)) return false;
				Normal = DragNormal(View, Direction);
				StartY = Position.y;
				return RayPlane(Origin, Direction, Frame.Pivot, Normal, Start);
			}

			auto Drag(const FSceneView& View, const FVector2f& Position, const FTransform& Initial,
				const FSnap& Settings) const -> std::optional<FTransform> override
			{
				FVector3 Origin, Direction, Current;
				if (!SceneViewProjection::BuildViewportRay(View, Position, Origin, Direction)
					|| !RayPlane(Origin, Direction, Frame.Pivot, Normal, Current)) return {};
				return ApplyParameter(Initial, Current, Position, Settings);
			}

		protected:
			virtual FVector3 DragNormal(const FSceneView& View, const FVector3& Ray) const = 0;
			virtual std::optional<FTransform> ApplyParameter(FTransform Initial, const FVector3& Point,
				const FVector2f& Position, const FSnap& Settings) const = 0;

			FTransform Translate(FTransform Initial, FVector3 Delta, const FSnap& Settings) const
			{
				if (Settings.bEnabled)
				{
					FVector3 Snapped(0.0);
					for (size_t I = 0; I < 3; ++I)
					{
						const FVector3 Direction = Axis(Frame, I);
						Snapped += Direction * Snap(Math::Dot(Delta, Direction), Settings.Translation);
					}
					Delta = Snapped;
				}
				Initial.Translation += Delta;
				return Initial;
			}

			static double ScaleFactor(double Delta, const FSnap& Settings)
			{
				return std::max(0.001, 1.0 + (Settings.bEnabled ? Snap(Delta, Settings.Scale) : Delta));
			}

			const FFrame& Frame;
			EHandle Handle;
			FVector3 Normal{0.0};
			FVector3 Start{0.0};
			float StartY = 0.0f;
		};

		class FAxisPositionHandle final : public FPlanarDrag
		{
		public:
			FAxisPositionHandle(const FFrame& Frame, size_t InAxis, bool bInScale)
				: FPlanarDrag(Frame, AxisHandles[InAxis]), AxisIndex(InAxis), bScale(bInScale) {}

			auto HitTest(const FSceneView& View, const FVector2f& Mouse) const -> std::optional<FGizmoInputHit> override
			{
				FVector2f Center, End;
				if (!SceneViewProjection::ProjectWorldToViewport(View, Frame.Pivot, Center)
					|| !SceneViewProjection::ProjectWorldToViewport(View, Tip(Frame), End)) return {};
				return NearHandle(DistanceToSegment(Mouse, Center, End));
			}

			void Draw(FSceneView& View, const FFrame& Display, bool bHovered, bool bActive) const override
			{
				const auto Color = ColorForHandle(Handle, bHovered, bActive, 1.0f);
				const auto Matrix = Math::TranslationMatrix(Display.Pivot) * Math::RotationMatrix(RotationFromX(Axis(Display, AxisIndex)))
					* Math::ScaleMatrix(FVector3(Display.WorldScale));
				View.OverlayPrimitives.push_back({bScale ? EViewOverlayShape::Axis : EViewOverlayShape::Arrow, Matrix, Color});
				if (bScale)
				{
					const auto Box = Math::TranslationMatrix(Tip(Display)) * Math::ScaleMatrix(FVector3(Display.WorldScale * 0.11f));
					View.OverlayPrimitives.push_back({EViewOverlayShape::Box, Box, Color});
				}
			}

		private:
			FVector3 Tip(const FFrame& F) const { return F.Pivot + Axis(F, AxisIndex) * static_cast<double>(F.WorldScale); }
			FVector3 DragNormal(const FSceneView&, const FVector3& Ray) const override
			{
				const auto Direction = Axis(Frame, AxisIndex);
				const auto Side = Math::Cross(Ray, Direction);
				if (Math::LengthSquared(Side) <= GizmoTolerance) return FVectorConstants::Zero;
				return Math::Normalize(Math::Cross(Direction, Side));
			}
			auto ApplyParameter(FTransform Initial, const FVector3& Point, const FVector2f&, const FSnap& Settings) const
				-> std::optional<FTransform> override
			{
				const auto Direction = Axis(Frame, AxisIndex);
				const double Distance = Math::Dot(Point - Start, Direction);
				if (!bScale) return Translate(Initial, Direction * Distance, Settings);
				Initial.Scale3D[AxisIndex] *= ScaleFactor(Distance / std::max(0.001f, Frame.WorldScale), Settings);
				return Initial;
			}
			size_t AxisIndex;
			bool bScale;
		};

		class FPlanePositionHandle final : public FPlanarDrag
		{
		public:
			FPlanePositionHandle(const FFrame& Frame, EHandle Handle, size_t A, size_t B)
				: FPlanarDrag(Frame, Handle), First(A), Second(B) {}

			auto HitTest(const FSceneView& View, const FVector2f& Mouse) const -> std::optional<FGizmoInputHit> override
			{
				const auto A = Axis(Frame, First) * static_cast<double>(Frame.WorldScale);
				const auto B = Axis(Frame, Second) * static_cast<double>(Frame.WorldScale);
				const auto Corner = Frame.Pivot + (A + B) * Offset;
				const std::array Corners{Corner, Corner + A * Extent, Corner + (A + B) * Extent, Corner + B * Extent};
				std::array<FVector2f, 4> Points;
				for (size_t I = 0; I < Points.size(); ++I)
					if (!SceneViewProjection::ProjectWorldToViewport(View, Corners[I], Points[I])) return {};
				if (PointInTriangle(Mouse, Points[0], Points[1], Points[2]) || PointInTriangle(Mouse, Points[0], Points[2], Points[3]))
					return FGizmoInputHit{0.0f, 1};
				return {};
			}
			void Draw(FSceneView& View, const FFrame& Display, bool bHovered, bool bActive) const override
			{
				const auto A = Axis(Display, First), B = Axis(Display, Second);
				FMatrix Matrix(1.0);
				Matrix[0] = FVector4(A * (Display.WorldScale * Extent), 0.0);
				Matrix[1] = FVector4(B * (Display.WorldScale * Extent), 0.0);
				Matrix[2] = FVector4(Math::Cross(A, B) * (Display.WorldScale * 0.01), 0.0);
				Matrix[3] = FVector4(Display.Pivot + (A + B) * (Display.WorldScale * Offset), 1.0);
				View.OverlayPrimitives.push_back({EViewOverlayShape::Plane, Matrix, ColorForHandle(Handle, bHovered, bActive, 0.36f)});
			}
		private:
			FVector3 DragNormal(const FSceneView&, const FVector3&) const override { return Math::Cross(Axis(Frame, First), Axis(Frame, Second)); }
			auto ApplyParameter(FTransform Initial, const FVector3& Point, const FVector2f&, const FSnap& Settings) const
				-> std::optional<FTransform> override { return Translate(Initial, Point - Start, Settings); }
			static constexpr double Offset = 0.22, Extent = 0.20;
			size_t First, Second;
		};

		class FAxisAngleHandle final : public FPlanarDrag
		{
		public:
			FAxisAngleHandle(const FFrame& Frame, size_t InAxis)
				: FPlanarDrag(Frame, AxisHandles[InAxis]), AxisIndex(InAxis) {}

			auto HitTest(const FSceneView& View, const FVector2f& Mouse) const -> std::optional<FGizmoInputHit> override
			{
				const auto U = Axis(Frame, (AxisIndex + 1) % 3), V = Axis(Frame, (AxisIndex + 2) % 3);
				FVector2f Previous;
				bool bPrevious = false;
				float Best = HitRadiusPixels;
				for (uint32 Segment = 0; Segment <= 64; ++Segment)
				{
					const double Angle = Math::TwoPi<double>() * Segment / 64.0;
					const auto Point = Frame.Pivot + (U * std::cos(Angle) + V * std::sin(Angle)) * static_cast<double>(Frame.WorldScale);
					FVector2f Current;
					const bool bCurrent = SceneViewProjection::ProjectWorldToViewport(View, Point, Current);
					if (bCurrent && bPrevious) Best = std::min(Best, DistanceToSegment(Mouse, Previous, Current));
					if (bCurrent) Previous = Current;
					bPrevious = bCurrent;
				}
				return NearHandle(Best);
			}
			void Draw(FSceneView& View, const FFrame& Display, bool bHovered, bool bActive) const override
			{
				const auto Matrix = Math::TranslationMatrix(Display.Pivot) * Math::RotationMatrix(RotationFromX(Axis(Display, AxisIndex)))
					* Math::ScaleMatrix(FVector3(Display.WorldScale));
				View.OverlayPrimitives.push_back({EViewOverlayShape::Ring, Matrix, ColorForHandle(Handle, bHovered, bActive, 1.0f)});
			}
		private:
			FVector3 DragNormal(const FSceneView&, const FVector3&) const override { return Axis(Frame, AxisIndex); }
			auto ApplyParameter(FTransform Initial, const FVector3& Point, const FVector2f&, const FSnap& Settings) const
				-> std::optional<FTransform> override
			{
				const auto From = Start - Frame.Pivot, To = Point - Frame.Pivot;
				if (Math::LengthSquared(To) <= GizmoTolerance) return {};
				double Angle = std::atan2(Math::Dot(Normal, Math::Cross(From, To)), Math::Dot(From, To));
				if (Settings.bEnabled) Angle = Math::DegreesToRadians(Snap(Math::RadiansToDegrees(Angle), Settings.RotationDegrees));
				Initial.Rotation = Math::Normalize(Math::MakeQuaternionFromAxisAngleRadians(Angle, Normal) * Initial.Rotation);
				return Initial;
			}
			size_t AxisIndex;
		};

		class FUniformScaleHandle final : public FPlanarDrag
		{
		public:
			explicit FUniformScaleHandle(const FFrame& Frame) : FPlanarDrag(Frame, EHandle::Uniform) {}
			auto HitTest(const FSceneView& View, const FVector2f& Mouse) const -> std::optional<FGizmoInputHit> override
			{
				FVector2f Center;
				if (SceneViewProjection::ProjectWorldToViewport(View, Frame.Pivot, Center) && Math::Length(Mouse - Center) <= HitRadiusPixels)
					return FGizmoInputHit{0.0f, 1};
				return {};
			}
			void Draw(FSceneView& View, const FFrame& Display, bool bHovered, bool bActive) const override
			{
				const auto Matrix = Math::TranslationMatrix(Display.Pivot) * Math::ScaleMatrix(FVector3(Display.WorldScale * 0.13f));
				View.OverlayPrimitives.push_back({EViewOverlayShape::Box, Matrix, ColorForHandle(Handle, bHovered, bActive, 1.0f)});
			}
		private:
			FVector3 DragNormal(const FSceneView& View, const FVector3&) const override { return Math::Normalize(View.ViewLocation - Frame.Pivot); }
			auto ApplyParameter(FTransform Initial, const FVector3&, const FVector2f& Position, const FSnap& Settings) const
				-> std::optional<FTransform> override
			{
				Initial.Scale3D *= ScaleFactor((StartY - Position.y) / TransformGizmoPixels, Settings);
				return Initial;
			}
		};
	}

	auto MakeTransformHandleBehaviors(ETransformGizmoMode Mode, const FTransformGizmoHandleFrame& Frame)
		-> std::vector<std::unique_ptr<FTransformHandleBehavior>>
	{
		std::vector<std::unique_ptr<FTransformHandleBehavior>> Handles;
		for (size_t AxisIndex = 0; AxisIndex < 3; ++AxisIndex)
		{
			if (Mode == ETransformGizmoMode::Rotate)
				Handles.push_back(std::make_unique<FAxisAngleHandle>(Frame, AxisIndex));
			else
				Handles.push_back(std::make_unique<FAxisPositionHandle>(Frame, AxisIndex, Mode == ETransformGizmoMode::Scale));
		}
		if (Mode == ETransformGizmoMode::Translate)
		{
			Handles.push_back(std::make_unique<FPlanePositionHandle>(Frame, EHandle::XY, 0, 1));
			Handles.push_back(std::make_unique<FPlanePositionHandle>(Frame, EHandle::XZ, 0, 2));
			Handles.push_back(std::make_unique<FPlanePositionHandle>(Frame, EHandle::YZ, 1, 2));
		}
		else if (Mode == ETransformGizmoMode::Scale)
			Handles.push_back(std::make_unique<FUniformScaleHandle>(Frame));
		return Handles;
	}
}
