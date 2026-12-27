#pragma once

#include "RHIAPI.h"
#include "CoreMinimal.h"

#include "RHIDefinitions.h"
#include "RHIShaderBindingLayout.h"

namespace Durin
{
	// Binding and execution data can outlive the bytes used to create a native shader.
	struct FShaderStageInfo
	{
		EShaderFrequency Frequency = EShaderFrequency::Vertex;
		// Reflected [numthreads] for compute; zero for all other stages.
		std::array<uint32, 3> ComputeThreadGroupSize{};
		// Source-level entry point requested by the caller, such as `vertexMain`.
		std::string SourceEntryPoint;
		// Backend-visible entry point exported by the compiled binary, such as Vulkan SPIR-V `main`.
		std::string BinaryEntryPoint = "main";
		std::string DebugName;
		// Target-tagged immutable bytes; decoded platform maps never persist here.
		uint32 PlatformDataVersion = 1;
		FSharedByteBuffer PlatformData;
	};

	struct FShaderMetadata : FShaderStageInfo
	{
		FShaderReflectionData Reflection;

		RHI_API auto GetRetainedSize() const -> uint64;
	};

	// A stage can only be replaced as a whole. Cooked stages acquire code on demand.
	class FShaderCode
	{
	public:
		FShaderCode() = default;
		explicit operator bool() const { return Metadata != nullptr; }
		auto operator->() const -> const FShaderMetadata* { return Metadata.get(); }
		auto GetTarget() const -> const FShaderTargetIdentity& { return Target; }
		auto GetCodeFormat() const -> EShaderCodeFormat { return Target.OutputFormat; }
		auto GetCodeHash() const -> FXxHash128 { return CodeHash; }
		auto GetShaderIdentity() const -> FXxHash128 { return ShaderIdentity; }
		auto GetMetadata() const -> const FShaderMetadata& { return *Metadata; }
		auto GetCode() const -> const FSharedByteBuffer& { return Code; }

	private:
		friend class FShaderCodePublisher;
		friend class FShaderOutputReader;
		friend class FRHIShader;
		FShaderCode(const FShaderTargetIdentity& InTarget, FXxHash128 InHash, FXxHash128 InIdentity,
			std::shared_ptr<const FShaderMetadata> InMetadata, FSharedByteBuffer InCode)
			: Target(InTarget), CodeHash(InHash), ShaderIdentity(InIdentity)
			, Metadata(std::move(InMetadata)), Code(std::move(InCode)) {}

		// Native Metal libraries share the MSL interface, but have their own target and hashes.
		FShaderTargetIdentity Target;
		FXxHash128 CodeHash{};
		FXxHash128 ShaderIdentity{};
		std::shared_ptr<const FShaderMetadata> Metadata;
		FSharedByteBuffer Code;
	};
}
