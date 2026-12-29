#include "PropertyEditor/MDetailRows.h"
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

	auto MDetailGroupRow::Initialize(const FDetailGroup& Group, size_t Depth, bool Expanded, std::function<void(bool)> InSave,
		bool Favorite, const std::shared_ptr<FDetailColumnSizeData>& Size) -> void
	{
		Band = std::make_shared<MDetailRow>(!Depth && !Group.bInlineComponents);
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
		Arrow = std::make_shared<MImage>();
		Body->SetCollapsed(!Expanded);
		if (!Group.bInlineComponents) Band->Open = {};
		auto Header = std::make_shared<MHorizontalBox>();
		Arrow->SetCollapsed(!Save);
		const auto Indent = Favorite ? 0.f : 4 + 8.f * std::min<size_t>(Depth, 4);
		Header->AddChild(Arrow, {}, {.Padding = {Indent, 0, 2, 0},
			.Vertical = EMonaAlign::Center});
		Header->AddChild(std::make_shared<MEllipsisLabel>(Favorite ? "★ " + Group.Label : Group.Label, Depth ? &FMonaStyles::Label : &FMonaStyles::Heading),
			FMonaBoxSize::Fill(), {.Padding = {.Left = Save ? 0.f : 8.f}});
		Title = Header;
		if (Save)
		{
			auto Button = MNew<MButton>({.OnClick = [Weak = weak_from_this()] {
				if (auto Self = std::static_pointer_cast<MDetailGroupRow>(Weak.lock()))
				{
					const bool Open = Self->Body->IsCollapsed();
					Self->Expand(Open);
				}
			}});
			Button->SetName("DetailsGroup");
			Button->SetContent(Header);
			Button->SetStyleRole(&FMonaStyles::Tool);
			Title = Button;
		}
		Arrow->SetBrush(EditorIcon(Expanded ? EEditorIcon::Collapse : EEditorIcon::Expand));
		if (Group.bInlineComponents) Band->ReplaceContent(Title);
		else Band->ReplaceContent(Title, {.Padding = {0, 0, 0, 1}});
	}

	auto MDetailGroupRow::Expand(bool Open) -> void
	{
		if (!Save || Body->IsCollapsed() == !Open) return;
		Body->SetCollapsed(!Open);
		Save(Open);
		Arrow->SetBrush(EditorIcon(Open ? EEditorIcon::Collapse : EEditorIcon::Expand));
	}

	auto MDetailCategoryTableRow::SetMenu(FDetailMenuHost Menu, std::function<std::vector<FDetailMenuItem>()> Actions) -> void
	{
		Band->Open = [Menu, Title = Title, Actions = std::move(Actions)](FVector2f Point) {
			Menu.Open(Point, Title, Actions());
		};
	}

	auto MDetailGroupRow::SetRows(std::vector<std::shared_ptr<MWidget>> Order) -> void
	{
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
