#include "Engine/World.h"
#include "WorldOperation.h"

#include "Actors/Controller.h"
#include "Components/ActorComponent.h"
#include "DObject/Archive.h"
#include "DObject/ObjectLifecycle.h"
#include "Engine/Actor.h"
#include "Engine/StreamableManager.h"
#include "Logging/LogMacros.h"
#include <exception>

namespace Durin
{
	namespace
	{
		using EState = DLevelStreaming::ECurrentState;

		auto DescribeFailure() -> std::string
		{
			try { throw; }
			catch (const std::exception& Error) { return Error.what(); }
			catch (...) { return "Unknown streaming exception"; }
		}

		void Notify(FLevelStreamingEvent& Event)
		{
			try { Event.Broadcast(); }
			catch (const std::exception& Error) { DURIN_ERROR("Level streaming notification failed: {}", Error.what()); }
			catch (...) { DURIN_ERROR("Level streaming notification failed."); }
		}
	}

	auto DLevelStreaming::SetShouldBeLoaded(bool bLoaded) -> void
	{
		CheckGameThread();
		LoadRequested = bLoaded;
		if (State == EState::FailedToLoad)
		{
			State = EState::Unloaded;
			LastError.clear();
		}
	}

	auto DLevelStreaming::SetShouldBeVisible(bool bVisible) -> void
	{
		CheckGameThread();
		VisibilityRequested = bVisible;
	}

	auto DWorld::UpdateLevelStreaming() -> void
	{
		if (StreamingLevels.empty() || !CurrentLevel || !CanDispatchSubsystems() || Operation != EOperation::Idle) return;
		if (WorldType != EWorldType::Game && WorldType != EWorldType::PIE) return;
		if (PersistentLevel && CurrentLevel != PersistentLevel) return;
		FOperationScope Scope(*this, EOperation::Streaming);
		const auto Entries = StreamingLevels;
		for (const auto& Entry : Entries)
		{
			if (!CanDispatchSubsystems()) break;
			if (!Entry || (Entry->GetCurrentState() == EState::Unloaded && !Entry->ShouldBeLoaded())) continue;
			try { AdvanceStreamingLevel(*Entry); }
			catch (...)
			{
				const std::string Message = DescribeFailure();
				UnloadStreamingLevel(*Entry);
				Entry->LastError = std::format("{} ({}): {}", Entry->GetObjectPath(), Entry->WorldAsset.ToSoftObjectPath().ToString(), Message);
				Entry->State = EState::FailedToLoad;
				DURIN_WARN("{}", Entry->LastError);
			}
		}
	}

	auto DWorld::AdvanceStreamingLevel(DLevelStreaming& Entry) -> void
	{
		if (!Entry.ShouldBeLoaded()) return UnloadStreamingLevel(Entry);
		if (Entry.State == EState::FailedToLoad) return;
		if (!Entry.Residency)
		{
			// Poll only this consumer's current handle. Canceled generations have no callback into the World.
			Entry.Residency = GetStreamableManager().RequestAsyncLoad(Entry.WorldAsset.ToSoftObjectPath(), {}, DWorld::StaticClass());
			Entry.State = EState::Loading;
			return;
		}
		if (Entry.State == EState::Loading)
		{
			if (!Entry.Residency->IsComplete()) return;
			if (Entry.Residency->HasError()) throw std::runtime_error(Entry.Residency->GetError()->ToString());
			auto* Source = Cast<DWorld>(Entry.Residency->GetLoadedAsset());
			if (!Source || !Source->GetPersistentLevel()) throw std::runtime_error("Map has no persistent level.");
			if (Source == this || !Source->GetStreamingLevels().empty()) throw std::runtime_error("Nested streaming maps are unsupported.");
			static uint64 InstanceSerial = 0;
			auto Copy = StaticDuplicateObjectEx({.SourceObject = Source,
				.DestName = FName(std::format("StreamingWorld_{}", ++InstanceSerial)), .ApplyFlags = EObjectFlags::Transient});
			if (!Copy) throw std::runtime_error(ToString(Copy.error()));
			Entry.InstanceWorld = Cast<DWorld>(*Copy);
			Entry.LoadedLevel = Entry.InstanceWorld->GetPersistentLevel();
			auto* Level = Entry.GetLoadedLevel();
			Level->bStreamingInstance = true;
			Level->InstanceTransform = Entry.LevelTransform;
			for (const auto& Actor : Level->GetActors())
				if (Actor) Level->RefreshInstanceTransform(*Actor);
			Entry.State = EState::LoadedNotVisible;
			Notify(Entry.OnLevelLoaded);
			return;
		}
		if (!Entry.ShouldBeVisible())
		{
			if (Entry.IsLevelVisible()) HideStreamingLevel(Entry);
			return;
		}
		if (Entry.State == EState::LoadedNotVisible) ShowStreamingLevel(Entry);
	}

