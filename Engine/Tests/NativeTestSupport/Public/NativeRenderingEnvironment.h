#pragma once

#include "NativeRHIEnvironment.h"
#include "Modules/ModuleTestSupport.h"
#include "RendererModule.h"
#include "Texture/Texture.h"
#include "RenderingThread.h"
#include "RHICommandList.h"

namespace Durin::Testing
{
	// Share this environment across cases. Never recreate the RHI between tests.
	// ReleaseRenderer() can tear down the renderer while the device stays alive.
	class FScopedRenderingEnvironment final
	{
	public:
		explicit FScopedRenderingEnvironment(ERHIInitializationMode Mode = ERHIInitializationMode::Headless)
			: Device(Mode)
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
			DTexture::ReleaseDefaultTextures();
			EnqueueRenderCommand("DrainTestRendering", [](FRHICommandListImmediate& Commands) {
				Commands.BlockUntilGPUIdle();
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
			});
			ShutdownRenderingThread();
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
