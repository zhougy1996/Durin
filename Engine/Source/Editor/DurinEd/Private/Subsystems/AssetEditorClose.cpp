#include "Subsystems/AssetEditorSubsystem.h"

#include "Toolkits/AssetEditorToolkit.h"

namespace Durin
{
	auto DAssetEditorSubsystem::QueueClose(FAssetEditorToolkit& Toolkit) -> uint64
	{
		const uint64 RequestId = NextCloseRequest++;
		PendingCloses.push_back({RequestId, Toolkit.weak_from_this()});
		return RequestId;
	}

	auto DAssetEditorSubsystem::RemoveQueuedClose(uint64 RequestId) -> void
	{
		std::erase_if(PendingCloses, [&](const auto& Entry) {
			return Entry.RequestId == RequestId || Entry.Toolkit.expired();
		});
	}

	auto DAssetEditorSubsystem::GetNextCloseToolkit() const -> std::shared_ptr<FAssetEditorToolkit>
	{
		if (!CanCall()) return {};
		for (const auto& Entry : PendingCloses)
			if (auto Toolkit = Entry.Toolkit.lock(); Toolkit && Toolkit->IsWaitingForCloseResponse(Entry.RequestId))
				return Toolkit;
		return {};
	}

	auto DAssetEditorSubsystem::ResumeReadyCloseRequests() -> void
	{
		const auto Snapshot = PendingCloses;
		for (const auto& Entry : Snapshot)
		{
			if (!CanCall()) return;
			if (const auto Toolkit = Entry.Toolkit.lock()) Toolkit->ResumePendingClose(Entry.RequestId);
		}
	}
}
