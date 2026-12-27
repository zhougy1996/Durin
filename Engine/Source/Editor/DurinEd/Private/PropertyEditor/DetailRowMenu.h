#pragma once

#include "PropertyEditor/RetainedPropertyLayout.h"
#include "Widgets/MControls.h"

namespace Durin::PropertyEditor
{
	struct FDetailMenuItem
	{
		std::string Label;
		std::function<void()> Execute;
	};

	// The form owns the overlay. Rows and open actions must not retain the form.
	struct FDetailMenuHost
	{
		std::weak_ptr<MWidget> Panel;
		std::weak_ptr<MModalLayer> Layer;
		std::weak_ptr<MEditableText> Search;
		auto Open(FVector2f Point, const std::shared_ptr<MWidget>& Restore, std::vector<FDetailMenuItem> Items) const -> void;
	};

	auto ResetAction(const FDetailWidgetContext& Context, const std::shared_ptr<IPropertyHandle>& Handle)
		-> std::function<void()>;
	auto PropertyMenu(FDetailMenuHost Host, FDetailWidgetContext Context, const FRetainedPropertyRow& Row,
		const std::shared_ptr<MWidget>& Control, FDetailMenuItem Favorite, std::string Axis = {}) -> std::function<void(FVector2f)>;
}
