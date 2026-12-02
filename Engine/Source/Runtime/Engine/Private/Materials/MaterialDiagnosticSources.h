#pragma once

#include "Materials/MaterialProgramCompiler.h"

namespace Durin::MaterialBuildPrivate
{
	inline auto IndexMaterialSources(std::span<const MIR::FSource> Sources) -> std::vector<FMaterialTranslationSourceIndex>
	{
		std::vector<FMaterialTranslationSourceIndex> Indices;
		Indices.reserve(Sources.size());
		for (const auto& Source : Sources) Indices.push_back({Source.SourceOrdinal, Source.ExpressionIndex});
		return Indices;
	}

	inline auto CanRebindMaterialSources(std::span<const MIR::FSource> Captured, std::span<const FMaterialTranslationSourceIndex> Indices) -> bool
	{
		return std::ranges::all_of(Indices, [&](const auto& Index) { return Index.SourceOrdinal < Captured.size(); });
	}

	inline auto RebindMaterialSources(std::span<const MIR::FSource> Captured, std::span<const FMaterialTranslationSourceIndex> Locations) -> std::vector<MIR::FSource>
	{
		std::vector<MIR::FSource> Sources;
		Sources.reserve(Locations.size());
		for (const auto& Location : Locations)
		{
			if (Location.SourceOrdinal >= Captured.size()) return {};
			auto& Source = Sources.emplace_back(Captured[Location.SourceOrdinal]);
			Source.ExpressionIndex = Location.ExpressionIndex;
			Source.SourceOrdinal = Location.SourceOrdinal;
		}
		return Sources;
	}

	inline auto SetDiagnosticOrigin(FMaterialProgramDiagnostic& Diagnostic, const MIR::FSource& Source) -> void
	{
		Diagnostic.NodeId = Source.NodeId;
		Diagnostic.PortId = Source.PortId;
		Diagnostic.FunctionAssetPath = Source.FunctionAssetPath;
		Diagnostic.CallPath = Source.CallPath;
	}
}
