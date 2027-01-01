#include "Widgets/MSearchBox.h"
#include "Styling/MonaBrush.h"
#include "Styling/MonaButtonStyle.h"
#include "Styling/MonaEditableStyle.h"
#include "Styling/MonaTextStyle.h"
#include "Styling/MonaCoreStyle.h"
#include "Widgets/MEditableText.h"
#include "Widgets/MLabel.h"
#include "Widgets/MPressable.h"

namespace Durin
{
	namespace
	{
		class MSearchIcon final : public MImage
		{
		public:
			struct FArguments { FMonaBrush Artwork; };
			auto Construct(FArguments Args) -> void
			{
				Artwork = std::move(Args.Artwork);
				OnStyleChanged();
			}
		private:
			FMonaBrush Artwork;
			auto ApplyStyle(const FMonaLabelStyle& Style) -> void
			{
				auto Brush = Artwork;
				Brush.Tint = Style.Text.Foreground;
				SetBrush(std::move(Brush));
			}

		protected:
			auto OnStyleChanged() -> void override
			{
				ApplyStyle(MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaLabelStyle>("Caption"));
			}
		};

		class MSearchHint final : public MLabel
		{
		public:
			struct FArguments
			{
				TAttribute<std::string> Text;
				std::shared_ptr<MEditableText> Input;
			};
			auto Construct(FArguments Args) -> void
			{
				MLabel::Construct({.Text = std::move(Args.Text), .Role = "Caption"});
				Input = std::move(Args.Input);
			}
		private:
			std::shared_ptr<MEditableText> Input;
			auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
			{
				if (!Input->HasFocus() && Bounds.Max.x - Bounds.Min.x >= GetCachedDesiredSize().x)
					MLabel::OnPaint(Out, Bounds, Clip);
			}
			auto IsSelfHitTestVisible() const -> bool override { return false; }
		};

		// The clear affordance belongs to the text field. Tab goes straight to results.
		class MClearSearch final : public MPressable
		{
		public:
			struct FArguments { std::shared_ptr<MEditableText> Input; };
			auto Construct(FArguments Args) -> void
			{
				Search = std::move(Args.Input);
			}
		private:
			auto ApplyStyle(const FMonaButtonStyle& Style) -> void { ApplyFrame(Style.Frame); }
			auto SupportsKeyboardFocus() const -> bool override { return IsPressed(); }
			auto Activate(EMonaInputSource) -> void override
			{
				Search->ResetText("");
				Search->RequestFocus();
			}
			std::shared_ptr<MEditableText> Search;

		protected:
			auto OnStyleChanged() -> void override
			{
				ApplyStyle(MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaButtonStyle>("Tool"));
			}
		};
	}

	auto MSearchBox::Construct(const FArguments& Args) -> void
	{
		Magnifier = MNew<MSearchIcon>({.Artwork = Args._SearchIcon});
		AddSlot({.Content = Magnifier,
			.Layout = {.Padding = {6, 0, 0, 0}, .Vertical = EMonaAlign::Center}});
		auto Field = MNew<MOverlay>({});
		Input = MNew<MEditableText>({.Text = Args._InitialText, .OnCommit = MEditableText::FCommit{}});
		Input->SetBubbleUnchangedEscape(true);
		Field->AddSlot({.Content = Input});
		auto Hint = MNew<MSearchHint>({.Text = Args._HintText, .Input = Input});
		Field->AddSlot({.Content = Hint, .Placement = 1, .Layout = {.Padding = {.Left = 6}, .Vertical = EMonaAlign::Center}});
		AddSlot({.Content = Field, .Placement = FMonaBoxSize::Fill()});
		auto Clear = MNew<MClearSearch>({.Input = Input});
		Clear->SetName("Clear filter");
		Clear->SetToolTipText("Clear search");
		Clear->SetContent(MNew<MSearchIcon>({.Artwork = Args._ClearIcon}), {.Padding = {5, 5, 5, 5}});
		ClearButton = Clear;
		AddSlot({.Content = Clear});
		Hint->SetCollapsed(TAttribute<bool>::CreateLambda([Input = Input] { return !Input->GetCurrentText().empty(); }));
		Clear->SetCollapsed(Args._InitialText.empty());
		Input->SetOnTextChanged(Args._OnTextChanged);
		Input->SetOnEditFinished(Args._OnEditFinished);
		OnStyleChanged();
	}

	auto MSearchBox::UpdateChildrenAfterLayout() -> void
	{
		// Reclaim the magnifier's space for the draft and clear button.
		const bool Editing = Input->HasFocus() || !Input->GetCurrentText().empty();
		const float Width = GetArrangedGeometry().GetLocalSize().x;
		Magnifier->SetCollapsed(Editing && Width < 96);
		ClearButton->SetCollapsed(Input->GetCurrentText().empty() || Width < MinWidth + 26);
	}

	auto MSearchBox::OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		if (Event.Button != EMouseButton::Left) return FMonaReply::Unhandled();
		return FMonaReply::Handled().SetUserFocus(Input);
	}

	auto MSearchBox::OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply
	{
		// The field handles reverting a draft first. An empty search lets its host handle Escape.
		if (!Event.IsCancel() || !Input->HasFocus() || Input->GetCurrentText().empty()) return FMonaReply::Unhandled();
		Input->ResetText("");
		return FMonaReply::Handled();
	}

	auto MSearchBox::OnStyleChanged() -> void
	{
		// One focus ring encloses the artwork, text and clear action.
		auto Style = MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaEditableStyle>("Editable");
		Style.Frame = {{}, {}, {}, {}, {}};
		Input->SetStyle(Style);
		Invalidate(EMonaInvalidateWidgetReason::Paint);
	}

	auto MSearchBox::OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		const auto& Frame = MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaEditableStyle>("Editable").Frame;
		Frame.Resolve(*this).Paint(Out, Bounds, Clip);
		if (Input->HasFocus()) Frame.PaintFocus(Out, Bounds, Clip, true);
	}
}
