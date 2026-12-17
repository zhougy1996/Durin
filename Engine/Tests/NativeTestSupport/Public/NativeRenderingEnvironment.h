#pragma once

#include "NativeRHIEnvironment.h"
#include "NativeTestEnvironmentVariable.h"
#include "Modules/ModuleTestSupport.h"
#include "RendererModule.h"
#include "RenderingThread.h"
#include "RHICommandList.h"

namespace Durin::Testing
{
	// Hardware rendering owns a fresh device and render queue per case, even in inline RHI mode.
	class FScopedRenderingEnvironment final
	{
	public:
		explicit FScopedRenderingEnvironment(std::optional<ERHIBackend> Backend = std::nullopt,
			ERHIInitializationMode Mode = ERHIInitializationMode::Headless,
			FTaskEnvironmentOptions TaskOptions = {})
			: Tasks(TaskOptions), Device(ResolveRHIExecutionMode(std::getenv("DURIN_RHI_EXECUTION")), [=] {
				std::optional<FScopedEnvironmentVariable> Override;
				if (Backend)
				{
					if (const char* Requested = std::getenv("DURIN_RHI_BACKEND");
						Requested && ResolveRHIBackend(Requested) != Backend)
						throw std::runtime_error("Rendering fixture requires a different RHI backend.");
					Override.emplace("DURIN_RHI_BACKEND", Backend == ERHIBackend::Vulkan ? "vulkan" : "metal");
				}
				RHIInit(Mode);
			}, TaskOptions)
		{
			if (Backend && GetActiveRHIBackend() != Backend)
				throw std::runtime_error("Rendering fixture started an unexpected backend.");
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

		FScopedTaskEnvironment Tasks;
		FScopedRHIEnvironment Device;
		const uint64 PreviousFrame = GRenderFrameCounterRenderThread;
		std::optional<FRendererOwner> Renderer;
	};
}
