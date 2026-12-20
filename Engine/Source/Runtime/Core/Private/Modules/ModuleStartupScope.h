#pragma once

#include "CoreAPI.h"
#include "Misc/Name.h"

namespace Durin
{
	class FModuleInfo;
	class IModuleInterface;
}

namespace Durin::Detail
{
	CORE_API auto StartModule(const FName& ModuleName, IModuleInterface& Module) -> void;
	CORE_API auto StartModule(FModuleInfo& Info) -> void;
}
