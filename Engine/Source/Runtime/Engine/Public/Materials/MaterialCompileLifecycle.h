#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "Shader/MaterialShaderIdentity.h"

namespace Durin
{
	class DMaterialInterface;
	struct FMaterial;
	using FMaterialResource = FMaterial;

	enum class EMaterialShaderPrecompileMode : uint8
	{
		None,
		Background,
		Synchronous,
		Default = Background,
	};

	// Editor policy for authored edits; explicit requests and loading bypass it.
	enum class EMaterialEditCompileMode : uint8
	{
		Immediate,
		Automatic,
		Manual,
	};

	// Query projection: Running comes from the live resource association, other values are outcomes.
	enum class EMaterialCompileState : uint8
	{
		NeverRequested,
		Running,
		Ready,
		Failed,
		Canceled,
	};

	// Independent observations of the most recent request, for compiler debugging.
	struct FMaterialCompileCacheInfo
	{
		bool bRetainedHit = false;
		bool bSharedCompilation = false;
	};

	// Derived owner-facing state; revision bookkeeping and compiler statistics stay separate.
	struct FMaterialCompileStatus
	{
		EMaterialCompileState State = EMaterialCompileState::NeverRequested;
		bool bCurrent = false;
		bool bHasUnsubmittedEdits = false;
		bool bHasScheduledEdits = false;
		auto IsCurrent() const -> bool { return bCurrent; }
		auto HasUnsubmittedEdits() const -> bool { return bHasUnsubmittedEdits; }
		auto HasScheduledEdits() const -> bool { return bHasScheduledEdits; }
	};

	// On-demand debug snapshot; never used for scheduling or admission decisions.
	struct FMaterialCompileDebugInfo
	{
		uint64 AuthoredRevision = 1;
		uint64 SubmittedRevision = 1;
		uint64 CompiledRevision = 0;
		uint64 CompiledDependencyRevision = 0;
		uint64 RequestId = 0;
		FMaterialCompileCacheInfo CacheInfo;
		FMaterialShaderMapId CompiledIdentity;
		std::string Target;
	};

	// Fixed aggregate counters retain no per-request history.
	struct FMaterialCompilationStatistics
	{
		bool bAcceptingRequests = false;
		uint64 AcceptedRequests = 0;
		uint64 CompletedRequests = 0;
		uint64 FailedRequests = 0;
		uint64 CanceledRequests = 0;
		uint64 RetainedHits = 0;
		uint64 SingleFlightConsumers = 0;
		uint32 InFlightCount = 0;
		uint32 OutstandingConsumerCount = 0;
		uint32 PendingPublicationCount = 0;
		uint32 RetainedProgramCount = 0;
		uint64 RetainedProgramBytes = 0;
	};

	// Detached facts derived from one owner's currently accepted program. This is
	// a value snapshot: it never retains the material or compiler result.
	enum class EMaterialProgramStatisticsState : uint8
	{
		Absent,
		Current,
		LastKnownGood,
	};

	struct FMaterialProgramStatistics
	{
		EMaterialProgramStatisticsState State = EMaterialProgramStatisticsState::Absent;
		FMaterialShaderMapId ProgramIdentity;
		uint64 NormalizedIRNodeCount = 0;
		uint64 ActiveParameterCount = 0;
		uint64 UniformPayloadBytes = 0;
		uint64 TextureCount = 0;
		uint64 SamplerCount = 0;
		uint64 CompiledShaderCount = 0;
		uint64 CompiledCodeBytes = 0;
		uint64 DependencyCount = 0;
		float CompileTime = 0;
		bool bSizeOverflow = false;
	};

	ENGINE_API auto IsMaterialCompilationAcceptingRequests() -> bool;
	// GameThread-only observation including canceled work awaiting owner-side reap.
	ENGINE_API auto HasPendingMaterialCompilation(const DMaterialInterface& Material) -> bool;
	ENGINE_API auto GetMaterialCompilationStatistics()
		-> FMaterialCompilationStatistics;

	enum class EMaterialShaderReloadScope : uint8 { None, Changed, All };
	// Thread-safe reload notification; object discovery and requests remain GameThread-only.
	ENGINE_API auto NotifyMaterialShaderReload(EMaterialShaderReloadScope Scope) -> void;
	ENGINE_API auto RequestMaterialRecompile(
		DMaterialInterface& Material) -> bool;
}
