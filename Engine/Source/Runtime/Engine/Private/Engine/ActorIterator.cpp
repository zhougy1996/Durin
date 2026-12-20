#include "Engine/ActorIterator.h"

#include "CoreGlobals.h"
#include "DObject/WeakObjectPtr.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	struct FActorIterator::FState
	{
		explicit FState(DWorld* InWorld, FActorIteratorFilter InFilter)
			: World(InWorld)
			, Filter(InFilter)
		{
			if (GIsGameThreadIdInitialized) CheckGameThread();
			if (!World.IsValid()) return;
			const auto& Levels = InWorld->GetLevels();
			for (size_t L = 0; L < Levels.size(); ++L)
			{
				auto* Level = Levels[L].Get();
				if (Filter.bRequireCurrentLevel && Level != InWorld->GetCurrentLevel()) continue;
				const auto& Actors = Level->GetActors();
				for (size_t I = 0; I < Actors.size(); ++I)
					if (Actors[I] && !Actors[I]->IsPendingKill() && !Actors[I]->IsBeingDestroyed())
						Candidates.push_back({Actors[I].Get(), L, I});
			}
		}

		auto IsEligible(size_t CandidateIndex) const -> bool
		{
			DWorld* CapturedWorld = World.Get();
			if (!CapturedWorld || CandidateIndex >= Candidates.size()) return false;
			const auto& Candidate = Candidates[CandidateIndex];
			auto* Actor = Candidate.Actor.Get();
			if (!Actor || Actor->IsBeingDestroyed() || (Filter.ActorClass && !Actor->IsA(Filter.ActorClass))) return false;
			auto* Level = Actor->GetLevel();
			if (!Level || Level->GetWorld() != CapturedWorld || (Filter.bRequireCurrentLevel && Level != CapturedWorld->GetCurrentLevel())) return false;
			// Most traversals leave membership unchanged. Validate the captured slots
			// in constant time and fall back to lookup when a callback reordered them.
			const auto& Levels = CapturedWorld->GetLevels();
			const auto& Actors = Level->GetActors();
			if (Candidate.LevelIndex < Levels.size() && Levels[Candidate.LevelIndex].Get() == Level
				&& Candidate.ActorIndex < Actors.size() && Actors[Candidate.ActorIndex].Get() == Actor) return true;
			return CapturedWorld->ContainsActor(Actor);
		}

		TWeakObjectPtr<DWorld> World;
		struct FCandidate
		{
			TWeakObjectPtr<AActor> Actor;
			size_t LevelIndex;
			size_t ActorIndex;
		};
		std::vector<FCandidate> Candidates;
		FActorIteratorFilter Filter;
	};

	FActorIterator::FActorIterator(std::shared_ptr<FState> InState, size_t InIndex)
		: State(std::move(InState))
		, Index(InIndex)
	{
		Normalize();
	}

	auto FActorIterator::Normalize() const -> void
	{
		if (!State) return;
		while (Index < State->Candidates.size() && !State->IsEligible(Index)) ++Index;
	}

	auto FActorIterator::operator*() const -> reference
	{
		Normalize();
		check(State && Index < State->Candidates.size());
		return State->Candidates[Index].Actor.Get();
	}

	auto FActorIterator::operator->() const -> pointer
	{
		return operator*();
	}

	auto FActorIterator::operator++() -> FActorIterator&
	{
		check(State && Index < State->Candidates.size());
		++Index;
		Normalize();
		return *this;
	}

	auto FActorIterator::operator++(int) -> FActorIterator
	{
		FActorIterator Previous = *this;
		++(*this);
		return Previous;
	}

	auto operator==(const FActorIterator& Left, const FActorIterator& Right) -> bool
	{
		Left.Normalize();
		Right.Normalize();
		return Left.State == Right.State && Left.Index == Right.Index;
	}

	FActorRange::FActorRange(DWorld* World, FActorIteratorFilter Filter)
		: State(std::make_shared<FActorIterator::FState>(World, Filter))
	{
	}

	auto FActorRange::begin() const -> FActorIterator
	{
		return FActorIterator(State, 0);
	}

	auto FActorRange::end() const -> FActorIterator
	{
		return FActorIterator(State, State ? State->Candidates.size() : 0);
	}

	auto FActorRange::GetInitialCandidateCount() const -> size_t
	{
		return State ? State->Candidates.size() : 0;
	}
} // namespace Durin
