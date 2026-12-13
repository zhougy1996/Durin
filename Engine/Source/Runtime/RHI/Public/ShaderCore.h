#pragma once

#include "CoreMinimal.h"

#include "RHIDefinitions.h"
#include "RHIShaderBindingLayout.h"

namespace Durin
{
	// Owns one compiled stage binary and the reflection data needed to bind it.
	struct FShaderCode
	{
		FShaderTargetIdentity Target;
		EShaderCodeFormat CodeFormat = EShaderCodeFormat::Spirv15;
		EShaderFrequency Frequency = EShaderFrequency::Vertex;
		// Reflected [numthreads] for compute; zero for all other stages.
		std::array<uint32, 3> ComputeThreadGroupSize{};
		// Source-level entry point requested by the caller, such as `vertexMain`.
		std::string SourceEntryPoint;
		// Backend-visible entry point exported by the compiled binary, such as Vulkan SPIR-V `main`.
		std::string BinaryEntryPoint = "main";
		std::string DebugName;
		// Immutable shared bytes survive compiler, session, LRU and waiter lifetimes.
		FSharedByteBuffer Code;
		// Bytecode-only hash; complete binding/execution identity is ShaderIdentity.
		FXxHash128 CodeHash{};
		FShaderReflectionData Reflection;
		// Target-tagged immutable bytes; decoded platform maps never persist here.
		uint32 PlatformDataVersion = 1;
		FSharedByteBuffer PlatformData;
		// Set only on an immutable published owner; never trusted without admission validation.
		FXxHash128 ShaderIdentity{};
	};
}
