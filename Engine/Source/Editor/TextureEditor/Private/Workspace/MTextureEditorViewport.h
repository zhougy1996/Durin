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
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::ClipToBounds; }
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;
		auto OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		auto OnMouseMove(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		auto OnMouseButtonUp(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		auto OnMouseWheel(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		auto OnMouseCaptureLost(const FMonaCaptureLostEvent& Event) -> void override;
		auto OnFocusLost(const FMonaFocusEvent& Event) -> void override;
		auto Scale(FMonaRect Bounds) const -> float;
		std::shared_ptr<IViewportDisplaySource> Display;
		FVector2f Size{}, Pan{};
		std::optional<FVector2f> Last;
		float Zoom = 0;
		bool bChecker = false;
	};
}
