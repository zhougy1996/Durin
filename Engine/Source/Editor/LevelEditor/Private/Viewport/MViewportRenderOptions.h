#pragma once

#include "CoreMinimal.h"
#include "Viewport/ViewportRenderOptions.h"
#include "Widgets/MControls.h"

namespace Durin
{
	class FViewportClient;
	class DWorld;
}

namespace Durin::LevelEditor
{
	class FLevelEditorViewportClient;
	struct FLevelEditorContext;

	// Resolve again on dispatch. A play session can stop between layout and input.
	struct FViewportRenderTarget
	{
		FViewportClient* Client = nullptr;
		FLevelEditorViewportClient* Editor = nullptr;
		DWorld* World = nullptr;
		DWorld* PlayWorld = nullptr;
		FViewportToolbarCapabilities Access;

		auto operator==(const FViewportRenderTarget&) const -> bool = default;
		static auto Resolve(const FLevelEditorContext& Context, FLevelEditorViewportClient& Editor) -> FViewportRenderTarget;
	};

	class FViewportRenderOptions : public std::enable_shared_from_this<FViewportRenderOptions>
	{
	public:
		using FResolve = std::function<FViewportRenderTarget()>;
		explicit FViewportRenderOptions(FResolve InResolve) : Resolve(std::move(InResolve)) {}
		auto Attach(const std::shared_ptr<MHorizontalBox>& Bar, const std::shared_ptr<MOverlay>& Stack,
			const std::shared_ptr<MWidget>& Scene) -> void;
		auto Refresh(bool Visible, bool Compact) -> void;

	private:
		auto Open() -> void;
		FResolve Resolve;
		std::shared_ptr<MButton> Button;
		std::shared_ptr<MModalLayer> Layer = std::make_shared<MModalLayer>();
		std::weak_ptr<MWidget> View;
		FViewportRenderTarget Opened;
		std::vector<std::function<void(const FViewportRenderTarget&)>> Bindings;
	};
}
