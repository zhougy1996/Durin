#pragma once

#include "CoreMinimal.h"
#include "Misc/Name.h"

namespace Durin
{
	using FAssetDataTagMap = std::unordered_map<FName, std::string>;

	class FAssetRegistryTagsContext
	{
	public:
		explicit FAssetRegistryTagsContext(FAssetDataTagMap& InTags) : Tags(InTags) {}

		auto AddTag(FName Name, std::string Value) const -> void
		{
			if (Name.IsNone()) return;
			if (Value.empty()) Tags.erase(Name);
			else Tags.insert_or_assign(Name, std::move(Value));
		}

	private:
		FAssetDataTagMap& Tags;
	};
}
