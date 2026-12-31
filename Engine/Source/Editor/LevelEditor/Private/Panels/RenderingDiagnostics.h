#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	struct FRDGPassCapture;
	struct FRDGCapture;
	struct FRDGParameterCapture;
	struct FRDGResourceCapture;
	struct FEngineFrameTiming;
	struct FSceneViewportStatisticsSnapshot;
}

namespace Durin::LevelEditor::Diagnostics
{
	enum class EMetricKind { Value, Summary, Section };

	struct FMetric
	{
		std::string Label, Value;
		const char* Hint = nullptr;
		EMetricKind Kind = EMetricKind::Value;
	};

	using FMetrics = std::vector<FMetric>;
	auto Overview(const FSceneViewportStatisticsSnapshot& Snapshot, const FEngineFrameTiming& Timing,
		float FramesPerSecond, const FRDGCapture* Capture) -> FMetrics;
	auto Scene(const FSceneViewportStatisticsSnapshot& Snapshot) -> FMetrics;

	// Data takes precedence when multiple reasons share a wire.
	enum class ELinkKind { Other, WriteOrder, Data };

	// A pass may bind different ranges of one resource as both input and output.
	struct FResourcePorts
	{
		bool Input = false;
		bool Output = false;
		bool operator==(const FResourcePorts&) const = default;
	};

	// Declaration indices need not be contiguous or in execution order.
	struct FPassFilter
	{
		FPassFilter(const FRDGCapture& Capture, std::string_view Filter, bool OnlyData = false);
		bool DataOnly;
		auto Find(uint32 Declaration) const -> size_t;
		std::unordered_map<uint32, size_t> Indices;
		std::vector<bool> Matches, Visible;
		std::vector<size_t> Passes, Rows;

		// Capture indices stay valid when a view hides passes or dependency reasons.
		std::vector<std::map<size_t, FResourcePorts>> ResourceUsers;

		// Links and positions use visible row indices, shared by the list and canvas.
		struct FLink
		{
			size_t From, To;
			std::string Reasons;
			std::vector<uint32> Resources;
			ELinkKind Kind = ELinkKind::Other;
		};
		std::vector<FLink> Links;
		std::vector<size_t> Columns, Lanes, ColumnSizes;
	};

	struct FCaptureState
	{
		uint64 Revision = 0;
		bool Pending = false;
		bool Initialized = false;

		// A failed publication is terminal until the user explicitly requests another frame.
		auto Update(uint64 Latest, bool Available, bool Requested) -> bool
		{
			if (Latest != Revision) Pending = false;
			Revision = Latest;
			const bool Initial = !std::exchange(Initialized, true) && !Available;
			if (Pending || (!Initial && !Requested)) return false;
			Pending = true;
			return true;
		}
	};

	auto PassTypeLabel(const FRDGPassCapture& Pass) -> const char*;
	auto DescribeUse(const FRDGParameterCapture& Use, const FRDGResourceCapture& Resource) -> std::string;
}
