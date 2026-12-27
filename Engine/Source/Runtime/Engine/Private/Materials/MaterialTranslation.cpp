#include "MaterialCompileTypes.h"
#include "MaterialTranslation.h"
#include "Materials/MaterialShaderMap.h"
#if DURIN_WITH_EDITOR
namespace Durin::MaterialBuildPrivate
{
	auto TranslateValidatedMaterialGraph(const MIR::FGraphSnapshot& Input, const FMaterialCompilerEnvironment& Environment,
		FMaterialShaderMapLayoutPtr Selection, FMaterialShaderMapId AdmittedId) -> FMaterialTranslatedProgram
	{
		FMaterialTranslatedProgram Product;
		Product.Selection = std::move(Selection);
		Product.Dependencies = Environment.Dependencies;
		Product.ResourceLimits = Environment.ResourceLimits;
		Product.CompilerIdentity = Environment.CompilerIdentity;
		Product.Target = Environment.Target;
		Product.PassContractVersion = Environment.PassContractVersion;
		auto Prepared = PrepareMaterialProgram(Input, Environment, *Product.Selection);
		if (Prepared)
		{
			Product.Identity = AdmittedId;
			Product.IR = Input.IR;
			Product.Evaluation = std::move(Prepared.Evaluation);
			Product.UniformProgram = std::move(Prepared.Uniforms);
			static_cast<FMaterialCompilationOutput&>(Product) = BuildMaterialCompilationOutput(Product.UniformProgram->Layout,
				Prepared.ActiveCollections, Input.StaticProperties, Environment,
				Product.Evaluation, *Product.Selection);
			Product.Status = EMaterialProgramStatus::Ok;
		}
		else Product.Diagnostics = std::move(Prepared.Diagnostics);
		return Product;
	}
}
#endif
