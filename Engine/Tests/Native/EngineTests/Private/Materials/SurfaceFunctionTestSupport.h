#pragma once

#include "CoreMinimal.h"
#include "DObject/DObjectGlobals.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialExpressionScalarParameter.h"

namespace Durin::Testing
{
	inline auto SetSurfacePassThrough(DMaterialFunction& Function, const FMaterialFunctionPort& Port)
		-> FMaterialProgramValidationResult
	{
		auto* Input = NewObject<DMaterialExpressionFunctionInput>();
		Input->Id = FGuid::NewGuid();
		Input->Port = Port;
		auto* Output = NewObject<DMaterialExpressionFunctionOutput>();
		Output->Id = FGuid::NewGuid();
		Output->Port = Function.GetFunctionSignature().Outputs.front();
		Output->Source = {Input};
		return Function.SetFunctionExpressions(std::array<DMaterialExpression*, 2>{Input, Output});
	}

	inline auto SetSurfaceWeight(DMaterialFunction& Function, FGuid Id, float Default)
		-> FMaterialProgramValidationResult
	{
		auto* Weight = NewObject<DMaterialExpressionScalarParameter>();
		Weight->Id = FGuid::NewGuid();
		Weight->Metadata = {.Id = Id, .Name = "Weight"};
		Weight->DefaultValue = Default;
		auto* Output = NewObject<DMaterialExpressionFunctionOutput>();
		Output->Id = FGuid::NewGuid();
		Output->Port = {.Id = Function.GetFunctionSignature().Outputs.front().Id, .Type = EMaterialProgramValueType::Float, .Name = "Value"};
		Output->Source = {Weight};
		return Function.SetFunctionExpressions(std::array<DMaterialExpression*, 2>{Weight, Output});
	}

	inline auto SetSurfaceCall(DMaterialFunction& Caller, DMaterialFunctionInterface* Callee, FGuid Id = FGuid::NewGuid())
		-> FMaterialProgramValidationResult
	{
		auto* Call = NewObject<DMaterialExpressionFunctionCall>();
		Call->Id = Id;
		if (Callee)
		{
			if (!Call->SetMaterialFunction(Callee))
				return {.Diagnostics = {{.Message = "Cannot bind surface function."}}};
		}
		else
		{
			// An unresolved call still has its serialized output.
			Call->FunctionOutputs = {{FGuid::NewGuid(), EMaterialProgramValueType::MaterialAttributes}};
		}
		auto* Output = NewObject<DMaterialExpressionFunctionOutput>();
		Output->Id = FGuid::NewGuid();
		Output->Port = Caller.GetFunctionSignature().Outputs.front();
		Output->Source = {Call, 0, Call->FunctionOutputs.front().OutputId};
		return Caller.SetFunctionExpressions(std::array<DMaterialExpression*, 2>{Call, Output});
	}
}
