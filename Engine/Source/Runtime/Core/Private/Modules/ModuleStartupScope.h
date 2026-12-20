#pragma once

#include "Misc/Name.h"

namespace Durin
{
	class FModuleInfo;
	class IModuleInterface;
}

namespace Durin::Detail
{
	auto StartModule(const FName& ModuleName, IModuleInterface& Module) -> void;
	auto StartModule(FModuleInfo& Info) -> void;
}
