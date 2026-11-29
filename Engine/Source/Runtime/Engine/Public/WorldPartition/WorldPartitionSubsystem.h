#pragma once

#include "Engine/WorldSubsystem.h"
#include "WorldPartition/WorldPartitionStreamingSource.h"
#include "WorldPartitionSubsystem.gen.h"

namespace Durin
{
	DCLASS()
	class DWorldPartitionSubsystem : public DWorldSubsystem
	{
		GENERATED_BODY()
	public:
		explicit DWorldPartitionSubsystem(const FObjectInitializer& Initializer) : Super(Initializer) {}
		// Game-thread providers unregister before destruction. Registration is non-owning.
		ENGINE_API auto RegisterStreamingSourceProvider(IWorldPartitionStreamingSourceProvider* Provider) -> bool;
		ENGINE_API auto UnregisterStreamingSourceProvider(IWorldPartitionStreamingSourceProvider* Provider) -> bool;
		ENGINE_API auto GetStreamingSources(std::vector<FWorldPartitionStreamingSource>& OutSources) const -> void;
		auto Deinitialize() noexcept -> void override { Providers.clear(); }
	private:
		std::vector<IWorldPartitionStreamingSourceProvider*> Providers;
	};
}
