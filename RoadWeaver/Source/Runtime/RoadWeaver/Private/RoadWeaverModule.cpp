#include "Modules/ModuleManager.h"
#include "Misc/Build.h"
#if DURIN_WITH_EDITOR
#include "RoadNet/RoadPartitionFragments.h"
#elif !DURIN_BUILD_SHIPPING
#include "Misc/StartupCommand.h"
#include "RoadNet/RoadCorridorQualification.h"
#endif

namespace Durin
{
	class FRoadWeaverModule final : public IModuleInterface
	{
#if DURIN_WITH_EDITOR
		RoadNet::FRoadPartitionFragments Generator;
		FModularFeatureRegistration Registration;
		auto StartupModule() -> void override { Registration = RegisterModularFeature(Generator); }
		auto ShutdownModule() -> void override { Registration.Reset(); }
#elif !DURIN_BUILD_SHIPPING
		uint64 Command = 0;
		auto StartupModule() -> void override
		{
			Command = RegisterStartupCommandHandler("roadweaver.verify-cells", RoadNet::VerifyRoadCorridor);
		}
		auto ShutdownModule() -> void override { UnregisterStartupCommandHandler(Command); }
#endif
	};
	IMPLEMENT_MODULE(FRoadWeaverModule, RoadWeaver)
}
