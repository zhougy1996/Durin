#include "NativeTestEnvironments.h"
#include "NativeAuthoredShaderEnvironment.h"

namespace Durin::Testing
{
#if DURIN_WITH_EDITOR
	static TTestEnvironments<FAuthoredShaderEnvironment> Environments;
#endif
}
