#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	// A borrowed event name. Only compile-time text can bypass a recording copy.
	class FRHIEventNameView final
	{
	public:
		constexpr FRHIEventNameView() = default;

		template<typename T>
			requires std::convertible_to<T&, std::string_view>
		constexpr FRHIEventNameView(T&& Value) : Text(Value) {}

		static consteval auto Static(std::string_view Name) -> FRHIEventNameView
		{
			FRHIEventNameView View(Name);
			View.bStatic = true;
			return View;
		}

		template<size_t N>
		consteval FRHIEventNameView(const char (&Literal)[N]) : FRHIEventNameView(Static(Literal)) {}

		constexpr auto GetName() const -> std::string_view { return Text; }
		constexpr auto IsStatic() const -> bool { return bStatic; }

	private:
		std::string_view Text;
		bool bStatic = false;
	};
}
