#pragma once

#include "CoreMinimal.h"

#if DURIN_WITH_EDITOR
#include "Materials/MaterialIR.h"
#include "Materials/MaterialDiagnostic.h"
#include "Materials/MaterialCompiledLayout.h"

namespace Durin::MIR
{
	struct FBuildResult
	{
		FModule IR;
		std::vector<FMaterialParameterCollectionLayout> Collections;
		std::vector<FMaterialProgramDiagnostic> Diagnostics;
	};

	class FModuleBuilder
	{
	public:
		FModuleBuilder();
		~FModuleBuilder();
		FModuleBuilder(const FModuleBuilder&) = delete;
		auto operator=(const FModuleBuilder&) -> FModuleBuilder& = delete;
		auto GetValues() const -> const FValueList&;
		[[nodiscard]] auto Freeze() && -> FModule;
		auto Attribute(EMaterialProperty Property) -> FModule::FAttributeRoot&;
		auto CustomOutputs() -> std::vector<FModule::FAttributeRoot>&;
		EMaterialDomain Domain = EMaterialDomain::Surface;

	private:
		friend class FValueBuilder;
		auto Append(FValue&& Value) -> const FValue&;
		std::unique_ptr<FModule::FStorage> Storage;
	};
}

namespace Durin
{
	class DMaterial;
	struct FMaterialShaderMapInputs;
	auto BuildMaterialGraph(const DMaterial& Owner, const FMaterialShaderMapInputs& Inputs) -> MIR::FBuildResult;
}
#endif
