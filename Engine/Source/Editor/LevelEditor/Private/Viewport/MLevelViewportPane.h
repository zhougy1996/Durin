#pragma once

#include "CoreMinimal.h"
#include "EditorToolbar.h"
#include "Styling/MonaStyle.h"
#include "Widgets/MViewport.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Viewport/MLevelViewport.h"
#include "Viewport/ViewportContextMenu.h"
#include "Viewport/ViewportStatistics.h"
#include "Viewport/MBufferVisualizationOverlay.h"
#include "Viewport/MViewportRenderOptions.h"
#include "Workspace/LevelEditorCommands.h"

namespace Durin::LevelEditor
{
	class MCameraPreview final : public MViewport
	{
	public:
		static constexpr float Radius = 6;

	private:
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			Out.push_back({.Bounds = Bounds, .Clip = Clip, .Color = 0xffffffffu,
				.Payload = GetDisplaySource(), .Shape = {Radius}});
		}
	};

	// Toolbar controls sit outside the scene. Overlays leave its pixel extent unchanged.
	class MLevelViewportPane final : public MVerticalBox
	{
	public:
		auto Build(const std::shared_ptr<MLevelViewport>& Image, const std::shared_ptr<MCameraPreview>& Camera,
			const std::shared_ptr<const FLevelEditorCommands>& Commands, std::weak_ptr<const FUICommandList> Gizmo,
			const std::shared_ptr<FViewportRenderOptions>& Options) -> void
		{
			Scene = Image;
			Preview = Camera;
			auto Bar = std::make_shared<MHorizontalBox>();
			auto Stack = std::make_shared<MOverlay>();
			RenderOptions = Options;
			Options->Attach(Bar, Stack, Scene);
			auto Tools = std::make_shared<MClippingHorizontalBox>();
			Bar->AddChild(Tools, FMonaBoxSize::Fill());
			FMultiBoxBuilder::FOverflowItems Overflow;
			if (Commands)
			{
				auto Owner = std::weak_ptr(std::static_pointer_cast<MLevelViewportPane>(shared_from_this()));
				auto Args = MEditorTool::FArguments{}
					.Compact_Lambda([Owner] { auto Pane = Owner.lock(); return Pane && Pane->Compact; })
					.IsEnabled_Lambda([Owner] { auto Pane = Owner.lock(); return Pane && Pane->AllowExecution; });
				auto Add = [&](std::shared_ptr<const FUICommandInfo> Command, EEditorIcon Icon, std::weak_ptr<const FUICommandList> List) {
					auto Entry = FMenuEntryBlock::FromCommand(List, Command, [Owner] {
						auto Pane = Owner.lock();
						if (!Pane || !Pane->AllowExecution || !Pane->Scene->IsMounted()) return false;
						Pane->Scene->RequestFocus();
						return true;
					});
					auto Tool = MNew<MEditorTool>({Entry, Icon}, Args);
					Tools->AddCommand(Tool, {.Padding = {2, 0, 0, 0}});
					Entry.IsRegistered = [Owner] { auto Pane = Owner.lock(); return Pane && Pane->AllowExecution; };
					Overflow.emplace_back(Tool, std::move(Entry));
				};
				Add(Commands->Translate, EEditorIcon::Move, Gizmo);
				Add(Commands->Rotate, EEditorIcon::Rotate, Gizmo);
				Add(Commands->Scale, EEditorIcon::Scale, Gizmo);
				Tools->AddCommand(std::make_shared<MEditorDivider>(), {.Padding = {5, 0, 3, 0}, .Vertical = EMonaAlign::Center});
				Add(Commands->FocusSelection, EEditorIcon::Frame,
					std::shared_ptr<const FUICommandList>(Commands, &Commands->Viewport));
			}
			auto Readouts = std::make_shared<MHorizontalBox>();
			auto Flexible = std::make_shared<MSizeBox>();
			Flexible->SetConstraints({.Override = 0}, {});
			Flexible->SetContent(Status, {.Horizontal = EMonaAlign::End});
			Readouts->AddChild(Flexible, FMonaBoxSize::Fill(), {.Padding = {4, 0, 6, 0},
				.Vertical = EMonaAlign::Center});
			auto Weak = std::weak_ptr(Statistics);
			auto ToggleSummary = [Weak] {
				if (auto State = Weak.lock()) State->Toggle = true;
			};
			FrameRate = MNew<MButton>({.OnClick = ToggleSummary});
			FrameRate->SetContent(Rate, {.Vertical = EMonaAlign::Center});
			FrameRate->SetStyleRole(&FMonaStyles::Tool);
			FrameRate->SetName("ViewportStatistics");
			FrameRate->SetToolTipText("Toggle frame summary");
			Readouts->AddChild(FrameRate, {.Limits = {FrameRateWidth, FrameRateWidth}},
				{.Vertical = EMonaAlign::Center});
			Tools->AddCommand(Readouts);
			Overflow.emplace_back(Readouts, FMenuEntryBlock{
				.Label = TAttribute<std::string>::CreateLambda([Rate = Rate] { return Rate->GetText(); }),
				.Action = {ToggleSummary}});
			auto More = SMenuAnchor::CreateMenu("…", FMultiBoxBuilder::MakeOverflow(std::move(Overflow)));
			More->SetName("ViewportOverflow");
			More->SetToolTipText("More viewport actions");
			Tools->SetOverflow(More, true);
			AddChild(Bar, {}, {.Padding = PanelToolbarPadding});

			Stack->AddChild(Scene);
			Stack->AddChild(Buffers, 1);
			auto Card = std::make_shared<MCameraCard>();
			auto Header = std::make_shared<MHorizontalBox>();
			Header->AddChild(std::make_shared<MImage>(EditorIcon(EEditorIcon::Camera)), {},
				{.Padding = {5, 0, 3, 0}, .Vertical = EMonaAlign::Center});
			Header->AddChild(CameraName, FMonaBoxSize::Fill());
			Card->AddChild(Header, {.Limits = {HeaderHeight, HeaderHeight}});
			Card->AddChild(Preview);
			CameraBox->SetContent(Card);
			CameraBox->SetCollapsed(true);
			Stack->AddChild(CameraBox, 1, {.Padding = {Margin, Margin, Margin, Margin},
				.Horizontal = EMonaAlign::End, .Vertical = EMonaAlign::End});
			auto Rows = std::make_shared<MVerticalBox>();
			Rows->AddChild(std::make_shared<MLabel>("Frame Summary", &FMonaStyles::Heading));
			Rows->AddChild(Unavailable);
			VisitViewportSummary({}, 0, [&](const char* Title, const std::string&) {
				auto Row = std::make_shared<MHorizontalBox>();
				Row->AddChild(std::make_shared<MLabel>(Title, &FMonaStyles::Caption), FMonaBoxSize::Fill());
				Values.push_back(std::make_shared<MLabel>(""));
				Row->AddChild(Values.back());
				Metrics->AddChild(Row);
			});
			Rows->AddChild(Metrics);
			auto Details = MNew<MButton>({.Caption = "Details...", .OnClick = [Weak] {
				if (auto State = Weak.lock()) State->OpenDetails = true;
			}});
			Details->SetName("OpenRenderingDiagnostics");
			Rows->AddChild(Details, {}, {.Padding = {0, 4, 0, 0}});
			auto Surface = std::make_shared<MBorder>();
			Surface->SetContent(Rows, {.Padding = {10, 6, 10, 8}});
			Summary->SetConstraints({.Override = 248.f}, {});
			Summary->SetContent(Surface);
			Summary->SetCollapsed(true);
			Stack->AddChild(Summary, 1, {.Padding = {4, 4, 4, 4},
				.Horizontal = EMonaAlign::End, .Vertical = EMonaAlign::Start});
			Stack->AddChild(ContextMenu.Layer, 2);
			AddChild(Stack, FMonaBoxSize::Fill());
			Refresh(false, {});
		}

		auto Refresh(bool Editable, std::string Text, float FramesPerSecond = 0, bool Visible = true) -> void
		{
			AllowExecution = Editable;
			if (auto Options = RenderOptions.lock()) Options->Refresh(Visible, Compact);
			Status->SetText(std::move(Text));
			const int Fps = static_cast<int>(std::round(FramesPerSecond));
			if (std::exchange(DisplayedFps, Fps) != Fps)
				Rate->SetText(Fps > 0 ? std::format("{} FPS", Fps) : "-- FPS");
		}

		auto TakeStatisticsToggle() -> bool { return std::exchange(Statistics->Toggle, false); }
		auto TakeDetailsRequest() -> bool { return std::exchange(Statistics->OpenDetails, false); }

		auto ShowStatistics(bool Expanded) -> bool
		{
			const auto Size = Scene->GetArrangedGeometry().GetLocalSize();
			const bool Show = Expanded && Size.x >= 256 && Size.y >= 300;
			Summary->SetCollapsed(!Show);
			FrameRate->SetStyleRole(Expanded ? &FMonaStyles::CheckedTool : &FMonaStyles::Tool);
			return Show;
		}

		auto UpdateStatistics(const FSceneViewStatistics* Data, float IntervalMs) -> void
		{
			Unavailable->SetCollapsed(Data != nullptr);
			Metrics->SetCollapsed(!Data);
			if (!Data) return;
			size_t Index = 0;
			VisitViewportSummary(*Data, IntervalMs, [&](const char*, std::string Value) {
				Values[Index++]->SetText(std::move(Value));
			});
		}

		FViewportContextMenu ContextMenu;
		auto GetBuffers() -> MBufferVisualizationOverlay& { return *Buffers; }

		auto SetCamera(std::string Name, float Aspect) -> void
		{
			if (Aspect > 0) CameraName->SetText(std::move(Name));
			if (std::exchange(CameraAspect, Aspect) != Aspect) ArrangeCamera();
		}

	private:
		class MCameraCard final : public TMonaStyled<MVerticalBox, &FMonaStyles::Border>
		{
			FMonaFrameStyle Frame;
			auto ApplyStyle(const FMonaFrameStyle& Value) -> void override
			{
				if (Frame == Value) return;
				Frame = Value;
				Invalidate(EMonaInvalidateWidgetReason::Paint);
			}

			auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
			{
				const FVector2f Offset{0, 2};
				FMonaBrush::Rounded(0x55000000, MCameraPreview::Radius).Paint(Out,
					{Bounds.Min + Offset, Bounds.Max + Offset}, Clip);
				FMonaBrush::Rounded(Frame.Background.Tint, MCameraPreview::Radius).Paint(Out, Bounds, Clip);
			}

			auto OnPaintAfterChildren(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
			{
				const auto Accent = Frame.Focus.Shape.OutlineWidth > 0 ? Frame.Focus.Shape.OutlineColor : Frame.Focus.Tint;
				FMonaBrush::Rounded(0, MCameraPreview::Radius, 1, Accent).Paint(Out, Bounds, Clip);
			}
		};

		auto ArrangeCamera() -> void
		{
			const auto Size = Scene->GetArrangedGeometry().GetLocalSize();
			const float Width = std::clamp(Size.x * .28f, 220.f, 360.f);
			const float Height = CameraAspect > 0 ? Width / CameraAspect : 0;
			const bool Show = Size.x >= 300 && Size.y >= 180 && Height > 0
				&& Height + HeaderHeight + 2 * Margin <= Size.y;
			CameraBox->SetCollapsed(!Show);
			if (!Show) return;
			CameraBox->SetConstraints({.Override = Width}, {});
			Preview->SetDesiredSize({Width, Height});
		}

		auto HasDynamicChildren() const -> bool override { return true; }
		auto UpdateChildrenAfterLayout() -> void override
		{
			if (CameraAspect > 0) ArrangeCamera();
			const bool Next = GetArrangedGeometry().GetLocalSize().x < 580;
			if (Compact == Next) return;
			Compact = Next;
			if (auto Options = RenderOptions.lock()) Options->Refresh(true, Compact);
		}
		static constexpr float Margin = 12, HeaderHeight = 24;
		float CameraAspect = 0;
		bool Compact = false;
		bool AllowExecution = false;
		int DisplayedFps = 0;
		// Keep the toolbar geometry stable across digit changes, including 99 -> 100.
		static constexpr float FrameRateWidth = 76;
		class MFrameRateLabel final : public MLabel
		{
		public:
			MFrameRateLabel() : MLabel("-- FPS", &FMonaStyles::Label) {}

			auto ComputeDesiredSize() const -> FVector2f override
			{
				return {FrameRateWidth, MLabel::ComputeDesiredSize().y};
			}

			auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
			{
				if (const auto& Run = GetTextLayout())
					Bounds.Min.x = std::max(Bounds.Min.x, Bounds.Max.x - Run->Size.x - 2 * GetStyle().Insets().x);
				MLabel::OnPaint(Out, Bounds, Clip);
			}
		};
		std::shared_ptr<MFrameRateLabel> Rate = std::make_shared<MFrameRateLabel>();
		struct FRequests { bool Toggle = false, OpenDetails = false; };
		std::shared_ptr<FRequests> Statistics = std::make_shared<FRequests>();
		std::shared_ptr<MButton> FrameRate;
		std::shared_ptr<MSizeBox> Summary = std::make_shared<MSizeBox>();
		std::shared_ptr<MLabel> Unavailable = std::make_shared<MLabel>("Statistics unavailable");
		std::shared_ptr<MVerticalBox> Metrics = std::make_shared<MVerticalBox>();
		std::vector<std::shared_ptr<MLabel>> Values;
		std::shared_ptr<MBufferVisualizationOverlay> Buffers = std::make_shared<MBufferVisualizationOverlay>();
		std::weak_ptr<FViewportRenderOptions> RenderOptions;
		std::shared_ptr<MLevelViewport> Scene;
		std::shared_ptr<MCameraPreview> Preview;
		std::shared_ptr<MEllipsisLabel> Status = std::make_shared<MEllipsisLabel>("", &FMonaStyles::Caption);
		std::shared_ptr<MEllipsisLabel> CameraName = std::make_shared<MEllipsisLabel>("Camera Preview", &FMonaStyles::Caption);
		std::shared_ptr<MSizeBox> CameraBox = std::make_shared<MSizeBox>();
	};
}
