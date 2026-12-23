#pragma once

#include "CoreMinimal.h"

#include "RenderResourceCreation.h"
#include "Shader/ShaderMapPreparation.h"

namespace Durin
{
	auto MakeRendererResourceCreateError(
		ERenderResourceCreateErrorCategory Category,
		std::string Context, std::string Identity,
		ERenderResourceCreateErrorReason Reason,
		ERenderResourceGenerationDependency RetryDependencies,
		std::string Cause = {}) -> FRenderResourceCreateError;

	inline auto MakeRendererResourceCreateError(const FShaderMapQueryResult& Result,
		std::string Context, std::string Identity) -> FRenderResourceCreateError
	{
		using EDependency = ERenderResourceGenerationDependency;
		return {.Category = Result.FailureCategory, .Reason = ERenderResourceCreateErrorReason::ShaderFailure,
			.Context = std::move(Context), .Identity = std::move(Identity), .Cause = Result.Error,
			.RetryDependencies = EDependency::Shader | EDependency::Manual};
	}

	auto ReportRendererResourceCreateDiagnostic(
		const FRenderResourceCreateDiagnostic& Diagnostic) -> void;

} // namespace Durin
