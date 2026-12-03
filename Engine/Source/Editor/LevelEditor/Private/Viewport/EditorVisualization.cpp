#include "Viewport/EditorVisualization.h"
#include "Viewport/EditorPrimitiveDrawing.h"
#include "Components/ActorComponent.h"
#include "Engine/Actor.h"
#include "Math/Operations.h"
#include "SceneViewProjection.h"

namespace Durin::LevelEditor
{
	namespace
	{
		auto DistanceToSegment(const FVector2f& Point, const FVector2f& A, const FVector2f& B, float& OutT) -> float
		{
			const FVector2f Segment = B - A;
			const float LengthSquared = Math::LengthSquared(Segment);
			OutT = LengthSquared > 1.e-6f ? std::clamp(Math::Dot(Point - A, Segment) / LengthSquared, 0.0f, 1.0f) : 0.0f;
			return Math::Length(Point - (A + Segment * OutT));
		}

		auto GetScreenSizedBoxTransform(const FSceneView& View, const FEditorVisualizationBox& Box) -> std::optional<FMatrix>
		{
			const FVector4 Clip = View.ViewProjectionMatrix * FVector4(Box.WorldPosition, 1.0);
			const double ProjectionScale = Math::Length(FVector3(
				View.ProjectionMatrix[0][1], View.ProjectionMatrix[1][1], View.ProjectionMatrix[2][1]));
			if (!std::isfinite(Clip.w) || Clip.w <= 1.e-8 || !std::isfinite(ProjectionScale) || ProjectionScale <= 1.e-8) return std::nullopt;
			const double WorldSize = Box.SizePixels * 2.0 * Clip.w / (ProjectionScale * std::max(1u, View.ViewRect.Height));
			if (!std::isfinite(WorldSize) || WorldSize <= 0.0) return std::nullopt;
			return Math::TranslationMatrix(Box.WorldPosition) * Math::ScaleMatrix(FVector3(WorldSize));
		}
	} // namespace

	auto FEditorVisualizationCollector::AddLine(const FEditorVisualizationLine& Line) -> void
	{
		if (!Line.Actor.IsValid() || !Line.Component.IsValid() || !std::isfinite(Line.WidthPixels) || !std::isfinite(Line.HitTolerancePixels)
			|| !std::isfinite(Line.PatternPeriodPixels)) return;
		if (Math::Length(Line.End - Line.Start) <= SmallNumber) return;
		Lines.push_back(Line);
	}

	auto FEditorVisualizationCollector::AddIcon(const FEditorVisualizationIcon& Icon) -> void
	{
		if (!Icon.Actor.IsValid() || !Icon.Component.IsValid() || !std::isfinite(Icon.SizePixels) || !std::isfinite(Icon.HitPaddingPixels)
			|| Icon.SizePixels <= 0.0f || Icon.HitPaddingPixels < 0.0f) return;
		Icons.push_back(Icon);
	}

	auto FEditorVisualizationCollector::AddBox(const FEditorVisualizationBox& Box) -> void
	{
		if (!Box.Actor.IsValid() || !Box.Component.IsValid() || !std::isfinite(Box.SizePixels) || !std::isfinite(Box.HitPaddingPixels)
			|| Box.SizePixels <= 0.0f || Box.HitPaddingPixels < 0.0f) return;
		Boxes.push_back(Box);
	}

	auto FEditorVisualizationCollector::AddPrimitive(const FEditorVisualizationPrimitive& Primitive) -> void
	{
		if (!Primitive.Actor.IsValid() || !Primitive.Component.IsValid()
			|| !Math::IsFinite(Primitive.LocalToWorld)) return;
		Primitives.push_back(Primitive);
	}

