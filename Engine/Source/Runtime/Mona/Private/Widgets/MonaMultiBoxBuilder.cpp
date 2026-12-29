#include "Widgets/MonaMultiBoxBuilder.h"

namespace Durin
{
	auto FMonaMultiBoxBuilder::AddSection(std::string Hook, FMonaMenu Entries) -> bool
	{
		if (Hook.empty() || std::ranges::contains(Sections, Hook, &FSection::Name)) return false;
		Sections.push_back({std::move(Hook), std::move(Entries)});
		return true;
	}

	auto FMonaMultiBoxBuilder::Extend(std::string_view Hook, FMonaMenu Entries) -> FExtension
	{
		auto Section = std::ranges::find(Sections, Hook, &FSection::Name);
		if (Section == Sections.end() || Entries.empty()) return {};
		std::erase_if(Section->Extensions, [](const auto& Entry) { return Entry.expired(); });
		auto Handle = std::make_shared<const FMonaMenu>(std::move(Entries));
		Section->Extensions.push_back(Handle);
		return Handle;
	}

	auto FMonaMultiBoxBuilder::MakeMenu(std::string_view Hook) const -> FMonaMenu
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

	auto FMonaMultiBoxBuilder::MakeToolBar(FMakeTool MakeTool, MMenuAnchor::FCapture Capture) const
		-> std::shared_ptr<MClippingHorizontalBox>
	{
		if (!MakeTool) return {};
		auto Bar = std::make_shared<MClippingHorizontalBox>();
		FOverflowItems Blocks;
		for (const auto& Section : Sections)
		{
			auto Entries = MakeMenu(Section.Name);
			if (Entries.empty()) continue;
			if (!Blocks.empty()) Bar->AddCommand(std::make_shared<MSeparator>(),
				{.Padding = {5, 0, 3, 0}, .Vertical = EMonaAlign::Center});
			for (auto& Entry : Entries)
			{
				auto Tool = MakeTool(Entry);
				if (!Tool || !Bar->AddCommand(Tool, {.Padding = {2, 3, 0, 3}})) return {};
				Blocks.emplace_back(Tool, std::move(Entry));
			}
		}
		Bar->SetOverflow(MMenuAnchor::CreateMenu("More", MakeOverflow(std::move(Blocks)), std::move(Capture)));
		return Bar;
	}

	auto FMonaMultiBoxBuilder::MakeOverflow(FOverflowItems Items) -> MMenuAnchor::FOnGetMenuContent
	{
		return [Items = std::move(Items)] {
			FMonaMenu Menu;
			for (const auto& [Weak, Entry] : Items)
				if (auto Widget = Weak.lock(); Widget && !Widget->GetArrangedGeometry().IsArranged() && Entry.GetState().bVisible)
					Menu.push_back(Entry);
			return Menu;
		};
	}
}
