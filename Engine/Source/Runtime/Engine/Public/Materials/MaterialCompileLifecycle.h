#pragma once

#include "CoreMinimal.h"

#include "EngineAPI.h"
#include "Shader/MaterialShaderIdentity.h"

namespace Durin
{
	class DMaterialInterface;
	struct FMaterial;
	struct FMaterialResource;
	class FObjectCacheContext;

	enum class EMaterialShaderPrecompileMode : uint8
	{
		None,
		Background,
		Synchronous,
		Default = Background,
	};

#if DURIN_WITH_EDITOR
	// Editor policy for authored edits; explicit requests and loading bypass it.
	enum class EMaterialEditCompileMode : uint8
	{
		Immediate,
		Automatic,
		Manual,
	};
#endif
	enum class EMaterialResourceState : uint8 { Unrequested, Preparing, Ready, Failed };

	enum class EMaterialResourceFailure : uint8
	{
		None,
		UnsupportedConfiguration,
		MissingPayload,
		PayloadRead,
		InvalidPayload,
		IncompatibleAsset,
		MissingCollection,
#if DURIN_WITH_EDITOR
		Compilation,
#endif
	};

	struct FMaterialResourceStatus
	{
		EMaterialResourceState State = EMaterialResourceState::Unrequested;
		EMaterialResourceFailure Failure = EMaterialResourceFailure::None;
		auto IsReady() const -> bool { return State == EMaterialResourceState::Ready; }
	};

#if DURIN_WITH_EDITOR
	// Independent observations of the most recent request, for compiler debugging.
	struct FMaterialCompileCacheInfo
	{
		bool bRetainedHit = false;
		bool bSharedCompilation = false;
	};

	// On-demand debug snapshot; never used for scheduling or admission decisions.
	struct FMaterialCompileDebugInfo
	{
		uint64 RequestId = 0;
		FMaterialCompileCacheInfo CacheInfo;
		std::string Target;
	};

	// Detached facts derived from one owner's currently accepted program. This is
	// a value snapshot: it never retains the material or compiler result.
	struct FMaterialProgramStatistics
	{
		FMaterialShaderMapId ProgramIdentity;
		std::optional<uint32> LiveValueCount;
		uint64 NumericInputCount = 0;
		uint64 TextureCount = 0;
		uint64 PreshaderInstructionCount = 0;
		uint64 OutputSlotCount = 0;
		uint64 UniformPayloadBytes = 0;
		uint64 ScratchBytes = 0;
		uint64 CompiledShaderCount = 0;
		uint64 CompiledCodeBytes = 0;
		uint64 DependencyCount = 0;
		float CompileTime = 0;
		bool bSizeOverflow = false;
	};

	ENGINE_API auto IsMaterialCompilationAcceptingRequests() -> bool;

	enum class EMaterialShaderReloadScope : uint8 { None, Changed, All };
	// Thread-safe reload notification; object discovery and requests remain GameThread-only.
	ENGINE_API auto NotifyMaterialShaderReload(EMaterialShaderReloadScope Scope) -> void;
	ENGINE_API auto RequestMaterialRecompile(
		DMaterialInterface& Material, FObjectCacheContext* Context = nullptr) -> bool;
#endif
}
