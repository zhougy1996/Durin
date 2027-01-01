#include "DefaultPlayerController.h"
#include "Styling/MonaBrush.h"
#include "Styling/MonaStyleRegistry.h"

#include "Client/GameLayer.h"
#include "Widgets/MButton.h"
#include "Widgets/MLabel.h"
#include "Widgets/MScrollBox.h"

namespace Durin::Sandbox
{
	namespace
	{
		class MPauseMenu final : public MScrollBox
		{
			auto OnNavigation(EMonaNavigation, EMonaInputSource) const -> FMonaNavigationReply override
			{
				return {EMonaNavigationRule::WrapSequential};
			}
		};

		class MCard final : public MVerticalBox
		{
			FMonaBrush Background, Accent;

		protected:
			auto OnStyleChanged() -> void override
			{
				const auto* Set = GetStyleSet();
				Background = Set ? Set->GetWidgetStyle<FMonaBrush>("Sandbox.Card.Background") : FMonaBrush{};
				Accent = Set ? Set->GetWidgetStyle<FMonaBrush>("Sandbox.Card.Accent") : FMonaBrush{};
				Invalidate(EMonaInvalidateWidgetReason::Paint);
			}

			auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
			{
				Background.Paint(Out, Bounds, Clip);
				Accent.PaintLeft(Out, Bounds, Clip);
			}
		};

		// Only the responsive safe area is game-specific. Let the slot clamp
		// the requested width and align the content inside that area.
		class MGameInset final : public MCompoundWidget
		{
		public:
			static auto Wrap(const std::shared_ptr<MWidget>& Content, float Width, EMonaAlign Align)
				-> std::shared_ptr<MGameInset>
			{
				auto Box = MNew<MSizeBox>({.Width = {.Override = Width}, .Content = Content});
				auto Inset = std::make_shared<MGameInset>();
				Inset->ReplaceContent(Box, {.Horizontal = Align, .Vertical = Align});
				return Inset;
			}

		protected:
			auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void override
			{
				const auto Size = Bounds.Max - Bounds.Min;
				const float Gap = std::min({24.f, Size.x * 0.05f, Size.y * 0.05f});
				const FVector2f Inset{Gap, Gap};
				MCompoundWidget::OnArrangeChildren({Bounds.Min + Inset, Bounds.Max - Inset}, Arrange);
			}
		};

		class FSandboxLayer final : public IGameLayer
		{
			std::shared_ptr<MOverlay> Layers;
			std::shared_ptr<MGameInset> Hud, Menu;
			std::shared_ptr<MBox> Shade = MNew<MBox>({.Size = FVector2f{}, .Color = 0x920e0905});
			std::shared_ptr<MLabel> Position;
			std::shared_ptr<MButton> Visibility;
			bool bResume = false;
			std::optional<FVector3> LastPosition;

		public:
			auto StyleSet() const -> std::shared_ptr<const FMonaNamedStyleSet> override
			{
				return MonaStyleRegistry::Find("Sandbox");
			}

			FSandboxLayer()
			{
				auto Card = std::make_shared<MCard>();
				auto Scroll = MNew<MPauseMenu>({});
				Hud = MGameInset::Wrap(Card, 350, EMonaAlign::Start);
				Menu = MGameInset::Wrap(Scroll, 360, EMonaAlign::Center);
				MAssignNew(Layers, {.Slots = {{Hud, 0}, {Shade, 1}, {Menu, 2}}});
				Card->AddSlot({.Content = MNew<MLabel>({.Text = "SANDBOX     /     PLAYER POSITION", .Role = "Caption"})});
				Position = MNew<MLabel>({.Text = "Waiting for player"});
				Card->AddSlot({.Content = Position});
				Card->AddSlot({.Content = MNew<MLabel>({.Text = "F10   /   Start        Pause", .Role = "Caption"})});
				Scroll->AddSlot({.Content = MNew<MLabel>({.Text = "Paused", .Role = "Heading"})});
				auto Resume = MNew<MButton>({.Caption = "Resume", .OnClick = [this] { bResume = true; }});
				Resume->SetStyleName("Primary");
				Scroll->AddSlot({.Content = Resume});
				MAssignNew(Visibility, {.Caption = "Hide HUD", .OnClick = [this] {
					const bool bHide = !Hud->IsCollapsed();
					Hud->SetCollapsed(bHide);
					Visibility->SetText(bHide ? "Show HUD" : "Hide HUD");
				}});
				Scroll->AddSlot({.Content = Visibility});
				Scroll->AddSlot({.Content = MNew<MLabel>({.Text = "Enter / A   Select       Esc / B   Back", .Role = "Caption"})});
				ShowMenu(false);
			}

			auto Content() const -> std::shared_ptr<MWidget> override { return Layers; }
			auto TakeResumeRequest() -> bool override { return std::exchange(bResume, false); }

			auto ShowMenu(bool bShow) -> void override
			{
				Hud->SetEnabled(!bShow);
				Menu->SetCollapsed(!bShow);
				Shade->SetCollapsed(!bShow);
			}

			auto UpdatePosition(std::optional<FVector3> Value) -> void override
			{
				if (Hud->IsCollapsed() || Value == LastPosition) return;
				LastPosition = Value;
				Position->SetText(Value ? std::format("X {:.1f}    Y {:.1f}    Z {:.1f}", Value->x, Value->y, Value->z)
					: std::string("Waiting for player"));
			}
		};
	}

	auto ADefaultPlayerController::CreateGameLayer() -> std::shared_ptr<IGameLayer>
	{
		return std::make_shared<FSandboxLayer>();
	}
}
