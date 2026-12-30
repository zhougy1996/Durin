#include "Widgets/MSearchBox.h"

namespace Durin
{
	namespace
	{
		class MSearchIcon final : public TMonaStyled<MImage, &FMonaStyles::Caption>
		{
		public:
			struct FArguments { FMonaBrush Artwork; };
			explicit MSearchIcon(FArguments Args) : Artwork(std::move(Args.Artwork)) { InitializeStyle({}); }
		private:
			FMonaBrush Artwork;
			auto ApplyStyle(const FMonaLabelStyle& Style) -> void override
			{
				auto Brush = Artwork;
				Brush.Tint = Style.Text.Foreground;
				SetBrush(std::move(Brush));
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
			explicit MSearchHint(FArguments Args)
				: MLabel({.Text = std::move(Args.Text), .Role = &FMonaStyles::Caption}), Input(std::move(Args.Input)) {}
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
		class MClearSearch final : public TMonaStyled<MPressable, &FMonaStyles::Tool>
		{
		public:
			struct FArguments { std::shared_ptr<MEditableText> Input; };
			explicit MClearSearch(FArguments Args) : Search(std::move(Args.Input)) {}
		private:
			auto ApplyStyle(const FMonaButtonStyle& Style) -> void override { ApplyFrame(Style.Frame); }
			auto SupportsKeyboardFocus() const -> bool override { return IsPressed(); }
			auto Activate(EMonaInputSource) -> void override
			{
				Search->ResetText("");
				Search->RequestFocus();
			}
			std::shared_ptr<MEditableText> Search;
		};
	}

	auto MSearchBox::Construct(const FArguments& Args) -> void
	{
		Magnifier = MNew<MSearchIcon>({.Artwork = Args._SearchIcon});
		AddChild(Magnifier, {},
			{.Padding = {6, 0, 0, 0}, .Vertical = EMonaAlign::Center});
		auto Field = MNew<MOverlay>({});
		Input = MNew<MEditableText>({.Text = Args._InitialText, .OnCommit = MEditableText::FCommit{}});
		Input->SetBubbleUnchangedEscape(true);
		Field->AddChild(Input);
		auto Hint = MNew<MSearchHint>({.Text = Args._HintText, .Input = Input});
		Field->AddChild(Hint, 1, {.Padding = {.Left = 6}, .Vertical = EMonaAlign::Center});
		AddChild(Field, FMonaBoxSize::Fill());
		auto Clear = MNew<MClearSearch>({.Input = Input});
		Clear->SetName("Clear filter");
		Clear->SetToolTipText("Clear search");
		Clear->SetContent(MNew<MSearchIcon>({.Artwork = Args._ClearIcon}), {.Padding = {5, 5, 5, 5}});
		ClearButton = Clear;
		AddChild(Clear);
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

	auto MSearchBox::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		if (Event.Type == EMonaInput::Down)
		{
			Input->RequestFocus();
			return {.bHandled = true};
		}
		// The field handles reverting a draft first. An empty search lets its host handle Escape.
		if (!Event.IsCancel() || !Input->HasFocus() || Input->GetCurrentText().empty()) return {};
		Input->ResetText("");
		return {.bHandled = true};
	}

	auto MSearchBox::OnStyleChanged() -> void
	{
		// One focus ring encloses the artwork, text and clear action.
		auto Style = FMonaStyleSet::Resolve(GetStyleSet()).Editable;
		Style.Frame = {{}, {}, {}, {}, {}};
		Input->SetStyle(Style);
		Invalidate(EMonaInvalidateWidgetReason::Paint);
	}

	auto MSearchBox::OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		const auto& Frame = FMonaStyleSet::Resolve(GetStyleSet()).Editable.Frame;
		Frame.Resolve(*this).Paint(Out, Bounds, Clip);
		if (Input->HasFocus()) Frame.PaintFocus(Out, Bounds, Clip, true);
	}
}