	auto FEditorVisualizationCollector::AppendToView(FSceneView& View, const FEditorVisualizationHit* Hovered) const -> void
	{
		for (const FEditorVisualizationLine& Line : Lines)
		{
			const AActor* Actor = Line.Actor.Get();
			if (!Actor || !Line.Component.IsValid()) continue;
			const bool bHovered = Hovered && Actor == Hovered->Actor && Line.Component.Get() == Hovered->Component && Line.Element == Hovered->Element;
			const FVector4f& Color = bHovered && Line.HoverColor ? *Line.HoverColor : Line.Color;
			SubmitXRayVisibleLine(View, Line.Start, Line.End, Color,
				{.WidthPixels = Line.WidthPixels, .Pattern = Line.Pattern,
					.PatternPeriodPixels = Line.PatternPeriodPixels});
		}
		for (const FEditorVisualizationIcon& Icon : Icons)
		{
			const AActor* Actor = Icon.Actor.Get();
			if (!Actor || !Icon.Component.IsValid()) continue;
			const bool bHovered = Hovered && Actor == Hovered->Actor && Icon.Component.Get() == Hovered->Component && Icon.Element == Hovered->Element;
			const FVector4f& Color = bHovered && Icon.HoverColor ? *Icon.HoverColor : Icon.Color;
			SubmitXRayVisibleIcon(View, Icon.Icon, Icon.WorldPosition,
				Color, Icon.SizePixels);
		}
		View.OverlayPrimitives.reserve(
			View.OverlayPrimitives.size() + Primitives.size() + Boxes.size());
		for (const FEditorVisualizationPrimitive& Primitive : Primitives)
		{
			const AActor* Actor = Primitive.Actor.Get();
			if (!Actor || !Primitive.Component.IsValid()) continue;
			const bool bHovered = Hovered && Actor == Hovered->Actor
				&& Primitive.Component.Get() == Hovered->Component
				&& Primitive.Element == Hovered->Element;
			const FVector4f& Color = bHovered && Primitive.HoverColor
				? *Primitive.HoverColor : Primitive.Color;
			View.OverlayPrimitives.push_back({
				Primitive.Shape, Primitive.LocalToWorld, Color});
		}
		for (const FEditorVisualizationBox& Box : Boxes)
		{
			const AActor* Actor = Box.Actor.Get();
			if (!Actor || !Box.Component.IsValid()) continue;
			const std::optional<FMatrix> LocalToWorld = GetScreenSizedBoxTransform(View, Box);
			if (!LocalToWorld) continue;
			const bool bHovered = Hovered && Actor == Hovered->Actor && Box.Component.Get() == Hovered->Component && Box.Element == Hovered->Element;
			const FVector4f& Color = bHovered && Box.HoverColor ? *Box.HoverColor : Box.Color;
			View.OverlayPrimitives.push_back({EViewOverlayShape::Box, *LocalToWorld, Color});
		}
	}

	auto FEditorVisualizationCollector::AppendToView(FSceneView& View, const AActor* HoveredActor) const -> void
	{
		FEditorVisualizationHit Hit;
		Hit.Actor = const_cast<AActor*>(HoveredActor);
		for (const FEditorVisualizationLine& Line : Lines)
		{
			const AActor* Actor = Line.Actor.Get();
			if (!Actor || !Line.Component.IsValid()) continue;
			const FVector4f& Color = Actor == Hit.Actor && Line.HoverColor ? *Line.HoverColor : Line.Color;
			SubmitXRayVisibleLine(View, Line.Start, Line.End, Color,
				{.WidthPixels = Line.WidthPixels, .Pattern = Line.Pattern,
					.PatternPeriodPixels = Line.PatternPeriodPixels});
		}
		for (const FEditorVisualizationIcon& Icon : Icons)
		{
			const AActor* Actor = Icon.Actor.Get();
			if (!Actor || !Icon.Component.IsValid()) continue;
			const FVector4f& Color = Actor == Hit.Actor && Icon.HoverColor ? *Icon.HoverColor : Icon.Color;
			SubmitXRayVisibleIcon(View, Icon.Icon, Icon.WorldPosition,
				Color, Icon.SizePixels);
		}
		View.OverlayPrimitives.reserve(
			View.OverlayPrimitives.size() + Primitives.size() + Boxes.size());
		for (const FEditorVisualizationPrimitive& Primitive : Primitives)
		{
			const AActor* Actor = Primitive.Actor.Get();
			if (!Actor || !Primitive.Component.IsValid()) continue;
			const FVector4f& Color = Actor == Hit.Actor && Primitive.HoverColor
				? *Primitive.HoverColor : Primitive.Color;
			View.OverlayPrimitives.push_back({
				Primitive.Shape, Primitive.LocalToWorld, Color});
		}
		for (const FEditorVisualizationBox& Box : Boxes)
		{
			const AActor* Actor = Box.Actor.Get();
			if (!Actor || !Box.Component.IsValid()) continue;
			const std::optional<FMatrix> LocalToWorld = GetScreenSizedBoxTransform(View, Box);
			if (!LocalToWorld) continue;
			const FVector4f& Color = Actor == Hit.Actor && Box.HoverColor ? *Box.HoverColor : Box.Color;
			View.OverlayPrimitives.push_back({EViewOverlayShape::Box, *LocalToWorld, Color});
		}
	}

