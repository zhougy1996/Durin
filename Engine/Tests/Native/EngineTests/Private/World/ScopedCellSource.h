#pragma once

#include "Engine/World.h"
#include "Misc/Time.h"
#include "WorldPartition/WorldPartition.h"
#include "WorldPartition/WorldPartitionSubsystem.h"

namespace Durin::Testing
{
	// Follow the host's Tick/update order so activation slots renew naturally.
	inline auto AdvanceCellUntil(DWorld& World, const DWorldPartitionLevelStreaming& Cell, auto Ready) -> bool
	{
		const double Timeout = FTime::Seconds() + 5.;
		while (!Ready())
		{
			if (Cell.GetCurrentState() == DLevelStreaming::ECurrentState::FailedToLoad || FTime::Seconds() >= Timeout)
				return false;
			World.Tick({});
			World.UpdateLevelStreaming();
		}
		return true;
	}

	// Keep synthetic bounds clear of player sources without moving the rendered actors.
	struct FScopedCellSource final : IWorldPartitionStreamingSourceProvider
	{
		DWorldPartitionLevelStreaming* Streaming;
		FScopedCellSource(DWorld& World, const std::string& Name, double X = 10000.)
			: Subsystem(World.GetSubsystem<DWorldPartitionSubsystem>())
		{
			const FVector3 Point{X, 0., 0.};
			Streaming = World.CreateWorldPartition()->GetRuntimeHash()->CreateRuntimeCell(Name, "/Engine/Tests/" + Name, Point, Point)->GetLevelStreaming();
			Source = {FName(Name), Point, 0.};
			if (Subsystem && !Subsystem->RegisterStreamingSourceProvider(this)) Subsystem = nullptr;
		}
		FScopedCellSource(const FScopedCellSource&) = delete;
		~FScopedCellSource() override
		{
			if (Subsystem) Subsystem->UnregisterStreamingSourceProvider(this);
		}
		auto GetStreamingSource(FWorldPartitionStreamingSource& Out) const -> bool override
		{
			Out = Source;
			return true;
		}
		DWorldPartitionSubsystem* Subsystem;
		FWorldPartitionStreamingSource Source;
	};
}
