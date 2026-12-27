#pragma once

#include "CoreMinimal.h"
#include "ViewRenderStatistics.h"

namespace Durin::LevelEditor
{
	inline auto FormatViewportStatistic(uint64 Value) -> std::string
	{
		if (Value < 1000) return std::to_string(Value);
		if (Value < 1'000'000)
			return std::format("{:.1f}K", static_cast<double>(Value) / 1000.0);
		if (Value < 1'000'000'000)
			return std::format("{:.2f}M", static_cast<double>(Value) / 1'000'000.0);
		return std::format("{:.2f}B", static_cast<double>(Value) / 1'000'000'000.0);
	}

	inline auto VisitViewportSummary(const FSceneViewStatistics& Statistics, float IntervalMs, auto&& Row) -> void
	{
		Row("Frame interval", std::format("{:.2f} ms", IntervalMs));
		Row("Submitted", FormatViewportStatistic(Statistics.Visibility.SubmittedPrimitives));
		Row("Passed frustum", FormatViewportStatistic(Statistics.Visibility.FrustumVisiblePrimitives));
		Row("Occlusion culled", FormatViewportStatistic(Statistics.Visibility.OcclusionCulledPrimitives));
		Row("Visible", FormatViewportStatistic(Statistics.Visibility.VisiblePrimitives));
		Row("Main pass relevant", FormatViewportStatistic(Statistics.Visibility.DrawRelevantPrimitives));
		Row("Triangles", FormatViewportStatistic(Statistics.Summary.Triangles));
		Row("Draw calls", FormatViewportStatistic(Statistics.Summary.DrawCalls));
	}
}
