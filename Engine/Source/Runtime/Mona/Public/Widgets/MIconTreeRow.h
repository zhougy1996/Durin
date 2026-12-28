#pragma once

#include "CoreMinimal.h"
#include "Widgets/MControls.h"
#include "Widgets/MTreeExpander.h"

namespace Durin
{
	// A reusable single-column tree row. The host binds a label and an icon pair
	// whenever a virtualized row is assigned to a new item.
	class MIconTreeRow final : public MTableRow
	{
	public:
		using FIconRole = FMonaIconStyle FMonaStyles::*;

		static auto Create(float Indent = 16.f) -> std::shared_ptr<MIconTreeRow>
		{
			auto Row = std::shared_ptr<MIconTreeRow>(new MIconTreeRow);
			Row->SetStyleRole(&FMonaStyles::TreeRow);
			auto Line = std::make_shared<MHorizontalBox>();
			Line->AddChild(std::make_shared<MTreeExpander>(Indent, true),
				{.Rule = EMonaSizeRule::StretchContent, .Grow = 0, .Limits = {.Min = 16.f}});
			Line->AddChild(Row->Image, {}, {.Padding = {.Left = 2, .Right = 6}, .Vertical = EMonaAlign::Center});
			// Give each label the same basis so long names cannot change the indentation.
			auto Text = std::make_shared<MSizeBox>();
			Text->SetConstraints({.Override = 42.f}, {});
			Text->SetContent(Row->Label, {.Vertical = EMonaAlign::Center});
			Line->AddChild(Text, {.Rule = EMonaSizeRule::StretchContent, .Shrink = 0});
			Row->SetContent(Line, {.Padding = {8, 0, 8, 0}});
			return Row;
		}
		auto Bind(std::string Text, FIconRole Icon, bool Emphasize = false) -> void
		{
			Label->SetStyleRole(Emphasize ? &FMonaStyles::Heading : &FMonaStyles::Label);
			Label->SetText(std::move(Text));
			Role = Icon;
			Image->SetCollapsed(!Role);
			RefreshIcon();
		}

	private:
		MIconTreeRow() = default;
		std::shared_ptr<MImage> Image = std::make_shared<MImage>();
		std::shared_ptr<MEllipsisLabel> Label = std::make_shared<MEllipsisLabel>("");
		FIconRole Role = nullptr;
		bool Expanded = false;
		auto RefreshIcon() -> void
		{
			if (!Role) return;
			const auto& Icon = FMonaStyleSet::Resolve(GetStyleSet()).*Role;
			Image->SetBrush(Expanded ? Icon.Alternate : Icon.Normal);
		}
		auto OnStyleChanged() -> void override
		{
			MTableRow::OnStyleChanged();
			RefreshIcon();
		}
		auto HasDynamicChildren() const -> bool override { return true; }
		auto UpdateChildrenAfterLayout() -> void override
		{
			const auto Tree = std::dynamic_pointer_cast<MTreeView>(GetOwnerList());
			const auto Id = GetItemId();
			const bool Open = Tree && Id && Tree->IsItemExpanded(*Id);
			if (Expanded == Open) return;
			Expanded = Open;
			RefreshIcon();
		}
	};
}
