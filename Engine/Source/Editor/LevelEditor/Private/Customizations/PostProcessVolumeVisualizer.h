#pragma once

#include "CoreMinimal.h"
#include "Actors/PostProcessVolume.h"
#include "LevelEditorCustomizations.h"
#include "Math/Operations.h"
#include "MonaImGui.h"

namespace Durin::LevelEditor
{
	class FPostProcessVolumeVisualizer final : public IActorEditorVisualizer
	{
	public:
		auto DrawVisualization(AActor* Actor, const FEditorVisualizationContext& Context,
			FEditorVisualizationCollector& Collector) const -> void override
		{
			auto* Volume = Cast<APostProcessVolume>(Actor);
			auto* Box = Volume ? Volume->GetBox() : nullptr;
			if (!Box) return;
			const auto& Transform = Box->GetWorldTransform();
			const auto& Theme = MonaImGui::GetThemeColor(Context.bSelected
				? MonaImGui::EUIThemeColor::SelectionPrimary : MonaImGui::EUIThemeColor::Info);
			const FVector4f Color(Theme.x, Theme.y, Theme.z, Volume->bEnabled ? 1.f : .45f);
			Collector.AddBox({.WorldPosition = Transform.Translation, .Color = Color,
				.SizePixels = MonaImGui::ScaleUI(14.f), .Actor = Actor, .Component = Box});
			const auto Props = Volume->GetProperties();
			if (Props.bIsUnbound || Props.Size <= 0.) return;

			const auto Extent = glm::abs(Transform.Scale3D) * Box->GetBoxHalfExtent();
			const auto ToWorld = [&](FVector3 Point) { return Transform.Translation + Transform.Rotation * Point; };
			for (int Axis = 0; Axis < 3; ++Axis)
			{
				const int U = (Axis + 1) % 3, V = (Axis + 2) % 3;
				for (double A : {-1., 1.})
					for (double B : {-1., 1.})
					{
						FVector3 Corner = Extent;
						Corner[U] *= A;
						Corner[V] *= B;
						const auto Start = ToWorld(Corner);
						Corner[Axis] *= -1.;
						Collector.AddLine({.Start = Start, .End = ToWorld(Corner), .Color = Color,
							.WidthPixels = MonaImGui::ScaleUI(1.5f), .Actor = Actor, .Component = Box});
					}
				if (!Context.bSelected || !(Props.BlendRadius > 0.) || !std::isfinite(Props.BlendRadius)) continue;

				// Each centre section of the exterior distance field is a rounded rectangle.
				const auto Falloff = [&](FVector3 From, FVector3 To) {
					Collector.AddLine({.Start = ToWorld(From), .End = ToWorld(To), .Color = Color,
						.Actor = Actor, .Component = Box, .Pattern = ESimpleElementLinePattern::Dashed, .bHitTest = false});
				};
				for (double A : {-1., 1.})
					for (double B : {-1., 1.})
					{
						FVector3 Center(0.);
						Center[U] = A * Extent[U];
						Center[V] = B * Extent[V];
						auto Previous = Center;
						Previous[U] += A * Props.BlendRadius;
						auto Across = Previous;
						Across[V] *= -1.;
						if (B > 0.) Falloff(Previous, Across);
						constexpr int Segments = 8;
						for (int I = 1; I <= Segments; ++I)
						{
							const double Angle = Math::TwoPi<double>() * I / (4 * Segments);
							auto Point = Center;
							Point[U] += A * Props.BlendRadius * std::cos(Angle);
							Point[V] += B * Props.BlendRadius * std::sin(Angle);
							Falloff(Previous, Point);
							Previous = Point;
						}
						Across = Previous;
						Across[U] *= -1.;
						if (A > 0.) Falloff(Previous, Across);
					}
			}
		}
	};
}
