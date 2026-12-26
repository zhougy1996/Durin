#pragma once

#include "CoreMinimal.h"

namespace Durin::PropertyEditor
{
	enum class EEditEndReason
	{
		Commit, Handoff, Escape, Cancel, Missing, ReadOnly, OwnerChanged, WriteFailed
	};

	constexpr auto ShouldRestorePreview(EEditEndReason Reason) -> bool
	{
		return Reason != EEditEndReason::Commit && Reason != EEditEndReason::Handoff && Reason != EEditEndReason::Escape;
	}
}
