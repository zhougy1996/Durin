#include "Engine/TickFunction.h"

#include "Components/ActorComponent.h"
#include "CoreGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	namespace
	{
		auto TickGroupIndex(ETickingGroup Group) -> size_t
		{
			return static_cast<size_t>(Group);
		}
	}

	FTickFunction::~FTickFunction()
	{
		UnregisterTickFunction();
	}

	auto FTickFunction::CaptureState() const -> FTickFunctionState
	{ return {GetTickGroup(), IsTickFunctionEnabled(), IsTickFunctionRegistered()}; }

	auto FTickFunction::ValidateState(const FTickFunctionState& State, DLevel* Level) -> std::expected<void, std::string>
	{
		if (State.Group > ETickingGroup::PostPhysics) return std::unexpected("Tick group is invalid.");
		if (State.bRegistered && (!IsValid(Level) || !Level->GetWorld())) return std::unexpected("Tick registration requires a live World Level.");
		return {};
	}
	auto FTickFunction::RestoreState(const FTickFunctionState& State, DLevel* Level) -> std::expected<void, std::string>
	{
		if (auto Valid = ValidateState(State, Level); !Valid) return Valid;
		if (!SetTickGroup(State.Group)) return std::unexpected("Tick group cannot change during an active frame.");
		SetTickFunctionEnable(State.bEnabled);
		if (State.bRegistered) RegisterTickFunction(Level); else UnregisterTickFunction();
		if (IsTickFunctionRegistered() != State.bRegistered) return std::unexpected("Tick registration did not settle.");
		return {};
	}
	auto FTickFunction::RegisterTickFunction(DLevel* Level) -> void
	{
		if (!Level) return;
		if (Registry == &Level->TickRegistry) return;
		UnregisterTickFunction();
		Level->TickRegistry.Register(*this);
	}

	auto FTickFunction::UnregisterTickFunction() -> void
	{
		if (Registry) Registry->Unregister(*this);
	}

	auto FTickFunction::SetTickFunctionEnable(bool bInEnabled) -> void
	{
		if (bEnabled == bInEnabled) return;
		bEnabled = bInEnabled;
		if (Registry) Registry->OnEnabledChanged(*this);
	}

	auto FTickFunction::SetTickGroup(ETickingGroup Group) -> bool
	{
		if (Group > ETickingGroup::PostPhysics) return false;
		if (TickGroup == Group) return true;
		if (Registry && Registry->IsTicking()) return false;
		TickGroup = Group;
		return true;
	}

	auto FTickFunction::CancelPendingTick() -> void
	{
		if (Registry) Registry->Cancel(*this);
	}

	auto FTickFunction::NotifyEligibilityChanged() -> void
	{
		if (Registry) Registry->OnEnabledChanged(*this);
	}

	auto FActorTickFunction::CanExecute(const DLevel& Level) const -> bool
	{
		return Target
			&& !Target->IsPendingKill()
			&& Target->GetOuter() == &Level
			&& !Target->IsBeingDestroyed()
			&& Target->HasBegunPlay()
			&& !Target->IsBeginningPlay()
			&& !Target->IsEndingPlay();
	}

	auto FActorTickFunction::ExecuteTick(float DeltaSeconds) -> void
	{
		if (Target) Target->Tick(DeltaSeconds);
	}

	auto FActorComponentTickFunction::CanExecute(const DLevel& Level) const -> bool
	{
		AActor* Owner = Target ? Target->GetOwner() : nullptr;
		return Target
			&& Owner
			&& !Target->IsPendingKill()
			&& !Owner->IsPendingKill()
			&& Target->GetOuter() == Owner
			&& Owner->GetOuter() == &Level
			&& Target->IsOwnedByActor()
			&& !Target->IsBeingDestroyed()
			&& !Owner->IsBeingDestroyed()
			&& Owner->HasBegunPlay()
			&& !Owner->IsEndingPlay()
			&& Target->IsRegistered()
			&& Target->HasBegunPlay()
			&& !Target->IsBeginningPlay()
			&& !Target->IsEndingPlay();
	}

	auto FActorComponentTickFunction::ExecuteTick(float DeltaSeconds) -> void
	{
		if (Target) Target->TickComponent(DeltaSeconds);
	}

	auto FActorTickFunction::GatherPrerequisites(std::vector<FTickFunction*>& Out) const -> void
	{
		if (Target) Target->GatherTickPrerequisites(Out);
	}

	auto FActorComponentTickFunction::GatherPrerequisites(std::vector<FTickFunction*>& Out) const -> void
	{
		AActor* Owner = Target ? Target->GetOwner() : nullptr;
		if (Owner) Out.push_back(&Owner->PrimaryActorTick);
	}

	FTickRegistry::FTickRegistry(DLevel* InLevel)
		: Level(InLevel)
	{
	}

	FTickRegistry::~FTickRegistry()
	{
		Reset();
	}

	auto FTickRegistry::StartFrame(float InDeltaSeconds) -> void
	{
		CheckGameThreadContract();
		check(!bTicking);
		++Frame;
		if (Frame == 0) ++Frame;
		DeltaSeconds = InDeltaSeconds;
		CurrentGroup = -1;
		bTicking = true;
		for (auto& Queue : GroupQueues) Queue.clear();
		for (FTickFunction* TickFunction : RegisteredTicks)
		{
			if (TickFunction) TryQueue(*TickFunction);
		}
	}

	auto FTickRegistry::RunTickGroup(std::span<DLevel* const> Levels, ETickingGroup Group) -> bool
	{
		// Seal the group across all active levels before following cross-level edges.
		const int32 GroupIndex = static_cast<int32>(Group);
		for (auto* Level : Levels)
		{
			auto& Registry = Level->TickRegistry;
			Registry.CheckGameThreadContract();
			if (!Registry.bTicking || Group > ETickingGroup::PostPhysics || GroupIndex <= Registry.CurrentGroup)
				return false;
			Registry.CurrentGroup = GroupIndex;
		}
		for (auto* Level : Levels)
		{
			auto& Registry = Level->TickRegistry;
			for (auto* Tick : Registry.GroupQueues[TickGroupIndex(Group)])
				if (Tick && !Registry.ExecuteQueued(*Tick)) return false;
		}
		return true;
	}

	auto FTickRegistry::EndFrame() -> void
	{
		CheckGameThreadContract();
		if (!bTicking) return;
		for (auto& Queue : GroupQueues) Queue.clear();
		CurrentGroup = -1;
		DeltaSeconds = 0.0f;
		bTicking = false;
	}

	auto FTickRegistry::Reset() -> void
	{
		CheckGameThreadContract();
		for (FTickFunction* TickFunction : RegisteredTicks)
		{
			if (!TickFunction || TickFunction->Registry != this) continue;
			TickFunction->Registry = nullptr;
			TickFunction->RegistrationOrder = 0;
			TickFunction->bCancelled = true;
		}
		RegisteredTicks.clear();
		for (auto& Queue : GroupQueues) Queue.clear();
		CurrentGroup = -1;
		DeltaSeconds = 0.0f;
		bTicking = false;
	}

	auto FTickRegistry::Register(FTickFunction& TickFunction) -> void
	{
		CheckGameThreadContract();
		if (TickFunction.Registry == this) return;
		check(TickFunction.Registry == nullptr);
		TickFunction.Registry = this;
		TickFunction.RegistrationOrder = NextRegistrationOrder++;
		RegisteredTicks.push_back(&TickFunction);
		TryQueue(TickFunction);
	}

	auto FTickRegistry::Unregister(FTickFunction& TickFunction) -> void
	{
		CheckGameThreadContract();
		if (TickFunction.Registry != this) return;
		Cancel(TickFunction);
		const auto It = std::ranges::find(RegisteredTicks, &TickFunction);
		if (It != RegisteredTicks.end()) RegisteredTicks.erase(It);
		TickFunction.Registry = nullptr;
		TickFunction.RegistrationOrder = 0;
	}

	auto FTickRegistry::OnEnabledChanged(FTickFunction& TickFunction) -> void
	{
		CheckGameThreadContract();
		if (TickFunction.Registry != this) return;
		if (!TickFunction.bEnabled)
		{
			Cancel(TickFunction);
			return;
		}
		TryQueue(TickFunction);
	}

	auto FTickRegistry::Cancel(FTickFunction& TickFunction) -> void
	{
		CheckGameThreadContract();
		if (bTicking && TickFunction.QueuedFrame == Frame && !TickFunction.bExecuting)
		{
			TickFunction.bCancelled = true;
		}
	}

	auto FTickRegistry::TryQueue(FTickFunction& TickFunction) -> void
	{
		if (!bTicking
			|| TickFunction.Registry != this
			|| !TickFunction.bEnabled
			|| TickFunction.QueuedFrame == Frame
			|| !Level
			|| !TickFunction.CanExecute(*Level))
		{
			return;
		}
		const int32 GroupIndex = static_cast<int32>(TickFunction.TickGroup);
		if (GroupIndex <= CurrentGroup || TickFunction.TickGroup > ETickingGroup::PostPhysics) return;
		TickFunction.QueuedFrame = Frame;
		TickFunction.bCancelled = false;
		GroupQueues[TickGroupIndex(TickFunction.TickGroup)].push_back(&TickFunction);
	}

	auto FTickRegistry::ExecuteQueued(FTickFunction& TickFunction) -> bool
	{
		DWorld* World = Level ? Level->GetWorld() : nullptr;
		if (!World || !World->IsLive()) return false;
		if (TickFunction.Registry != this
			|| TickFunction.QueuedFrame != Frame
			|| TickFunction.ExecutedFrame == Frame
			|| TickFunction.bCancelled
			|| !TickFunction.bEnabled
			|| !TickFunction.CanExecute(*Level))
		{
			return true;
		}

		// Snapshot edges before any prerequisite can mutate the owner's components.
		// Recursive calls can grow the shared stack, so retain indices only.
		const size_t First = PrerequisiteStack.size();
		TickFunction.GatherPrerequisites(PrerequisiteStack);
		const size_t End = PrerequisiteStack.size();
		TickFunction.bVisiting = true;
		for (size_t Index = First; Index < End && !TickFunction.bCancelled; ++Index)
		{
			auto* Prerequisite = PrerequisiteStack[Index];
			auto* Registry = Prerequisite->Registry;
			if (!Registry || !Prerequisite->bEnabled || !Registry->bTicking
				|| Registry->Level->GetWorld() != World || Registry->CurrentGroup != CurrentGroup) continue;
			const int32 Group = static_cast<int32>(Prerequisite->TickGroup);
			if (Group > CurrentGroup || Prerequisite->bVisiting)
			{
				DURIN_ERROR("Invalid later group or cycle in Tick prerequisites. Dependent Tick cancelled.");
				TickFunction.bCancelled = true;
				break;
			}
			if (Group == CurrentGroup && Prerequisite->QueuedFrame == Registry->Frame
				&& Prerequisite->ExecutedFrame != Registry->Frame && !Registry->ExecuteQueued(*Prerequisite))
			{
				PrerequisiteStack.resize(First);
				TickFunction.bVisiting = false;
				return false;
			}
		}
		PrerequisiteStack.resize(First);
		TickFunction.bVisiting = false;

		if (TickFunction.Registry != this
			|| TickFunction.bCancelled
			|| !TickFunction.bEnabled
			|| TickFunction.ExecutedFrame == Frame
			|| !TickFunction.CanExecute(*Level))
		{
			return true;
		}

		TickFunction.ExecutedFrame = Frame;
		TickFunction.bExecuting = true;
		TickFunction.ExecuteTick(DeltaSeconds);
		TickFunction.bExecuting = false;
		return World->IsLive();
	}

	auto FTickRegistry::CheckGameThreadContract() const -> void
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
	}
} // namespace Durin
