#pragma once

#include "CoreMinimal.h"
#include "Delegates/Delegate.h"
#include "RHIAPI.h"
#include "RHIInitialization.h"

namespace Durin
{
	class FDynamicRHI;
	DECLARE_MULTICAST_DELEGATE(FRHIReleaseResourcesDelegate)

	// Process-wide opt-in for automatic pass markers and backend instrumentation.
	RHI_API auto IsRHICommandDiagnosticsEnabled() -> bool;

	// Diagnostic sampling defaults off in Shipping. Explicit RHI queries remain
	// available independently for runtime algorithms and backend conformance.
	RHI_API auto IsRHIGPUTimingSamplingEnabled() -> bool;
	RHI_API auto SetRHIGPUTimingSamplingEnabled(bool bEnabled) -> void;
	// Includes hardware support; callers additionally require a timing consumer.
	RHI_API auto ShouldSampleRHIGPUTiming() -> bool;

	enum class ERHIExecutionMode
	{
		Inline,
		Threaded
	};

	enum class ERHIBackend
	{
		Vulkan,
		Metal
	};

	// Select one backend. Defaults are Metal on macOS and Vulkan elsewhere.
	RHI_API auto ResolveRHIBackend(const char* ConfiguredBackend)
		-> std::optional<ERHIBackend>;

	// The successfully initialized production backend, independent of configuration.
	// Uninitialized RHI and injected test backends have no production identity.
	RHI_API auto GetActiveRHIBackend() -> std::optional<ERHIBackend>;

	// Resolves DURIN_RHI_EXECUTION semantics. Threaded execution is the normal
	// path; "inline" remains an explicit diagnostic override. Invalid configured
	// values are diagnosed and use the normal threaded path.
	RHI_API auto ResolveRHIExecutionMode(const char* ConfiguredMode)
		-> ERHIExecutionMode;

	// Returns only after successful startup. Initialization failure terminates the process.
	RHI_API auto RHIInit(ERHIInitializationMode Mode = ERHIInitializationMode::Windowed) -> void;
	// Published by successful RHI initialization before the rendering thread starts.
	RHI_API auto IsRHIInitialized() -> bool;
	RHI_API auto RHIExit() -> void;
	// Broadcast before the command-list flush and backend shutdown so upper
	// layers can drop device-backed references while the RHI is still valid.
	RHI_API auto GetRHIReleaseResourcesDelegate()
		-> FRHIReleaseResourcesDelegate&;

	// Takes ownership of Backend for lifecycle tests without a platform RHI module.
	RHI_API auto RHIInitWithBackendForTests(
		FDynamicRHI* Backend,
		bool bThreaded,
		ERHIInitializationMode Mode) -> void;
}
