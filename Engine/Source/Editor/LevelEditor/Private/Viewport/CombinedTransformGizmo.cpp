#include "Viewport/CombinedTransformGizmo.h"
#include "Viewport/TransformProxy.h"
#include "Viewport/TransformGizmoCallbacks.h"
#include "Viewport/TransformGizmoStateTarget.h"

#include "Transactions/Transactor.h"
#include "Templates/GuardValue.h"
#include "Logging/LogMacros.h"
#include "Math/Operations.h"
#include "DObject/Object.h"
#include "DObject/ObjectLifecycle.h"
#include "Viewport/TransformGizmoHandles.h"

namespace Durin
{
	using namespace LevelEditor;
	auto DCombinedTransformGizmo::RebuildState(const FTransformGizmoTargetSet& Targets, const FSceneView& View, DTransactor* Transactions) -> bool
	{
		const auto ClearTarget = [&] {
			ActiveTarget.reset();
			HandleFrame.WorldScale = 0.0f;
			return false;
		};
		if (Targets.Targets.empty()) return ClearTarget();
		FVector3 Sum(0.0);
		auto ActiveCapabilities = ETransformGizmoCapability::All;
		for (const auto& Target : Targets.Targets)
		{
			if (!Target || !Target->IsValid()) return ClearTarget();
			Sum += Target->GetTransform().Translation;
			ActiveCapabilities = static_cast<ETransformGizmoCapability>(static_cast<uint8>(ActiveCapabilities) & static_cast<uint8>(Target->GetCapabilities()));
		}
		const auto Center = Sum / static_cast<double>(Targets.Targets.size());
		const auto& Primary = Targets.Targets.front();
		const auto Rotation = Primary->GetTransform().Rotation;
		auto* Proxy = GetActiveTarget();
		if (!Proxy || !Proxy->MatchesSelection(Targets))
		{
			Proxy = NewObject<DTransformProxy>();
			Proxy->Initialize(Targets, Center, Rotation);
			SetActiveTarget(Proxy, Transactions);
		}
		Transactor = Transactions;
		Proxy->SyncSelectionFrame(Center, Rotation);
		HandleFrame.Pivot = Proxy->GetTransform().Translation;
		HandleFrame.Basis = FQuatConstants::Identity;
		const ETransformGizmoSpace EffectiveSpace = GetEffectiveSpace();
		if (EffectiveSpace == ETransformGizmoSpace::Local)
			HandleFrame.Basis = Proxy->GetTransform().Rotation;
		else if (EffectiveSpace == ETransformGizmoSpace::Parent)
			HandleFrame.Basis = Primary->GetParentRotation();
		const ETransformGizmoCapability Required = Mode == ETransformGizmoMode::Translate ? ETransformGizmoCapability::Translate
			: Mode == ETransformGizmoMode::Rotate ? ETransformGizmoCapability::Rotate : ETransformGizmoCapability::Scale;
		if (!HasCapability(ActiveCapabilities, Required))
		{
			HandleFrame.WorldScale = 0.0f;
			return false;
		}
		const double Distance = std::max(0.05, Math::Length(HandleFrame.Pivot - View.ViewLocation));
		HandleFrame.WorldScale = static_cast<float>(Distance * 2.0 * std::tan(Math::DegreesToRadians(60.0) * 0.5) * TransformGizmoPixels / std::max(1u, View.ViewRect.Height));
		return std::isfinite(HandleFrame.WorldScale) && HandleFrame.WorldScale > 0.0f;
	}

