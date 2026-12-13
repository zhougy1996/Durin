#pragma once

#include "CoreMinimal.h"

#include "DObject/DObjectFwd.h"
#include "DObject/ObjectMacros.h"
#include "EngineAPI.h"

#include "WorldPartitionStreamingSource.gen.h"

namespace Durin
{
	DENUM()
	enum class EStreamingSourceTargetState : uint8 { Loaded, Activated };

	struct FWorldPartitionStreamingSource
	{
		FName Name;
		FVector3 Location{0.};
		double Radius = 5.;
		EStreamingSourceTargetState TargetState = EStreamingSourceTargetState::Activated;
	};

	struct IWorldPartitionStreamingSourceProvider
	{
		virtual ~IWorldPartitionStreamingSourceProvider() = default;
		virtual auto GetStreamingSource(FWorldPartitionStreamingSource&) const -> bool { return false; }
		virtual auto GetStreamingSources(std::vector<FWorldPartitionStreamingSource>& OutSources) const -> bool
		{
			FWorldPartitionStreamingSource Source;
			if (!GetStreamingSource(Source)) return false;
			OutSources.push_back(Source);
			return true;
		}
	};
}
