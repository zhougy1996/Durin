#pragma once

#include "CoreMinimal.h"
#include "DObject/ObjectPtr.h"
#include "Engine/LevelStreaming.h"

namespace Durin
{
	class DWorldPartitionLevelStreaming;

	// One source sample and one load allowance per World streaming pass.
	class FWorldPartitionStreamingPolicy
	{
		using EAction = DLevelStreaming::EAction;
		enum class EPriority { Remove, ContinueActivation, Activate, Preload };

	public:
		struct FWork
		{
			DWorldPartitionLevelStreaming* Streamer;
			EPriority Priority;
			double Distance;
		};

		auto Prepare(DWorld& Host, std::vector<TObjectPtr<DWorldPartitionLevelStreaming>>& Participants) -> std::vector<FWork>;
		auto Admit(const FWork& Work, EAction Action, uint32& ActivationsThisFrame) -> bool;

	private:
		static auto GetPriority(EAction Action, bool Visible) -> EPriority;
		size_t AvailableLoads = 0;
		uint32 ActivationLimit = 0;
	};
}
