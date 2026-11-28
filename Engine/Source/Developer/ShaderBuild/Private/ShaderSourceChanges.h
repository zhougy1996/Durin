#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	// A missing batch means the OS could not account for every notification.
	class FShaderSourceChanges
	{
	public:
		FShaderSourceChanges();
		~FShaderSourceChanges();
		auto Take() -> std::optional<std::vector<std::string>>;
	private:
		struct FImpl;
		std::unique_ptr<FImpl> Impl;
	};
}
