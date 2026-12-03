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
	auto FNonWindowToolkitHost::OnToolkitHostingFinished(FAssetEditorToolkit& Toolkit) -> void
	{
		const bool bResume = CloseState == ECloseState::Waiting && !Toolkits.empty()
			&& Toolkits.front().lock().get() == &Toolkit;
		IToolkitHost::OnToolkitHostingFinished(Toolkit);
		if (bResume && CloseState == ECloseState::Waiting) ContinueClose();
	}
	auto FNonWindowToolkitHost::OnToolkitCloseAborted(FAssetEditorToolkit& Toolkit) -> void
	{
		if ((CloseState == ECloseState::Requesting || CloseState == ECloseState::Waiting)
			&& !Toolkits.empty() && Toolkits.front().lock().get() == &Toolkit)
			CloseState = ECloseState::Open;
	}
	auto FNonWindowToolkitHost::RequestClose() -> bool
	{
		if (CloseState == ECloseState::Open) ContinueClose();
		return CloseState == ECloseState::Closed;
	}
	auto FNonWindowToolkitHost::ContinueClose() -> void
	{
		// Synchronous closes detach inside the request. A deferred close resumes from
		// OnToolkitHostingFinished after the first remaining toolkit has detached.
		CloseState = ECloseState::Requesting;
		while (CloseState == ECloseState::Requesting && !Toolkits.empty())
		{
			const auto Toolkit = Toolkits.front().lock();
			if (!Toolkit || Toolkit->IsClosed())
			{
				Toolkits.erase(Toolkits.begin());
				continue;
			}
			Toolkit->RequestCloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed);
			if (!Toolkit->IsClosed() && CloseState == ECloseState::Requesting)
				CloseState = Toolkit->HasPendingWindowClose() ? ECloseState::Waiting : ECloseState::Open;
		}
		if (CloseState == ECloseState::Requesting) CloseState = ECloseState::Closed;
	}
}
