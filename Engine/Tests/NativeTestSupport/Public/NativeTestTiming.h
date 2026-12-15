#pragma once

#include "CoreMinimal.h"

namespace Durin::Testing
{
	struct FTestPhaseSample;

	// Synchronous test-thread wall time. Nested scopes charge only the innermost phase.
	class FScopedTestPhase final
	{
	public:
		explicit FScopedTestPhase(std::string_view Name);
		~FScopedTestPhase();
		// Classify a completed attempt once its result is known.
		auto SetName(std::string_view Name) -> void;
		FScopedTestPhase(const FScopedTestPhase&) = delete;
		auto operator=(const FScopedTestPhase&) -> FScopedTestPhase& = delete;

	private:
		FScopedTestPhase* Parent = nullptr;
		std::chrono::steady_clock::time_point Start;
		std::chrono::steady_clock::duration Elapsed{};
		FTestPhaseSample* Sample = nullptr;
	};
}
