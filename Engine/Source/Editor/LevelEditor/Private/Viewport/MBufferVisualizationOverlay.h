#pragma once

#include "CoreMinimal.h"
#include "BufferVisualizationData.h"
#include "BufferVisualizationLayout.h"
#include "Viewport/LevelEditorViewportClient.h"
#include "Widgets/MControls.h"

namespace Durin::LevelEditor
{
	// Paint in the same pixel partition as the renderer without intercepting scene input.
	class MBufferVisualizationOverlay final : public MFixedPanel
	{
		class MCaption final : public MLabel
		{
		public:
			MCaption() : MLabel({.Text = "", .Role = &FMonaStyles::OverlayText}) {}
			auto IsSelfHitTestVisible() const -> bool override { return false; }
			auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
			{
				Out.push_back({Bounds, Clip, 0xcc141414});
				MLabel::OnPaint(Out, Bounds, Clip);
			}
		};

	public:
		MBufferVisualizationOverlay() { SetCollapsed(true); }

		auto Update(const FLevelEditorViewportClient& Client, FSceneViewRect View, FVector2f Mouse, bool Hover) -> FName
		{
			if (!Client.GetViewSettings().bVisualizeBuffer)
			{
				SetCollapsed(true);
				return {};
			}
			if (!Status)
			{
				for (auto& Label : Labels) AppendChild(Label = std::make_shared<MCaption>());
				AppendChild(Status = std::make_shared<MCaption>());
			}
			SetCollapsed(false);
			if (View.Width != Extent.Width || View.Height != Extent.Height)
			{
				Extent = View;
				Invalidate(EMonaInvalidateWidgetReason::Layout);
			}
			auto& Data = GetBufferVisualizationData();
			const auto& Slots = Data.GetOverviewMaterials();
			const bool Overview = Client.IsBufferVisualizationModeSelected({});
			auto Settings = Client.GetViewSettings();
			auto Reason = Data.GetUnavailableReason(Settings);
			FName Selected;
			std::optional<size_t> Next;
			for (size_t I = 0; I < Labels.size(); ++I)
			{
				const bool Active = Overview && I < Slots.size() && !Slots[I].IsNone();
				Labels[I]->SetCollapsed(!Active);
				if (!Active) continue;
				Settings.CurrentBufferVisualizationMode = Slots[I];
				const auto Warning = Data.GetUnavailableReason(Settings);
				const auto Title = Data.GetMaterialDisplayName(Slots[I]);
				Labels[I]->SetText(Warning.empty() ? std::string(Title) : std::format("! {}", Title));
				const auto Tile = GetBufferVisualizationTileRect(View, I);
				if (Hover && Mouse.x >= Tile.X && Mouse.x < Tile.X + Tile.Width &&
					Mouse.y >= Tile.Y && Mouse.y < Tile.Y + Tile.Height)
				{
					Selected = Slots[I];
					Next = I;
					Reason = Warning;
				}
			}
			if (std::exchange(Highlighted, Next) != Next) Invalidate(EMonaInvalidateWidgetReason::Paint);
			std::string Text(Client.GetCurrentBufferVisualizationModeDisplayName());
			if (!Reason.empty()) Text += std::format(" — {}", Reason);
			if (!Client.GetBufferCaptureStatus().empty()) Text += "\n" + Client.GetBufferCaptureStatus();
			Status->SetText(std::move(Text));
			return Selected;
		}

		auto LabelHeight(size_t I) const -> uint32
		{
			return I < Labels.size() && Labels[I] ? uint32(std::ceil(Labels[I]->GetCachedDesiredSize().y * GetSurfaceScale())) : 0;
		}

	private:
		auto IsSelfHitTestVisible() const -> bool override { return false; }
		auto ComputeDesiredSize() const -> FVector2f override { return {}; }
		auto TileBounds(FMonaRect Bounds, size_t I) const -> FMonaRect
		{
			const auto Tile = GetBufferVisualizationTileRect(Extent, I);
			const auto Size = Bounds.Max - Bounds.Min;
			auto Point = [&](uint32 X, uint32 Y) {
				return Bounds.Min + FVector2f{Size.x * X / Extent.Width, Size.y * Y / Extent.Height};
			};
			return {Point(Tile.X, Tile.Y), Point(Tile.X + Tile.Width, Tile.Y + Tile.Height)};
		}
		auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void override
		{
			for (size_t I = 0; I < Labels.size(); ++I)
			{
				if (Labels[I]->IsCollapsed()) continue;
				auto Tile = TileBounds(Bounds, I);
				const auto Size = Labels[I]->GetCachedDesiredSize();
				if (Size.y > Tile.Max.y - Tile.Min.y) continue;
				Tile.Min.y = Tile.Max.y - Size.y;
				Tile.Max.x = std::min(Tile.Max.x, Tile.Min.x + Size.x);
				Arrange(*Labels[I], Tile);
			}
			const auto End = Bounds.Min + Status->GetCachedDesiredSize();
			Arrange(*Status, {Bounds.Min, {std::min(End.x, Bounds.Max.x), std::min(End.y, Bounds.Max.y)}});
		}
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			if (Highlighted) Out.push_back({.Bounds = TileBounds(Bounds, *Highlighted), .Clip = Clip,
				.Color = 0, .Shape = {.OutlineWidth = 2, .OutlineColor = 0xff00dcff}});
		}

		FSceneViewRect Extent{};
		std::optional<size_t> Highlighted;
		std::array<std::shared_ptr<MCaption>, 16> Labels;
		std::shared_ptr<MCaption> Status;
	};
}
