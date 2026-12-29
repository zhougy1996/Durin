#pragma once

#include "CoreMinimal.h"
#include "RHIEventName.h"

namespace Durin
{
	// RDG_EVENT_NAME can be saved before AddPass. Derive the view on demand
	// so copying or moving an owned short string never leaves a stale pointer.
	class FRDGEventName final
	{
	public:
		explicit FRDGEventName(std::string&& Value) : Owned(std::move(Value)) {}
		explicit constexpr FRDGEventName(FRHIEventNameView Value) : View(Value) {}

		static consteval auto Make(std::string_view Name) -> FRHIEventNameView
		{
			return FRHIEventNameView::Static(Name);
		}

		template<typename... T>
			requires (sizeof...(T) > 0)
		static auto Make(std::format_string<T...> Format, T&&... Args) -> std::string
		{
			return std::format(Format, std::forward<T>(Args)...);
		}

		operator FRHIEventNameView() const { return Owned.empty() ? View : FRHIEventNameView(Owned); }
		auto GetName() const -> std::string_view { return FRHIEventNameView(*this).GetName(); }

	private:
		FRHIEventNameView View;
		std::string Owned;
	};
}

#define RDG_EVENT_NAME(...) ::Durin::FRDGEventName(::Durin::FRDGEventName::Make(__VA_ARGS__))
