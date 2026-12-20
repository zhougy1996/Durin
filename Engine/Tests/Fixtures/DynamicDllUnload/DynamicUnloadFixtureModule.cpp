#include "Tasks/Task.h"
#include "DynamicUnloadFixtureContract.h"

#include "Console/ConsoleCommand.h"

namespace Durin
{
	namespace
	{
		auto RecordHostEvent(
			Tests::EDynamicUnloadFixtureEvent Phase,
			uint64 InstanceSerial) -> void
		{
			(void)Tests::VisitOnlyUnloadFeature<Tests::IDynamicUnloadHostFeature>([&](auto& Host) {
				Host.Record({Phase, InstanceSerial});
			});
		}

		struct FDestructionProbe
		{
			Tests::EDynamicUnloadFixtureEvent Event;
			uint64 InstanceSerial;

			~FDestructionProbe() { RecordHostEvent(Event, InstanceSerial); }
		};
	}

	class FDynamicUnloadFixtureModule final
		: public IModuleInterface
		, public Tests::IDynamicUnloadFixtureFeature
	{
	public:
		~FDynamicUnloadFixtureModule() override
		{
			RecordHostEvent(
				Tests::EDynamicUnloadFixtureEvent::ModuleDestroyed,
				InstanceSerial);
		}

		auto StartupModule() -> void override
		{
			const auto Serial = Tests::VisitOnlyUnloadFeature<Tests::IDynamicUnloadHostFeature>(
					[](Tests::IDynamicUnloadHostFeature& Host) {
						return Host.AllocateInstanceSerial();
					});
			if (!Serial) throw std::runtime_error(
				"Dynamic unload fixture requires its process-resident host feature.");
			InstanceSerial = *Serial;
			FeatureRegistration =
				RegisterModularFeature<Tests::IDynamicUnloadFixtureFeature>(*this);

			if (!FeatureRegistration.IsValid())
				throw std::runtime_error(
					"Dynamic unload fixture failed to create its owned boundaries.");
			ConsoleCommand = FConsoleCommandRegistry::Get().RegisterCommand({
				std::format("fixture.{}", InstanceSerial), "Fixture lifetime probe", "",
				[Probe = std::make_shared<FDestructionProbe>(
					Tests::EDynamicUnloadFixtureEvent::ConsoleCaptureDestroyed, InstanceSerial)](auto) {
					return FConsoleCommandResult::Success(std::to_string(Probe->InstanceSerial));
				}});
			require(ConsoleCommand != 0);
			RecordHostEvent(
				Tests::EDynamicUnloadFixtureEvent::Startup,
				InstanceSerial);
		}

		auto SupportsDynamicReloading() const -> bool override { return true; }

		auto ShutdownModule() -> void override
		{
			FeatureRegistration.Reset();
			RecordHostEvent(
				Tests::EDynamicUnloadFixtureEvent::Shutdown,
				InstanceSerial);
			FConsoleCommandRegistry::Get().UnregisterCommand(ConsoleCommand);
			ConsoleCommand = 0;
			if (Worker.IsValid() && !Worker.IsCompleted())
				throw std::runtime_error("Fixture worker is still active");
			Worker = {};
		}

		auto GetInstanceSerial() const -> uint64 override
		{
			return InstanceSerial;
		}

		auto StartWorker(std::function<void()> Work) -> bool override
		{
			if (Worker.IsValid()) return false;
			Worker = Tasks::Launch("DynamicUnloadFixture.Worker", [Work = std::move(Work), Serial = InstanceSerial] {
				Work();
				return FDestructionProbe{Tests::EDynamicUnloadFixtureEvent::WorkerResultDestroyed, Serial};
			});
			return Worker.IsValid();
		}

	private:
		uint64 InstanceSerial = 0;
		FConsoleCommandHandle ConsoleCommand = 0;
		FModularFeatureRegistration FeatureRegistration;
		Tasks::FTask Worker;
	};

	IMPLEMENT_MODULE(FDynamicUnloadFixtureModule, DynamicUnloadFixture)
}
