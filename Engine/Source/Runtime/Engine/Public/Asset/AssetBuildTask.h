#pragma once

#include "CoreMinimal.h"
#include "EngineAPI.h"
#include "Tasks/Task.h"

namespace Durin
{
	// Owner-thread handle for background work in the shared asset build queue.
	// Destruction withdraws pending work or joins a dispatched worker.
	class ENGINE_API FAssetBuildTask final
	{
	public:
		FAssetBuildTask(uint64 RequiredMemory, std::function<void()> Work);
		~FAssetBuildTask();
		FAssetBuildTask(const FAssetBuildTask&) = delete;
		auto operator=(const FAssetBuildTask&) -> FAssetBuildTask& = delete;
		auto IsCompleted() const -> bool { return Task.IsValid() && Task.IsCompleted(); }
		auto IsRunning() const -> bool { return Task.IsValid() && !Task.IsCompleted(); }
	private:
		Tasks::FTask Task;
	};
}
