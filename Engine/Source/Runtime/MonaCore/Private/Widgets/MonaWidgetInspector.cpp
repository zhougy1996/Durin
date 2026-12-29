#include "Widgets/MonaWidgetRoot.h"

namespace Durin
{
	auto FMonaWidgetRoot::RequestFullRebuild() -> void
	{
#if !DURIN_BUILD_SHIPPING
		Invalidation.Trace(EMonaTraceEvent::RequestedRebuild);
#endif
		Invalidation.RequestFullRebuild();
	}

#if !DURIN_BUILD_SHIPPING
	namespace
	{
		auto Location(std::source_location Site, std::string_view Name = {}) -> std::string
		{
			if (!Site.line()) return {};
			return std::format("{}{}{}:{} ({})", Name, Name.empty() ? "" : " @ ", Site.file_name(), Site.line(), Site.function_name());
		}
	}

	auto FMonaInvalidationRoot::Describe(const MWidget& Widget) -> FMonaWidgetIdentity
	{
		return {Widget.LifetimeId, Widget.MountGeneration, Widget.GetName(), typeid(Widget).name(), Location(Widget.CreationSite)};
	}

	auto FMonaInvalidationRoot::Trace(EMonaTraceEvent Event, const MWidget* Widget, EMonaInvalidateWidgetReason Reason) -> void
	{
		if (!Events) return;
		if (Events->size() == 512) Events->pop_front();
		Events->push_back({Event, Widget ? Describe(*Widget) : FMonaWidgetIdentity{}, Reason,
			Evaluating.Owner, Evaluating.Mount, Location(Evaluating.Site, Evaluating.Name)});
	}

	auto FMonaWidgetRoot::EnableTracing(bool Enabled) -> void
	{
		if (!Enabled) Invalidation.Events.reset();
		else if (!Invalidation.Events) Invalidation.Events = std::make_unique<std::deque<FMonaTraceEntry>>();
	}

	auto FMonaWidgetRoot::TakeTrace() -> std::deque<FMonaTraceEntry>
	{
		std::deque<FMonaTraceEntry> Result;
		if (Invalidation.Events) Result.swap(*Invalidation.Events);
		return Result;
	}

	auto FMonaWidgetRoot::Inspect(FVector2f Pixels) -> std::vector<FMonaWidgetInspection>
	{
		std::vector<FMonaWidgetInspection> Result;
		// Inspection includes disabled hits that routing deliberately skips.
		for (auto Node = Pick(Pixels); Node; Node = Node->GetParent())
		{
			auto& Entry = Result.emplace_back(FMonaInvalidationRoot::Describe(*Node), Node->GetArrangedGeometry(),
				Node == GetFocus(), Node == GetCapture());
			if (Node->Attributes)
				for (const auto& Binding : *Node->Attributes) Entry.Bindings.push_back(Location(Binding->Site, Binding->Definition.Name));
		}
		return Result;
	}
#endif
}
