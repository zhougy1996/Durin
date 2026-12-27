#include "TransactionFeedback.h"

#include "DObject/DObjectGlobals.h"
#include "Notifications/Notification.h"
#include "Transactions/Transaction.h"
#include "Transactions/Transactor.h"

namespace Durin::MainFrame
{
	FTransactionFeedback::~FTransactionFeedback()
	{
		UnbindTransactions();
	}

	auto FTransactionFeedback::UnbindTransactions() -> void
	{
		if (auto* Source = Cast<DTransactor>(TransactionSource.ResolveObjectPtr()))
		{
			Source->OnTransactionStateChanged().Remove(StateHandle);
			Source->OnUndo().Remove(UndoHandle);
			Source->OnRedo().Remove(RedoHandle);
		}
	}

	auto FTransactionFeedback::Bind(FNotificationManager& Notifications, DTransactor& Transactions) -> void
	{
		if (TransactionSource == FObjectKey(&Transactions)) return;
		UnbindTransactions();
		TransactionSource = FObjectKey(&Transactions);
		StateHandle = Transactions.OnTransactionStateChanged().AddLambda([&](const auto& Context, auto State) {
			if (State != ETransactionStateEventType::PostTransactionFinalized) return;
			const auto Head = Transactions.GetUndoContext(false);
			if (Head.TransactionId == Context.TransactionId)
				PublishTransaction(Notifications, Head.Description, false, true);
		});
		UndoHandle = Transactions.OnUndo().AddLambda([&](const auto& Context, bool Succeeded) {
			PublishTransaction(Notifications,
				Succeeded ? std::format("Undid {}", Context.Description) : "Failed to undo", true, Succeeded);
		});
		RedoHandle = Transactions.OnRedo().AddLambda([&](const auto& Context, bool Succeeded) {
			PublishTransaction(Notifications,
				Succeeded ? std::format("Redid {}", Context.Description) : "Failed to redo", false, Succeeded);
		});
	}

	auto FTransactionFeedback::PublishTransaction(FNotificationManager& Notifications,
		std::string Message, bool bUndo, bool bSucceeded) -> void
	{
		FNotificationDesc Desc;
		Desc.Message = std::move(Message);
		if (!bSucceeded)
		{
			Desc.Type = ENotificationType::Error;
			Desc.DurationSeconds = 0.0f;
			Notifications.Post(std::move(Desc));
			return;
		}
		Desc.Type = bUndo ? ENotificationType::Info : ENotificationType::Success;
		Desc.Presentation = ENotificationPresentation::StatusBar;
		Notifications.Post(std::move(Desc));
	}
}
