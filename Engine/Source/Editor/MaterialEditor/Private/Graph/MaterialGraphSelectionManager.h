#pragma once

#include "CoreMinimal.h"
#include "MaterialGraphOperations.h"

namespace Durin::MaterialEditor
{
	// Stores the selected addresses for one material graph canvas.
	class FGraphSelectionManager
	{
	public:
		auto operator==(const FGraphSelectionManager&) const -> bool = default;
		auto IsEmpty() const -> bool { return Addresses.empty(); }
		auto Contains(const FMaterialGraphNodeAddress& Address) const -> bool { return Addresses.contains(Address); }
		auto GetAddresses() const { return std::ranges::subrange(Addresses); }
		auto GetSingle() const -> std::optional<FMaterialGraphNodeAddress>
		{
			if (Addresses.size() != 1) return std::nullopt;
			return *Addresses.begin();
		}

		auto Clear() -> void { Addresses.clear(); }
		auto Add(const FMaterialGraphNodeAddress& Address) -> void { Addresses.insert(Address); }
		auto Remove(const FMaterialGraphNodeAddress& Address) -> void { Addresses.erase(Address); }

		auto SelectOnly(FMaterialGraphNodeAddress Address) -> void
		{
			Clear();
			Add(Address);
		}

		// Returns whether the address is selected after the toggle.
		auto Toggle(const FMaterialGraphNodeAddress& Address) -> bool
		{
			if (Addresses.erase(Address) != 0) return false;
			Add(Address);
			return true;
		}

		auto Replace(std::ranges::input_range auto&& NewAddresses) -> void
		{
			std::unordered_set<FMaterialGraphNodeAddress> Replacement;
			for (const auto& Address : NewAddresses) Replacement.insert(Address);
			Addresses = std::move(Replacement);
		}

		auto RemoveIf(auto ShouldRemove) -> void
		{
			std::erase_if(Addresses, ShouldRemove);
		}

	private:
		std::unordered_set<FMaterialGraphNodeAddress> Addresses;
	};
}
