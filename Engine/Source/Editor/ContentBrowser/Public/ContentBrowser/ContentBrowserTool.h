#pragma once

#include "CoreMinimal.h"

#include "ContentBrowser/ContentBrowserContracts.h"
#include "ContentBrowserAPI.h"

namespace Durin { class MWidget; }

namespace Durin::ContentBrowser
{
	// Carries browser-owned presentation state across construction boundaries.
	struct FPresentationSettings
	{
		static constexpr float MinimumIconSize = 56.0f;
		static constexpr float DefaultIconSize = 88.0f;
		static constexpr float MaximumIconSize = 160.0f;
		static constexpr float MinimumTreeRatio = 0.15f;
		static constexpr float DefaultTreeRatio = 0.24f;
		static constexpr float MaximumTreeRatio = 0.55f;

		uint8 ViewMode = 0;
		float IconSize = DefaultIconSize;
		bool bIconSizeLocked = false;
		// Unset until a user commits a splitter drag. Never persist arranged widths.
		std::optional<float> TreeWidth;
		bool bShowHiddenFiles = false;
		std::string LastDirectory;
		bool bSaveAssetsOnPaste = true;

		auto operator==(const FPresentationSettings&) const -> bool = default;
	};

	using FSavePresentationSettings =
		std::function<bool(const FPresentationSettings&)>;

	// The host owns placement. Update replaces the immediate body tick for a mounted frame.
	class IRetainedBrowser
	{
	public:
		virtual ~IRetainedBrowser() = default;
		virtual auto Content() const -> std::shared_ptr<MWidget> = 0;
		virtual auto HasActiveDrag() const -> bool = 0;
		// A pending command or modal edit also keeps the host from auto-dismissing the drawer.
		virtual auto CanYield() const -> bool = 0;
		virtual auto Update(bool FocusSearch) -> void = 0;
	};


	class IContentBrowserTool : public IContentBrowser
	{
	public:
		// A presenter change must not discard an edit or a deferred user command.
		virtual auto CreateRetainedBrowser() -> std::shared_ptr<IRetainedBrowser> = 0;
		virtual auto TickWhenHidden() -> void = 0;
		virtual auto DrawContents(bool bAllowAssetMutation) -> void = 0;
		virtual auto DispatchHostPresenters(EHostPhase Phase, bool bAllowAssetMutation) -> void = 0;
	};

	CONTENTBROWSER_API auto CreateContentBrowserTool(
		FContentBrowserHostContext Services,
		FPresentationSettings Settings,
		FSavePresentationSettings SaveSettings)
		-> std::unique_ptr<IContentBrowserTool>;


	CONTENTBROWSER_API auto LoadPresentationSettings(
		FPresentationSettings& Settings, std::string* OutWarning = nullptr)
		-> bool;
	CONTENTBROWSER_API auto SavePresentationSettings(
		const FPresentationSettings& Settings) -> bool;
} // namespace Durin::ContentBrowser
