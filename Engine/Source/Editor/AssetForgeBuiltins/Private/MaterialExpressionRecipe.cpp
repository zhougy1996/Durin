#include "AssetForge/Builtins/MaterialExpressionRecipe.h"
#include "Materials/MaterialExpression.h"

namespace Durin::AssetForge::Builtins
{
	auto FMaterialExpressionRecipe::Apply(DMaterial& Material) const -> FMaterialProgramValidationResult
	{
		std::vector<DMaterialExpression*> Nodes;
		for (const auto& Expression : Expressions) Nodes.push_back(Expression.Get());
		auto Result = Material.SetMaterialExpressions(Nodes, Outputs);
		if (Result)
		{
			Material.SetRootPosition(OutputPosition.first, OutputPosition.second);
			Material.SetMaterialGraphPresentation(Presentation);
		}
		return Result;
	}
}
