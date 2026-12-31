#pragma once

#include "CoreMinimal.h"
#include "DObject/StrongObjectPtr.h"
#include "MaterialDraft.h"
#include "Graph/MaterialFunctionPreviewController.h"
#include "Materials/MaterialFunction.h"

namespace Durin::MaterialEditor
{
	class DMaterialGraph;
	class FMaterialGraphCanvas;

	// Owns the editable function draft and its derived presentation.
	struct FMaterialFunctionEditingSession : public TMaterialDraft<DMaterialFunction>
	{
		TStrongObjectPtr<DMaterialGraph> Graph;
		std::unique_ptr<FMaterialGraphCanvas> Canvas;
		FMaterialFunctionPreviewController Preview;
		FMaterialFunctionEditingSession();
		~FMaterialFunctionEditingSession();
		auto Function() const -> DMaterialFunction* { return GetWorkingObject(); }
		auto Initialize(DMaterialFunction& Original, std::string& Error) -> bool;
		auto Publish(std::string& Error) -> bool;
	};
}
