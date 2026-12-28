#include "Notifications/Notification.h"

namespace Durin
{
	namespace
	{
		constexpr float DefaultInfoDuration = 5.0f;
		constexpr float DefaultWarningDuration = 8.0f;
		auto NormalizeProgress(std::optional<float> Progress) -> std::optional<float>
		{
			return Progress && std::isfinite(*Progress) ? std::optional(std::clamp(*Progress, 0.0f, 1.0f)) : std::nullopt;
		}

	}

	FNotificationManager::FNotificationManager(std::function<void(std::function<void()>)> InDispatcher)
		: Dispatcher(std::move(InDispatcher)) {}

	FNotificationManager::~FNotificationManager() { Retire(); }

	auto FNotificationManager::Retire() noexcept -> void
	{
		Admission->store(false);
		std::vector<std::function<void()>> Discarded;
		{
			std::scoped_lock Lock(PendingMutex);
			Discarded.swap(PendingCommands);
		}
		Notifications.clear();
		ActiveProgressCount.reset();
		StatusTasks.clear();
		StatusNotification.reset();
		History.clear();
	}

	auto FNotificationManager::GuardCallback(std::function<void()> Callback) const -> std::function<void()>
	{
		if (!Callback) return {};
		return [Open = Admission, Dispatch = Dispatcher, Callback = std::move(Callback)] {
			if (!Open->load()) return;
			if (Dispatch) Dispatch(Callback);
			else Callback();
		};
	}

	auto FNotificationManager::GuardAction(std::optional<FNotificationAction> Action) const -> std::optional<FNotificationAction>
	{
		if (!Action) return {};
		Action->Invoke = GuardCallback(std::move(Action->Invoke));
		Action->IsEnabled = [Open = Admission, Dispatch = Dispatcher, Enabled = std::move(Action->IsEnabled)] {
			if (!Open->load()) return false;
			bool bEnabled = true;
			if (Enabled)
			{
				if (Dispatch) Dispatch([&] { bEnabled = Enabled(); });
				else bEnabled = Enabled();
			}
			return bEnabled && Open->load();
		};
		return Action;
	}

	auto FNotificationManager::Publish(FNotification Item, ENotificationPresentation Presentation, bool RecordHistory) -> void
	{
		if (RecordHistory) History.emplace_back(Item);
		switch (Presentation)
		{
		case ENotificationPresentation::StatusBar:
			if (Item.Type == ENotificationType::Progress) StatusTasks.push_back(std::move(Item));
			else StatusNotification = std::move(Item);
			break;
		case ENotificationPresentation::HistoryOnly:
			break;
		case ENotificationPresentation::Toast:
			Notifications.emplace_back(std::move(Item));
			OnToastsChanged.Broadcast();
			break;
		}
		if (RecordHistory) OnHistoryChanged.Broadcast();
	}

	auto FNotificationManager::Post(FNotificationDesc Desc) -> FNotificationId
	{
		const FNotificationId Id = NextId.fetch_add(1, std::memory_order_relaxed);
		const bool bQueued = Enqueue([this, Id, Desc = std::move(Desc)]() mutable {
			FNotification Notification;
			Notification.Id = Id;
			Notification.Type = Desc.Type;
			Notification.Message = std::move(Desc.Message);
			Notification.Details = std::move(Desc.Details);
			Notification.RemainingSeconds = ResolveDuration(Notification.Type, Desc.DurationSeconds);
			Notification.Action = GuardAction(std::move(Desc.Action));
			Publish(std::move(Notification), Desc.Presentation, Desc.bRecordInHistory);
		});
		return bQueued ? Id : 0;
	}

	auto FNotificationManager::GetActiveProgressCount() const -> size_t
	{
		if (!ActiveProgressCount)
			ActiveProgressCount = StatusTasks.size() + std::ranges::count(Notifications, ENotificationType::Progress, &FNotification::Type);
		return *ActiveProgressCount;
	}

