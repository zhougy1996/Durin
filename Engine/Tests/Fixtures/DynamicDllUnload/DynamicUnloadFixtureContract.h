#pragma once

#include "Modules/ModuleManager.h"

namespace Durin::Tests
{
	enum class EDynamicUnloadFixtureEvent : uint8
	{
		Startup,
		WorkerResultDestroyed,
		Shutdown,
		ConsoleCaptureDestroyed,
		ModuleDestroyed,
	};

	struct FDynamicUnloadFixtureEvent
	{
		EDynamicUnloadFixtureEvent Phase = EDynamicUnloadFixtureEvent::Startup;
		uint64 InstanceSerial = 0;
	};

	class IDynamicUnloadHostFeature : public IModularFeature
	{
	public:
		static constexpr std::string_view FeatureName = "Tests.DynamicUnloadHost";

		virtual auto AllocateInstanceSerial() -> uint64 = 0;
		virtual auto Record(FDynamicUnloadFixtureEvent Event) -> void = 0;
	};

	class IDynamicUnloadFixtureFeature : public IModularFeature
	{
	public:
		static constexpr std::string_view FeatureName = "Tests.DynamicUnloadFixture";

		virtual auto GetInstanceSerial() const -> uint64 = 0;
		virtual auto StartWorker(std::function<void()> Work) -> bool = 0;
	};

	template<typename T, typename F>
	auto VisitOnlyUnloadFeature(F&& Visitor)
	{
		FScopedModularFeatureAccess Scope;
		const auto Features = IModularFeatures::Get().GetModularFeatureImplementations<T>(FName(T::FeatureName));
		using TResult = std::invoke_result_t<F, T&>;
		if constexpr (std::is_void_v<TResult>)
		{
			if (Features.size() != 1) return false;
			std::invoke(Visitor, *Features.front());
			return true;
		}
		else
		{
			if (Features.size() != 1) return std::optional<TResult>{};
			return std::optional<TResult>(std::invoke(Visitor, *Features.front()));
		}
	}
}
