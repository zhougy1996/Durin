#pragma once

#include "MaterialGraphOperations.h"

namespace Durin { class MVerticalBox; }

namespace Durin::MaterialEditor { class FMaterialParameterPreview; }

namespace Durin::MaterialEditor::Controls
{
	// The document resolves the live selection before executing a synchronous command.
	using FNodeCommand = std::function<FMaterialGraphCommandResult(DMaterialGraphNode&)>;
	using FEditNode = std::function<bool(FNodeCommand)>;
	auto BuildNodeDetails(MVerticalBox& Panel, DMaterialGraph& Graph, DMaterialGraphNode& Selected,
		const FEditNode& Edit, std::function<void(FGuid)> Navigate, std::function<void(std::string)> Error,
		std::weak_ptr<FMaterialParameterPreview> Preview = {}) -> void;
}
