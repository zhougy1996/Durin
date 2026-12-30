#include "Materials/MaterialExpressionTypes.h"

namespace Durin
{
	auto IsValidMaterialValueSemantics(const FMaterialValueSemantics& Value) -> bool
	{
		const auto StageBits = static_cast<uint8>(Value.Stages);
		return Value.Type <= EMaterialProgramValueType::MaterialAttributes && StageBits != 0
			&& (StageBits & ~static_cast<uint8>(EMaterialEvaluationStage::Both)) == 0;
	}

	auto GetMaterialValueSemanticsName(const FMaterialValueSemantics& Value)
		-> std::string
	{
		constexpr std::array Types{"Float", "Float2", "Float3", "Float4",
			"Texture2D", "TextureCube", "MaterialAttributes"};
		const auto Type = static_cast<size_t>(Value.Type);
		if (Type >= Types.size()) return "Invalid";
		std::string Result = Types[Type];
		Result += Value.Stages == EMaterialEvaluationStage::Both ? " [Vertex|Pixel]"
			: Value.Stages == EMaterialEvaluationStage::Vertex ? " [Vertex]" : " [Pixel]";
		return Result;
	}
}
