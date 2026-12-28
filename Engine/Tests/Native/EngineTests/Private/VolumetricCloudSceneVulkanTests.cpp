#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeAssetEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "Application/GenericApplication.h"
#include "ApplicationCoreGlobals.h"
#include "Window/GenericWindowDefinition.h"
#include "SceneRenderQualification.h"

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, FAssetEnvironment, FAuthoredShaderEnvironment> Environments;
}

namespace Durin
{
	TEST(FVolumetricCloudSceneVulkanTests, PresentsCloudSceneBeforeAndAfterResize)
	{
		class FTestApplication final : public FGenericApplication
		{
		public:
			explicit FTestApplication(std::shared_ptr<FGenericWindow> InWindow)
				: Window(std::move(InWindow))
			{
			}

			auto FindWindowByNativeWindowHandle(void* NativeWindowHandle)
				-> std::shared_ptr<FGenericWindow> override
			{
				return Window != nullptr
							   && Window->GetOSNativeWindowHandle() == NativeWindowHandle ?
						   Window :
						   nullptr;
			}

			std::shared_ptr<FGenericWindow> Window;
		};

		Durin::Testing::FScopedTaskEnvironment Tasks({.bGameThreadExecutor = true});
		struct FApplicationScope
		{
			bool Started = false;
			std::shared_ptr<FGenericApplication> Previous = GApp;
			~FApplicationScope()
			{
				if (!Started) return;
				GApp = std::move(Previous);
				ShutdownApplicationCore();
			}
		} Application;
		Application.Started = InitializeApplicationCore();
		ASSERT_TRUE(Application.Started);
		auto Window = MakePlatformWindow();
		auto Definition = std::make_shared<FGenericWindowDefinition>();
		Definition->XDesiredPositionOnScreen = 0.0f;
		Definition->YDesiredPositionOnScreen = 0.0f;
		Definition->WidthDesiredOnScreen = 96.0f;
		Definition->HeightDesiredOnScreen = 64.0f;
		Definition->Title = "Volumetric cloud scene qualification";
		Window->Initialize(Definition);
		ASSERT_NE(Window->GetOSNativeWindowHandle(), nullptr);
		GApp = std::make_shared<FTestApplication>(Window);
		QualifyCloudScene(Window.get());
	}
}
