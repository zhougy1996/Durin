#pragma once

#include "CoreMinimal.h"

#if DURIN_WITH_EDITOR
#include "Materials/MaterialIR.h"
#include "Materials/MaterialPreshader.h"
#include "Materials/MaterialShaderMap.h"
#include "Shader/MaterialShader.h"

namespace Durin
{
	// Dependency order refers directly to the captured module. Only demanded roots are present.
	struct FLinkedMaterialEntry
	{
		bool bVertex = false;
		std::vector<uint32> Nodes;
		std::vector<MIR::FModule::FAttributeRoot> AttributeRoots;
		std::vector<MIR::FModule::FAttributeRoot> CustomOutputRoots;
		bool bMaterialPrimitive = false;
		bool bUsesMaterialTime = false;
	};
	struct FLinkedMaterialEvaluation
	{
		bool bModifiesMeshPosition = false;
		std::vector<FMaterialSceneTextureRequirement> SceneTextures;
		struct FInterpolator
		{
			uint32 ReadNode;
			uint32 VertexValue;
			FMaterialValueSemantics Semantics;
		};
		// Positions in this vector define the shared varying slots.
		std::vector<FInterpolator> Interpolators;
		std::array<std::array<bool, 8>, 2> CustomDataSlots{};
		// LiveNodes retains the validated MIR closure. Entry orders stop at CPU outputs.
		std::vector<uint32> LiveNodes;
		// Shader expression, packed numeric output or texture slot, indexed by MIR value.
		std::vector<std::variant<std::monostate, FPreshaderRange, uint32>> Outputs;
		bool bVertexSuppliesSceneInstanceId = false;
		std::map<FMaterialShaderVariant, FLinkedMaterialEntry> Entries;
	};

	auto CompileMaterialPreshader(const MIR::FModule& IR, FLinkedMaterialEvaluation& Evaluation,
		const FMaterialResourceLimits& Limits) -> FUniformProgramResult;
}
#endif
