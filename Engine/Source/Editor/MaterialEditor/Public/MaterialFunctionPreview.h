#pragma once

#include "CoreMinimal.h"

#include "MaterialGraphOperations.h"
#include "Materials/MaterialFunction.h"

namespace Durin::MaterialEditor
{
	// Coalesces explicit requests and semantic edits across the dependency closure.
	// Layout-only edits do not invalidate the preview. Does not retain functions.
	class FMaterialFunctionPreviewInvalidation
	{
	public:
		MATERIALEDITOR_API FMaterialFunctionPreviewInvalidation();
		MATERIALEDITOR_API ~FMaterialFunctionPreviewInvalidation();
		FMaterialFunctionPreviewInvalidation(const FMaterialFunctionPreviewInvalidation&) = delete;
		auto operator=(const FMaterialFunctionPreviewInvalidation&) -> FMaterialFunctionPreviewInvalidation& = delete;
		MATERIALEDITOR_API auto SetFunction(DMaterialFunctionInterface* Function, DMaterial* Preview = nullptr) -> void;
		MATERIALEDITOR_API auto RequestRefresh() -> void;
		MATERIALEDITOR_API auto ConsumeRefreshRequest() -> bool;
	private:
		struct FState;
		std::shared_ptr<FState> State;
		FDelegateHandle Handle;
	};

	// Configures a transient material to capture directly from the function's
	// expressions. Required inputs receive neutral preview values.
	MATERIALEDITOR_API auto BuildMaterialFunctionPreview(DMaterialFunctionInterface& Function,
		const FGuid& OutputId, DMaterial& Preview) -> FMaterialGraphCommandResult;
}
