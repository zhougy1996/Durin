#pragma once

#include "CoreMinimal.h"
#include "DurinEdAPI.h"
#include "AssetDefinition/AssetOpenTypes.h"

namespace Durin
{
	class FAssetEditorToolkit;
	struct FStatusBarState;

	// Presentation attachment never becomes another persistent toolkit owner.
	class IToolkitHost
	{
	public:
		DURINED_API virtual ~IToolkitHost();
		virtual auto GetToolkitMode() const -> EToolkitMode = 0;
		virtual auto AttachToolkit(std::shared_ptr<FAssetEditorToolkit> Toolkit) -> bool = 0;
		virtual auto DetachToolkit(FAssetEditorToolkit& Toolkit) -> void = 0;
		DURINED_API virtual auto OnToolkitHostingFinished(FAssetEditorToolkit& Toolkit) -> void;
		virtual auto OnToolkitCloseAborted(FAssetEditorToolkit&) -> void {}
		virtual auto FocusToolkit(FAssetEditorToolkit& Toolkit) -> void = 0;
		virtual auto RequestClose() -> bool = 0;
		virtual auto IsAvailable() const -> bool = 0;
		virtual auto GetStatusBarState() const -> std::weak_ptr<const FStatusBarState> { return {}; }
		virtual auto OnRootWindowShown(uint32) -> void {}
	};

	// Semantic host for direct tests and non-window editing; dirty close can veto host closure.
	class FNonWindowToolkitHost : public IToolkitHost
	{
	public:
		explicit FNonWindowToolkitHost(EToolkitMode InMode = EToolkitMode::Standalone) : Mode(InMode) {}
		auto GetToolkitMode() const -> EToolkitMode override { return Mode; }
		DURINED_API auto AttachToolkit(std::shared_ptr<FAssetEditorToolkit> Toolkit) -> bool override;
		DURINED_API auto DetachToolkit(FAssetEditorToolkit& Toolkit) -> void override;
		DURINED_API auto OnToolkitHostingFinished(FAssetEditorToolkit& Toolkit) -> void override;
		DURINED_API auto OnToolkitCloseAborted(FAssetEditorToolkit& Toolkit) -> void override;
		auto FocusToolkit(FAssetEditorToolkit&) -> void override {}
		DURINED_API auto RequestClose() -> bool override;
		auto IsAvailable() const -> bool override { return CloseState != ECloseState::Closed; }
	private:
		enum class ECloseState { Open, Requesting, Waiting, Closed };
		auto ContinueClose() -> void;
		std::vector<std::weak_ptr<FAssetEditorToolkit>> Toolkits;
		EToolkitMode Mode;
		ECloseState CloseState = ECloseState::Open;
	};
}
