#include "Customizations/CameraEditorCustomizations.h"

#include "Actors/CameraActor.h"
#include "Components/CameraComponent.h"
#include "Engine/Level.h"
#include "Math/Operations.h"
#include "MonaImGui.h"
#include "SceneViewProjection.h"

namespace Durin::LevelEditor
{
	namespace
	{
		// Draws camera icons and frusta for camera components in the level viewport.
		class FCameraComponentVisualizer final : public IComponentEditorVisualizer
		{
		public:
			auto DrawVisualization(DActorComponent* Component, const FEditorVisualizationContext& Context, FEditorVisualizationCollector& Collector) const -> void override
			{
				auto* Camera = Cast<DCameraComponent>(Component);
				AActor* Actor = Camera ? Camera->GetOwner() : nullptr;
				if (!Camera || !Actor || Context.View.ViewRect.Height == 0) return;

				const bool bPrimary = Context.Level && Context.Level->GetPrimaryCameraActor() == Actor;
				const MonaImGui::EUIThemeColor ThemeColor = Context.bSelected ? MonaImGui::EUIThemeColor::SelectionPrimary
					: bPrimary ? MonaImGui::EUIThemeColor::Success
					: MonaImGui::EUIThemeColor::ViewportText;
				const ImVec4& ImColor = MonaImGui::GetThemeColor(ThemeColor);
				const FVector4f Color{ImColor.x, ImColor.y, ImColor.z, ImColor.w};
				const ImVec4& ImHoverColor = MonaImGui::GetThemeColor(MonaImGui::EUIThemeColor::Info);
				const std::optional<FVector4f> HoverColor = Context.bSelected
					? std::nullopt
					: std::optional<FVector4f>{{ImHoverColor.x, ImHoverColor.y, ImHoverColor.z, ImHoverColor.w}};

				const FVector3 Origin = Camera->GetWorldLocation();
				Collector.AddIcon({
					.Icon = EEditorVisualizationIcon::Camera,
					.WorldPosition = Origin,
					.Color = Color,
					.SizePixels = MonaImGui::ScaleUI(Context.bSelected ? 40.0f : 36.0f),
					.HitPaddingPixels = MonaImGui::ScaleUI(4.0f),
					.HitPriority = 100,
					.Actor = Actor,
					.Component = Camera,
					.bDepthIndependentHit = true,
					.HoverColor = HoverColor,
				});
				if (!Context.bSelected) return;

				const FQuat Rotation = Camera->GetWorldRotation();
				const FVector3 Forward = Math::Normalize(Rotation * FVectorConstants::Forward);
				const FVector3 Right = Math::Normalize(Rotation * FVectorConstants::Right);
				const FVector3 Up = Math::Normalize(Rotation * FVectorConstants::Up);
				const double NearDistance = Camera->GetNearClip();
				const double FarDistance = Camera->GetFarClip();
				const double HalfFovTangent = std::tan(
					Math::DegreesToRadians(static_cast<double>(Camera->GetFieldOfViewDegrees())) * 0.5);
				const double ViewportAspectRatio = static_cast<double>(Context.View.ViewRect.Width) / Context.View.ViewRect.Height;
				const double AspectRatio = Camera->ResolveAspectRatio(static_cast<float>(ViewportAspectRatio));
				const double SafeAspectRatio = std::max(AspectRatio, 0.001);
				auto MakePlaneCorners = [&](double PlaneDistance) {
					const double HalfHeight = HalfFovTangent * PlaneDistance;
					const double HalfWidth = HalfHeight * SafeAspectRatio;
					const FVector3 Center = Origin + Forward * PlaneDistance;
					return std::array<FVector3, 4>{
						Center + Right * HalfWidth + Up * HalfHeight,
						Center - Right * HalfWidth + Up * HalfHeight,
						Center - Right * HalfWidth - Up * HalfHeight,
						Center + Right * HalfWidth - Up * HalfHeight,
					};
				};
				const std::array<FVector3, 4> NearCorners = MakePlaneCorners(NearDistance);
				const std::array<FVector3, 4> FarCorners = MakePlaneCorners(FarDistance);
				const float Width = 2.5f;

				auto AddLine = [&](const FVector3& Start, const FVector3& End, ESimpleElementLinePattern Pattern = ESimpleElementLinePattern::Solid, int32 Priority = 10) {
					Collector.AddLine({Start, End, Color, Width, 7.0f, Priority, Actor, Camera, Pattern, 12.0f});
				};
				for (size_t Index = 0; Index < NearCorners.size(); ++Index)
				{
					const size_t Next = (Index + 1) % NearCorners.size();
					AddLine(NearCorners[Index], NearCorners[Next]);
					AddLine(NearCorners[Index], FarCorners[Index]);
					AddLine(FarCorners[Index], FarCorners[Next]);
				}
				// Keep the orientation cue stable in world space instead of tying it to the editor view distance.
				const double DirectionLength = std::max(NearDistance, FarDistance * 0.1);
				const ImVec4& ImForwardColor = MonaImGui::GetThemeColor(MonaImGui::EUIThemeColor::AxisX);
				const FVector4f ForwardColor{ImForwardColor.x, ImForwardColor.y, ImForwardColor.z, ImForwardColor.w};
				Collector.AddLine({Origin, Origin + Forward * DirectionLength, ForwardColor, 3.0f, 7.0f, 20, Actor, Camera});
			}
		};

	} // namespace

	auto CreateCameraComponentVisualizer() -> std::shared_ptr<IComponentEditorVisualizer>
	{
		return std::make_shared<FCameraComponentVisualizer>();
	}

}
