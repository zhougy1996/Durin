#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialCompileTestSupport.h"
#include "Threading/ThreadEvent.h"

#include <gtest/gtest.h>

namespace Durin::Testing
{
	// Pause new asynchronous producers after admission, before translation or reuse of a resident map.
	class FMaterialCompileGate
	{
		struct FEvents
		{
			FThreadEvent Entered, Release;
		};
		std::shared_ptr<FEvents> Events = std::make_shared<FEvents>();

	public:
		explicit FMaterialCompileGate(double TimeoutSeconds = 10.0)
		{
			MaterialBuildPrivate::SetMaterialCompileStartHookForTests([State = Events, TimeoutSeconds] {
				State->Entered.Trigger();
				EXPECT_TRUE(State->Release.WaitFor(TimeoutSeconds)) << "Material compile gate timed out";
			});
		}

		FMaterialCompileGate(const FMaterialCompileGate&) = delete;
		auto operator=(const FMaterialCompileGate&) -> FMaterialCompileGate& = delete;
		~FMaterialCompileGate()
		{
			MaterialBuildPrivate::SetMaterialCompileStartHookForTests({});
			Events->Release.Trigger();
		}

		auto WaitForStart() const -> bool { return Events->Entered.WaitFor(5.0); }
	};
}