	auto DCombinedTransformGizmo::BeginDrag(const FTransformGizmoTargetSet& Targets, const FSceneView& View, const FLevelEditorViewportInput& Input, DTransactor* Transactions,
		std::shared_ptr<const IComponentVisualizerInteraction> Interaction, ILevelEditor* Editor, const FViewportClient* Viewport) -> bool
	{
		if (!HoveredHandle || !HoveredHandle->BeginDrag(View, Input.MousePosition)) return false;
		StateTarget.Reset(NewObject<DTransformGizmoStateTarget>());
		ActiveHandle = HoveredHandle;
		TStrongObjectPtr<DTransformProxy> Replacement;
		if (!InvokeTransformGizmoCallback("binding capture", [&] {
			auto* Proxy = GetActiveTarget();
			PreviousHandleFrame = DragStartFrame = Proxy->GetTransform();
			if (Proxy->MatchesTargetTransforms() || StateTarget->IsCancelPending()) return;
			const auto Frame = Proxy->GetTransform();
			Replacement.Reset(NewObject<DTransformProxy>());
			Replacement->Initialize(Targets, Frame.Translation, Frame.Rotation, Frame.Scale3D);
		}) || StateTarget->IsCancelPending()) return false;
		if (Replacement) Replacement->Activate(ActiveTarget);
		const char* Action = Mode == ETransformGizmoMode::Translate ? "Translate" : Mode == ETransformGizmoMode::Rotate ? "Rotate" : "Scale";
		StateTarget->Initialize(GetActiveTarget(), FTransformGizmoTransactionProvider(Transactions), Action);
		if (!Interaction) return StateTarget->BeginUpdate();
		return StateTarget->BeginUpdate([&] {
			Interaction->TrackingStarted(*Editor, *Viewport, Targets, DragStartFrame, Input.bAlt);
			StateTarget->Interaction = std::move(Interaction);
			StateTarget->Viewport = Viewport;
		});
	}

	void DCombinedTransformGizmo::Setup()
	{
		if (!GetInputBehaviors().empty()) return;
		for (auto& Handle : MakeTransformHandleBehaviors(Mode, HandleFrame))
			AddInputBehavior(std::move(Handle));
	}

	void DCombinedTransformGizmo::Shutdown()
	{
		CancelUpdate();
		if (IsDragging())
		{
			if (bUpdating || StateTarget->TransactionProvider.IsRecording()) return;
			// A lost recording can leave restoration waiting for a foreign edit. The
			// viewport is going away, so never retry callbacks against it after shutdown.
			DURIN_WARN("Transform shutdown released capture before the preview could be restored.");
			StateTarget->ReleaseGesture();
			ClearDrag();
		}
		SetActiveTarget(nullptr);
		HoveredHandle = nullptr;
		ClearInputBehaviors();
	}

	auto DCombinedTransformGizmo::SetMode(ETransformGizmoMode InMode) -> void
	{
		if (Mode == InMode || IsDragging()) return;
		Mode = InMode;
		HoveredHandle = nullptr;
		ClearInputBehaviors();
		Setup();
	}

	void DCombinedTransformGizmo::SetActiveTarget(DTransformProxy* Target, DTransactor* Transactions)
	{
		if (Target == GetActiveTarget() && Transactions == Transactor.Get()) return;
		CancelUpdate();
		if (IsDragging()) return;
		ActiveTarget.reset();
		Transactor = Transactions;
		HoveredHandle = nullptr;
		HandleFrame.WorldScale = 0.0f;
		if (Target)
		{
			ActiveTarget = std::make_shared<TStrongObjectPtr<DTransformProxy>>();
			Target->Activate(ActiveTarget);
		}
	}

	bool DCombinedTransformGizmo::Update(const FSceneView& View, const FLevelEditorViewportInput& Input)
	{
		auto* Proxy = GetActiveTarget();
		const auto Selection = Proxy ? Proxy->GetSelection() : FTransformGizmoTargetSet{};
		return Update(Selection, View, Input, Transactor.Get());
	}

	DTransformProxy* DCombinedTransformGizmo::GetActiveTarget() const
	{
		return ActiveTarget ? ActiveTarget->Get() : nullptr;
	}

