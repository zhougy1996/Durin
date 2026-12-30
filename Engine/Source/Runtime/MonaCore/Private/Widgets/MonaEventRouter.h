#pragma once

#include "Widgets/MonaWidgetRoot.h"

namespace Durin
{
	// Paths pin recipients leaf first. A handler can retire the path during routing.
	struct FMonaEventRouter
	{
		static auto Route(FMonaWidgetRoot& Root, FMonaInput Event, std::optional<double> TimeSeconds) -> bool;
		static auto SynthesizeMove(FMonaWidgetRoot& Root) -> void;
		enum class EDelivery { Input, ButtonPress, FocusReceived };
		struct FReplyContext
		{
			FReplyContext(FMonaWidgetRoot& Root, EMonaInputSource Source, EDelivery Delivery = EDelivery::Input)
				: Root(Root), Source(Source), Delivery(Delivery), Host(Root.HostVersion), Focus(Root.User().FocusVersion),
				  Capture(Root.User().CaptureVersion(Root.ActiveId)) {}
			auto CanFocus() const -> bool { return Host == Root.HostVersion && Focus == Root.User().FocusVersion; }
			auto CanCapture() const -> bool { return Host == Root.HostVersion && Capture == Root.User().CaptureVersion(Root.ActiveId); }
			FMonaWidgetRoot& Root;
			EMonaInputSource Source;
			EDelivery Delivery;
			uint64 Host, Focus, Capture;
			EMonaNavigation Fallback = EMonaNavigation::None;
		};
		static auto ProcessReply(const FReplyContext& Context, const std::shared_ptr<MWidget>& Handler,
			const FMonaReply& Reply, const FMonaPointerEvent* Pointer = nullptr) -> bool;
		using FPath = std::span<const FMonaArrangedWidget>;

		static auto Tunnel(FPath Path, auto&& Handle) -> std::shared_ptr<MWidget>
		{
			for (auto It = Path.rbegin(); It != Path.rend(); ++It)
				if (Handle(*It)) return It->Widget;
			return {};
		}

		static auto Bubble(FPath Path, auto&& Handle) -> std::shared_ptr<MWidget>
		{
			for (const auto& Node : Path)
				if (Handle(Node)) return Node.Widget;
			return {};
		}

		static auto RouteDrag(FMonaWidgetRoot& Root, FPath Path, const FMonaDragDropEvent& Event) -> std::shared_ptr<MWidget>;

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
