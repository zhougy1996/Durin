#include "MaterialDiagnosticSources.h"
#include "MaterialTranslation.h"
#include "Materials/MaterialShaderMap.h"
#if DURIN_WITH_EDITOR
#include "CoreGlobals.h"
#include "Threading/RunnableThread.h"

namespace Durin::MaterialBuildPrivate
{
	namespace
	{
		std::atomic_uint64_t Producers{}, ProducerMicroseconds{}, GameThreadProducers{};
	}

	auto GetTranslationStats() -> FTranslationStats
	{
		return {Producers.load(), ProducerMicroseconds.load(), GameThreadProducers.load()};
	}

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
		const auto Begin = std::chrono::steady_clock::now();
		if (!Reusable)
		{
			++Producers;
			if (GIsGameThreadIdInitialized && IsInGameThread()) ++GameThreadProducers;
		}
		FMaterialTranslatedProgram Product;
		Product.Selection = std::move(Selection);
		Product.Dependencies = Environment.Dependencies;
		Product.ResourceLimits = Environment.ResourceLimits;
		Product.CompilerIdentity = Environment.CompilerIdentity;
		Product.Target = Environment.Target;
		Product.PassContractVersion = Environment.PassContractVersion;
		auto Prepared = PrepareMaterialProgram(Input, Environment, *Product.Selection, &Product.CompiledShaders, Reusable, AdmittedId);
		auto NormalizedSources = std::move(Prepared.Sources);
		if (Prepared)
		{
			Product.Identity = Prepared.Identity;
			Product.MaterialIdentity = Prepared.MaterialIdentity;
			if (Reusable)
			{
				Product.TranslationData = Reusable->TranslationData;
				Product.SourceMap = Reusable->SourceMap;
			}
			else
			{
				auto Evaluation = LinkMaterialEvaluation(Prepared.IR, Prepared.Layout, Product.Selection.get());
				Product.TranslationData = std::make_shared<const FMaterialProgramTranslationData>(
					FMaterialProgramTranslationData{std::move(Prepared.IR), std::move(Evaluation), InputIdentity, Prepared.ConfigurationIdentity});
				Product.SourceMap = std::make_shared<const FMaterialTranslationSourceMap>(IndexMaterialSources(NormalizedSources));
			}
			static_cast<FMaterialCompilationOutput&>(Product) = BuildMaterialCompilationOutput(Prepared.Layout,
				Prepared.ActiveParameters, Prepared.ActiveCollections, Input.StaticProperties, Environment, Product.Identity,
				Product.TranslationData->Evaluation, *Product.Selection);
			Product.Status = EMaterialProgramStatus::Ok;
		}
		else Product.Diagnostics = std::move(Prepared.Diagnostics);
		const auto& Sources = Product.TranslationData && !Product.TranslationData->IR.Nodes.empty()
			? NormalizedSources : Input.Sources;
		for (auto& Diagnostic : Product.Diagnostics)
		{
			if (Diagnostic.NodeId.IsValid() || (Diagnostic.LocationKind != EMaterialProgramDiagnosticLocationKind::Node
				&& Diagnostic.LocationKind != EMaterialProgramDiagnosticLocationKind::Input)) continue;
			const auto Source = std::ranges::find(Sources, Diagnostic.LocationIndex, &MIR::FSource::ExpressionIndex);
			if (Source == Sources.end()) continue;
			SetDiagnosticOrigin(Diagnostic, *Source);
		}
		if (!Reusable)
			ProducerMicroseconds.fetch_add(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - Begin).count());
		return Product;
	}
}
#endif
