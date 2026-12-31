#pragma once

#include "CoreMinimal.h"
#include "CacheDispatchPrivate.h"
#include "ShaderBuildAPI.h"
#include "DerivedDataBuildSession.h"

#include "ShaderCompileUtilities.h"

namespace Durin
{
	inline constexpr uint32 ShaderCompileBuildFunctionVersion = 10;
	inline constexpr uint32 ShaderCompileConstantsSchemaVersion = 10;
	inline constexpr uint32 ShaderCompileOutputSchemaVersion = 17;
	SHADERBUILD_API auto GetShaderBuildDescriptor() -> DerivedData::FBuildFunctionDescriptor;
	struct FShaderSessionRequest
	{
		DerivedData::FBuildAction Action;
		std::shared_ptr<const DerivedData::IBuildInputResolver> Resolver;
		DerivedData::FBuildOutputValidator ValidateOutput;
	};
	// The same immutable action identifies in-memory and persistent results.
	SHADERBUILD_API auto MakeShaderSessionRequest(const FShaderCompileOptions& Options, uint64 BuilderVersion,
		FShaderMetaData Sources, std::shared_ptr<const std::string> GeneratedSource = {})
		-> std::expected<FShaderSessionRequest, std::string>;
	// Adapts shader requests to DDC sessions with a service-local compiler.
	class SHADERBUILD_API FShaderBuildService
	{
	public:
		explicit FShaderBuildService(std::shared_ptr<DerivedData::ICacheBackend> Cache = {});
		~FShaderBuildService();
		auto GetBuildVersion() const -> uint64;
		auto GetCompilerEnvironmentIdentity() const -> const std::string&;
		auto Execute(FShaderSessionRequest Request, DerivedData::FBuildPolicy Policy = {})
			-> DerivedData::FBuildCompleteParams;
		auto Submit(FShaderSessionRequest Request, DerivedData::IRequestOwner& Owner, DerivedData::FBuildCompletionCallback Completion, DerivedData::FBuildPolicy Policy = {}) -> void;

	private:
		struct FState;
		std::unique_ptr<FState> State;
	};
}
