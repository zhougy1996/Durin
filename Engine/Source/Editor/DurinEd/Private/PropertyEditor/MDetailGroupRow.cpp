#include "PropertyEditor/MDetailRows.h"
#include "PropertyEditor/DetailRowLayout.h"
#include "EditorIcons.h"
#include "Mona.h"

namespace Durin::PropertyEditor
{
	auto MDetailRowBox::Reconcile(std::vector<std::shared_ptr<MWidget>> Order) -> void
	{
		if (std::ranges::equal(Order, GetChildren())) return;
		const std::unordered_set<std::shared_ptr<MWidget>> Keep(Order.begin(), Order.end());
		const auto Previous = std::ranges::to<std::vector>(GetChildren());
		for (const auto& Child : Previous)
			if (!Keep.contains(Child)) RemoveChild(Child);
		for (const auto& Child : Order)
			if (!Child->GetParent()) AddChild(Child);
		SetChildOrder(std::move(Order));
	}

	class MDetailHeader final : public MDetailRow
	{
	public:
		explicit MDetailHeader(bool Inline) : bInline(Inline) {}

	private:
		bool bInline;
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			if (bInline) return;
			auto Rule = FMonaStyleSet::Resolve(GetStyleSet()).Splitter.Normal;
			Rule.ScaleTintOpacity(.5f);
			Bounds.Min.y = Bounds.Max.y - 1;
			Rule.Paint(Out, Bounds, Clip);
		}
	};

	auto MDetailGroupRow::Initialize(const FDetailGroup& Group, size_t Depth, bool Expanded, std::function<void(bool)> InSave,
		bool Favorite, const std::shared_ptr<FDetailColumnSizeData>& Size) -> void
	{
		Band = std::make_shared<MDetailHeader>(Group.bInlineComponents);
		UpdateHeader(Group, Depth, Expanded, std::move(InSave), Favorite);
		if (Group.bInlineComponents)
		{
			Components = std::make_shared<MDetailColumns>(Size);
			Components->SetComponents(Band, Body);
			AddChild(Components, {}, {.Padding = {0, 1, 0, 1}});
			return;
		}
		AddChild(Band, {}, {.Padding = {0, Depth ? 0.f : 3.f, 0, 0}});
		AddChild(Body);
	}

	auto MDetailGroupRow::UpdateHeader(const FDetailGroup& Group, size_t Depth, bool Expanded,
		std::function<void(bool)> InSave, bool Favorite) -> void
	{
		if (Title && bool(Save) == bool(InSave) && bFavorite == Favorite) return;
		bFavorite = Favorite;
		Save = std::move(InSave);
		GroupDepth = Depth;
		Wide.reset();
		bExpanded = Expanded;
		Body->SetCollapsed(!bExpanded);
		if (!Group.bInlineComponents) Band->Open = {};
		Header = std::make_shared<MHorizontalBox>();
		Caption = std::make_shared<MEllipsisLabel>(Favorite ? "★ " + Group.Label : Group.Label,
			Depth ? &FMonaStyles::Label : &FMonaStyles::Heading);
		// Keep the distinguishing suffix when vector labels share a long prefix.
		if (Group.bInlineComponents) Caption->SetMiddleEllipsis(true);
		Title = Header;
		Arrow.reset();
		if (Save)
		{
			Arrow = std::make_shared<MImage>();
			Header->AddChild(Arrow);
			auto Button = MNew<MButton>({.OnClick = [Weak = weak_from_this()] {
				if (auto Self = std::static_pointer_cast<MDetailGroupRow>(Weak.lock()))
					Self->Expand(!Self->bExpanded);
			}});
			Button->SetName("DetailsGroup");
			Button->SetContent(Header);
			Button->SetOnHoverChanged([Weak = weak_from_this()](bool) {
				if (auto Self = std::static_pointer_cast<MDetailGroupRow>(Weak.lock())) Self->UpdateCaption();
			});
			Title = Button;
		}
		Header->AddChild(Caption, FMonaBoxSize::Fill());
		OnStyleChanged();
		if (Group.bInlineComponents) Band->ReplaceContent(Title);
		else if (Depth)
		{
			auto Line = std::make_shared<MHorizontalBox>();
			Line->AddChild(Title, FMonaBoxSize::Fill());
			ActionSlot = std::make_shared<MSizeBox>();
			Line->AddChild(ActionSlot, {}, {.Padding = {.Right = DetailContentInset}});
			Band->ReplaceContent(Line, {.Padding = {0, 0, 0, 1}});
		}
		else Band->ReplaceContent(Title, {.Padding = {0, 0, 0, 1}});
	}

	auto MDetailGroupRow::UpdateChildrenAfterLayout() -> void
	{
		const bool IsWide = GetArrangedGeometry().GetLocalSize().x >= DetailTwoColumnWidth;
		if (Wide == IsWide) return;
		Wide = IsWide;
		const float Inset = IsWide ? DetailNameInset(DetailGroupLevel(GroupDepth), bool(Arrow))
			: DetailCompactInset(GroupDepth, bool(Arrow), bFavorite);
		if (Arrow)
			Header->SetSlot(Arrow, {}, {.Padding = {Inset, 0, DetailArrowGap, 0}, .Vertical = EMonaAlign::Center});
		else Header->SetSlot(Caption, FMonaBoxSize::Fill(), {.Padding = {.Left = Inset}});
	}

	auto MDetailGroupRow::OnStyleChanged() -> void
	{
		if (!Save) return;
		const auto& Styles = FMonaStyleSet::Resolve(GetStyleSet());
		auto Style = Styles.Tool;
		Style.Frame.Background = Style.Frame.Hovered = Style.Frame.Pressed = Style.Frame.Disabled = FMonaBrush::Solid(0);
		Style.Frame.Focus = FMonaBrush::Solid(Styles.Dock.Active.Tint, {2, 2});
		std::static_pointer_cast<MButton>(Title)->SetStyle(Style);
		UpdateCaption();
	}

	auto MDetailGroupRow::UpdateCaption() -> void
	{
		if (!Arrow) return;
		const auto& Styles = FMonaStyleSet::Resolve(GetStyleSet());
		auto Text = GroupDepth ? Styles.Label : Styles.Heading;
		const bool Hovered = Title->IsHovered();
		if (!Hovered) Text.Text.Foreground = Styles.SecondaryText.Text.Foreground;
		Caption->SetStyle(Text);
		Arrow->SetBrush(EditorIcon(bExpanded ? EEditorIcon::Collapse : EEditorIcon::Expand,
			Hovered ? Text.Text.Foreground : Styles.Caption.Text.Foreground));
	}

	auto MDetailGroupRow::Expand(bool Open) -> void
	{
		if (!Save || bExpanded == Open) return;
		bExpanded = Open;
		Body->SetCollapsed(!bExpanded);
		Save(Open);
		UpdateCaption();
	}

	auto MDetailCategoryTableRow::SetMenu(FDetailMenuHost Menu, std::function<std::vector<FDetailMenuItem>()> Actions) -> void
	{
		Band->Open = [Menu, Title = Title, Actions = std::move(Actions)](FVector2f Point) {
			Menu.Open(Point, Title, Actions());
		};
	}

	auto MDetailGroupRow::SetRows(std::vector<std::shared_ptr<MWidget>> Order, const std::shared_ptr<MWidget>& Actions) -> void
	{
		if (ActionSlot) ActionSlot->SetContent(Actions);
		if (!Components) return Body->Reconcile(std::move(Order));
		for (const auto& Cell : Order)
			if (!Cell->GetParent()) Components->AddComponent(Cell, Reset);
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
