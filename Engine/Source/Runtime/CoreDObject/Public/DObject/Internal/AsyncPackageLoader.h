#pragma once

#include "CoreMinimal.h"
#include "DObject/AssetPath.h"
#include "Misc/UnifiedError.h"
#include "Threading/ThreadEvent.h"

namespace Durin
{
	// Only the owner changes edges and queues. Workers publish their result before
	// signalling Progress. Payload supplies the resource and linker operations.
	template<class Payload>
	class TAsyncPackageLoader
	{
	public:
		enum class EState { Predicted, Pending, Reading, Waiting, Ready, Executing, Published, Failed };

		// The next event also records which prerequisites this package has released.
		enum class EPhase { Setup, Create, Bind, Serialize, Validate, PostLoad, Deferred, Publish, Done };
		struct FAsyncPackage;
		using FComponent = std::vector<FAsyncPackage*>;

		struct FAsyncPackage : Payload
		{
			FPackagePath Path;
			uint64 ExecutionId = 0;
			uint64 FlushId = 0;
			EState State = EState::Predicted;
			std::vector<FAsyncPackage*> Dependencies;
			std::vector<FAsyncPackage*> Waiters;
			std::vector<FAsyncPackage*> Predictions;
			EPhase Phase = EPhase::Setup;
			std::shared_ptr<FComponent> Cycle;
			size_t RootCount = 0;
			bool bReached = false;
			std::optional<UnifiedError::FError> Failure;

			auto IsComplete() const -> bool { return State == EState::Published || State == EState::Failed; }
		};
		std::shared_ptr<FThreadEvent> Progress = std::make_shared<FThreadEvent>();

		auto Attach(uint64 Id, const FPackagePath& Path, int32 Priority) -> std::expected<FAsyncPackage*, UnifiedError::FError>
		{
			auto Root = FindOrInsert(Path, Path.GetPackageId());
			if (!Root) return Root;
			Requests.emplace(Id, *Root);
			++(*Root)->RootCount;
			Require(**Root, Priority, 0);
			return Root;
		}

		auto GetRoot(uint64 Id) const -> FAsyncPackage& { return *Requests.at(Id); }
		auto Detach(uint64 Id) -> void
		{
			auto& Root = GetRoot(Id);
			--Root.RootCount;
			Requests.erase(Id);
			if (Root.RootCount) return;
			if (Root.State == EState::Failed) Reap();
			else Collect();
		}

		// Consumer count alone cannot reclaim cycles. Mark from live roots, never
		// from reverse edges. An unfinished borrow keeps storage but cannot run.
		auto Collect() -> void
		{
			FComponent Stack;
			for (auto& [Key, Package] : Packages) Package.bReached = false;
			for (const auto& [Id, Root] : Requests)
				if (Root->State != EState::Failed) Stack.push_back(Root);
			while (!Stack.empty())
			{
				auto* Node = Stack.back();
				Stack.pop_back();
				if (Node->bReached) continue;
				Node->bReached = true;
				Stack.insert(Stack.end(), Node->Dependencies.begin(), Node->Dependencies.end());
				// Hints can retain speculative reads, never another root's abandoned graph.
				std::erase_if(Node->Predictions, [](auto* Hint) { return Hint->State != EState::Predicted && Hint->State != EState::Published; });
				Stack.insert(Stack.end(), Node->Predictions.begin(), Node->Predictions.end());
			}
			auto Dead = [](auto* Node) { return !Node->bReached; };
			std::erase_if(Pending, Dead);
			std::erase_if(Reading, Dead);
			std::erase_if(Ready, Dead);
			for (auto& [Key, Node] : Packages)
				if (Node.bReached) std::erase_if(Node.Waiters, Dead);
			for (auto It = Packages.begin(); It != Packages.end();)
			{
				auto& Node = It->second;
				if (Node.bReached) { ++It; continue; }
				// Preserve request pointers while removing failed roots from package lookup.
				if (Node.RootCount || !Node.CanAdvance()) Retiring.insert(Packages.extract(It++));
				else It = Packages.erase(It);
			}
			if (Packages.empty()) HasBackEdge = CheckCycles = false;
		}

		auto Reap() -> void
		{
			std::erase_if(Retiring, [](auto& Entry) {
				auto& Node = Entry.second;
				if (!Node.CanAdvance()) return false;
				if (!Node.RootCount) return true;
				Node.ReleaseFailedLoad();
				return false;
			});
		}

		auto Drain() -> void
		{
			for (const auto& [Id, Root] : Requests) --Root->RootCount;
			Requests.clear();
			Collect();
			while (!Retiring.empty())
			{
				Progress->Reset();
				Reap();
				if (!Retiring.empty()) Progress->Wait();
			}
		}

