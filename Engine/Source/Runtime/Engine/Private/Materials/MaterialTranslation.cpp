#include "MaterialDiagnosticSources.h"
#include "MaterialTranslation.h"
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

	auto TranslateMaterialInput(const MIR::FCompilerInput& Input, FMaterialShaderSelection Selection,
		FXxHash128 InputIdentity) -> FMaterialTranslatedProgram
	{
		if (auto Error = ValidateMaterialCompileRequest(Input); !Error.empty())
			return {.Diagnostics = {{.Message = std::move(Error)}}};
		if (!Selection) Selection = ResolveMaterialShaders(Input.StaticProperties, Input.Environment, Input.IR.Domain);
		const auto Begin = std::chrono::steady_clock::now();
		++Producers;
		if (GIsGameThreadIdInitialized && IsInGameThread()) ++GameThreadProducers;
		FMaterialTranslatedProgram Product;
		Product.Selection = std::move(Selection);
		auto Normalized = MIR::Normalize(Input, *Product.Selection, &Product.CompiledShaders);
		const bool HasNormalizedIR = bool(Normalized);
		auto NormalizedSources = std::move(Normalized.Sources);
		auto Debug = std::make_shared<FMaterialProgramDebugData>();
		Debug->InputIdentity = InputIdentity;
		Debug->ConfigurationIdentity = Normalized.ConfigurationIdentity;
		GenerateNormalizedMaterialProgram(Input, std::move(Normalized), Product, *Debug);
		const auto& Sources = Debug->IR.Nodes.empty() ? Input.Sources : NormalizedSources;
		for (auto& Diagnostic : Product.Diagnostics)
		{
			if (Diagnostic.NodeId.IsValid() || (Diagnostic.LocationKind != EMaterialProgramDiagnosticLocationKind::Node
				&& Diagnostic.LocationKind != EMaterialProgramDiagnosticLocationKind::Input)) continue;
			const auto Source = std::ranges::find(Sources, Diagnostic.LocationIndex, &MIR::FSource::ExpressionIndex);
			if (Source == Sources.end()) continue;
			SetDiagnosticOrigin(Diagnostic, *Source);
		}
		if (HasNormalizedIR) Debug->SourceIndices = IndexMaterialSources(NormalizedSources);
		Product.DebugData = std::move(Debug);
		ProducerMicroseconds.fetch_add(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - Begin).count());
		return Product;
	}
}
#endif