	auto FNotificationManager::BeginProgress(FProgressNotificationDesc Desc) -> FNotificationId
	{
		const FNotificationId Id = NextId.fetch_add(1, std::memory_order_relaxed);
		const bool bQueued = Enqueue([this, Id, Desc = std::move(Desc)]() mutable {
			FNotification Notification;
			Notification.Id = Id;
			Notification.Type = ENotificationType::Progress;
			Notification.Message = std::move(Desc.Message);
			Notification.Progress = NormalizeProgress(Desc.Progress);
			Notification.Action = GuardAction(std::move(Desc.Action));
			Notification.Cancel = GuardCallback(std::move(Desc.Cancel));
			Publish(std::move(Notification), Desc.Presentation, Desc.bRecordInHistory);
		});
		return bQueued ? Id : 0;
	}

	auto FNotificationManager::UpdateProgress(FNotificationId Id, std::optional<float> Progress, std::string Message) -> void
	{
		Enqueue([this, Id, Progress, Message = std::move(Message)]() mutable {
			UpdateAll(Id, [&](FNotification& Notification) {
				if (Notification.Type != ENotificationType::Progress) return;
				Notification.Progress = NormalizeProgress(Progress);
				if (!Message.empty()) Notification.Message = Message;
			});
		});
	}

	auto FNotificationManager::CompleteProgress(FNotificationId Id, std::string Message) -> void
	{ FinishProgress(Id, ENotificationType::Success, std::move(Message)); }

	auto FNotificationManager::FailProgress(FNotificationId Id, std::string Message) -> void
	{ FinishProgress(Id, ENotificationType::Error, std::move(Message)); }

	auto FNotificationManager::CancelProgress(FNotificationId Id, std::string Message) -> void
	{ FinishProgress(Id, ENotificationType::Info, std::move(Message)); }

	auto FNotificationManager::FinishProgress(FNotificationId Id, ENotificationType Type, std::string Message) -> void
	{
		Enqueue([this, Id, Type, Message = std::move(Message)]() mutable {
			UpdateAll(Id, [&](FNotification& Notification) {
				if (Notification.Type != ENotificationType::Progress) return;
				Notification.Type = Type;
				Notification.Progress.reset();
				Notification.RemainingSeconds = ResolveDuration(Type, -1.0f);
				Notification.Cancel = {};
				if (!Message.empty() || Type == ENotificationType::Error) Notification.Message = Message;
			});
			const auto Task = std::ranges::find(StatusTasks, Id, &FNotification::Id);
			if (Task != StatusTasks.end())
			{
				StatusNotification = std::move(*Task);
				StatusTasks.erase(Task);
			}
		});
	}

	auto FNotificationManager::Dismiss(FNotificationId Id) -> void
	{
		Enqueue([this, Id] {
			if (std::erase_if(Notifications, [Id](const FNotification& Notification) { return Notification.Id == Id; }))
				OnToastsChanged.Broadcast();
			std::erase_if(StatusTasks, [Id](const FNotification& Item) { return Item.Id == Id; });
			if (StatusNotification && StatusNotification->Id == Id) StatusNotification.reset();
		});
	}

	auto FNotificationManager::Tick(float DeltaSeconds) -> void
	{
		if (!Admission->load()) return;
		std::vector<std::function<void()>> Commands;
		{
			std::scoped_lock Lock(PendingMutex);
			Commands.swap(PendingCommands);
		}
		for (std::function<void()>& Command : Commands) Command();

		const float SafeDelta = std::max(DeltaSeconds, 0.0f);
		for (FNotification& Notification : Notifications)
		{
			if (Notification.RemainingSeconds && !Notification.bHovered)
			{
				*Notification.RemainingSeconds -= SafeDelta;
			}
		}
		const auto Expired = std::erase_if(Notifications, [](const FNotification& Notification) {
			return Notification.RemainingSeconds && *Notification.RemainingSeconds <= 0.0f;
		});
		if (!Commands.empty() || Expired) ActiveProgressCount.reset();
		if (StatusNotification)
		{
			if (StatusNotification->RemainingSeconds && !StatusNotification->bHovered)
				*StatusNotification->RemainingSeconds -= SafeDelta;
			if (StatusNotification->RemainingSeconds && *StatusNotification->RemainingSeconds <= 0.0f)
				StatusNotification.reset();
		}
		if (Expired) OnToastsChanged.Broadcast();
	}

