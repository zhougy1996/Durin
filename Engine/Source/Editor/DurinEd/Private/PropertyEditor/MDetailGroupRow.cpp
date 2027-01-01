#include "PropertyEditor/MDetailRows.h"
#include "Styling/MonaBrush.h"
#include "Styling/MonaButtonStyle.h"
#include "Styling/MonaDockStyle.h"
#include "Styling/MonaSplitterStyle.h"
#include "Styling/MonaTextStyle.h"
#include "Styling/MonaCoreStyle.h"
#include "PropertyEditor/DetailRowLayout.h"
#include "EditorIcons.h"
#include "Mona.h"
#include "Widgets/MButton.h"
#include "Widgets/MLabel.h"

namespace Durin::PropertyEditor
{
	class MDetailHeader final : public MDetailRow
	{
	public:
		explicit MDetailHeader(bool Inline) : bInline(Inline) {}

	private:
		bool bInline;
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			if (bInline) return;
			auto Rule = MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaSplitterStyle>("Splitter").Normal;
			Rule.ScaleTintOpacity(.5f);
			Bounds.Min.y = Bounds.Max.y - 1;
			Rule.Paint(Out, Bounds, Clip);
		}
	};

	auto MDetailGroupRow::Construct(FArguments Args) -> void
	{
		auto& [Group, Depth, Expanded, InSave, Favorite, Size] = Args;
		Band = std::make_shared<MDetailHeader>(Group.bInlineComponents);
		bFavorite = Favorite;
		Save = std::move(InSave);
		GroupDepth = Depth;
		IsExpanded = std::move(Expanded);
		Header = MNew<MHorizontalBox>({});
		Caption = MNew<MEllipsisLabel>({.Text = Favorite ? "★ " + Group.Label : Group.Label,
			.Role = Depth ? "Label" : "Heading"});
		// Keep the distinguishing suffix when vector labels share a long prefix.
		if (Group.bInlineComponents) Caption->SetMiddleEllipsis(true);
		Title = Header;
		if (Save)
		{
			Arrow = MNew<MImage>({});
			Header->AddSlot({.Content = Arrow});
			auto Button = MNew<MButton>({.OnClick = [Weak = weak_from_this()] {
				if (auto Self = std::static_pointer_cast<MDetailGroupRow>(Weak.lock()))
				{
					Self->Save(!Self->IsExpanded.Get());
				}
			}});
			Button->SetName("DetailsGroup");
			Button->SetContent(Header);
			Button->SetOnHoverChanged([Weak = weak_from_this()](bool) {
				if (auto Self = std::static_pointer_cast<MDetailGroupRow>(Weak.lock())) Self->UpdateCaption();
			});
			Title = Button;
		}
		Header->AddSlot({.Content = Caption, .Placement = FMonaBoxSize::Fill()});
		OnStyleChanged();
		if (Group.bInlineComponents) Band->ReplaceContent(Title);
		else if (Depth)
		{
			auto Line = MNew<MHorizontalBox>({});
			Line->AddSlot({.Content = Title, .Placement = FMonaBoxSize::Fill()});
			ActionSlot = MNew<MSizeBox>({});
			Line->AddSlot({.Content = ActionSlot, .Layout = {.Padding = {.Right = DetailContentInset}}});
			Band->ReplaceContent(Line, {.Padding = {0, 0, 0, 1}});
		}
		else Band->ReplaceContent(Title, {.Padding = {0, 0, 0, 1}});
		if (Group.bInlineComponents)
		{
			Body = MNew<MVerticalBox>({});
			Body->SetCollapsed(!IsExpanded.Get());
			Components = std::make_shared<MDetailColumns>(Size);
			Components->SetComponents(Band, Body);
			AddSlot({.Content = Components, .Layout = {.Padding = {0, 1, 0, 1}}});
			return;
		}
		AddSlot({.Content = Band, .Layout = {.Padding = {0, Depth ? 0.f : 3.f, 0, 0}}});
	}

	auto MDetailGroupRow::UpdateChildrenAfterLayout() -> void
	{
		const bool IsWide = GetArrangedGeometry().GetLocalSize().x >= DetailTwoColumnWidth;
		if (Wide == IsWide) return;
		Wide = IsWide;
		const float Inset = IsWide ? DetailNameInset(DetailGroupLevel(GroupDepth), bool(Arrow))
			: DetailCompactInset(GroupDepth, bool(Arrow), bFavorite);
		if (Arrow)
			Header->SetSlot({.Content = Arrow, .Layout = {.Padding = {Inset, 0, DetailArrowGap, 0}, .Vertical = EMonaAlign::Center}});
		else Header->SetSlot({.Content = Caption, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {.Left = Inset}}});
	}

	auto MDetailGroupRow::OnStyleChanged() -> void
	{
		if (!Save) return;
		const auto& Styles = MonaCoreStyle::Resolve(GetStyleSet());
		auto Style = Styles.GetWidgetStyle<FMonaButtonStyle>("Tool");
		Style.Frame.Background = Style.Frame.Hovered = Style.Frame.Pressed = Style.Frame.Disabled = FMonaBrush::Solid(0);
		Style.Frame.Focus = FMonaBrush::Solid(Styles.GetWidgetStyle<FMonaDockStyle>("Dock").Active.Tint, {2, 2});
		std::static_pointer_cast<MButton>(Title)->SetStyle(Style);
		UpdateCaption();
	}

	auto MDetailGroupRow::UpdateCaption() -> void
	{
		if (!Arrow) return;
		const auto& Styles = MonaCoreStyle::Resolve(GetStyleSet());
		auto Text = GroupDepth ? Styles.GetWidgetStyle<FMonaLabelStyle>("Label") : Styles.GetWidgetStyle<FMonaLabelStyle>("Heading");
		const bool Hovered = Title->IsHovered();
		if (!Hovered) Text.Text.Foreground = Styles.GetWidgetStyle<FMonaLabelStyle>("SecondaryText").Text.Foreground;
		Caption->SetStyle(Text);
		Arrow->SetBrush(EditorIcon(IsExpanded.Get() ? EEditorIcon::Collapse : EEditorIcon::Expand,
			Hovered ? Text.Text.Foreground : Styles.GetWidgetStyle<FMonaLabelStyle>("Caption").Text.Foreground));
	}

	auto MDetailGroupRow::RefreshHeader(const FDetailGroup& Group, bool Favorite) -> void
	{
		if (std::exchange(bFavorite, Favorite) != Favorite) Wide.reset();
		Caption->SetText(Favorite ? "★ " + Group.Label : Group.Label);
		if (Body) Body->SetCollapsed(!IsExpanded.Get());
		UpdateCaption();
	}

	auto MDetailCategoryHeader::SetMenu(FDetailMenuHost Menu, std::function<std::vector<FDetailMenuItem>()> Actions) -> void
	{
		Band->Open = [Menu, Title = Title, Actions = std::move(Actions)](FVector2f Point) {
			Menu.Open(Point, Title, Actions());
		};
	}

	auto MDetailGroupRow::AddCell(const std::shared_ptr<MWidget>& Cell) -> void
	{
		if (Components) Components->AddComponent(Cell, Reset);
		else if (ActionSlot) ActionSlot->SetContent(Cell);
	}

	auto MDetailGroupRow::ComponentReset(const FDetailMenuHost& Menu, const FDetailWidgetContext& Context,
		const FDetailFilterTarget& Target) -> std::shared_ptr<MButton>&
	{
		if (!Band->Open && !Target.Key.empty())
		{
			Band->Open = [Menu, Weak = weak_from_this(), Context, Target](FVector2f Point) {
				auto Group = std::static_pointer_cast<MDetailGroupRow>(Weak.lock());
				if (!Group || !Context.IsCurrent()) return;
				const auto Handle = Target.GetHandle();
				const bool Resettable = !Context.bReadOnly && Handle->CanResetToDefault();
				Menu.Open(Point, Group->Title, {
					{"Reset to Default", Resettable ? ResetAction(Context, Handle) : nullptr},
					Target.FavoriteAction(Context)
				});
			};
		}
		return Reset;
	}
}
