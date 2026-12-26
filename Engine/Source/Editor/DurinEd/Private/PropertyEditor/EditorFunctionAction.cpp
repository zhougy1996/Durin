#include "PropertyEditor/EditorFunctionAction.h"
#include "Editor/EditorEngine.h"

#include "DObject/Class.h"
#include "DObject/Function.h"
#include "DObject/StrongObjectPtr.h"
#include "DObject/Package.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	namespace { bool bExecutingFunction = false; }

	auto DescribeEditorFunctionError(EEditorFunctionError Error) -> std::string_view
	{
		switch (Error)
		{
		case EEditorFunctionError::None: return {};
		case EEditorFunctionError::WrongThread: return "Editor actions require the game thread.";
		case EEditorFunctionError::Reentrant: return "An editor action is already running.";
		case EEditorFunctionError::ReadOnly: return "This view is read-only.";
		case EEditorFunctionError::InvalidTarget: return "The target is no longer available.";
		case EEditorFunctionError::TemplateTarget: return "Actions cannot edit class defaults or templates.";
		case EEditorFunctionError::FunctionUnavailable: return "This editor action is no longer available.";
		case EEditorFunctionError::MissingTransactor: return "This host has no transaction service.";
		case EEditorFunctionError::BusyTransactor: return "Finish the current editor operation first.";
		case EEditorFunctionError::ActiveEdit: return "The active property edit could not be completed.";
		case EEditorFunctionError::History: return "The action's transaction could not be recorded.";
		case EEditorFunctionError::Invocation: return "Native function admission failed.";
		}
		return "Editor action failed.";
	}

	auto CanExecuteEditorFunction(const FPropertyViewContext& Context,
		const FEditorFunctionRequest& Request) -> EEditorFunctionError
	{
		if (!IsInGameThread()) return EEditorFunctionError::WrongThread;
		if (bExecutingFunction) return EEditorFunctionError::Reentrant;
		if (Context.bReadOnly) return EEditorFunctionError::ReadOnly;
		auto* Object = Request.Target.ResolveObjectPtr();
		if (!IsValid(Object)) return EEditorFunctionError::InvalidTarget;
		if (Object->IsTemplateObject()) return EEditorFunctionError::TemplateTarget;
		const auto* Function = Object->GetClass()->FindFunctionByName(Request.FunctionName);
		if (!Function || !Function->HasAnyFunctionFlags(EFunctionFlags::CallInEditor) || Function->GetNumParms() != 0
			|| Function->GetOuterDClass()->GetQualifiedName() != Request.DeclaringOwner)
			return EEditorFunctionError::FunctionUnavailable;
		if (!Context.bShouldTransact || !GetTransactionEditor() || !GetTransactionEditor()->GetTransactor())
			return EEditorFunctionError::MissingTransactor;
		if (!GetTransactionEditor()->CanTransact()) return EEditorFunctionError::BusyTransactor;
		return EEditorFunctionError::None;
	}

	auto ExecuteEditorFunction(FPropertyEditController& View, const FPropertyViewContext& Context,
		const FEditorFunctionRequest& Request) -> FEditorFunctionResult
	{
		return ExecuteEditorFunctions(Context, {&Request, 1}, [&] {
			return View.FinishActiveEdit(&Context, PropertyEditor::EEditEndReason::Commit);
		});
	}

	auto ExecuteEditorFunctions(const FPropertyViewContext& Context,
		std::span<const FEditorFunctionRequest> Requests, const std::function<bool()>& Prepare) -> FEditorFunctionResult
	{
		FEditorFunctionResult Result;
		auto Report = [&](std::string_view Detail = {}) {
			if (Context.ReportError && Result.Error != EEditorFunctionError::None)
			{
				std::string Message(DescribeEditorFunctionError(Result.Error));
				if (!Detail.empty()) { Message += " "; Message += Detail; }
				Context.ReportError(std::move(Message));
			}
			return Result;
		};
		// Do not touch an edit session from another thread or a recursive invocation.
		if (!IsInGameThread()) { Result.Error = EEditorFunctionError::WrongThread; return Report(); }
		if (bExecutingFunction) { Result.Error = EEditorFunctionError::Reentrant; return Report(); }
		if (!Prepare || !Prepare())
		{ Result.Error = EEditorFunctionError::ActiveEdit; return Report(); }
		if (Requests.empty()) { Result.Error = EEditorFunctionError::InvalidTarget; return Report(); }
		std::vector<TStrongObjectPtr<DObject>> Targets;
		for (const auto& Request : Requests)
		{
			Result.Error = CanExecuteEditorFunction(Context, Request);
			if (Result.Error != EEditorFunctionError::None) return Report();
			auto* Object = Request.Target.ResolveObjectPtr();
			if (ValidateFunctionInvocation(Object, Object->GetClass()->FindFunctionByName(Request.FunctionName), {})
				!= EFunctionInvokeError::None)
			{
				Result.Error = EEditorFunctionError::Invocation;
				return Report();
			}
			Targets.emplace_back(Object);
		}
		struct FExecutionGuard
		{
			FExecutionGuard() { bExecutingFunction = true; }
			~FExecutionGuard() { bExecutingFunction = false; }
		} Guard;
		{
			const auto& First = Requests.front();
			const auto* Action = Targets.front()->GetClass()->FindFunctionByName(First.FunctionName);
			FScopedTransaction Transaction(First.DeclaringOwner.ToString() + "::" + First.FunctionName.ToString(),
				Action->GetDisplayName(), Targets.front().Get());
			if (!Transaction.IsOutstanding())
			{
				Result.Error = EEditorFunctionError::History;
				return Report();
			}
			for (size_t I = 0; I < Targets.size(); ++I)
			{
				auto* Target = Targets[I].Get();
				if (!IsValid(Target)) { Result.Error = EEditorFunctionError::InvalidTarget; return Report(); }
				Target->Modify();
				const auto* Function = Target->GetClass()->FindFunctionByName(Requests[I].FunctionName);
				if (!Function || Function->GetOuterDClass()->GetQualifiedName() != Requests[I].DeclaringOwner
					|| ValidateFunctionInvocation(Target, Function, {}) != EFunctionInvokeError::None)
				{
					Result.Error = EEditorFunctionError::Invocation;
					return Report();
				}
				Target->ProcessEvent(Function, nullptr);
				Result.bInvoked = true;
				Target->PostEditChange();
			}
		}
		return Report();
	}
}
