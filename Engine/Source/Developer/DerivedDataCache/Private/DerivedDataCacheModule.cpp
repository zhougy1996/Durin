#include "CacheDispatchPrivate.h"
#include "Modules/ModuleManager.h"

namespace Durin
{
	class FDerivedDataCacheModule final : public IModuleInterface
	{
	public:
		auto StartupModule() -> void override { DerivedData::Private::StartCacheIOPool(); }
		auto ShutdownModule() -> void override { DerivedData::Private::ShutdownCacheIOPool(); }
	};

	IMPLEMENT_MODULE(FDerivedDataCacheModule, DerivedDataCache)
}