	auto DCombinedTransformGizmo::ClearDrag() -> void
	{
		// A component gesture can change both the selection and its authored frame.
		if (bVisualizerMovedTargets)
		{
			ActiveTarget.reset();
			HoveredHandle = nullptr;
			HandleFrame.WorldScale = 0.0f;
		}
		bVisualizerMovedTargets = false;
		StateTarget.Reset();
		ActiveHandle = nullptr;
	}

	DCombinedTransformGizmo::~DCombinedTransformGizmo()
	{
		if (IsDragging()) Shutdown();
	}

	bool DCombinedTransformGizmo::CanContinueDrag(const FTransformGizmoTargetSet& Targets, DTransactor* Transactions)
	{
		auto* Proxy = GetActiveTarget();
		if (!Proxy || !StateTarget->CanContinueWith(Transactions)) return false;
		bool bMatches = false;
		const TGuardValue Guard(bUpdating, true);
		return InvokeTransformGizmoCallback("selection validation", [&] {
			bMatches = Proxy->MatchesSelection(Targets);
			if (StateTarget->Interaction)
				bMatches = StateTarget->Interaction->MatchesTrackingSelection(*StateTarget->Viewport, Targets, bMatches);
		})
			&& bMatches && StateTarget->CanContinueWith(Transactions);
	}

	bool DCombinedTransformGizmo::EndDrag(const FTransformGizmoTargetSet& Targets)
	{
		if (!IsDragging()) return true;
		if (bUpdating || !CanContinueDrag(Targets, Transactor.Get()))
		{
			CancelUpdate();
			return true;
		}
		{
			const TGuardValue Guard(bUpdating, true);
			if (StateTarget->EndUpdate())
			{
				ClearDrag();
				return true;
			}
		}
		CancelUpdate();
		return false;
	}

	auto DCombinedTransformGizmo::CancelUpdate() -> void
	{
		if (!IsDragging()) return;
		StateTarget->RequestCancel();
		if (bUpdating) return;
		const TGuardValue Guard(bUpdating, true);
		StateTarget->CancelUpdate();
		if (!StateTarget->IsCancelPending()) ClearDrag();
	}

	bool DCombinedTransformGizmo::UpdateDrag(const FTransformGizmoTargetSet& Targets, const FSceneView& View,
		const FLevelEditorViewportInput& Input, DTransactor* Transactions)
	{
		const TGuardValue Guard(bUpdating, true);
		auto Snap = SnapSettings;
		Snap.bEnabled |= Input.bCtrl;
		auto* Proxy = GetActiveTarget();
		const auto Frame = ActiveHandle->Drag(View, Input.MousePosition, DragStartFrame, Snap);
		if (!Frame) return true;
		bool bConsumed = false;
		return InvokeTransformGizmoCallback("set transform", [&] {
			if (!StateTarget->Interaction)
			{
				if (StateTarget->CanContinueWith(Transactions)) Proxy->SetTransform(*Frame);
				return;
			}
			auto Delta = FViewportTransformDelta::Between(PreviousHandleFrame, *Frame);
			PreviousHandleFrame = *Frame;
			if (Delta.IsIdentity()) return;
			bConsumed = StateTarget->Interaction->HandleInputDelta(*StateTarget->Viewport, Delta);
			if (bConsumed)
			{
				// A visualizer may also swallow a delta without moving its targets.
				bVisualizerMovedTargets = StateTarget->CanContinueWith(Transactions) && !Proxy->MatchesTargetTransforms();
				return;
			}
			if (Delta.IsIdentity()) return;
			if (!CanContinueDrag(Targets, Transactions)) throw std::runtime_error("The transform selection changed.");
			// A consumed step may have edited the bound objects or replaced the selected elements.
			if (bVisualizerMovedTargets || !Proxy->MatchesSelection(Targets))
			{
				if (Targets.IsEmpty()) throw std::runtime_error("The default transform needs a selected target.");
				TStrongObjectPtr<DTransformProxy> Replacement(NewObject<DTransformProxy>());
				FVector3 Center(0.0);
				for (const auto& Target : Targets.Targets)
				{
					if (!Target || !Target->IsValid()) throw std::runtime_error("The transform target is unavailable.");
					Center += Target->GetTransform().Translation;
				}
				Replacement->Initialize(Targets, Center / static_cast<double>(Targets.Targets.size()),
					Targets.Targets.front()->GetTransform().Rotation, Proxy->GetTransform().Scale3D);
				Replacement->bRotatePerObject = Proxy->bRotatePerObject;
				Replacement->bSetPivotMode = Proxy->bSetPivotMode;
				if (!StateTarget->RebindProxy(Replacement.Get())) throw std::runtime_error("Unable to rebind the transform edit.");
				Replacement->Activate(ActiveTarget);
			}
			if (!StateTarget->ApplyProxyDelta(Delta)) throw std::runtime_error("Unable to apply the proxy edit.");
			bVisualizerMovedTargets = false;
		}) && (bConsumed ? StateTarget->CanContinueWith(Transactions) : CanContinueDrag(Targets, Transactions));
	}

