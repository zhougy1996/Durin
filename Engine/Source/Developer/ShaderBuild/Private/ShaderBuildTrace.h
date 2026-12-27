#pragma once

#include "CoreMinimal.h"
#include "RHIDefinitions.h"
#include "ShaderBuildAPI.h"

namespace Durin::ShaderBuildPrivate
{
	enum class EStageEvent { Request, MemoryHit, DerivedDataHit, BackendCompile };

	// Opt-in diagnostics. Record the actual entry points at each boundary.
	struct FStageEvent
	{
		EStageEvent Kind;
		EShaderFrequency Frequency;
		std::string Entry;
	};

	class FScopedStageTrace
	{
	public:
		SHADERBUILD_API FScopedStageTrace();
		SHADERBUILD_API ~FScopedStageTrace();
		FScopedStageTrace(const FScopedStageTrace&) = delete;
		auto operator=(const FScopedStageTrace&) -> FScopedStageTrace& = delete;
		SHADERBUILD_API auto Drain() -> std::vector<FStageEvent>;
		static auto Record(EStageEvent Kind, std::span<const std::string> Entries, std::span<const EShaderFrequency> Frequencies) -> void;
	private:
		std::vector<FStageEvent> Events;
	};
}
