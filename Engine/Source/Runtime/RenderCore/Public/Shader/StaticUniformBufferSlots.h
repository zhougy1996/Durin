#pragma once

#include "CoreMinimal.h"
#include "RHIShaderBindingLayout.h"

namespace Durin
{
	// Explicit IDs survive changes in registration order and are part of the cooked shader interface.
	class FStaticUniformBufferSlotRegistry
	{
	public:
		struct FSlot { std::string_view Name; uint32 Id; };

		consteval explicit FStaticUniformBufferSlotRegistry(std::initializer_list<FSlot> Slots)
		{
			for (const auto& [Name, Id] : Slots)
			{
				require(!Name.empty() && Id < Names.size() && Names[Id].empty());
				require(!std::ranges::contains(Names, Name));
				Names[Id] = Name;
			}
		}

		consteval auto operator[](std::string_view Name) const -> ERHIUniformBufferStaticSlot
		{
			const auto It = std::ranges::find(Names, Name);
			require(!Name.empty() && It != Names.end());
			return ERHIUniformBufferStaticSlot(It - Names.begin());
		}

	private:
		std::array<std::string_view, size_t(ERHIUniformBufferStaticSlot::Count)> Names{};
	};
}
