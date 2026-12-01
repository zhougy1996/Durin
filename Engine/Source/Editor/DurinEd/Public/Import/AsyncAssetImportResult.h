#pragma once
#include "CoreMinimal.h"
#include "DurinEdAPI.h"
#include "DObject/StrongObjectPtr.h"

namespace Durin
{
	class IAsyncAssetImportResult
	{
	public:
		// A blocking task wait cannot drive a different owner past its next editor tick.
		DURINED_API static auto IsInBlockingWait() -> bool;
		virtual ~IAsyncAssetImportResult() = default;
		// Called by the task driver on the game thread. True means outputs are ready to transfer.
		virtual auto Advance() -> bool = 0;
		virtual auto TakeImportedObjects() -> std::vector<TStrongObjectPtr<DObject>> = 0;
		virtual auto Cancel() -> void = 0;
	};
}