	auto DCombinedTransformGizmo::Update(const FTransformGizmoTargetSet& Targets, const FSceneView& View, const FLevelEditorViewportInput& Input, DTransactor* Transactions,
		std::shared_ptr<const IComponentVisualizerInteraction> Interaction, ILevelEditor* Editor, const FViewportClient* Viewport) -> bool
	{
		if (bUpdating) return true;
		if (Interaction && (!Editor || !Viewport)) return false;
		bool bReady = false;
		const auto RefreshSelection = [&] {
			return InvokeTransformGizmoCallback("selection refresh", [&] { bReady = RebuildState(Targets, View, Transactions); });
		};
		if (IsDragging())
		{
			if (Input.bCancel || Transactions != Transactor.Get()) CancelUpdate();
			else if (!Input.bLeftMouseDown)
			{
				if (!EndDrag(Targets)) return false;
			}
			else if (!CanContinueDrag(Targets, Transactions)) CancelUpdate();
			else
			{
				if (UpdateDrag(Targets, View, Input, Transactions)) return true;
				CancelUpdate();
				return false;
			}
			return IsDragging() ? GUndo != nullptr : RefreshSelection();
		}
		if (GUndo || (Transactions && ResolveEditorTransactor(true).value_or(nullptr) != Transactions))
		{
			HoveredHandle = nullptr;
			return true;
		}
		if (!RefreshSelection()) return false;
		if (!bReady)
		{
			HoveredHandle = nullptr;
			return true;
		}
		HoveredHandle = Input.bHovered ? static_cast<FTransformHandleBehavior*>(HitTestInputBehaviors(View, Input.MousePosition)) : nullptr;
		if (!Input.bLeftMousePressed || HoveredHandle == nullptr) return true;
		if (Input.bAlt && (!Targets.bSupportsAltTranslation || Mode != ETransformGizmoMode::Translate || !Transactions || !Interaction))
			return true;
		{
			const TGuardValue Guard(bUpdating, true);
			if (BeginDrag(Targets, View, Input, Transactions, std::move(Interaction), Editor, Viewport)) return true;
		}
		CancelUpdate();
		return false;
	}

	auto DCombinedTransformGizmo::AppendOverlayPrimitives(FSceneView& View) const -> void
	{
		auto* Proxy = GetActiveTarget();
		if (!Proxy || HandleFrame.WorldScale <= 0.0f) return;
		auto Display = HandleFrame;
		const auto Frame = bVisualizerMovedTargets ? PreviousHandleFrame : Proxy->GetTransform();
		Display.Pivot = Frame.Translation;
		if (GetEffectiveSpace() == ETransformGizmoSpace::Local) Display.Basis = Frame.Rotation;
		for (const auto& Behavior : GetInputBehaviors())
		{
			const auto* Handle = static_cast<const FTransformHandleBehavior*>(Behavior.get());
			Handle->Draw(View, Display, Handle == HoveredHandle, Handle == ActiveHandle);
		}
	}
}
