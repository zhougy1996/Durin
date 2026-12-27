#include "Widgets/MSearchBox.h"

namespace Durin
{
	namespace
	{
		class MSearchHint final : public MLabel
		{
		public:
			explicit MSearchHint(std::string Text) : MLabel(std::move(Text), &FMonaStyles::Caption) {}
		private:
			auto IsSelfHitTestVisible() const -> bool override { return false; }
		};

		// The clear affordance belongs to the text field. Tab goes straight to results.
		class MClearSearch final : public TMonaStyled<MPressable, &FMonaStyles::Tool>
		{
		public:
			MClearSearch(std::shared_ptr<MEditableText> InSearch, std::function<void()> InClear)
				: Search(std::move(InSearch)), Clear(std::move(InClear)) {}
		private:
			auto ApplyStyle(const FMonaButtonStyle& Style) -> void override { ApplyFrame(Style.Frame); }
			auto SupportsKeyboardFocus() const -> bool override { return IsPressed(); }
			auto Activate(EMonaInputSource) -> void override
			{
				if (Clear) Clear();
				else Search->SetText("");
				Search->RequestFocus();
			}
			std::shared_ptr<MEditableText> Search;
			std::function<void()> Clear;
		};
	}

	auto MSearchBox::Create(std::string Initial, FMonaBrush SearchIcon, FMonaBrush ClearIcon,
		std::string HintText, std::function<void()> ClearAction) -> std::shared_ptr<MSearchBox>
	{
		auto Box = std::make_shared<MSearchBox>();
		Box->AddChild(std::make_shared<MImage>(std::move(SearchIcon)), {},
			{.Padding = {0, 0, 5, 0}, .Vertical = EMonaAlign::Center});
		auto Field = std::make_shared<MOverlay>();
		Box->Input = std::make_shared<MEditableText>(std::move(Initial), MEditableText::FCommit{});
		Field->AddChild(Box->Input);
		Box->Hint = std::make_shared<MSearchHint>(std::move(HintText));
		Field->AddChild(Box->Hint, 1, {.Padding = {.Left = 6}, .Vertical = EMonaAlign::Center});
		Box->AddChild(Field, FMonaBoxSize::Fill());
		auto Clear = std::make_shared<MClearSearch>(Box->Input, std::move(ClearAction));
		Clear->SetName("Clear filter");
		Clear->SetToolTipText("Clear search");
		Clear->SetContent(std::make_shared<MImage>(std::move(ClearIcon)), {.Padding = {5, 5, 5, 5}});
		Box->Clear = Clear;
		Box->AddChild(Clear);
		Box->Refresh();
		return Box;
	}

	auto MSearchBox::Refresh() -> std::string_view
	{
		const auto Query = Input->IsEditingText() ? Input->GetDraft() : std::string_view(Input->GetText());
		Clear->SetCollapsed(Query.empty());
		Hint->SetCollapsed(!Query.empty() || Input->HasFocus());
		return Query;
	}
}
