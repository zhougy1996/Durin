#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Widgets/MMultiBoxWidget.h"
#include "Widgets/MSeparator.h"
#include "Widgets/SMenuAnchor.h"

namespace Durin
{
	auto FMultiBoxBuilder::AddSection(std::string Hook, FMenuEntries Entries) -> bool
	{
		if (Hook.empty() || std::ranges::contains(Sections, Hook, &FSection::Name)) return false;
		Sections.push_back({std::move(Hook), std::move(Entries)});
		return true;
	}

	auto FMultiBoxBuilder::Extend(std::string_view Hook, FMenuEntries Entries) -> FExtension
	{
		auto Section = std::ranges::find(Sections, Hook, &FSection::Name);
		if (Section == Sections.end() || Entries.empty()) return {};
		std::erase_if(Section->Extensions, [](const auto& Entry) { return Entry.expired(); });
		auto Handle = std::make_shared<const FMenuEntries>(std::move(Entries));
		Section->Extensions.push_back(Handle);
		return Handle;
	}

	auto FMultiBoxBuilder::MakeMenu(std::string_view Hook) const -> FMenuEntries
	{
		auto Section = std::ranges::find(Sections, Hook, &FSection::Name);
		if (Section == Sections.end()) return {};
		auto Menu = Section->Entries;
		for (const auto& Weak : Section->Extensions)
		{
			auto Extension = Weak.lock();
			if (!Extension) continue;
			for (auto Entry : *Extension)
			{
				Entry.IsRegistered = [Weak, Previous = std::move(Entry.IsRegistered)] {
					return !Weak.expired() && (!Previous || Previous());
				};
				Menu.push_back(std::move(Entry));
			}
		}
		return Menu;
	}

	auto FMultiBoxBuilder::MakeToolBar(FMakeTool MakeTool, SMenuAnchor::FCapture Capture) const
		-> std::shared_ptr<MClippingHorizontalBox>
	{
		if (!MakeTool) return {};
		auto Bar = MNew<MClippingHorizontalBox>({});
		FOverflowItems Blocks;
		for (const auto& Section : Sections)
		{
			auto Entries = MakeMenu(Section.Name);
			if (Entries.empty()) continue;
			if (!Blocks.empty()) Bar->AddCommand(MNew<MSeparator>({}),
				{.Padding = {5, 0, 3, 0}, .Vertical = EMonaAlign::Center});
			for (auto& Entry : Entries)
			{
				auto Tool = MakeTool(Entry);
				if (!Tool || !Bar->AddCommand(Tool, {.Padding = {2, 3, 0, 3}})) return {};
				Blocks.emplace_back(Tool, std::move(Entry));
			}
		}
		Bar->SetOverflow(MNew<SMenuAnchor>({.Caption = "More", .OnGetEntries = MakeOverflow(std::move(Blocks)), .Capture = std::move(Capture)}));
		return Bar;
	}

	auto FMultiBoxBuilder::MakeOverflow(FOverflowItems Items) -> SMenuAnchor::FOnGetEntries
	{
		return [Items = std::move(Items)] {
			FMenuEntries Menu;
			for (const auto& [Weak, Entry] : Items)
				if (auto Widget = Weak.lock(); Widget && !Widget->GetArrangedGeometry().IsArranged() && Entry.GetState().bVisible)
					Menu.push_back(Entry);
			return Menu;
		};
	}

	auto FMenuBuilder::BeginSection(FName Hook, TAttribute<std::string> Heading) -> void
	{
		if (!Heading.Get().empty())
			Entries.push_back({.Label = std::move(Heading), .Type = EMultiBlockType::Heading});
		else AddMenuSeparator();
		if (Extensions) Extensions->Apply(Hook, *this);
	}

	auto FMenuBuilder::EndSection() -> void
	{
		AddMenuSeparator();
	}

	auto FMenuBuilder::AddMenuSeparator(FName Hook) -> void
	{
		if (!Entries.empty() && Entries.back().Type != EMultiBlockType::Separator)
			Entries.push_back({.Type = EMultiBlockType::Separator});
		if (Extensions && !Hook.IsNone()) Extensions->Apply(Hook, *this);
	}