		// A nested flush borrows the same queues. Restore the outer tag by walking
		// its current edges, including any discovered during the nested call.
		template<class Step>
		auto Flush(uint64 Id, Step&& Advance) -> bool
		{
			struct FScope
			{
				TAsyncPackageLoader& Loader;
				uint64 Previous;
				bool PreviousConflict;
				~FScope()
				{
					// Retag the outer closure without treating its own running
					// notification as a new nested request.
					Loader.SetContext(Previous);
					Loader.Conflict = PreviousConflict;
				}
			} Scope{*this, FlushId, Conflict};
			SetContext(Id);
			auto& Root = GetRoot(Id);
			while (!Root.IsComplete())
			{
				if (Conflict) return false;
				Progress->Reset();
				if (!Advance() && !Root.IsComplete() && !Conflict) Progress->Wait();
			}
			return true;
		}

		// Directory discovery can overlap payload decoding. Only a completed
		// summary can enter the setup barrier or participate in a cycle.
		auto LinkDependencies(FAsyncPackage& Node, std::span<const FPackagePath> Paths) -> bool
		{
			// Resolve every identity before linking waiters. Fail collects unused nodes.
			for (const auto& Path : Paths)
			{
				auto Child = FindOrInsert(Path, Path.GetPackageId());
				if (!Child)
				{
					Fail(Node, std::move(Child.error()));
					return false;
				}
				Node.Dependencies.push_back(*Child);
			}
			for (auto* Child : Node.Dependencies)
			{
				if (Child->State == EState::Published) continue;
				Require(*Child, Node.Priority, FlushId);
				Child->Waiters.push_back(&Node);
			}
			if (!Node.Predictions.empty())
			{
				Node.Predictions.clear();
				Collect();
			}
			return true;
		}

		auto FinishSummary(FAsyncPackage& Node) -> void
		{
			Node.State = EState::Waiting;
			for (auto* Child : Node.Dependencies)
				if (Child->State == EState::Waiting && Child->Phase == EPhase::Setup) HasBackEdge = CheckCycles = true;
			TryQueue(Node);
		}

		auto AdvanceTo(std::span<FAsyncPackage* const> Group, EPhase Next) -> void
		{
			if (HasBackEdge && (Next == EPhase::Create || Next == EPhase::Done)) CheckCycles = true;
			for (auto* Member : Group)
			{
				Member->Phase = Next;
				Member->State = Next == EPhase::Done ? EState::Published : EState::Waiting;
			}
			for (auto* Member : Group)
			{
				for (auto* Parent : Member->Waiters)
					if (!Member->Cycle || Parent->Cycle != Member->Cycle) TryQueue(*Parent);
				if (Next == EPhase::Done) Member->Waiters.clear();
			}
			TryQueue(*Group.front());
		}

		auto Fail(FAsyncPackage& Node, UnifiedError::FError Error) -> void
		{
			FComponent Stack{&Node};
			while (!Stack.empty())
			{
				auto* Current = Stack.back();
				Stack.pop_back();
				if (Current->IsComplete()) continue;
				Current->State = EState::Failed;
				Current->Failure = Error;
				if (Current != &Node) Current->Failure->PushContext("dependency package", Node.Path.ToString());
				Stack.insert(Stack.end(), Current->Waiters.begin(), Current->Waiters.end());
				Current->Waiters.clear();
			}
			Collect();
			Reap();
		}

		auto Resume(FAsyncPackage& Node) -> void
		{
			if (Node.Cycle)
				for (auto* Member : *Node.Cycle) Member->State = EState::Ready;
			else Node.State = EState::Ready;
			Ready.push_back(&Node);
		}

		auto NextComponent() -> FComponent
		{
			if (auto* Node = Take(Ready, [](auto* Item) { return Item->CanAdvance(); }))
				return Node->Cycle ? *Node->Cycle : FComponent{Node};
			if (!CheckCycles) return {};
			CheckCycles = false;
			auto Members = FindCycle();
			if (!Members.empty())
			{
				auto Cycle = std::make_shared<FComponent>(Members);
				for (auto* Node : Members) Node->Cycle = Cycle;
			}
			return Members;
		}

	private:
		// Check only a woken importer. A cycle shares barriers, never a linker cursor.
		auto TryQueue(FAsyncPackage& Node) -> void
		{
			if (Node.State != EState::Waiting) return;
			const auto Required = Node.Phase == EPhase::Setup ? EPhase::Create :
				Node.Phase == EPhase::Publish ? EPhase::Done : Node.Phase;
			auto ReadyForPhase = [&](const FAsyncPackage* Member) {
				for (const auto* Child : Member->Dependencies)
					if (Child->Phase < Required && (!Node.Cycle || Child->Cycle != Node.Cycle)) return false;
				return true;
			};
			if (Node.Cycle ? !std::ranges::all_of(*Node.Cycle, ReadyForPhase) : !ReadyForPhase(&Node)) return;
			Resume(Node);
		}

