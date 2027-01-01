#include "Widgets/MToolTip.h"
#include "Styling/MonaComboStyle.h"
#include "Styling/MonaCoreStyle.h"
#include "Widgets/MLabel.h"

namespace Durin
{
	namespace
	{
		auto MakeToolTipContent(const FMonaToolTip& Tip) -> std::shared_ptr<MWidget>
		{
			if (Tip.MakeContent) return Tip.MakeContent();
			if (Tip.Text.empty()) return {};
			auto Text = MNew<MVerticalBox>({});
			Text->AddSlot({.Content = MNew<MWrappedLabel>({.Text = Tip.Text})});
			if (!Tip.Shortcut.empty())
				Text->AddSlot({.Content = MNew<MWrappedLabel>({.Text = Tip.Shortcut, .Role = "Shortcut"})});
			return Text;
		}
	}

	auto FMonaToolTipPresenter::Update(FMonaWidgetRoot& Owner, double Now) -> FSnapshot
	{
		PopupLayer = {};
		auto Base = Owner.GetSnapshot();
		const auto Tip = Owner.GetToolTipTarget();
		if (!Tip || !Base)
		{
			Close();
			return Base;
		}
		auto Arm = [&](double At) {
			Delay.Cancel();
			OpenAt = At;
			Delay = Owner.ScheduleOnce(*Tip->Widget, At, [](double) {});
		};
		if (Target.lock() != Tip->Widget || Generation != Tip->Generation)
		{
			Close();
			Target = Tip->Widget;
			Generation = Tip->Generation;
			Arm(Now + .15);
			Anchor = Tip->Position;
		}
		else if (Anchor != Tip->Position)
		{
			if (!Active) Arm(std::max(OpenAt, Now + .05));
			Anchor = Tip->Position;
		}
		if (Delay.IsActive()) return Base;
		const auto Source = Tip->Widget->GetToolTip();
		if (!Source) return Base;
		const bool External = Owner.GetPopupWorkArea().has_value();
		const auto Area = Owner.GetPopupWorkArea().value_or(Tip->Surface.Clip);
		const auto Extent = Area.Max - Area.Min;
		const FVector2f Padding{6, 4};
		const auto Available = Extent - Padding * 2.f;
		if (Available.x <= 0 || Available.y <= 0) return Base;
		if (!Active || Active->Source.lock() != Source)
		{
			auto Content = MakeToolTipContent(*Source);
			// A deferred builder may have closed its window or replaced the source.
			const auto Current = Owner.GetToolTipTarget();
			if (!Current || Current->Widget != Target.lock() || Current->Generation != Generation
				|| Current->Widget->GetToolTip() != Source) return Base;
			Active = std::make_unique<FPresentation>();
			Active->Source = Source;
			if (Content && !Content->IsWindow() && Active->Layer.SetContent(Content))
				Active->Content = std::move(Content);
		}
		if (!Active->Content) return Base;
		auto& View = *Active;
		View.Layer.SetStyleSource(Owner.GetStyleSource());
		const FVector2f Limit{std::min(Available.x, 360.f), Available.y};
		View.Layer.SetSurface(Limit, Tip->Surface.PixelScale);
		auto Foreground = View.Layer.Update();
		const auto Desired = View.Content->GetCachedDesiredSize();
		if (Desired.x <= 0 || Desired.y <= 0) return Base;
		const FVector2f Size{std::min(Desired.x, Limit.x), std::min(Desired.y, Limit.y)};
		const FVector2f Offset{12, 18};
		const auto Placement = CalculatePopupWindowPosition({Anchor + FVector2f{Offset.x, -6}, Anchor + Offset},
			Size + Padding * 2.f, Area, FPopupTransitionEffect::None);
		auto Publish = [&] {
			if (!External) return View.Combined;
			PopupLayer = {Placement, View.Combined};
			return Base;
		};
		const FMonaRect Bounds = External ? FMonaRect{{}, Placement.Max - Placement.Min} : Placement;
		if (View.Base == Base && View.Foreground == Foreground && View.Bounds == Bounds && View.bExternal == External)
			return Publish();

		auto Out = External ? std::make_shared<FMonaWindowElementList>() : std::make_shared<FMonaWindowElementList>(*Base);
		const auto& Style = MonaCoreStyle::Resolve(Owner.GetPublishedStyle());
		const auto Origin = Bounds.Min + Padding;
		if (!External)
		{
			const auto& Shadow = Style.GetWidgetStyle<FMonaComboStyle>("Menu").PopupShadow;
			const auto& Margin = Shadow.Margin;
			Shadow.Paint(*Out, {Bounds.Min - Shadow.Size * FVector2f{Margin.Left, Margin.Top},
				Bounds.Max + Shadow.Size * FVector2f{Margin.Right, Margin.Bottom}}, Area);
		}
		Style.GetWidgetStyle<FMonaComboStyle>("Menu").Option.Frame.Background.Paint(*Out, Bounds, Bounds);
		for (auto Element : *Foreground)
		{
			Element.Clip.Max = {std::min(Element.Clip.Max.x, Size.x), std::min(Element.Clip.Max.y, Size.y)};
			Element.TranslateOutput(Origin);
			if (Element.Clip.Min.x < Element.Clip.Max.x && Element.Clip.Min.y < Element.Clip.Max.y)
				Out->push_back(std::move(Element));
		}
		View.Base = Base;
		View.Foreground = Foreground;
		View.Bounds = Bounds;
		View.bExternal = External;
		View.Combined = std::move(Out);
		return Publish();
	}
}
