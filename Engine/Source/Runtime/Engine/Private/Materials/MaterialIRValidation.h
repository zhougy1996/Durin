#pragma once

#include "Materials/MaterialIR.h"

namespace Durin::MaterialBuildPrivate
{
	auto GetInstructionSignature(const MIR::FNode& Node) -> std::optional<FMaterialProgramNodeSignature>;

	// Only earlier instructions have depths and may be used as operands.
	auto ValidateInstruction(const MIR::FNode& Node, const FMaterialProgramNodeSignature& Signature,
		std::span<const MIR::FNode> Nodes, std::span<const uint32> PreviousDepths, uint32& Depth)
		-> std::expected<EMaterialEvaluationStage, std::string>;
}
