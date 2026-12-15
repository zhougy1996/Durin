#pragma once

#include "CoreMinimal.h"
#include "RenderCoreAPI.h"
#include <typeindex>

namespace Durin
{
	namespace RDGPrivate
	{
		RENDERCORE_API auto RequireOutsideSetupTask() -> void;
	}

	// Typed state owned by one graph. Populate it during graph construction.
	class FRDGBlackboard final
	{
	public:
		template<class T>
		auto Get() const -> const T*
		{
			const auto Entry = Entries.find(typeid(T));
			return Entry == Entries.end() ? nullptr : static_cast<const T*>(Entry->second.get());
		}

		template<class T>
		auto GetOrCreate() -> T&
		{
			RDGPrivate::RequireOutsideSetupTask();
			if (const auto Entry = Entries.find(typeid(T)); Entry != Entries.end())
				return *static_cast<T*>(Entry->second.get());
			auto Value = std::make_shared<T>();
			return *static_cast<T*>(Entries.emplace(typeid(T), std::move(Value)).first->second.get());
		}

	private:
		std::unordered_map<std::type_index, std::shared_ptr<void>> Entries;
	};
}
