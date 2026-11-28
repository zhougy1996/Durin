#include "Viewport/TransformGizmoStateTarget.h"

namespace Durin
{
	void DTransformGizmoStateTarget::Initialize(DTransformProxy* InProxy, DTransactor* Transactions, std::string_view InAction)
	{
		Proxy = InProxy;
		TransactionManager = Transactions;
		Action = InAction;
	}

	bool DTransformGizmoStateTarget::CanContinueWith(const DTransactor* Transactions) const
	{
		return !bCancelPending && Transactions == TransactionManager.Get()
			&& (Recording ? Recording->IsRecording() : !GUndo);
	}

	auto DTransformGizmoStateTarget::BeginUpdate() -> void
	{
		auto* Transactions = TransactionManager.Get();
		if (!Transactions) return;
		const auto Description = Proxy->DescribeChange(Action);
		if (GUndo)
			throw std::runtime_error("Unable to begin the transform transaction.");
		Recording = std::make_unique<FScopedTransaction>(*Transactions, "TransformGizmo", Description);
		if (!Recording->IsRecording())
			throw std::runtime_error("Unable to begin the transform transaction.");
		ChangeSource.emplace(*Proxy.Get(), Transactions->GetHistoryId(), Description);
	}

	auto DTransformGizmoStateTarget::EndUpdate() -> void
	{
		auto* Transactions = TransactionManager.Get();
		if (Transactions)
		{
			if (!Recording || !Recording->IsRecording()) throw std::runtime_error("Transform transaction is no longer active.");
			if (bCancelPending || !Transactions->StoreUndo(Proxy.Get(), ChangeSource->EndChange()))
				throw std::runtime_error("Unable to record the transform change.");
			if (bCancelPending || !Recording->IsRecording()) throw std::runtime_error("Transform update interrupted.");
			Recording.reset();
		}
		ReleaseGesture();
	}

	void DTransformGizmoStateTarget::CancelUpdate()
	{
		bCancelPending = true;
		if (Recording) Recording->Cancel();
		if (GUndo) return;
		if (Proxy && !Proxy->Restore()) return;
		ReleaseGesture();
	}

	void DTransformGizmoStateTarget::ReleaseGesture()
	{
		ChangeSource.reset();
		if (Proxy) Proxy->EndTransformEditSequence();
		Proxy.Reset();
		TransactionManager.Reset();
		Recording.reset();
		bCancelPending = false;
	}
}
