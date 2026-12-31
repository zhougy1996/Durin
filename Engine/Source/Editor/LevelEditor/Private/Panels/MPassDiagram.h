#pragma once

#include "CoreMinimal.h"
#include "Panels/RenderingDiagnostics.h"
#include "Widgets/MWidget.h"

namespace Durin::LevelEditor
{
	auto GraphTip(std::string Text) -> std::shared_ptr<const FMonaToolTip>;

	class MWireSample final : public MLeafWidget
	{
	public:
		explicit MWireSample(Diagnostics::ELinkKind InKind) : Kind(InKind) {}

	private:
		Diagnostics::ELinkKind Kind;
		auto ComputeDesiredSize() const -> FVector2f override { return {32, 12}; }
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;
	};

	class MPassDiagram final : public MLeafWidget
	{
	public:
		MPassDiagram(std::shared_ptr<const FRDGCapture> Data, std::string_view Filter, bool OnlyData = false);
		auto Select(size_t Row, bool Center = false) -> void;
		auto Fit() -> void;
		auto SetResource(std::optional<uint32> Id, bool Frame) -> void;
		static auto AccessColor(Diagnostics::FResourcePorts Use) -> uint32;
		auto SetFocusDependencies(bool On) -> void;
		auto PassIndex(size_t Row) const -> size_t { return Projection.Passes[Row]; }
		auto Selection() const -> std::optional<size_t> { return Selected; }
		std::function<void()> OnPassSelected, OnFocusRequested;
		const Diagnostics::FPassFilter Projection;
		std::vector<std::string> Tips;

	private:
		struct FCamera
		{
			FVector2f Center;
			float Zoom;
		};
		auto LayoutPasses() -> void;
		auto MapHeight(FVector2f Size) const -> float;
		auto PaintMap(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip, FCamera View) const -> void;
		auto Camera(FVector2f Size) const -> FCamera;
		auto Repaint() -> void { Invalidate(EMonaInvalidateWidgetReason::Paint); }
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::ClipToBounds; }
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		auto ComputeDesiredSize() const -> FVector2f override { return {200, 140}; }
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;
		auto OnMouseCaptureLost(const FMonaCaptureLostEvent& Event) -> void override;
		auto OnFocusLost(const FMonaFocusEvent& Event) -> void override;
		auto OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply override;
		auto CancelPan() -> void;
		auto OnMouseButtonDoubleClick(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		auto OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		auto OnMouseMove(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		auto OnMouseButtonUp(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		auto OnMouseWheel(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		auto MoveMap(FVector2f Local, FVector2f Size, float Strip) -> void;
		auto NearestPath(FVector2f World, float Zoom) const -> std::optional<size_t>;
		auto OnHoverChanged(bool Inside) -> void override;
		auto Hover(std::optional<size_t> Row, std::optional<size_t> Link) -> void;

		std::shared_ptr<const FRDGCapture> Capture;
		std::vector<FVector2f> Centers;
		std::vector<size_t> VisibleRows;
		std::optional<uint32> Resource;
		std::vector<std::optional<Diagnostics::FResourcePorts>> Access;
		std::optional<FMonaRect> Framed;
		std::optional<FVector2f> BackgroundClick;
		std::vector<std::vector<FVector2f>> Paths;
		FVector2f Half{}, Extent{}, Pointer{};
		float TopEdge = 0, BottomEdge = 0;
		std::optional<size_t> Selected, Hovered, HoveredLink;
		std::optional<FCamera> Manual;
		bool Focus = false, Panning = false, MapDrag = false;
	};
}
