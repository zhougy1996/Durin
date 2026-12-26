#pragma once

#include "CoreMinimal.h"
#include "Rendering/ViewportDisplaySource.h"
#include "Widgets/MWidget.h"

namespace Durin { class FTexturePreview; }

namespace Durin::TextureEditor
{
	class MTextureEditorViewport final : public MLeafWidget
	{
	public:
		auto Present(const FTexturePreview& Preview, float Zoom, bool Checkerboard) -> void;
		auto ResetPan() -> void;
		std::function<void(float)> OnZoom;

	private:
		class FDisplay final : public IViewportDisplaySource
		{
		public:
			auto PrepareDisplay(const FVector2f&) -> void override {}
			auto GetDisplayTexture() const -> const FTextureRHIRef& override { return Texture; }
			FTextureRHIRef Texture;
		};
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::ClipToBounds; }
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;
		auto OnInput(const FMonaInput& Event) -> FMonaReply override;
		auto Scale(FMonaRect Bounds) const -> float;
		std::shared_ptr<FDisplay> Display = std::make_shared<FDisplay>();
		FVector2f Size{}, Pan{};
		std::optional<FVector2f> Last;
		float Zoom = 0;
		bool bChecker = false;
	};
}
