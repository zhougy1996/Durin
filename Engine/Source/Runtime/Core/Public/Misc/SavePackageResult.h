#pragma once

#include "Misc/CoreTypes.h"
#include "Misc/UnifiedError.h"

namespace Durin
{
	enum class EPackageWriteState : uint8 { NotCommitted, Committed, RecoveryRequired, Unknown };

	// Cleanup warnings may leave recovery paths on success. A catalog failure cannot undo a commit.
	struct FSavePackageResult
	{
		std::optional<UnifiedError::FError> Error;
		EPackageWriteState State = EPackageWriteState::NotCommitted;
		std::vector<std::filesystem::path> RecoveryFiles;
		std::vector<std::filesystem::path> AffectedFiles;
		auto IsCommitted() const -> bool { return State == EPackageWriteState::Committed; }
		auto Succeeded() const -> bool { return !Error; }
		explicit operator bool() const { return Succeeded(); }
	};
}
