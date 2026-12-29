#pragma once

#include "CoreMinimal.h"
#include "Misc/StaticStringView.h"

namespace Durin
{
	// Borrow runtime views until AddPass. Formatted names own their result so
	// callers can prepare them before declaring the pass.
	class FRDGEventName final
	{
	public:
		template<typename T>
			requires std::convertible_to<T&, std::string_view>
		constexpr FRDGEventName(T&& Value) : Text(std::string_view(Value)) {}

		FRDGEventName(std::string&& Value) : Text(std::move(Value)) {}
		constexpr FRDGEventName(FStaticStringView Value) : Text(Value) {}

		static consteval auto Make(std::string_view Name) -> FStaticStringView
		{
			return FStaticStringView(Name);
		}

		template<typename... T>
			requires (sizeof...(T) > 0)
		static auto Make(std::format_string<T...> Format, T&&... Args) -> std::string
		{
			return std::format(Format, std::forward<T>(Args)...);
		}

		auto GetStaticName() const -> const FStaticStringView* { return std::get_if<FStaticStringView>(&Text); }

		auto GetName() const -> std::string_view
		{
			if (const auto* Name = GetStaticName()) return Name->Get();
			if (const auto* View = std::get_if<std::string_view>(&Text)) return *View;
			return std::get<std::string>(Text);
		}

	private:
		std::variant<FStaticStringView, std::string_view, std::string> Text;
	};
}

#define RDG_EVENT_NAME(...) ::Durin::FRDGEventName(::Durin::FRDGEventName::Make(__VA_ARGS__))
