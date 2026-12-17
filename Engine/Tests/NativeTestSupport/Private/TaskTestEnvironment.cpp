#include "NativeTaskEnvironment.h"

namespace
{
	[[maybe_unused]] auto* Tasks = testing::AddGlobalTestEnvironment(new Durin::Testing::FTaskEnvironment);
}