	auto FEditorVisualizationCollector::HitTest(const FSceneView& View, const FVector2f& ViewportPosition) const -> FEditorVisualizationHit
	{
		FEditorVisualizationHit Best;
		FVector3 RayOrigin, RayDirection;
		if (!SceneViewProjection::BuildViewportRay(View, ViewportPosition, RayOrigin, RayDirection)) return Best;
		(void)RayDirection;
		for (const FEditorVisualizationBox& Box : Boxes)
		{
			AActor* Actor = Box.Actor.Get();
			DActorComponent* Component = Box.Component.Get();
			if (!Actor || !Component) continue;
			FVector2f ScreenPosition;
			if (!SceneViewProjection::ProjectWorldToViewport(View, Box.WorldPosition, ScreenPosition)) continue;
			const float HitHalfExtent = Box.SizePixels * 0.5f + Box.HitPaddingPixels;
			const FVector2f Delta = Math::Abs(ViewportPosition - ScreenPosition);
			if (Delta.x > HitHalfExtent || Delta.y > HitHalfExtent) continue;
			const double Distance = Math::Length(Box.WorldPosition - RayOrigin);
			if (!std::isfinite(Distance)) continue;
			if (Distance < Best.Distance - 1.e-6 || (std::abs(Distance - Best.Distance) <= 1.e-6 && Box.HitPriority > Best.Priority))
				Best = {Actor, Component, Box.Element, Distance, Box.HitPriority, Box.bDepthIndependentHit};
		}
		for (const FEditorVisualizationIcon& Icon : Icons)
		{
			AActor* Actor = Icon.Actor.Get();
			DActorComponent* Component = Icon.Component.Get();
			if (!Actor || !Component) continue;
			FVector2f ScreenPosition;
			if (!SceneViewProjection::ProjectWorldToViewport(View, Icon.WorldPosition, ScreenPosition)) continue;
			const float HitHalfExtent = Icon.SizePixels * 0.5f + Icon.HitPaddingPixels;
			const FVector2f Delta = Math::Abs(ViewportPosition - ScreenPosition);
			if (Delta.x > HitHalfExtent || Delta.y > HitHalfExtent) continue;
			const double Distance = Math::Length(Icon.WorldPosition - RayOrigin);
			if (!std::isfinite(Distance)) continue;
			if (Distance < Best.Distance - 1.e-6 || (std::abs(Distance - Best.Distance) <= 1.e-6 && Icon.HitPriority > Best.Priority))
				Best = {Actor, Component, Icon.Element, Distance, Icon.HitPriority, Icon.bDepthIndependentHit};
		}
		for (const FEditorVisualizationLine& Line : Lines)
		{
			AActor* Actor = Line.Actor.Get();
			DActorComponent* Component = Line.Component.Get();
			if (!Line.bHitTest || !Actor || !Component) continue;
			if (Best.bDepthIndependent && Best.Priority >= Line.HitPriority) continue;
			FVector2f StartScreen, EndScreen;
			if (!SceneViewProjection::ProjectWorldToViewport(View, Line.Start, StartScreen) || !SceneViewProjection::ProjectWorldToViewport(View, Line.End, EndScreen)) continue;
			float T = 0.0f;
			if (DistanceToSegment(ViewportPosition, StartScreen, EndScreen, T) > std::max(Line.HitTolerancePixels, Line.WidthPixels * 0.5f)) continue;
			const FVector3 HitLocation = Math::Lerp(Line.Start, Line.End, static_cast<double>(T));
			const double Distance = Math::Length(HitLocation - RayOrigin);
			if (!std::isfinite(Distance)) continue;
			if (Distance < Best.Distance - 1.e-6 || (std::abs(Distance - Best.Distance) <= 1.e-6 && Line.HitPriority > Best.Priority))
				Best = {Actor, Component, Line.Element, Distance, Line.HitPriority, false};
		}
		return Best;
	}
} // namespace Durin::LevelEditor
