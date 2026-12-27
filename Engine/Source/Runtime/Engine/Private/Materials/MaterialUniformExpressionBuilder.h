#pragma once

#if DURIN_WITH_EDITOR
#include "Materials/MaterialShaderMap.h"

namespace Durin
{
	class FUniformExpressionBuilder
	{
	public:
		FUniformExpressionBuilder() = default;
		ENGINE_API static auto DeclareInputs(std::span<const FMaterialCompilerParameterDeclaration> Parameters)
			-> std::expected<FUniformExpressionBuilder, FMaterialLayoutValidationResult>;
		auto GetData() const -> const FUniformExpressionData& { return Data; }
		// First fit in a deterministic, widest-first traversal. Keep padding at the end of each slot.
		auto AllocateOutput(uint8 Width) -> std::optional<uint16>
		{
			if (!Width || Width > 4) return {};
			auto& OutputWidths = Data.Preshader.OutputWidths;
			const auto It = std::ranges::find_if(OutputWidths, [Width](uint8 Used) { return Used + Width <= 4; });
			if (It == OutputWidths.end())
			{
				if (OutputWidths.size() >= FMaterialPreshader::MaxOutputs) return {};
				OutputWidths.push_back(Width);
				return static_cast<uint16>(4 * (OutputWidths.size() - 1));
			}
			const auto Offset = static_cast<uint16>(4 * (It - OutputWidths.begin()) + *It);
			*It += Width;
			return Offset;
		}

		auto AddLoad(FMaterialNumericLoad Load) -> void { Data.Preshader.Loads.push_back(Load); }
		auto AddConstant(FPreshaderConstant Constant) -> void { Data.Preshader.Constants.push_back(Constant); }
		auto AddInstruction(FPreshaderInstruction Instruction) -> void { Data.Preshader.Instructions.push_back(Instruction); }
		auto SetScratchSlots(uint16 Slots) -> void { Data.Preshader.ScratchSlots = Slots; }
		ENGINE_API auto Finalize(const FMaterialResourceLimits& Limits = {}) && -> FUniformProgramResult;
	private:
		FUniformExpressionData Data;
	};
}
#endif
