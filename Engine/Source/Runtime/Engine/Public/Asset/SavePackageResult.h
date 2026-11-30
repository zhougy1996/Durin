#pragma once

#include "CoreMinimal.h"
#include "Misc/UnifiedError.h"

namespace Durin
{
	enum class ESavePackageEffect : uint8
	{
		None, ContentCommittedProjectionPending, PartiallyWritten, ContentUncertain
	};
	// One owning failure plus observed write effects. Success is absence of Error.
	// Effects never determine retry policy and may remain present after failure.
	struct FSavePackageResult
	{
		std::optional<UnifiedError::FError> Error;
		ESavePackageEffect Effect = ESavePackageEffect::None;
		auto Succeeded() const -> bool { return !Error; }
		explicit operator bool() const { return Succeeded(); }
	};
}
