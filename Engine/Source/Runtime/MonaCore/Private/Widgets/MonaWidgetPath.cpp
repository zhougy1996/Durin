#include "Widgets/MonaWidgetPath.h"

namespace Durin
{
	auto FWeakWidgetPath::Contains(const MWidget* Widget) const -> bool
	{
		return std::ranges::any_of(Nodes, [Widget](const auto& Node) { return Node.Pin().get() == Widget; });
	}

	auto FWeakWidgetPath::Assign(const FWidgetPath& Path) -> void
	{
		Nodes.clear();
		Nodes.reserve(Path.size());
		for (const auto& Node : Path) Nodes.emplace_back(*Node.Widget);
	}

	auto FWeakWidgetPath::Pin() const -> FWidgetPath
	{
		// Parent links cannot change without LoseOwnership. Never skip a missing node.
		FWidgetPath Path;
		Path.reserve(Nodes.size());
		for (const auto& Node : Nodes)
		{
			auto Widget = Node.Pin();
			if (!Widget) return {};
			Path.push_back({Widget, Widget->GetArrangedGeometry()});
		}
		return Path;
	}
}
