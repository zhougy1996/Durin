#pragma once

#include "CoreMinimal.h"
#include "MaterialGraphOperations.h"

namespace Durin { class DMaterialExpressionParameter; struct FMaterialConfiguration; }

namespace Durin::MaterialEditor::MaterialEditing
{
	MATERIALEDITOR_API auto SetConfiguration(DMaterial& Material, const FMaterialConfiguration& Configuration,
		bool bShouldTransact = true) -> FMaterialGraphCommandResult;
	MATERIALEDITOR_API auto SetUseMaterialAttributes(DMaterial& Material, bool bEnabled, bool bShouldTransact = true) -> FMaterialGraphCommandResult;

	// Creates a node; an existing name reuses its compatible parameter definition.
	MATERIALEDITOR_API auto CreateParameter(DMaterial& Material, FMaterialParameterDefinition Definition,
		bool bShouldTransact = true) -> DMaterialExpressionParameter*;
	MATERIALEDITOR_API auto SetParameterDefault(DMaterial& Material, FGuid Id, const FMaterialParameterValue& Value,
		bool bShouldTransact = true) -> FMaterialGraphCommandResult;
	// Renames all references while preserving the parameter ID and instance overrides.
	MATERIALEDITOR_API auto RenameParameter(DMaterial& Material, const FGuid& ParameterId, FName Name,
		bool bShouldTransact = true) -> FMaterialGraphCommandResult;
	// Removes every node referencing this parameter; RemoveNodes deletes individual references.
	MATERIALEDITOR_API auto DeleteParameter(DMaterial& Material, const FGuid& ParameterId,
		bool bShouldTransact = true) -> FMaterialGraphCommandResult;
	MATERIALEDITOR_API auto ConvertConstantToParameter(DMaterial& Material, const FGuid& NodeId, FName Name,
		bool bShouldTransact = true) -> FMaterialGraphCommandResult;
	struct FMaterialGraphSurfaceNodeRequest
	{
		EMaterialProperty Output = EMaterialProperty::MP_BaseColor;
		int32 X = 0;
		int32 Y = 0;
	};

	MATERIALEDITOR_API auto CanPromoteSurfaceOutput(const DMaterial& Material, EMaterialProperty Property) -> bool;
	MATERIALEDITOR_API auto SurfaceTextureOutput(const DMaterial& Material, EMaterialProperty Property) -> std::optional<EMaterialSampleOutput>;
	MATERIALEDITOR_API auto AddTextureToSurfaceOutput(DMaterial& Material, const FMaterialGraphSurfaceNodeRequest& Request,
		bool bShouldTransact = true)
		-> FMaterialGraphCommandResult;
}
