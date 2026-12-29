#include "Customizations/CameraEditorCustomizations.h"

#include "Customizations/VisualizationArrow.h"
#include "Engine/Actor.h"
#include "Components/CameraComponent.h"
#include "Math/Operations.h"
#include "EditorStyle.h"
#include "Viewport/EditorPrimitiveDrawing.h"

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

				const auto& Style = FEditorStyle::Get().GetVisuals();
				const auto Color = Context.bSelected ? Style.SelectionPrimary : Style.ViewportText;
				const std::optional<FVector4f> HoverColor = Context.bSelected
					? std::nullopt
					: std::optional<FVector4f>{Style.Info};

				const FVector3 Origin = Camera->GetWorldLocation();
				Collector.AddIcon({
					.Icon = EEditorVisualizationIcon::Camera,
					.WorldPosition = Origin,
					.Color = Color,
					.SizePixels = Style.Pixels(Context.bSelected ? 40.0f : 36.0f),
					.HitPaddingPixels = Style.Pixels(4.0f),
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
				// The framing guide has a fixed depth in world space, independent of editor zoom.
				constexpr double GuideDepth = 3.0;
				const bool bFull = Context.bShowFullCameraFrustum;
				const double FrameDepth = bFull ? FarDistance : std::min(GuideDepth, FarDistance);
				const double RenderDistance = Camera->GetViewRenderDistance();
				const FVector3 Vertical = Up * HalfFovTangent;
				const FVector3 Horizontal = Right * (HalfFovTangent * AspectRatio);
				const std::array<FVector3, 4> Rays{
					Forward + Vertical + Horizontal, Forward + Vertical - Horizontal,
					Forward - Vertical - Horizontal, Forward - Vertical + Horizontal};

				auto EdgeColor = Color;
				EdgeColor.a *= 0.55f;
				const float HitTolerance = Style.Pixels(5.0f);
				auto AddEdge = [&](const FVector3& Start, const FVector3& End) {
					Collector.AddLine({Start, End, EdgeColor, Style.Pixels(1.25f), HitTolerance, 10, Actor, Camera});
				};
				auto AddFrameLine = [&](const FVector3& Start, const FVector3& End) {
					Collector.AddLine({Start, End, Color, Style.Pixels(2.0f), HitTolerance, 10, Actor, Camera});
				};
				for (size_t Index = 0; Index < Rays.size(); ++Index)
				{
					const FVector3& A = Rays[Index];
					const FVector3& B = Rays[(Index + 1) % Rays.size()];
					const FVector3 Corner = Origin + A * FrameDepth;
					AddFrameLine(Corner, Origin + B * FrameDepth);
					if (!bFull)
					{
						AddEdge(Origin, Corner);
						continue;
					}

					const FVector3 NearCorner = Origin + A * NearDistance;
					AddEdge(NearCorner, Origin + B * NearDistance);
					AddEdge(NearCorner, Corner);
					if (RenderDistance > NearDistance && RenderDistance < FarDistance)
					{
						Collector.AddLine({.Start = Origin + A * RenderDistance, .End = Origin + B * RenderDistance,
							.Color = Style.Info, .WidthPixels = Style.Pixels(1.5f), .Actor = Actor, .Component = Camera,
							.Pattern = ESimpleElementLinePattern::Dashed, .bHitTest = false});
					}
				}

				const FVector3 Top = Origin + (Forward + Vertical) * FrameDepth;
				const double MarkerSize = FrameDepth * HalfFovTangent * std::min(AspectRatio, 1.0) * 0.22;
				const FVector3 Apex = Top + Up * MarkerSize;
				AddFrameLine(Top - Right * MarkerSize, Apex);
				AddFrameLine(Top + Right * MarkerSize, Apex);

				// Wide lenses flatten the cone, but the facing cue must still clear the camera icon.
				const double PixelScale = WorldUnitsPerPixel(Context.View, Origin);
				if (PixelScale == 0.0) return;
				const double Length = std::min(FrameDepth * 0.75, PixelScale * Style.Pixels(90.0f));
				DrawVisualizationArrow(Origin, Forward, Right, Up, Length, Length * 0.22, Length * 0.1,
					[&](const FVector3& Start, const FVector3& End) {
						Collector.AddLine({Start, End, Color, Style.Pixels(2.0f), HitTolerance, 20, Actor, Camera});
					});
			}
		};

	} // namespace

	auto CreateCameraComponentVisualizer() -> std::shared_ptr<IComponentEditorVisualizer>
	{
		return std::make_shared<FCameraComponentVisualizer>();
	}

}