	auto FMenuBuilder::AddMenuEntry(FMenuEntryBlock Entry) -> void
	{
		if (Entry.Type == EMultiBlockType::MenuEntry && !Entry.Command && !Entry.Action.Execute
			&& !Entry.BuildSubMenu && !Entry.SubMenu.IsBound() && !Entry.SubMenu.Get())
			Entry.Action.CanExecute = [] { return false; };
		Entry.bCloseAfterSelection &= bClose;
		Entry.bCloseSelfOnly |= bSelfOnly;
		Entries.push_back(std::move(Entry));
	}

	auto FMenuBuilder::AddMenuEntry(const std::shared_ptr<const FUICommandInfo>& Command, FName Hook,
		TAttribute<std::string> Label, TAttribute<std::string> ToolTip, FMonaBrush Icon) -> void
	{
		if (Extensions && !Hook.IsNone()) Extensions->Apply(Hook, *this);
		auto Entry = FMenuEntryBlock::FromCommand(List, Command);
		if (Command) Entry.Label = std::move(Label);
		Entry.ToolTip = std::move(ToolTip);
		Entry.Icon = std::move(Icon);
		AddMenuEntry(std::move(Entry));
	}

	auto FMenuBuilder::AddMenuEntry(TAttribute<std::string> Label, TAttribute<std::string> ToolTip, FMonaBrush Icon,
		const FUIAction& Action, FName Hook, EUserInterfaceActionType Type, FName, TAttribute<std::string> Shortcut) -> void
	{
		if (Extensions && !Hook.IsNone()) Extensions->Apply(Hook, *this);
		AddMenuEntry({.Label = std::move(Label), .Action = Action, .Shortcut = std::move(Shortcut),
			.ToolTip = std::move(ToolTip), .Icon = std::move(Icon), .bCloseAfterSelection = Type != EUserInterfaceActionType::Check});
	}

	auto FMenuBuilder::AddSubMenu(TAttribute<std::string> Label, TAttribute<std::string> ToolTip, FNewMenuDelegate Populate,
		bool OpenOnClick, FMonaBrush Icon, bool CloseAfterSelection) -> void
	{
		if (!Populate) return;
		AddMenuEntry({.Label = std::move(Label), .ToolTip = std::move(ToolTip), .Icon = std::move(Icon),
			.bOpenOnClick = OpenOnClick, .BuildSubMenu = [Populate = std::move(Populate), Commands = List,
				Ext = Extensions, Close = CloseAfterSelection && bClose, SelfOnly = bSelfOnly] {
				FMenuBuilder Child(Close, Commands, Ext, SelfOnly);
				Populate(Child);
				return std::move(Child.Entries);
			}});
	}

	auto FMenuBarBuilder::AddPullDownMenu(TAttribute<std::string> Label, TAttribute<std::string> ToolTip,
		FNewMenuDelegate Populate, FName Hook, FName) -> void
	{
		FMenuBuilder Builder(true, List, Extensions);
		Builder.AddSubMenu(std::move(Label), std::move(ToolTip), [Hook, Ext = Extensions, Populate = std::move(Populate)](FMenuBuilder& Menu) {
			if (Ext && !Hook.IsNone()) Ext->Apply(Hook, Menu);
			if (Populate) Populate(Menu);
		});
		Headings.push_back(Builder.GetEntries().front());
	}

	auto FMenuBarBuilder::MakeWidget() const -> std::shared_ptr<MWidget>
	{
		auto Bar = MNew<MMultiBoxWidget>({});
		FMultiBoxBuilder::FOverflowItems Overflow;
		for (const auto& Heading : Headings)
		{
			auto Anchor = MNew<SMenuAnchor>({.Caption = Heading.Label.Get(), .OnGetEntries = Heading.BuildSubMenu, .Capture = Capture});
			Anchor->SetToolTipText(Heading.ToolTip.Get());
			if (Bar->AddMenu(Anchor)) Overflow.emplace_back(Anchor, Heading);
		}
		Bar->SetOverflow(MNew<SMenuAnchor>({.Caption = "Commands", .OnGetEntries = FMultiBoxBuilder::MakeOverflow(std::move(Overflow)), .Capture = Capture}));
		return Bar;
	}
}