	protected:
		auto FindOrInsert(const FPackagePath& Path, FPackageId Id) -> std::expected<FAsyncPackage*, UnifiedError::FError>
		{
			if (!Id.IsValid())
				return std::unexpected(UnifiedError::FError{{"Package", "InvalidId"}, Path.GetView()});
			auto [It, Added] = Packages.try_emplace(Id);
			auto& Node = It->second;
			if (Added)
			{
				Node.Path = Path;
				Node.ExecutionId = NextExecutionId++;
				Node.PinResident(Path);
			}
			else if (Node.Path != Path)
				return std::unexpected(UnifiedError::FError{{"Package", "IdCollision"},
					std::format("Package ID {:016x} identifies both '{}' and '{}'.", Id.Value(), Node.Path.GetView(), Path.GetView())});
			return &Node;
		}

		auto Eligible(const FAsyncPackage& Node) const -> bool { return !FlushId || Node.FlushId == FlushId; }

		template<class Predicate>
		auto Take(FComponent& Queue, Predicate&& Runnable) -> FAsyncPackage*
		{
			auto Best = Queue.end();
			for (auto It = Queue.begin(); It != Queue.end(); ++It)
				if (Eligible(**It) && Runnable(*It) && (Best == Queue.end() || (*It)->Priority > (*Best)->Priority))
					Best = It;
			if (Best == Queue.end()) return nullptr;
			auto* Node = *Best;
			Queue.erase(Best);
			return Node;
		}

		FComponent Pending, Reading, Ready;
		uint64 FlushId = 0;

	private:
		auto SetContext(uint64 Id) -> void
		{
			FlushId = Id;
			Conflict = false;
			CheckCycles = HasBackEdge;
			if (Id)
				for (auto& [Key, Node] : Packages) Node.FlushId = 0;
			if (Id) Require(GetRoot(Id), std::numeric_limits<int32>::max(), Id);
		}

		auto Require(FAsyncPackage& First, int32 Priority, uint64 Context) -> void
		{
			FComponent Stack{&First};
			while (!Stack.empty())
			{
				auto* Node = Stack.back();
				Stack.pop_back();
				if (Node->IsComplete()) continue;
				if (Context && Node->State == EState::Executing) Conflict = true;
				if (Node->State == EState::Predicted)
				{
					Node->State = EState::Pending;
					Pending.push_back(Node);
				}
				else if (Node->Priority >= Priority && (!Context || Node->FlushId == Context)) continue;
				if (Context) Node->FlushId = Context;
				Node->RaisePriority(Priority);
				Stack.insert(Stack.end(), Node->Dependencies.begin(), Node->Dependencies.end());
			}
		}

		std::unordered_map<FPackageId, FAsyncPackage> Packages;
		std::unordered_map<uint64, FAsyncPackage*> Requests;
		std::unordered_multimap<FPackageId, FAsyncPackage> Retiring;
		uint64 NextExecutionId = 1;
		bool HasBackEdge = false;
		bool CheckCycles = false;
		bool Conflict = false;

		// Iterative low-link search over sealed edges. Only a sink component
		// can run. Pending reads and suspended exports remain barriers.
		auto FindCycle() -> FComponent
		{
			struct FFrame { size_t Index, Low, Next = 0; };
			std::vector<FFrame> Frames;
			std::unordered_map<FAsyncPackage*, size_t> Indices;
			FComponent Open;
			constexpr size_t Closed = std::numeric_limits<size_t>::max();
			auto Visit = [&](FAsyncPackage* Node) {
				const size_t Index = Open.size();
				Indices.emplace(Node, Index);
				Frames.push_back({Index, Index});
				Open.push_back(Node);
			};
			for (auto& [Key, Root] : Packages)
			{
				if (!Eligible(Root) || Root.State != EState::Waiting || Root.Phase != EPhase::Setup || Indices.contains(&Root)) continue;
				Visit(&Root);
				while (!Frames.empty())
				{
					auto& Frame = Frames.back();
					auto& Imports = Open[Frame.Index]->Dependencies;
					if (Frame.Next < Imports.size())
					{
						auto* Child = Imports[Frame.Next++];
						if (Child->State != EState::Waiting || Child->Phase != EPhase::Setup) continue;
						if (auto It = Indices.find(Child); It != Indices.end())
							Frame.Low = std::min(Frame.Low, It->second);
						else Visit(Child);
						continue;
					}
					const auto [Index, Low, Next] = Frame;
					Frames.pop_back();
					if (Index != Low)
					{
						Frames.back().Low = std::min(Frames.back().Low, Low);
						continue;
					}
					const auto Members = std::span(Open).subspan(Index);
					bool Runnable = true;
					for (auto* Member : Members)
						for (auto* Child : Member->Dependencies)
							if (Child->Phase == EPhase::Setup &&
								(Child->State != EState::Waiting || Indices.at(Child) < Index || Indices.at(Child) == Closed))
								Runnable = false;
					if (Runnable) return {Members.begin(), Members.end()};
					for (auto* Member : Members) Indices.at(Member) = Closed;
					Open.resize(Index);
				}
			}
			return {};
		}
	};
}
