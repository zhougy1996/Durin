#pragma once

#include "CoreMinimal.h"
#include "DurinEdAPI.h"
#include "DObject/ObjectKey.h"
#include "PropertyEditor/PropertyEditController.h"
#include "Transactions/Transactor.h"

namespace Durin
{
	// Requests own identities only; they are re-resolved after finishing a property edit.
	struct FEditorFunctionRequest
	{
		FObjectKey Target;
		FName FunctionName;
		FName DeclaringOwner;
	};

	enum class EEditorFunctionError : uint8
	{
		None, WrongThread, Reentrant, ReadOnly, InvalidTarget, TemplateTarget,
		FunctionUnavailable, MissingTransactor, BusyTransactor, ActiveEdit, History, Invocation
	};
	struct FEditorFunctionResult
	{
		EEditorFunctionError Error = EEditorFunctionError::None;
		bool bInvoked = false;
	};

	DURINED_API auto CanExecuteEditorFunction(const FPropertyViewContext& Context,
		const FEditorFunctionRequest& Request) -> EEditorFunctionError;
	DURINED_API auto ExecuteEditorFunctions(const FPropertyViewContext& Context,
		std::span<const FEditorFunctionRequest> Requests, const std::function<bool()>& Prepare) -> FEditorFunctionResult;
	DURINED_API auto ExecuteEditorFunction(FPropertyEditController& View, const FPropertyViewContext& Context,
		const FEditorFunctionRequest& Request) -> FEditorFunctionResult;
	DURINED_API auto DescribeEditorFunctionError(EEditorFunctionError Error) -> std::string_view;
}
