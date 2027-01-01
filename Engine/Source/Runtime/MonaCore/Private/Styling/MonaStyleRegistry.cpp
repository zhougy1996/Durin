#include "Styling/MonaStyleRegistry.h"

namespace Durin::MonaStyleRegistry
{
	namespace
	{
		std::mutex RegistryLock;
		std::unordered_map<FName, FRevision> Publications;
	}

	auto Register(FRevision Revision) -> bool
	{
		if (!Revision) return false;
		std::lock_guard Guard(RegistryLock);
		return Publications.try_emplace(Revision->GetName(), std::move(Revision)).second;
	}

	auto Find(FName Name) -> FRevision
	{
		std::lock_guard Guard(RegistryLock);
		const auto It = Publications.find(Name);
		return It == Publications.end() ? nullptr : It->second;
	}

	auto Replace(const FRevision& Expected, FRevision Next) -> bool
	{
		if (!Expected || !Next || Expected->GetName() != Next->GetName()) return false;
		std::lock_guard Guard(RegistryLock);
		const auto It = Publications.find(Expected->GetName());
		if (It == Publications.end() || It->second != Expected) return false;
		It->second = std::move(Next);
		return true;
	}

	auto Unregister(const FRevision& Expected) -> bool
	{
		if (!Expected) return false;
		std::lock_guard Guard(RegistryLock);
		const auto It = Publications.find(Expected->GetName());
		if (It == Publications.end() || It->second != Expected) return false;
		Publications.erase(It);
		return true;
	}
}
