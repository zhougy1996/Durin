#pragma once
#include "CoreMinimal.h"
#include "Import/AssetImportResults.h"
#include "DObject/StrongObjectPtr.h"

namespace Durin
{
	class IAssetImportOperation
	{
	public:
		virtual ~IAssetImportOperation() = default;
		struct FCompletion
		{
			FAssetImportReport Report;
			std::vector<TStrongObjectPtr<DObject>> Objects;
		};
		// Only pending work returns nullopt. Workers may read bCanceled until the operation ends.
		virtual auto Advance(FAssetImportProgress& Progress, const std::atomic<bool>& bCanceled,
			bool bBlockingWait) -> std::optional<FCompletion> = 0;
	};
}
