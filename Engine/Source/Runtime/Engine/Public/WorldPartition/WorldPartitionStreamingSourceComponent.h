#pragma once

#include "Components/ActorComponent.h"
#include "DObject/WeakObjectPtr.h"
#include "WorldPartition/WorldPartitionStreamingSource.h"
#include "WorldPartitionStreamingSourceComponent.gen.h"

namespace Durin
{
	class DWorldPartitionSubsystem;

	DCLASS()
	class DWorldPartitionStreamingSourceComponent : public DActorComponent, public IWorldPartitionStreamingSourceProvider
	{
		GENERATED_BODY()
	public:
		explicit DWorldPartitionStreamingSourceComponent(const FObjectInitializer& Initializer) : Super(Initializer) {}
		DPROPERTY(Edit)
		double Radius = 5.;
		DPROPERTY(Edit)
		EStreamingSourceTargetState TargetState = EStreamingSourceTargetState::Activated;
		DPROPERTY(Edit)
		bool bStreamingSourceEnabled = true;
		auto EnableStreamingSource() -> void { bStreamingSourceEnabled = true; }
		auto DisableStreamingSource() -> void { bStreamingSourceEnabled = false; }
		auto IsStreamingSourceEnabled() const -> bool { return bStreamingSourceEnabled; }
		ENGINE_API auto GetStreamingSource(FWorldPartitionStreamingSource& OutSource) const -> bool override;
		ENGINE_API auto BeginDestroy() -> void override;
		ENGINE_API auto BeginPlay() -> void override;
	protected:
		ENGINE_API auto OnRegister() -> void override;
		ENGINE_API auto OnUnregister() -> void override;
	private:
		auto RegisterWithWorld() -> void;
		TWeakObjectPtr<DWorldPartitionSubsystem> RegisteredSubsystem;
	};
}
