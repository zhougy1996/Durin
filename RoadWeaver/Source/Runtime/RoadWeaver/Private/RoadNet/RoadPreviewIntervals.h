#pragma once

#include "RoadNet/RoadNetActor.h"

namespace Durin::RoadNet
{
	struct FRoadPreviewInterval { FActorGeneratedComponentKey Key; FSplineMeshParams Params; };

	inline void BuildRoadPreviewIntervals(const DRoadNet& RoadNet, const FBox& Bounds,
		std::vector<FRoadPreviewInterval>& Specs, std::vector<std::shared_ptr<const FRoadAlignment>>& Candidates)
	{
		std::string OutError;
		for (const auto& Road : RoadNet.GetRoads())
		{
			std::shared_ptr<const FRoadAlignment> Alignment;
			if (!FRoadAlignment::Build(Road, RoadNet.GetDefinition().Planet, Alignment, OutError)) throw std::runtime_error(OutError);
			FRoadSample Start;
			if (!Alignment->Sample(0, Start, OutError)) throw std::runtime_error(OutError);
			double Left = 0, Right = 0;
			for (const auto& Extent : Start.Lanes)
			{
				Left = std::min(Left, Extent.MinimumMeters);
				Right = std::max(Right, Extent.MaximumMeters);
			}
			for (const auto& Section : Road.LaneSections)
			{
				double SectionLeft = 0, SectionRight = 0;
				for (const auto& Lane : Section.Lanes)
					if (Lane.Index > 0) SectionRight += Lane.WidthMeters; else SectionLeft -= Lane.WidthMeters;
				if (std::abs(SectionLeft - Left) > RoadEndpointTolerance || std::abs(SectionRight - Right) > RoadEndpointTolerance)
					throw std::runtime_error("P0 preview requires constant left and right road widths across all sections.");
			}
			for (const auto& Interval : Alignment->GetIntervals())
			{
				auto Params = Interval.Params;
				Params.SourceForwardMin = Bounds.Min.x;
				Params.SourceForwardMax = Bounds.Max.x;
				Params.StartScale.x = Params.EndScale.x = (Right - Left) / (Bounds.Max.y - Bounds.Min.y);
				Params.StartOffset.x = Params.EndOffset.x = (Right + Left) * 0.5
					- (Bounds.Max.y + Bounds.Min.y) * 0.5 * Params.StartScale.x;
				FSplineMeshParams Normalized;
				const auto Validation = FSplineMeshDeformer::Normalize(Params, Normalized);
				if (!Validation) throw std::runtime_error(FormatSplineMeshValidationError(Validation.Error));
				Specs.push_back({{FName(std::format("Road-{}-{}", Interval.SegmentIndex, Interval.SubdivisionKey)),
					Road.Id}, Normalized});
			}
			Candidates.push_back(std::move(Alignment));
		}
	}
}
