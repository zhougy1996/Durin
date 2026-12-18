#pragma once

#include "NativeRHIEnvironment.h"
#include "Modules/ModuleTestSupport.h"
#include "RendererModule.h"
#include "RenderingThread.h"
#include "RHICommandList.h"

namespace Durin::Testing
{
	// The scope owns the device and render queue. The renderer can be released between cases.
	class FScopedRenderingEnvironment final
	{
	public:
		explicit FScopedRenderingEnvironment(std::optional<ERHIBackend> Backend = std::nullopt,
			ERHIInitializationMode Mode = ERHIInitializationMode::Headless)
			: Device(Backend, ResolveRHIExecutionMode(std::getenv("DURIN_RHI_EXECUTION")), Mode)
		{
			InitRenderingThread();
		}

		auto GetRenderer() -> FRendererModule&
		{
			if (!Renderer) Renderer.emplace();
			return Renderer->Module;
		}

		auto ReleaseRenderer() -> void
		{
			FlushRenderingCommands();
			Renderer.reset();
		}

		~FScopedRenderingEnvironment()
		{
			ReleaseRenderer();
			EnqueueRenderCommand("DrainTestRendering", [](FRHICommandListImmediate& Commands) {
				Commands.BlockUntilGPUIdle();
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
			});
			ShutdownRenderingThread();
			EXPECT_FALSE(IsRenderingThreadRunning());
			EXPECT_EQ(GRenderingThread, nullptr);
			FRHICommandListImmediate::Get().SwitchPipeline(ERHIPipeline::None);
			GRenderFrameCounterRenderThread = PreviousFrame;
		}

	private:
		struct FRendererOwner
		{
			FRendererModule Module;
			FModuleTestHarness Lifecycle{"NativeTestRenderer"};

			FRendererOwner() { Lifecycle.Start(Module); }
			~FRendererOwner() { Lifecycle.Shutdown(); }
		};

		FScopedRHIEnvironment Device;
		const uint64 PreviousFrame = GRenderFrameCounterRenderThread;
		std::optional<FRendererOwner> Renderer;
	};
}
