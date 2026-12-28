#include "Toolkits/ToolkitHost.h"

#include "Toolkits/AssetEditorToolkit.h"
#include "Toolkits/ToolkitManager.h"

namespace Durin
{
	IToolkitHost::~IToolkitHost()
	{
		FToolkitManager::Get().OnToolkitHostDestroyed(this);
	}
	auto IToolkitHost::OnToolkitHostingFinished(FAssetEditorToolkit& Toolkit) -> void
	{
		DetachToolkit(Toolkit);
	}
	auto FNonWindowToolkitHost::AttachToolkit(std::shared_ptr<FAssetEditorToolkit> Toolkit) -> bool
	{
		if (CloseState != ECloseState::Open || !IsAvailable() || !Toolkit) return false;
		for (const auto& Existing : Toolkits) if (Existing.lock() == Toolkit) return false;
		Toolkits.push_back(Toolkit);
		return true;
	}
	auto FNonWindowToolkitHost::DetachToolkit(FAssetEditorToolkit& Toolkit) -> void
	{
		std::erase_if(Toolkits, [&](const auto& Weak) {
			const auto Existing = Weak.lock();
			return !Existing || Existing.get() == &Toolkit;
		});
	}
	auto FNonWindowToolkitHost::RequestClose() -> bool
	{
		if (CloseState != ECloseState::Open) return CloseState == ECloseState::Closed;
		CloseState = ECloseState::Requesting;
		const auto Snapshot = Toolkits;
		for (const auto& Weak : Snapshot)
		{
			if (auto Toolkit = Weak.lock(); Toolkit && !Toolkit->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed))
			{
				CloseState = ECloseState::Open;
				return false;
			}
		}
		CloseState = ECloseState::Closed;
		return true;
	}
}
