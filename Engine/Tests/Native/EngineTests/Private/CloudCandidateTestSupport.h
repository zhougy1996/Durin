#pragma once

#include "Rendering/VolumetricCloudSceneProxy.h"

namespace
{
	struct FCloudCandidate
	{
		uint64 HistoryKey = 0;
		Durin::FGuid PersistentId;
		std::string SelectionKey;
		Durin::FVolumetricCloudSceneData Data;

		operator Durin::FVolumetricCloudSceneData() &&
		{
			return std::move(Data);
		}
	};

	auto MakeCandidate(uint64 HistoryKey, int32 Priority,
		Durin::FGuid PersistentId, std::string SelectionKey) -> FCloudCandidate
	{
		FCloudCandidate Candidate;
		Candidate.HistoryKey = HistoryKey;
		Candidate.PersistentId = PersistentId;
		Candidate.SelectionKey = std::move(SelectionKey);
		Candidate.Data.Priority = Priority;
		Candidate.Data.bEligible = true;
		return Candidate;
	}
}
