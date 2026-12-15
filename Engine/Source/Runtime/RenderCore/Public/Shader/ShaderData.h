#pragma once

#include "CoreMinimal.h"
#include "ShaderCore.h"

#include "Shader/ShaderDiagnostics.h"

#include "RenderCoreAPI.h"
#include "Shader/ShaderCookedLibrary.h"

namespace Durin
{
	enum class EShaderDataDomain : uint8
	{
		Authored,
		Cooked,
	};

	// Immutable process-wide selection of the only legal Shader data path.
	struct FShaderDataConfiguration
	{
		EShaderDataDomain Domain = EShaderDataDomain::Authored;
		EShaderTargetPlatform TargetPlatform = EShaderTargetPlatform::Win64;
		EShaderTargetProfile TargetProfile = EShaderTargetProfile::EditorValidation;
		std::filesystem::path CookRoot;

		RENDERCORE_API static auto Authored(
			EShaderTargetPlatform InTargetPlatform = EShaderTargetPlatform::Win64)
			-> FShaderDataConfiguration;
		RENDERCORE_API static auto Cooked(
			std::filesystem::path InCookRoot,
			EShaderTargetPlatform InTargetPlatform = EShaderTargetPlatform::Win64,
			EShaderTargetProfile InTargetProfile = EShaderTargetProfile::Game)
			-> FShaderDataConfiguration;
	};

	RENDERCORE_API auto InitializeShaderData(FShaderDataConfiguration Configuration) -> FShaderOperationResult;
	RENDERCORE_API auto ShutdownShaderData() -> void;
	RENDERCORE_API auto GetShaderDataDomain() -> EShaderDataDomain;
	// Requires initialized Shader data. Authored builds follow the active device after startup.
	// Cooked libraries keep their packaged target. Offline builds pass a target explicitly.
	RENDERCORE_API auto GetRuntimeShaderTarget() -> FShaderTargetIdentity;
	RENDERCORE_API auto LoadCookedMaterialShaderCode(FXxHash128 Hash, std::string& OutError) -> FSharedByteBuffer;
	RENDERCORE_API auto LoadCookedShaderRuntimeRequest(
		std::string_view RequestName,
		std::span<const FShaderType* const> ShaderTypes,
		FShaderCompilerOutput& OutOutput) -> FShaderOperationResult;
}
