#include "Widgets/MSearchBox.h"

namespace Durin
{
	namespace
	{
		class MSearchIcon final : public TMonaStyled<MImage, &FMonaStyles::Caption>
		{
		public:
			explicit MSearchIcon(FMonaBrush Value) : Artwork(std::move(Value)) { InitializeStyle({}); }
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
			MSearchHint(TAttribute<std::string> Text, std::shared_ptr<MEditableText> InInput)
				: MLabel(std::move(Text), &FMonaStyles::Caption), Input(std::move(InInput)) {}
		private:
			std::shared_ptr<MEditableText> Input;
			auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
			{
				if (!Input->HasFocus()) MLabel::OnPaint(Out, Bounds, Clip);
			}
			auto IsSelfHitTestVisible() const -> bool override { return false; }
		};

		// The clear affordance belongs to the text field. Tab goes straight to results.
		class MClearSearch final : public TMonaStyled<MPressable, &FMonaStyles::Tool>
		{
		public:
			explicit MClearSearch(std::shared_ptr<MEditableText> InSearch) : Search(std::move(InSearch)) {}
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

	auto MSearchBox::Create(const FArguments& Args) -> std::shared_ptr<MSearchBox>
	{
		auto Box = std::make_shared<MSearchBox>();
		Box->AddChild(std::make_shared<MSearchIcon>(Args._SearchIcon), {},
			{.Padding = {6, 0, 0, 0}, .Vertical = EMonaAlign::Center});
		auto Field = std::make_shared<MOverlay>();
		Box->Input = std::make_shared<MEditableText>(Args._InitialText, MEditableText::FCommit{});
		Box->Input->SetBubbleUnchangedEscape(true);
		Field->AddChild(Box->Input);
		auto Hint = std::make_shared<MSearchHint>(Args._HintText, Box->Input);
		Field->AddChild(Hint, 1, {.Padding = {.Left = 6}, .Vertical = EMonaAlign::Center});
		Box->AddChild(Field, FMonaBoxSize::Fill());
		auto Clear = std::make_shared<MClearSearch>(Box->Input);
		Clear->SetName("Clear filter");
		Clear->SetToolTipText("Clear search");
		Clear->SetContent(std::make_shared<MSearchIcon>(Args._ClearIcon), {.Padding = {5, 5, 5, 5}});
		Box->AddChild(Clear);
		Hint->SetCollapsed(TAttribute<bool>::CreateLambda([Input = Box->Input] { return !Input->GetCurrentText().empty(); }));
		Clear->SetCollapsed(TAttribute<bool>::CreateLambda([Input = Box->Input] { return Input->GetCurrentText().empty(); }));
		Box->Input->SetOnTextChanged(Args._OnTextChanged);
		Box->Input->SetOnEditFinished(Args._OnEditFinished);
		Box->OnStyleChanged();
		return Box;
	}

	auto MSearchBox::OnInput(const FMonaInput& Event) -> FMonaReply
	{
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
