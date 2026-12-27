#pragma once

#include "CoreMinimal.h"
#include "DObject/ObjectKey.h"
#include "Delegates/Delegate.h"

namespace Durin
{
	class DTransactor;
	class FNotificationManager;
}

namespace Durin::MainFrame
{
	class FTransactionFeedback final
	{
	public:
		FTransactionFeedback() = default;
		FTransactionFeedback(const FTransactionFeedback&) = delete;
		auto operator=(const FTransactionFeedback&) -> FTransactionFeedback& = delete;
		~FTransactionFeedback();
		auto Bind(FNotificationManager& Notifications, DTransactor& Transactions) -> void;

	private:
		auto UnbindTransactions() -> void;
		static auto PublishTransaction(FNotificationManager& Notifications, std::string Message, bool bUndo, bool bSucceeded) -> void;
		FObjectKey TransactionSource;
		FDelegateHandle StateHandle;
		FDelegateHandle UndoHandle;
		FDelegateHandle RedoHandle;
	};
}
