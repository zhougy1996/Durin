#pragma once

#include "DObject/Object.h"
#include "DObject/StrongObjectPtr.h"
#include "LevelEditorAPI.h"
#include "Viewport/TransformGizmoTransactionProvider.h"
#include "Viewport/TransformProxy.h"
#include "LevelEditorCustomizations.h"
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
		LEVELEDITOR_API bool BeginUpdate(const std::function<void()>& StartTracking = {});
		LEVELEDITOR_API bool EndUpdate();
		LEVELEDITOR_API void CancelUpdate();
		LEVELEDITOR_API bool CanContinueWith(const DTransactor* Transactions) const;
		void RequestCancel() { bCancelPending = true; }
		bool IsCancelPending() const { return bCancelPending; }

	private:
		friend class DCombinedTransformGizmo;
		std::shared_ptr<const LevelEditor::IComponentVisualizerInteraction> Interaction;
		const FViewportClient* Viewport = nullptr;
		bool BeginProxyEdit();
		bool FinishProxyEdit();
		bool ApplyProxyDelta(const LevelEditor::FViewportTransformDelta& Delta);
		bool RebindProxy(DTransformProxy* Replacement);
		std::vector<TStrongObjectPtr<DTransformProxy>> PreviousProxyEdits;
		bool CanContinue() const;
		bool OwnsEditState() const;
		void EndProxySequence();
		void ReleaseGesture();
		TStrongObjectPtr<DTransformProxy> Proxy;
		std::optional<FTransformProxyChangeSource> ChangeSource;
		bool bReplayed = false;
		bool bProxyWritePending = false;
		FTransformGizmoTransactionProvider TransactionProvider;
		std::string Action;
		bool bPivotEdit = false;
		bool bProxySequenceOpen = false;
		bool bCancelPending = false;
	};
}
