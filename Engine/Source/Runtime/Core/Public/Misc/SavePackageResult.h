#pragma once

#include "Misc/CoreTypes.h"
#include "Misc/UnifiedError.h"

namespace Durin
{
	enum class EPackageWriteState : uint8 { NotCommitted, Committed, RecoveryRequired, Unknown };

	// Backup cleanup can fail after the writer has committed valid content.
	struct FSavePackageResult
	{
		std::optional<UnifiedError::FError> Error;
		EPackageWriteState State = EPackageWriteState::NotCommitted;
		std::vector<std::filesystem::path> RecoveryFiles;
		std::vector<std::filesystem::path> AffectedFiles;
		auto Succeeded() const -> bool { return !Error; }
		explicit operator bool() const { return Succeeded(); }
	};
}
