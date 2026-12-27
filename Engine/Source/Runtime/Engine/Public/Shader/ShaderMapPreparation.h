#pragma once

#include "CoreMinimal.h"

#if DURIN_WITH_EDITOR
#include "EngineAPI.h"
#include "Shader/ShaderBuildRequest.h"

namespace Durin
{
	class FShaderMapBase;
	class FShaderType;
	struct FPreparedShaderMapState;
	// Capture may consume existing CPU output but cannot submit or wait for compilation.
	class ENGINE_API FPreparedShaderMapScope
	{
	public:
		FPreparedShaderMapScope();
		~FPreparedShaderMapScope();
		FPreparedShaderMapScope(const FPreparedShaderMapScope&) = delete;
		auto operator=(const FPreparedShaderMapScope&) -> FPreparedShaderMapScope& = delete;
	};

	enum class EShaderMapStatus : uint8 { Pending, Ready, Failed, Canceled };

	// Availability describes this lookup; the compiler only produces terminal outputs.
	struct FShaderMapQueryResult
	{
		EShaderMapStatus Status;
		std::string Error;

		FShaderMapQueryResult(EShaderMapStatus InStatus = EShaderMapStatus::Ready, std::string InError = {},
			std::shared_ptr<const FPreparedShaderMapState> InRequest = {})
			: Status(InStatus), Error(std::move(InError)), Request(std::move(InRequest))
		{ Error.resize(std::min(Error.size(), ShaderBuildDiagnosticMaxBytes)); }
		FShaderMapQueryResult(std::unexpected<std::string> Failure)
			: FShaderMapQueryResult(EShaderMapStatus::Failed, std::move(Failure.error())) {}
		FShaderMapQueryResult(FShaderOperationResult Result)
			: FShaderMapQueryResult(Result ? EShaderMapStatus::Ready : EShaderMapStatus::Failed,
				Result ? std::string{} : std::move(Result.error())) {}
		explicit operator bool() const { return Status == EShaderMapStatus::Ready; }
	private:
		// The shared preparation table only holds weak references.
		std::shared_ptr<const FPreparedShaderMapState> Request;
	};

	// Keep the previous result alive while polling. Pending work and failures are
	// shared until invalidation or last release. Capture only reads existing output.
	ENGINE_API auto InitializeShaderMapFromTypes(FShaderMapBase& Map, std::span<const FShaderType* const> Types,
		const FShaderCompileOptions& Options) -> FShaderMapQueryResult;

	// Startup/tools only. Rejects rendering-thread and consumption-only capture calls.
	ENGINE_API auto InitializeShaderMapFromTypesSync(FShaderMapBase& Map, std::span<const FShaderType* const> Types,
		const FShaderCompileOptions& Options) -> FShaderCompletion;

	// Retains exact registered programs while ShaderBuild prepares CPU outputs.
	// Poll never waits and refreshes requests after a shader reload.
	class FShaderMapPreparation
	{
	public:
		ENGINE_API static auto Request(std::string_view Owner,
			std::initializer_list<std::string_view> Programs,
			EShaderBuildPriority Priority = EShaderBuildPriority::Normal) -> FShaderMapPreparation;
		ENGINE_API auto Poll() -> FShaderMapQueryResult;
		// Resolve only appended programs; invalidation refreshes the complete list.
		ENGINE_API auto Add(std::string_view Owner,
			std::initializer_list<std::string_view> Programs) -> void;
	private:
		std::vector<std::pair<std::string, std::string>> Programs;
		std::vector<std::shared_ptr<FPreparedShaderMapState>> States;
		std::string Error;
		uint64 Generation = 0;
		uint64 Epoch = 0;
		EShaderBuildPriority Priority = EShaderBuildPriority::Normal;
		auto Refresh(size_t FirstProgram = 0) -> void;
	};


	ENGINE_API auto ClearShaderMapPreparations() -> void;
	// Nonblocking invalidation; in-flight results remain private to retired requests.
	ENGINE_API auto InvalidateShaderMapPreparations() -> void;
}
#endif
