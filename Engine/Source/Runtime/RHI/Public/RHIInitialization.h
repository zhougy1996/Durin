#pragma once

#include "CoreMinimal.h"

#include "RHIAPI.h"
#include "HAL/NativePresentationTarget.h"

namespace Durin
{
	// Describes a live non-owning platform target used for presentation admission.
	struct FRHIPresentationTarget
	{
		std::shared_ptr<const FNativePresentationTarget> PlatformTarget;

		auto GetNativeWindowHandle() const -> void*
		{ return PlatformTarget ? PlatformTarget->GetNativeWindowHandle() : nullptr; }

		auto IsValid() const -> bool
		{
			return GetNativeWindowHandle() != nullptr;
		}
	};

	// Windowed startup enables platform presentation before any window exists.
	enum class ERHIInitializationMode
	{
		Headless,
		Windowed
	};
}
