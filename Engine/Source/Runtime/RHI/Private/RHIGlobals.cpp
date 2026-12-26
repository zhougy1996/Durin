#include "RHIGlobals.h"

#include "DynamicRHI.h"
#include "Backend/RHIValidation.h"
#include "PipelineStateCache.h"
#include "RHICommandList.h"
#include "RHIThread.h"
#include "Misc/StartupFailure.h"
#include "CoreGlobals.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	static std::unique_ptr<FRHIThread> RHIThreadOwner;
	static std::atomic<bool> GRHIInitialized{false};
	static std::optional<ERHIBackend> GActiveBackend;
	static FRHIReleaseResourcesDelegate RHIReleaseResourcesDelegate;
	static std::atomic<bool> GSampleGPUTiming{!DURIN_BUILD_SHIPPING};

	auto IsRHICommandDiagnosticsEnabled() -> bool
	{
#if DURIN_BUILD_SHIPPING
		return false;
#else
		static const bool bEnabled = [] {
			const char* Value = std::getenv("DURIN_RHI_DIAGNOSTICS");
			return Value && std::string_view(Value) == "on";
		}();
		return bEnabled;
#endif
	}

	auto IsRHIGPUTimingSamplingEnabled() -> bool
	{
		return GSampleGPUTiming.load(std::memory_order_relaxed);
	}

	auto SetRHIGPUTimingSamplingEnabled(bool bEnabled) -> void
	{
		GSampleGPUTiming.store(bEnabled, std::memory_order_relaxed);
	}

	auto ShouldSampleRHIGPUTiming() -> bool
	{
		const auto* Capabilities = GDynamicRHI ? GDynamicRHI->RHIGetCapabilities() : nullptr;
		return IsRHIGPUTimingSamplingEnabled() && Capabilities && Capabilities->bSupportsGPUTimestamps;
	}

	namespace
	{
		auto UseThreadedRHIExecution() -> bool
		{
			return ResolveRHIExecutionMode(std::getenv("DURIN_RHI_EXECUTION"))
				== ERHIExecutionMode::Threaded;
		}

		auto CreateDynamicRHI() -> FDynamicRHI*
		{
			const auto Backend = ResolveRHIBackend(std::getenv("DURIN_RHI_BACKEND"));
			if (!Backend) ExitOnStartupFailure("RHI", "Invalid DURIN_RHI_BACKEND.");
#if !defined(__APPLE__)
			if (*Backend == ERHIBackend::Metal)
				ExitOnStartupFailure("RHI", "MetalRHI requires macOS on Apple Silicon.");
#endif
			const char* ModuleName = *Backend == ERHIBackend::Metal ? "MetalRHI" : "VulkanRHI";
			auto* Module = FModuleManager::LoadModule<IDynamicRHIModule>(ModuleName);
			if (!Module)
				ExitOnStartupFailure("RHI", std::format("Failed to load {}.", ModuleName).c_str());
			GActiveBackend = Backend;
			return Module->CreateRHI();
		}

		auto InitializeRHI(auto CreateBackend, bool bThreaded, ERHIInitializationMode Mode) -> void
		try
		{
			requiref(GIsGameThreadIdInitialized && IsInGameThread(),
				"RHI lifecycle entry requires the registered game thread.");
			requiref(!GRenderingThread,
				"Stop and join the rendering thread before entering RHI lifecycle operations.");
			if (GDynamicRHI || RHIThreadOwner)
				ExitOnStartupFailure("RHI", "Cannot initialize RHI more than once.");

			GDynamicRHI = RHIValidation::CreateDevice(std::unique_ptr<FDynamicRHI>(CreateBackend())).release();
			if (!GDynamicRHI) ExitOnStartupFailure("RHI", "Failed to create dynamic RHI.");
			if (bThreaded)
			{
				RHIThreadOwner = std::make_unique<FRHIThread>();
				if (!RHIThreadOwner->Start()) ExitOnStartupFailure("RHI", "Failed to start RHI thread.");
				std::exception_ptr InitFailure;
				FRHIThreadWork InitWork;
				InitWork.Execute = [&] {
					try { GDynamicRHI->Init(Mode); }
					catch (...) { InitFailure = std::current_exception(); }
				};
				RHIThreadOwner->EnqueueSynchronous(std::move(InitWork));
				if (InitFailure) std::rethrow_exception(InitFailure);
				GCommandListExecutor.SetThreadedMode(*RHIThreadOwner);
			}
			else
			{
				GDynamicRHI->Init(Mode);
			}
			DURIN_DEBUG("RHI execution mode: {}", bThreaded ? "threaded" : "inline");
			FRHICommandListImmediate::Get().SwitchPipeline(ERHIPipeline::Graphics);
			GRHIInitialized.store(true, std::memory_order_release);
			DURIN_DEBUG("RHI initialized");
		}
		catch (const std::exception& Exception)
		{
			ExitOnStartupFailure("RHI", Exception.what());
		}
		catch (...)
		{
			ExitOnStartupFailure("RHI", "Unknown backend exception.");
		}
	}

	auto ResolveRHIExecutionMode(const char* ConfiguredMode)
		-> ERHIExecutionMode
	{
		if (!ConfiguredMode)
		{
			return ERHIExecutionMode::Threaded;
		}

		const std::string_view Mode(ConfiguredMode);
		if (Mode == "inline")
		{
			return ERHIExecutionMode::Inline;
		}
		if (Mode != "threaded")
		{
			DURIN_ERROR(
				"Invalid DURIN_RHI_EXECUTION value '{}'; expected 'inline' or 'threaded'. Using threaded mode.",
				Mode);
		}
		return ERHIExecutionMode::Threaded;
	}

	auto ResolveRHIBackend(const char* ConfiguredBackend)
		-> std::optional<ERHIBackend>
	{
		if (!ConfiguredBackend)
		{
#if defined(__APPLE__)
			return ERHIBackend::Metal;
#else
			return ERHIBackend::Vulkan;
#endif
		}
		const std::string_view Name(ConfiguredBackend);
		if (Name == "vulkan") return ERHIBackend::Vulkan;
		if (Name == "metal") return ERHIBackend::Metal;
		DURIN_ERROR(
			"Invalid DURIN_RHI_BACKEND value '{}'; expected 'vulkan' or 'metal'.",
			Name);
		return std::nullopt;
	}

	auto GetActiveRHIBackend() -> std::optional<ERHIBackend>
	{
		if (!GDynamicRHI || !GDynamicRHI->RHIGetCapabilities())
			return std::nullopt;
		return GActiveBackend;
	}

	auto RHIInit(ERHIInitializationMode Mode) -> void
	{
		InitializeRHI(CreateDynamicRHI, UseThreadedRHIExecution(), Mode);
	}

	auto GetRHIReleaseResourcesDelegate()
		-> FRHIReleaseResourcesDelegate&
	{
		return RHIReleaseResourcesDelegate;
	}

	auto RHIInitWithBackendForTests(
		FDynamicRHI* Backend,
		bool bThreaded,
		ERHIInitializationMode Mode) -> void
	{
		InitializeRHI([Backend] { return Backend; }, bThreaded, Mode);
	}

	auto IsRHIInitialized() -> bool
	{
		return GRHIInitialized.load(std::memory_order_acquire);
	}

	auto RHIExit() -> void
	{
		requiref(GIsGameThreadIdInitialized && IsInGameThread(),
			"RHI lifecycle entry requires the registered game thread.");
		requiref(!GRenderingThread,
			"Stop and join the rendering thread before entering RHI lifecycle operations.");
		check(GDynamicRHI);
		auto& Cache = GDynamicRHI->GetNativeRHI().PipelineStateCache;
		RHIReleaseResourcesDelegate.Broadcast();
		FRHICommandListImmediate::Get().SwitchPipeline(ERHIPipeline::None);
		FRHICommandListImmediate::Get().ImmediateFlush(
			EImmediateFlushType::FlushRHIThread);
		if (Cache) Cache->Shutdown();
		if (RHIThreadOwner)
		{
			RHIThreadOwner->Stop();
			GCommandListExecutor.SetInlineMode();
			RHIThreadOwner.reset();
		}
		// Final replay and cache destruction can both release the last resource reference.
		Cache.reset();
		RHIFlushDeferredResources();
		GRHIInitialized.store(false, std::memory_order_release);
		GDynamicRHI->Shutdown();
		delete GDynamicRHI;
		GDynamicRHI = nullptr;
		GActiveBackend.reset();
	}
}
