#pragma once

#include "CoreMinimal.h"
#include "CoreGlobals.h"
#include "Materials/Material.h"

#include "MaterialGraphOperations.h"
#include "Materials/MaterialFunction.h"
#include "DObject/ObjectLifecycle.h"
#include "Transactions/Transactor.h"

// Private helpers shared by material graph commands, layout, and edit sessions.
namespace Durin::MaterialEditor::GraphEditInternals
{
	auto UniqueParameterName(DObject& Owner, std::string_view BaseName) -> FName;

	auto RemoveGraphNodes(DObject* Owner, std::span<const FGuid> NodeIds, bool bShouldTransact) -> FMaterialGraphCommandResult;

	// MaterialEditor is the presentation boundary for command failures. Recovery
	// depends on status, never on message text or an implementation-specific cause.
	inline auto RejectCommand(std::string Message,
		std::vector<FMaterialProgramDiagnostic> Diagnostics = {}) -> FMaterialGraphCommandResult
	{
		return {.Status = EMaterialGraphCommandStatus::Rejected, .Diagnostics = std::move(Diagnostics), .Message = std::move(Message)};
	}

	inline auto FailWithError(std::string* OutError, std::string_view Message) -> bool
	{
		if (OutError) *OutError = Message;
		return false;
	}

	// Beginning a transaction can run editor callbacks. Check the targets before writing.
	inline auto ModifyGraphObjects(DObject& Owner, const auto& Objects) -> bool
	{
		if (!CanApplyEditorEdit() || !IsValid(&Owner)
			|| std::ranges::any_of(Objects, [](const auto* Object) { return !IsValid(Object); })) return false;
		if (GUndo)
			for (auto* Object : Objects)
			{
				Object->SetFlags(EObjectFlags::Transactional);
				Object->Modify(false);
			}
		return true;
	}

	inline auto ReadGraphPresentation(const DObject& Owner) -> FMaterialGraphPresentation
	{
		if (const auto* Material = Cast<DMaterial>(&Owner)) return Material->GetMaterialGraphPresentation();
		return {.Nodes = Cast<DMaterialFunction>(&Owner)->GetFunctionPresentation().Nodes};
	}

}
