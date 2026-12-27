#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "ShaderCookIntegrationTestSupport.h"

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment> Environments;
}

namespace Durin
{
	TEST(FMetalShaderCookIntegrationTests, ProducesAndLoadsCompleteGameLibraryWithoutProducer)
	{
		QualifyCompleteGameLibrary(EShaderTargetPlatform::MacOS);
	}
}
