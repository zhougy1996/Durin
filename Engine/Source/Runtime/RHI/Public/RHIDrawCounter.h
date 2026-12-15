#pragma once

#include "CoreMinimal.h"
#include "RHICommandList.h"

namespace Durin
{
	// Independent recorders may contribute to one counter. Read it after they join.
	class FRHIDrawCounter final
	{
	public:
		auto GetDrawCount() const -> uint64 { return Draws.load(std::memory_order_relaxed); }

		class FScope final
		{
		public:
			FScope(FRHIDrawCounter* InCounter, const FRHICommandListBase& InCommands)
				: Counter(InCounter), Commands(InCommands), Before(Counter ? Commands.WaitAndGetNumRecordedDrawCommands() : 0) {}
			FScope(const FScope&) = delete;
			auto operator=(const FScope&) -> FScope& = delete;
			~FScope()
			{
				if (!Counter) return;
				const auto Count = Commands.WaitAndGetNumRecordedDrawCommands() - Before;
				if (Count) Counter->Draws.fetch_add(Count, std::memory_order_relaxed);
			}

		private:
			FRHIDrawCounter* Counter;
			const FRHICommandListBase& Commands;
			uint64 Before;
		};

	private:
		std::atomic<uint64> Draws{0};
	};
}
