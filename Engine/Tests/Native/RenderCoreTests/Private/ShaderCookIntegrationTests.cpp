#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "ShaderCookIntegrationTestSupport.h"

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment> Environments;
}

namespace Durin
{
	TEST(FShaderCookIntegrationTests, ProducesDeterministicCompleteGameLibraryThroughModule)
	{
		QualifyCompleteGameLibrary(EShaderTargetPlatform::Win64);
	}
}