	auto FNotificationManager::SetHovered(FNotificationId Id, bool bHovered) -> void
	{
		if (FNotification* Notification = Find(Id)) Notification->bHovered = bHovered;
		if (FNotification* Notification = FindStatus(Id)) Notification->bHovered = bHovered;
	}

	auto FNotificationManager::InvokeAction(FNotificationId Id) -> bool
	{
		if (!Admission->load()) return false;
		FNotification* Notification = Find(Id);
		if (!Notification) Notification = FindStatus(Id);
		if (!Notification) Notification = FindHistory(Id);
		if (!Notification || !Notification->Action || !Notification->Action->Invoke) return false;
		// Enablement is an extension callback and may retire the manager's entries.
		const FNotificationAction Action = *Notification->Action;
		if (Action.IsEnabled && !Action.IsEnabled()) return false;
		const std::function<void()> Callback = Action.Invoke;
		Callback();
		return true;
	}

	auto FNotificationManager::RequestCancel(FNotificationId Id) -> bool
	{
		if (!Admission->load()) return false;
		FNotification* Notification = Find(Id);
		if (!Notification) Notification = FindStatus(Id);
		if (!Notification) Notification = FindHistory(Id);
		if (!Notification || Notification->Type != ENotificationType::Progress || !Notification->Cancel || Notification->bCancelRequested) return false;
		const std::function<void()> Callback = Notification->Cancel;
		UpdateAll(Id, [](FNotification& Item) { Item.bCancelRequested = true; });
		Callback();
		return true;
	}

	auto FNotificationManager::ClearHistory() -> void
	{
		if (History.empty()) return;
		History.clear();
		OnHistoryChanged.Broadcast();
	}

	auto FNotificationManager::Enqueue(std::function<void()> Command) -> bool
	{
		std::scoped_lock Lock(PendingMutex);
		if (!Admission->load()) return false;
		PendingCommands.emplace_back(std::move(Command));
		return true;
	}

	auto FNotificationManager::Find(FNotificationId Id) -> FNotification*
	{
		const auto Iterator = std::ranges::find(Notifications, Id, &FNotification::Id);
		return Iterator == Notifications.end() ? nullptr : &*Iterator;
	}

	auto FNotificationManager::FindStatus(FNotificationId Id) -> FNotification*
	{
		if (StatusNotification && StatusNotification->Id == Id) return &*StatusNotification;
		const auto Task = std::ranges::find(StatusTasks, Id, &FNotification::Id);
		return Task == StatusTasks.end() ? nullptr : &*Task;
	}

	auto FNotificationManager::FindHistory(FNotificationId Id) -> FNotification*
	{
		const auto Iterator = std::ranges::find(History, Id, &FNotification::Id);
		return Iterator == History.end() ? nullptr : &*Iterator;
	}

	auto FNotificationManager::UpdateAll(FNotificationId Id, const std::function<void(FNotification&)>& Update) -> void
	{
		auto* Toast = Find(Id);
		auto* Record = FindHistory(Id);
		for (auto* Item : {Toast, FindStatus(Id), Record})
		{
			if (!Item) continue;
			Update(*Item);
			++Item->Revision;
		}
		if (Toast) OnToastsChanged.Broadcast();
		if (Record) OnHistoryChanged.Broadcast();
	}

	auto FNotificationManager::ResolveDuration(ENotificationType Type, float RequestedSeconds) -> std::optional<float>
	{
		if (RequestedSeconds == 0.0f || Type == ENotificationType::Error || Type == ENotificationType::Progress) return std::nullopt;
		if (RequestedSeconds > 0.0f) return RequestedSeconds;
		return Type == ENotificationType::Warning ? DefaultWarningDuration : DefaultInfoDuration;
	}
}
