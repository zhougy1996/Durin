#include "CoreMinimal.h"
#include "WaterSubsystem.h"
#include "Modules/ModuleManager.h"

namespace Durin
{
	class FWaterModule final : public IModuleInterface
	{
	public:
		auto SupportsDynamicReloading() const -> bool override { return false; }
		auto StartupModule() -> void override
		{
			Registration = std::make_unique<FWorldSubsystemRegistration>(FSubsystemDescriptor{
				.Type = DWaterSubsystem::StaticClass(), .Provider = FModuleStartup::GetModuleName()});
		}
		auto ShutdownModule() -> void override { Registration.reset(); }
	private:
		std::unique_ptr<FWorldSubsystemRegistration> Registration;
	};

	IMPLEMENT_MODULE(FWaterModule, Water)
}
