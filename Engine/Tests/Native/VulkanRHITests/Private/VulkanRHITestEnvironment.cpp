#include "NativeTaskScheduler.h"
#include "VulkanRHITestEnvironment.h"
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "DynamicRHI.h"
#include "NativeRHIExecutionTestSupport.h"
#include "NativeRHITestTiming.h"
#include "RHICommandList.h"
#include "Threading/ThreadEvent.h"
#include <gtest/gtest.h>

#include "Application/GenericApplication.h"
#include "ApplicationCoreGlobals.h"
#include "Window/GenericWindow.h"
#include "Window/GenericWindowDefinition.h"

namespace Durin::VulkanRHI
{
	auto SubmitPrimaryPair(FRHICommandList&& A, FRHICommandList&& B, EPrimaryOrder Order) -> void
	{
		auto& Commands = FRHICommandListImmediate::Get();
		const bool Serial = Order == EPrimaryOrder::Serial;
		const bool Combined = Order == EPrimaryOrder::Combined;
		const size_t Leading = Order == EPrimaryOrder::BFirst ? 1 : 0;
		FThreadEvent Ready;
		std::atomic<int> Finalized = 0;
		FRHIRenderPassTranslationProbe Probe{.bForceSerial = Serial, .MaxCommandsPerTranslate = Combined ? 0 : -1};
		Probe.OnPrimary = [&](size_t Index) {
			if (!Combined && Index != Leading) EXPECT_TRUE(Ready.WaitFor(10));
		};
		Probe.OnPrimaryFinalized = [&](size_t Index) {
			if (++Finalized == 1)
			{
				EXPECT_EQ(Index, Combined ? 1u : Leading);
				Ready.Trigger();
			}
		};
		SetRenderPassTranslationProbe(&Probe);
		Commands.QueueCommandList(std::move(A));
		Commands.QueueCommandList(std::move(B));
		Commands.GetExecutor().SubmitFence(ERHISubmitFlags::None).Wait();
		SetRenderPassTranslationProbe(nullptr);
		EXPECT_EQ(Finalized.load(), Serial ? 0 : Combined ? 1 : 2);
	}

	namespace
	{
		[[maybe_unused]] auto* SchedulerEnvironment =
			testing::AddGlobalTestEnvironment(new Testing::FTaskSchedulerEnvironment);

		// Publishes the fixture window through the production surface lookup boundary.
		class FVulkanTestApplication final : public FGenericApplication
		{
		public:
			explicit FVulkanTestApplication(
				std::shared_ptr<FGenericWindow> InWindow)
				: Window(std::move(InWindow))
			{
			}

			auto FindWindowByNativeWindowHandle(void* InNativeWindowHandle)
				-> std::shared_ptr<FGenericWindow> override
			{
				if (Window
					&& Window->GetOSNativeWindowHandle() == InNativeWindowHandle)
				{
					return Window;
				}
				return nullptr;
			}

		private:
			std::shared_ptr<FGenericWindow> Window;
		};

		// Owns one hidden platform window and its reference-counted ApplicationCore lease.
		class FVulkanTestPresentationWindow
		{
		public:
			FVulkanTestPresentationWindow()
			{
				if (!InitializeApplicationCore()) return;
				bApplicationCoreInitialized = true;
				Window = MakePlatformWindow();
				auto Definition = std::make_shared<FGenericWindowDefinition>();
				Definition->XDesiredPositionOnScreen = 0.0f;
				Definition->YDesiredPositionOnScreen = 0.0f;
				Definition->WidthDesiredOnScreen = 64.0f;
				Definition->HeightDesiredOnScreen = 64.0f;
				Definition->Title = "Vulkan RHI integration test admission";
				Window->Initialize(Definition);
				if (!Window->GetOSNativeWindowHandle()) return;
				Application = std::make_shared<FVulkanTestApplication>(Window);
				GApp = Application;
			}

			~FVulkanTestPresentationWindow()
			{
				if (GApp == Application) GApp = nullptr;
				Application.reset();
				Window.reset();
				if (bApplicationCoreInitialized) ShutdownApplicationCore();
			}

			auto GetNativeHandle() -> void*
			{
				void* Handle = Window ? Window->GetOSNativeWindowHandle() : nullptr;
				if (Handle && (!GApp
					|| !GApp->FindWindowByNativeWindowHandle(Handle)))
				{
					GApp = Application;
				}
				return Handle;
			}

			auto GetInitializationContext() -> FRHIInitializationContext
			{
				void* Handle = GetNativeHandle();
				if (!Handle || !Window)
					return FRHIInitializationContext::Headless();
				return FRHIInitializationContext::Presentation({
					.PlatformTarget = Window->GetPresentationTarget()});
			}

		private:
			bool bApplicationCoreInitialized = false;
			std::shared_ptr<FGenericWindow> Window;
			std::shared_ptr<FVulkanTestApplication> Application;
		};
	}

	auto FScopedVulkanTestDevice::Initialize(const char* ExecutionMode,
		FRHIInitializationContext Context) -> bool
	{
		if (PreviousMode || GDynamicRHI) return false;
		const char* Previous = std::getenv("DURIN_RHI_EXECUTION");
		PreviousMode = Previous ? Previous : "";
		if (_putenv_s("DURIN_RHI_EXECUTION", ExecutionMode) != 0) return false;
		if (!Testing::InitializeTestRHI(std::move(Context))) return false;
		Device = GDynamicRHI;
		return Device && (GRHIThread != nullptr) == (std::string_view(ExecutionMode) == "threaded");
	}

	FScopedVulkanTestDevice::~FScopedVulkanTestDevice()
	{
		Shutdown();
	}

	auto FScopedVulkanTestDevice::Shutdown() -> void
	{
		if (Device)
		{
			EXPECT_EQ(GDynamicRHI, Device);
			if (GDynamicRHI == Device) Testing::ExitTestRHI();
			Device = nullptr;
		}
		if (PreviousMode)
		{
			EXPECT_EQ(_putenv_s("DURIN_RHI_EXECUTION", PreviousMode->c_str()), 0);
			PreviousMode.reset();
		}
	}

	auto FScopedVulkanTestDevice::RunVariant(const std::function<void()>& Body) const -> void
	{
		ASSERT_NE(Device, nullptr);
		ASSERT_EQ(GDynamicRHI, Device);
		Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Commands = FRHICommandListImmediate::Get();
			// A real frame boundary retires cached descriptors from the previous variant.
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			Commands.GetExecutor().SubmitBeginFrame();
			Body();
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			Commands.GetExecutor().SubmitEndFrame();
			Commands.BlockUntilGPUIdle();
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
		});
	}

	auto GetVulkanTestInitializationContext() -> FRHIInitializationContext
	{
		if (!GIsGameThreadIdInitialized)
		{
			GGameThreadId = FPlatformLTS::GetCurrentThreadId();
			GIsGameThreadIdInitialized = true;
		}
	#if defined(_WIN32) || defined(__APPLE__)
		static FVulkanTestPresentationWindow PresentationWindow;
		return PresentationWindow.GetInitializationContext();
	#else
		return FRHIInitializationContext::Headless();
	#endif
	}
}