	auto DWorld::ShowStreamingLevel(DLevelStreaming& Entry) -> void
	{
		auto* Level = Entry.GetLoadedLevel();
		Entry.State = EState::MakingVisible;
		Entry.ActivationOrder = ++StreamingActivationOrder;
		AddLevelMembership(Level);
		// Insert in authored order even when loads complete out of order.
		const auto Placement = std::ranges::find(StreamingLevels, &Entry, &TObjectPtr<DLevelStreaming>::Get);
		for (auto Next = std::next(Placement); Next != StreamingLevels.end(); ++Next)
			if (*Next && (*Next)->IsLevelVisible())
			{
				std::rotate(std::ranges::find(Levels, (*Next)->GetLoadedLevel(), &TObjectPtr<DLevel>::Get), Levels.end() - 1, Levels.end());
				break;
			}
		Subsystems.LevelChanged(*Level, true);
		auto ShouldMount = [&] { return CanDispatchSubsystems() && Entry.ShouldBeLoaded() && Entry.ShouldBeVisible(); };
		const auto Actors = Level->GetActors();
		for (const auto& Actor : Actors)
		{
			if (!ShouldMount()) break;
			if (Actor && !Actor->IsBeingDestroyed()) Level->ActivateActor(Actor.Get());
		}
		if (HasBegunPlay())
		{
			const auto RegisteredActors = Level->GetActors();
			for (const auto& Actor : RegisteredActors)
			{
				if (!ShouldMount()) break;
				if (Actor && Level->ContainsActor(Actor.Get())) Actor->DispatchBeginPlay();
			}
		}
		if (!ShouldMount())
		{
			HideStreamingLevel(Entry);
			if (!Entry.ShouldBeLoaded()) UnloadStreamingLevel(Entry);
			return;
		}
		Entry.State = EState::LoadedVisible;
		Notify(Entry.OnLevelShown);
	}

	auto DWorld::HideStreamingLevel(DLevelStreaming& Entry) -> void
	{
		auto* Level = Entry.GetLoadedLevel();
		const bool bWasVisible = Entry.IsLevelVisible();
		std::exception_ptr FirstError;
		auto Cleanup = [&](auto&& Callback) {
			try { Callback(); }
			catch (...) { if (!FirstError) FirstError = std::current_exception(); }
		};
		Entry.State = EState::MakingInvisible;
		RemoveLevelMembership(Level);
		const auto Actors = Level->GetActors();
		for (auto It = Actors.rbegin(); It != Actors.rend(); ++It)
		{
			auto* Actor = It->Get();
			if (!Actor || !Level->ContainsActor(Actor)) continue;
			Cleanup([&] { Actor->RouteEndPlay(); });
			if (auto* Controller = Cast<AController>(Actor)) Cleanup([&] { Controller->UnPossess(); });
			Actor->UnregisterTickFunction();
			Timers.ClearAllTimersForObject(Actor);
			for (const auto& Component : Actor->GetComponentsSnapshot())
				if (Component)
				{
					Timers.ClearAllTimersForObject(Component.Get());
					Cleanup([&] { Component->RouteEndPlay(); });
					if (Component->IsRegistered()) Cleanup([&] { Component->UnregisterComponent(); });
				}
		}
		Timers.ClearAllTimersForObject(Level);
		Subsystems.LevelChanged(*Level, false);
		Level->TickRegistry.Reset();
		Level->SetOwningWorld(nullptr);
		Entry.State = EState::LoadedNotVisible;
		if (bWasVisible) Notify(Entry.OnLevelHidden);
		if (FirstError) std::rethrow_exception(FirstError);
	}

	auto DWorld::UnloadStreamingLevel(DLevelStreaming& Entry) -> void
	{
		if (Entry.State == EState::MakingVisible || Entry.IsLevelVisible())
		{
			try { HideStreamingLevel(Entry); }
			catch (...) { DURIN_ERROR("Streaming level teardown failed for {}: {}", Entry.GetObjectPath(), DescribeFailure()); }
		}
		const bool bWasLoaded = Entry.IsLevelLoaded();
		Entry.LoadedLevel = nullptr;
		Entry.InstanceWorld = nullptr;
		if (Entry.Residency) Entry.Residency->CancelHandle();
		Entry.Residency.reset();
		Entry.State = EState::Unloaded;
		if (bWasLoaded) Notify(Entry.OnLevelUnloaded);
	}

	auto DWorld::RetireStreamingLevels() -> void
	{
		auto Entries = StreamingLevels;
		std::ranges::stable_sort(Entries, std::greater{}, [](const auto& Entry) { return Entry ? Entry->ActivationOrder : 0; });
		for (auto& Entry : Entries)
			if (Entry)
			{
				UnloadStreamingLevel(*Entry);
				if (PersistentLevel) Entry->LoadRequested.reset();
				else Entry->LoadRequested = false;
				Entry->VisibilityRequested.reset();
				Entry->LastError.clear();
			}
	}
}
