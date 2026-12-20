#pragma once

#include "DynamicUnloadFixtureContract.h"

#ifdef _WIN32
	#include <Windows.h>
#elif defined(__APPLE__)
	#include <dlfcn.h>
#endif

namespace Durin::Tests
{
	inline auto IsFixtureImageMapped(const FModuleManager::FModuleInfoPtr& ModuleInfo)
		-> bool
	{
#ifdef _WIN32
		if (!ModuleInfo) return false;
		const std::wstring FileName =
			std::filesystem::path(ModuleInfo->FileName).filename().wstring();
		return ::GetModuleHandleW(FileName.c_str()) != nullptr;
#elif defined(__APPLE__)
		if (!ModuleInfo) return false;
		void* Handle = dlopen(ModuleInfo->FileName.c_str(), RTLD_LAZY | RTLD_NOLOAD);
		if (!Handle) return false;
		dlclose(Handle);
		return true;
#else
		(void)ModuleInfo;
		return false;
#endif
	}

	// All lifecycle events, including task result destruction, run on the control thread.
	class FDynamicUnloadHost final : public IDynamicUnloadHostFeature
	{
	public:
		auto AllocateInstanceSerial() -> uint64 override { return NextSerial++; }
		auto Record(FDynamicUnloadFixtureEvent Event) -> void override { Events.push_back(Event); }

		auto EventIndex(EDynamicUnloadFixtureEvent Phase, uint64 Serial) const -> size_t
		{
			const auto It = std::ranges::find_if(Events, [&](const auto& Event) {
				return Event.Phase == Phase && Event.InstanceSerial == Serial;
			});
			return static_cast<size_t>(It - Events.begin());
		}

		auto HasEvent(EDynamicUnloadFixtureEvent Phase, uint64 Serial) const -> bool
		{
			return EventIndex(Phase, Serial) != Events.size();
		}

		auto EventCount(uint64 Serial) const -> size_t
		{
			return std::ranges::count(Events, Serial, &FDynamicUnloadFixtureEvent::InstanceSerial);
		}

	private:
		uint64 NextSerial = 1;
		std::vector<FDynamicUnloadFixtureEvent> Events;
	};
}
