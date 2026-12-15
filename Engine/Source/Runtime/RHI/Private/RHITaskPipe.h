#pragma once

#include "Backend/RHICreation.h"
#include "Tasks/Task.h"
#include "Templates/MoveOnlyFunction.h"
#include "Threading/RunnableThread.h"

namespace Durin::RHIPrivate
{
	// One producer. FIFO positions are reserved at enqueue, before prerequisites
	// resolve. A closed chain can outlive its pipe.
	class FTaskPipe
	{
	public:
		enum class ETarget { Worker, RHIThread, Caller };

		class FTask
		{
		public:
			// Resume this body with its captured cursor after the new prerequisite.
			auto ExtendTask(const Tasks::FTask& Dependency) -> void
			{
				check(!Gate.IsValid() && Dependency.IsValid());
				Gate = Dependency;
			}

		private:
			friend class FTaskPipe;
			Tasks::FTask Gate;
		};

		explicit FTaskPipe(ETarget InTarget = ETarget::Worker) : Target(InTarget) {}
		FTaskPipe(const FTaskPipe&) = delete;
		FTaskPipe(FTaskPipe&&) noexcept = default;

		// Transfer the ordered stream between closed pipes. The incoming event
		// already covers this pipe's earlier work.
		auto StartAfter(Tasks::FTask Previous) -> void
		{
			check(!Current && !Head);
			LastEvent = std::move(Previous);
		}

		auto Enqueue(const char* Name, const Tasks::FTask& Gate, TMoveOnlyFunction<void(FTask&)> Body) -> void
		{
			auto Node = std::make_shared<FNode>();
			Node->Name = Name;
			Node->Gate = Gate;
			Node->Body = std::move(Body);
			if (auto Previous = std::exchange(Current, Node))
			{
				// Exactly one producer can append and one consumer can finish.
				// If the consumer won, it cannot read Next. Launch a new chain.
				Previous->Next = Node;
				if (!Previous->Handoff.test_and_set(std::memory_order_release)) return;
			}
			if (Target == ETarget::Caller) Head = std::move(Node);
			else LastEvent = Launch(Target, std::move(Node), LastEvent);
		}

		auto Close() -> Tasks::FTask
		{
			Current.reset();
			if (Head) Execute(Target, std::exchange(Head, {}));
			return LastEvent;
		}

	private:
		struct FNode : FTask
		{
			const char* Name;
			TMoveOnlyFunction<void(FTask&)> Body;
			std::shared_ptr<FNode> Next;
			std::atomic_flag Handoff{};
		};

		static auto Launch(ETarget Target, std::shared_ptr<FNode> Node, const Tasks::FTask& Previous) -> Tasks::FTask
		{
			const auto* Name = Node->Name;
			auto Dependencies = Tasks::Prerequisites(Previous, std::exchange(Node->Gate, {}));
			const bool Owner = Target == ETarget::RHIThread;
			return Tasks::Launch(Name, [Target, Node = std::move(Node)]() mutable {
				Execute(Target, std::move(Node));
			}, Dependencies, Owner ? Tasks::ETaskPriority::Default : Tasks::ETaskPriority::High,
				Owner ? Tasks::EExtendedTaskPriority::RHIThreadNormalPri : Tasks::EExtendedTaskPriority::None);
		}

		static auto Execute(ETarget Target, std::shared_ptr<FNode> Node) -> void
		{
			for (;;)
			{
				if (!Node->Gate.IsCompleted())
				{
					if (Target != ETarget::Caller)
					{
						Tasks::AddNested(Launch(Target, std::move(Node), {}));
						return;
					}
					if (IsInWorkerThread()) RHITerminateOnFailure("RHI dispatch", "DependencyWaitUnsupported");
					require(Node->Gate.Wait());
				}
				Node->Gate = {};
				Node->Body(*Node);
				if (Node->Gate.IsValid()) continue;
				Node->Body = nullptr;
				if (!Node->Handoff.test_and_set(std::memory_order_acquire)) return;
				auto Next = std::move(Node->Next);
				Node = std::move(Next);
			}
		}

		ETarget Target;
		std::shared_ptr<FNode> Current;
		std::shared_ptr<FNode> Head;
		Tasks::FTask LastEvent;
	};
}
