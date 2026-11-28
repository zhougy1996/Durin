#pragma once

#include "DObject/Object.h"
#include "DObject/StrongObjectPtr.h"
#include "LevelEditorAPI.h"
#include "Viewport/TransformGizmoTransactionProvider.h"
#include "Viewport/TransformProxy.h"
#include "TransformGizmoStateTarget.gen.h"

namespace Durin
{
	// Transaction and restore lifetime for one transform gesture.
	DCLASS(NoClassDefaultObject)
	class DTransformGizmoStateTarget : public DObject
	{
		GENERATED_BODY()
	public:
		explicit DTransformGizmoStateTarget(const FObjectInitializer& Initializer) : Super(Initializer) {}
		LEVELEDITOR_API void Initialize(DTransformProxy* InProxy, FTransformGizmoTransactionProvider InTransactionProvider, std::string_view InAction);
		LEVELEDITOR_API bool BeginUpdate();
		LEVELEDITOR_API bool EndUpdate();
		LEVELEDITOR_API void CancelUpdate();
		LEVELEDITOR_API bool CanContinueWith(const DTransactor* Transactions) const;
		void RequestCancel() { bCancelPending = true; }
		bool IsCancelPending() const { return bCancelPending; }

	private:
		bool CanContinue() const;
		void EndProxySequence();
		void ReleaseGesture();
		TStrongObjectPtr<DTransformProxy> Proxy;
		std::optional<FTransformProxyChangeSource> ChangeSource;
		std::optional<std::unordered_set<size_t>> ReplayedComponentWrites;
		FTransformGizmoTransactionProvider TransactionProvider;
		std::string Action;
		bool bPivotEdit = false;
		bool bProxySequenceOpen = false;
		bool bRestoreOnCancel = false;
		bool bCancelPending = false;
	};
}
