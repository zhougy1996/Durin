#include "DefaultPlayerController.h"

#include "Client/GameLayer.h"
#include "Widgets/MControls.h"

namespace Durin::Sandbox
{
	namespace
	{
		class MCard final : public MVerticalBox
		{
		protected:
			auto OnPaint(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
			{
				Out.push_back({Bounds, Clip, 0xe2231a12});
				Bounds.Max.x = Bounds.Min.x + 3;
				Out.push_back({Bounds, Clip, 0xffcbd35e});
			}
		};

		class MGameLayers final : public MPanel
		{
		public:
			std::shared_ptr<MCard> Hud = std::make_shared<MCard>();
			std::shared_ptr<MBox> Shade = std::make_shared<MBox>(FVector2f{}, 0x920e0905);
			std::shared_ptr<MScrollBox> Menu = std::make_shared<MScrollBox>();

		protected:
			auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void override
			{
				const auto Size = Bounds.Max - Bounds.Min;
				const float Gap = std::min({24.f, Size.x * 0.05f, Size.y * 0.05f});
				const FVector2f Inset{Gap, Gap};
				const auto Start = Bounds.Min + Inset;
				if (!Hud->IsCollapsed())
				{
					const FVector2f Card{std::min(350.f, Size.x - Gap * 2), Hud->GetCachedDesiredSize().y};
					Arrange(*Hud, {Start, Start + Card});
				}
				if (Menu->IsCollapsed()) return;
				Arrange(*Shade, Bounds);
				const FVector2f Panel{std::min(360.f, Size.x - Gap * 2),
					std::min(Menu->GetCachedDesiredSize().y, Size.y - Gap * 2)};
				const auto Origin = Bounds.Min + (Size - Panel) * 0.5f;
				Arrange(*Menu, {Origin, Origin + Panel});
			}
		};

		class FSandboxLayer final : public IGameLayer
		{
			std::shared_ptr<MGameLayers> Layers = std::make_shared<MGameLayers>();
			std::shared_ptr<MLabel> Position;
			std::shared_ptr<MButton> Visibility;
			bool bResume = false;
			std::optional<FVector3> LastPosition;

		public:
			FSandboxLayer()
			{
				FMonaStyle Accent;
				Accent.Text.FontSize = 14;
				Accent.Padding = 12;
				Accent.Text.Foreground = 0xffcbd35e;
				FMonaStyle Body;
				Body.Padding = 12;
				Body.Text.FontSize = 17;
				FMonaStyle Heading = Body;
				Heading.Text.FontSize = 30;
				FMonaStyle Primary = Body;
				Primary.Frame.Background = 0xff605320;
				Layers->AddChild(Layers->Hud);
				Layers->AddChild(Layers->Shade);
				Layers->AddChild(Layers->Menu);
				Layers->Hud->AddChild(std::make_shared<MLabel>("SANDBOX     /     PLAYER POSITION", Accent));
				Position = std::make_shared<MLabel>("Waiting for player", Body);
				Layers->Hud->AddChild(Position);
				Layers->Hud->AddChild(std::make_shared<MLabel>("F10   /   Start        Pause", Accent));
				Layers->Menu->AddChild(std::make_shared<MLabel>("Paused", Heading));
				Layers->Menu->AddChild(MButton::Create("Resume", [this] { bResume = true; }, Primary));
				Visibility = MButton::Create("Hide HUD", [this] {
					const bool bHide = !Layers->Hud->IsCollapsed();
					Layers->Hud->SetCollapsed(bHide);
					Visibility->SetText(bHide ? "Show HUD" : "Hide HUD");
				}, Body);
				Layers->Menu->AddChild(Visibility);
				Layers->Menu->AddChild(std::make_shared<MLabel>("Enter / A   Select       Esc / B   Back", Accent));
				ShowMenu(false);
			}

			auto Content() const -> std::shared_ptr<MWidget> override { return Layers; }
			auto TakeResumeRequest() -> bool override { return std::exchange(bResume, false); }

			auto ShowMenu(bool bShow) -> void override
			{
				Layers->Menu->SetCollapsed(!bShow);
				Layers->Shade->SetCollapsed(!bShow);
			}

			auto UpdatePosition(std::optional<FVector3> Value) -> void override
			{
				if (Layers->Hud->IsCollapsed() || Value == LastPosition) return;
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
