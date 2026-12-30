#pragma once

#include "CoreMinimal.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	// Pinned for one route. Weak paths store only widget identity.
	struct FMonaArrangedWidget
	{
		std::shared_ptr<MWidget> Widget;
		FMonaGeometry Geometry;
	};

	using FWidgetPath = std::vector<FMonaArrangedWidget>;

	// An object can be remounted on the same surface before a callback returns.
	struct FMonaWidgetAttachment
	{
		explicit FMonaWidgetAttachment(MWidget& Widget) : Weak(Widget.weak_from_this()), Generation(Widget.MountGeneration) {}
		auto Pin() const -> std::shared_ptr<MWidget>
		{
			auto Widget = Weak.lock();
			return Widget && Widget->MountGeneration == Generation ? Widget : nullptr;
		}
		std::weak_ptr<MWidget> Weak;
		uint64 Generation;
	};

	struct FWeakWidgetPath
	{
		std::vector<FMonaWidgetAttachment> Nodes;
		auto Leaf() const -> std::shared_ptr<MWidget> { return Nodes.empty() ? nullptr : Nodes.front().Pin(); }
		auto Contains(const MWidget* Widget) const -> bool;
		auto Assign(const FWidgetPath& Path) -> void;
		auto Pin() const -> FWidgetPath;
	};
}
