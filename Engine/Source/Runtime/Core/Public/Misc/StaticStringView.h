#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	// A copyable proof that the referenced bytes have static storage duration.
	class FStaticStringView final
	{
	public:
		explicit consteval FStaticStringView(std::string_view InText) : Text(InText) {}

		constexpr auto Get() const -> std::string_view { return Text; }

	private:
		std::string_view Text;
	};
}
