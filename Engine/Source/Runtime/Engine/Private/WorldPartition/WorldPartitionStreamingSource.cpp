#include "WorldPartition/WorldPartitionStreamingSourceComponent.h"
#include "WorldPartition/WorldPartitionSubsystem.h"

#include "Actors/PlayerController.h"
#include "Engine/Level.h"
#include "Engine/World.h"

namespace Durin
{
	auto DWorldPartitionSubsystem::RegisterStreamingSourceProvider(IWorldPartitionStreamingSourceProvider* Provider) -> bool
	{
		CheckGameThread();
		if (!Provider || std::ranges::find(Providers, Provider) != Providers.end()) return false;
		Providers.push_back(Provider);
		return true;
	}

	auto DWorldPartitionSubsystem::UnregisterStreamingSourceProvider(IWorldPartitionStreamingSourceProvider* Provider) -> bool
	{
		CheckGameThread();
		return std::erase(Providers, Provider) != 0;
	}

	auto DWorldPartitionSubsystem::GetStreamingSources(std::vector<FWorldPartitionStreamingSource>& OutSources) const -> void
	{
		CheckGameThread();
		OutSources.clear();
		const auto Snapshot = Providers;
		auto* Controller = GetWorld()->GetLocalPlayerController();
		auto Append = [&](const IWorldPartitionStreamingSourceProvider& Provider) {
			const auto Count = OutSources.size();
			if (!Provider.GetStreamingSources(OutSources)) OutSources.resize(Count);
		};
		if (Controller) Append(*Controller);
		for (auto* Provider : Snapshot)
			if (Provider != Controller && std::ranges::find(Providers, Provider) != Providers.end()) Append(*Provider);
	}

	auto DWorldPartitionStreamingSourceComponent::GetStreamingSource(FWorldPartitionStreamingSource& OutSource) const -> bool
	{
		auto* Owner = GetOwner();
		if (!IsStreamingSourceEnabled() || !Owner) return false;
		OutSource = {GetFName(), Owner->GetActorTransform().Translation,
			bUseGridLoadingRange ? std::nullopt : std::optional{Radius}, TargetState, bForce2D};
		return true;
	}

	auto DWorldPartitionStreamingSourceComponent::RegisterWithWorld() -> void
	{
		auto* Level = GetOwner() ? GetOwner()->GetLevel() : nullptr;
		auto* World = Level ? Level->GetWorld() : nullptr;
		auto* Subsystem = World ? World->GetSubsystem<DWorldPartitionSubsystem>() : nullptr;
		if (RegisteredSubsystem.Get() == Subsystem) return;
		if (auto* Old = RegisteredSubsystem.Get()) Old->UnregisterStreamingSourceProvider(this);
		RegisteredSubsystem = Subsystem;
		if (Subsystem) Subsystem->RegisterStreamingSourceProvider(this);
	}

	auto DWorldPartitionStreamingSourceComponent::OnRegister() -> void
	{
		Super::OnRegister();
		RegisterWithWorld();
	}

	auto DWorldPartitionStreamingSourceComponent::BeginPlay() -> void
	{
		Super::BeginPlay();
		RegisterWithWorld();
	}

	auto DWorldPartitionStreamingSourceComponent::BeginDestroy() -> void
	{
		if (auto* Subsystem = RegisteredSubsystem.Get()) Subsystem->UnregisterStreamingSourceProvider(this);
		RegisteredSubsystem = nullptr;
		Super::BeginDestroy();
	}

	auto DWorldPartitionStreamingSourceComponent::OnUnregister() -> void
	{
		if (auto* Subsystem = RegisteredSubsystem.Get()) Subsystem->UnregisterStreamingSourceProvider(this);
		RegisteredSubsystem = nullptr;
		Super::OnUnregister();
	}
}
