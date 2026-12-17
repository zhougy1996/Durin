#include "NativeTaskEnvironment.h"
#include "NativeTestEnvironmentVariable.h"
#include "VulkanRHITestEnvironment.h"
#include "CoreGlobals.h"
#include "DynamicRHI.h"
#include "NativeRHIExecutionTestSupport.h"
#include "RHIGlobals.h"
#include "RHICommandList.h"
#include "Threading/ThreadEvent.h"
#include <gtest/gtest.h>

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
			testing::AddGlobalTestEnvironment(new Testing::FTaskEnvironment);
	}

	auto FScopedVulkanTestDevice::Initialize(const char* ExecutionMode,
		ERHIInitializationMode InitializationMode) -> bool
	{
		if (Environment || !ExecutionMode || GDynamicRHI) return false;
		if (const char* Backend = std::getenv("DURIN_RHI_BACKEND");
			Backend && ResolveRHIBackend(Backend) != ERHIBackend::Vulkan) return false;
		const std::string_view Mode(ExecutionMode);
		if (Mode != "inline" && Mode != "threaded") return false;
		Environment.emplace(ResolveRHIExecutionMode(ExecutionMode), [&] {
			// A fixed Vulkan fixture must not follow the host's default Metal selection.
			Testing::FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "vulkan");
			return RHIInit(InitializationMode);
		});
		if (GetActiveRHIBackend() == ERHIBackend::Vulkan) return true;
		Environment.reset();
		return false;
	}

	auto FScopedVulkanTestDevice::RunVariant(const std::function<void()>& Body) const -> void
	{
		ASSERT_TRUE(Environment && Environment->IsCurrent());
		Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Commands = FRHICommandListImmediate::Get();
			// A real frame boundary retires cached descriptors from the previous variant.
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			Commands.GetExecutor().SubmitBeginFrame();
			std::exception_ptr Failure;
			try { Body(); }
			catch (...) { Failure = std::current_exception(); }
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			Commands.GetExecutor().SubmitEndFrame();
			Commands.BlockUntilGPUIdle();
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
			if (Failure) std::rethrow_exception(Failure);
		});
	}
}
