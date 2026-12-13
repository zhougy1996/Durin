#pragma once

#include "CoreMinimal.h"
#if DURIN_WITH_EDITOR
#include "DerivedDataBuildExecution.h"

namespace Durin::AssetPrivate
{
	// Convert the terminal build diagnostic once at the asset-family boundary.
	inline auto GetBuildFailureDiagnostic(const DerivedData::FBuildCompleteParams& Completion, std::string_view Fallback) -> std::string
	{
		for (const auto& Message : Completion.Output.GetMessages())
			if (Message.Severity == DerivedData::EBuildMessageSeverity::Error) return Message.Text;
		for (const auto& Log : Completion.Output.GetLogs())
			if (Log.Severity == DerivedData::EBuildLogSeverity::Error) return Log.Text;
		return std::string(Fallback);
	}
}
#endif
