#include "MaterialCompileTypes.h"
#include "MaterialTranslation.h"
#include "Materials/MaterialShaderMap.h"
#if DURIN_WITH_EDITOR
namespace Durin::MaterialBuildPrivate
{
	auto TranslateMaterialInput(const MIR::FCompilerInput& Input, FMaterialShaderMapLayoutPtr Selection,
		FXxHash128 InputIdentity) -> FMaterialTranslatedProgram
	{
		if (auto Error = ValidateMaterialCompileRequest(Input, Input.Environment); !Error.empty())
			return {.Diagnostics = {{.Message = std::move(Error)}}};
		if (!Selection) Selection = AcquireMaterialShaderMapLayout(Input.StaticProperties, Input.Environment, Input.IR.Domain);
		auto Environment = Input.Environment;
		Selection->SelectDependencies(Environment);
		return TranslateValidatedMaterialGraph(Input, Environment, std::move(Selection), InputIdentity, {}, nullptr);
	}

	auto TranslateValidatedMaterialGraph(const MIR::FGraphSnapshot& Input, const FMaterialCompilerEnvironment& Environment,
		FMaterialShaderMapLayoutPtr Selection, FXxHash128 InputIdentity, FMaterialShaderMapId AdmittedId, const FMaterialShaderMap* Reusable) -> FMaterialTranslatedProgram
	{
		FMaterialTranslatedProgram Product;
		Product.Selection = std::move(Selection);
		Product.Dependencies = Environment.Dependencies;
		Product.ResourceLimits = Environment.ResourceLimits;
		Product.CompilerIdentity = Environment.CompilerIdentity;
		Product.Target = Environment.Target;
		Product.PassContractVersion = Environment.PassContractVersion;
		auto Prepared = PrepareMaterialProgram(Input, Environment, *Product.Selection, &Product.CompiledShaders, Reusable, AdmittedId, InputIdentity);
		if (Prepared)
		{
			Product.Identity = Prepared.Identity;
			Product.MaterialIdentity = Prepared.MaterialIdentity;
			Product.TranslationData = std::move(Prepared.TranslationData);
			static_cast<FMaterialCompilationOutput&>(Product) = BuildMaterialCompilationOutput(Prepared.Layout,
				Prepared.ActiveParameters, Prepared.ActiveCollections, Input.StaticProperties, Environment,
				Product.TranslationData->Evaluation, *Product.Selection);
			Product.Status = EMaterialProgramStatus::Ok;
		}
		else Product.Diagnostics = std::move(Prepared.Diagnostics);
		return Product;
	}
}
#endif
