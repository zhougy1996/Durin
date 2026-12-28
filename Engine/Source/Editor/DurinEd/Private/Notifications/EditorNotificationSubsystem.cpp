#include "Notifications/EditorNotificationSubsystem.h"
#include "Editor/EditorEngine.h"
#include "Transactions/Transaction.h"
#include "Transactions/Transactor.h"

namespace Durin
{
	DEditorNotificationSubsystem::DEditorNotificationSubsystem(const FObjectInitializer& Initializer) : Super(Initializer) {}
	auto DEditorNotificationSubsystem::Initialize(FSubsystemCollection& Collection) -> void
	{
		Manager = std::make_unique<FNotificationManager>(
			[Host = GetEditor()](std::function<void()> Callback) { if (!Host->IsShutdownRequested()) Callback(); });

		auto* History = GetEditor()->GetTransactor();
		TransactionFinalized = History->OnTransactionStateChanged().AddLambda([this, History](const auto& Context, auto State) {
			if (State != ETransactionStateEventType::PostTransactionFinalized) return;
			// Transient edits also finalize, but restore the previous undo entry.
			const auto Head = History->GetUndoContext(false);
			if (Head.TransactionId == Context.TransactionId)
				Manager->Post({.Type = ENotificationType::Success, .Message = Head.Description,
					.Presentation = ENotificationPresentation::StatusBar});
		});
		Undo = History->OnUndo().AddLambda([this](const auto& Context, bool Succeeded) {
			if (Succeeded) Manager->Post({.Type = ENotificationType::Info, .Message = std::format("Undid {}", Context.Description),
				.Presentation = ENotificationPresentation::StatusBar});
			else Manager->Post({.Type = ENotificationType::Error, .Message = "Failed to undo"});
		});
		Redo = History->OnRedo().AddLambda([this](const auto& Context, bool Succeeded) {
			if (Succeeded) Manager->Post({.Type = ENotificationType::Success, .Message = std::format("Redid {}", Context.Description),
				.Presentation = ENotificationPresentation::StatusBar});
			else Manager->Post({.Type = ENotificationType::Error, .Message = "Failed to redo"});
		});
	}
	auto DEditorNotificationSubsystem::Tick(float DeltaSeconds) -> void
	{
		if (Manager) Manager->Tick(DeltaSeconds);
	}
	auto DEditorNotificationSubsystem::RequestShutdown() noexcept -> void
	{
		if (Manager) Manager->StopAcceptingRequests();
	}
	auto DEditorNotificationSubsystem::Deinitialize() noexcept -> void
	{
		auto* History = GetEditor()->GetTransactor();
		History->OnTransactionStateChanged().Remove(TransactionFinalized);
		History->OnUndo().Remove(Undo);
		History->OnRedo().Remove(Redo);
		if (Manager) Manager->Retire();
	}
}
