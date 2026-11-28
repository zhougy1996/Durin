#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialCustomOutput.h"
#include "Materials/MaterialExpression.h"

#include "MaterialExpressionCustomOutput.gen.h"

namespace Durin
{
	// Shader output terminals publish typed roots instead of graph value pins.
	DCLASS(Abstract, NoClassDefaultObject)
	class DMaterialExpressionCustomOutput : public DMaterialExpression
	{
		GENERATED_BODY()
	public:
		explicit DMaterialExpressionCustomOutput(const FObjectInitializer& Initializer) : Super(Initializer) {}
		virtual auto GetOutputDefinition() const -> const FMaterialCustomOutputDefinition& = 0;
		auto GetFunctionName() const -> std::string_view { return GetOutputDefinition().FunctionName; }
		auto GetDisplayName() const -> std::string_view { return GetOutputDefinition().DisplayName; }
		auto GetNumOutputs() const -> int32 { return static_cast<int32>(GetOutputDefinition().Outputs.size()); }
		auto GetAuthoredInputCount() const -> uint32 override { return static_cast<uint32>(GetNumOutputs()); }
		auto GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo override
		{
			const auto Slots = GetOutputDefinition().Outputs;
			if (Index < 0 || static_cast<size_t>(Index) >= Slots.size()) return {};
			return {Slots[Index].Name, Slots[Index].Semantics.Type};
		}

#if DURIN_WITH_EDITORONLY_DATA
		// The active shading model validates these connections during compilation.
		auto IsInputConnectionRequired(int32 Index) const -> bool override { return false; }
#endif
	};
}
