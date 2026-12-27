#pragma once

#include "CoreMinimal.h"

#if DURIN_WITH_EDITOR
#include "Materials/MaterialIR.h"

namespace Durin::MaterialBuildPrivate
{

	auto ChargeInputText(const MIR::FValue& Node, size_t& RemainingText) -> std::expected<void, std::string>;

	// Only stored edges contribute to the MIR depth.
	inline auto InputDepth(std::span<const uint32> Uses, std::span<const uint32> Earlier) -> std::expected<uint32, std::string>
	{
		uint32 Depth = 1;
		for (const auto Index : Uses)
		{
			if (Index >= Earlier.size()) return std::unexpected("Material IR inputs must refer to an earlier expression.");
			Depth = std::max(Depth, Earlier[Index] + 1);
		}
		if (Depth > MaterialProgramMaxDepth) return std::unexpected("Expression Build exceeds the IR depth bound.");
		return Depth;
	}

	auto ValidateInstruction(const MIR::FValue& Node, const MIR::FValueList& Nodes)
		-> std::expected<EMaterialEvaluationStage, std::string>;
}
#endif
