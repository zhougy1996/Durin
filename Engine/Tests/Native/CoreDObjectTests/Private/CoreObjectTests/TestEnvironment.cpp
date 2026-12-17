#include "NativeTestEnvironments.h"
#include "NativeObjectEnvironment.h"
#include "NativeTestSupport.h"

namespace Durin::Testing
{
	static FDisableAutomaticDDC DisableAutomaticDDC;
	static TTestEnvironments<FObjectEnvironment> Environments;
}
