#pragma once

#include "CoreMinimal.h"
#include "Backend/RHICompletionBackend.h"

namespace Durin::VulkanRHI
{
	// One planner per native call on one consumer queue. Only validated device
	// timelines with an ALL_COMMANDS destination participate in wait coverage.
	class FVulkanSubmitPlan
	{
	public:
		struct FBoundary
		{
			bool HasCommands = false;
			bool BinarySemaphore = false;
			bool Signal = false;
			bool TimingEnd = false;
		};

		explicit FVulkanSubmitPlan(bool Minimal) : bMinimal(Minimal) {}

		void AddWait(FRHIGPUCompletionPoint Point)
		{
			// A prior wait scopes later commands on this queue. A higher signal
			// on the same producer timeline includes the earlier signal's work.
			if (bMinimal && std::ranges::any_of(Covered, [&](const auto& Prior) {
				return Prior.Queue == Point.Queue && Prior.Value >= Point.Value;
			})) return;
			Advance(Waits, Point);
		}

		// A new wait must never be hoisted over earlier commands. A signal must
		// never be delayed past later commands. Binary and empty submits stand alone.
		auto FinishPayload(FBoundary Boundary) -> bool
		{
			const bool Movable = bMinimal && Boundary.HasCommands && !Boundary.BinarySemaphore;
			const bool Start = !CanExtend || !Movable || !Waits.empty();
			CanExtend = Movable && !Boundary.Signal && !Boundary.TimingEnd;
			if (bMinimal)
				for (const auto& Point : Waits) Advance(Covered, Point);
			return Start;
		}

		auto PendingWaits() const -> const std::vector<FRHIGPUCompletionPoint>& { return Waits; }
		void BeginPayload() { Waits.clear(); }

	private:
		static void Advance(std::vector<FRHIGPUCompletionPoint>& Points, FRHIGPUCompletionPoint Point)
		{
			auto It = std::ranges::find(Points, Point.Queue, &FRHIGPUCompletionPoint::Queue);
			if (It == Points.end()) Points.push_back(Point);
			else It->Value = std::max(It->Value, Point.Value);
		}
		bool bMinimal;
		bool CanExtend = false;
		std::vector<FRHIGPUCompletionPoint> Waits, Covered;
	};
}
