#pragma once

#include "Widgets/MonaWidgetRoot.h"

namespace Durin
{
	// Paths are leaf first. The root defers edits until routing has finished.
	struct FMonaEventRouter
	{
		static auto Route(FMonaWidgetRoot& Root, FMonaInput Event, std::optional<double> TimeSeconds) -> bool;
		using FPath = std::span<const FMonaArrangedWidget>;

		static auto Bubble(FPath Path, auto&& Handle) -> std::shared_ptr<MWidget>
		{
			for (const auto& Node : Path)
				if (Handle(Node)) return Node.Widget;
			return {};
		}

		// Bind the original surface event independently for each recipient.
		// A child cannot change the coordinates that its ancestors will see.
		static auto Bubble(FPath Path, const auto& Event, auto&& Handle) -> std::shared_ptr<MWidget>
		{
			return Bubble(Path, [&](const FMonaArrangedWidget& Node) {
				return Handle(*Node.Widget, Event.ForWidget(Node.Geometry));
			});
		}

		static auto CommonLength(FPath A, FPath B) -> size_t
		{
			size_t Count = 0;
			while (Count < A.size() && Count < B.size() && A[A.size() - 1 - Count].Widget == B[B.size() - 1 - Count].Widget)
				++Count;
			return Count;
		}

		static auto Transition(FPath Previous, FPath Next, auto&& Notify) -> void
		{
			const auto Common = CommonLength(Previous, Next);
			for (const auto& Node : Previous.first(Previous.size() - Common)) Notify(Node, false);
			for (const auto& Node : Next.first(Next.size() - Common)) Notify(Node, true);
		}
	};
}
