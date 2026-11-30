#pragma once
#include "CoreMinimal.h"
#include "DObject/StrongObjectPtr.h"

namespace Durin
{
	class IAsyncAssetImportResult
	{
	public:
		virtual ~IAsyncAssetImportResult() = default;
		// Advance on the game thread. A ready result transfers ownership, including an empty result.
		virtual auto Poll() -> std::optional<std::vector<TStrongObjectPtr<DObject>>> = 0;
		virtual auto Cancel() -> void = 0;
	};
}
