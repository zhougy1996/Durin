#pragma once

#include "CoreMinimal.h"
#include "Shader/IShaderBuildModule.h"

namespace Durin
{
	// An incomplete batch means the OS could not account for every notification.
	class FShaderSourceChanges
	{
	public:
		FShaderSourceChanges();
		~FShaderSourceChanges();
		auto Take() -> FShaderSourceChangeBatch;
	private:
		struct FImpl;
		std::unique_ptr<FImpl> Impl;
	};
}
