#pragma once

#include "Materials/MaterialIR.h"

namespace Durin::MaterialBuildPrivate
{
	auto GetInstructionSignature(const MIR::FValue& Node) -> std::optional<FMaterialProgramNodeSignature>;

	auto DescribeParameter(const MIR::FValue& Node) -> FMaterialCompilerParameterDeclaration;
	auto ChargeInputText(const MIR::FValue& Node, size_t& RemainingText) -> std::expected<void, std::string>;

	// Emission tracks paths before folding. Detached inputs use their stored edges.
	template<class F>
	auto InputDepth(std::span<const uint32> Uses, size_t EarlierCount, F DepthOf) -> std::expected<uint32, std::string>
	{
		uint32 Depth = 1;
		for (const auto Index : Uses)
		{
			if (Index >= EarlierCount) return std::unexpected("Material IR inputs must refer to an earlier expression.");
			Depth = std::max(Depth, DepthOf(Index) + 1);
		}
		if (Depth > MaterialProgramMaxDepth) return std::unexpected("Expression Build exceeds the IR depth bound.");
		return Depth;
	}

	auto ValidateInstruction(const MIR::FValue& Node, const FMaterialProgramNodeSignature& Signature,
		const MIR::FValueList& Nodes)
		-> std::expected<EMaterialEvaluationStage, std::string>;
}
