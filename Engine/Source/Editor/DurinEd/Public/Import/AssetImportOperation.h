#pragma once
#include "CoreMinimal.h"
#include "DurinEdAPI.h"
#include "Import/AssetImportResults.h"
#include "DObject/StrongObjectPtr.h"

namespace Durin
{
	struct FAssetImportTaskAccess;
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
		virtual auto Advance(FAssetImportProgress& Progress, const std::atomic<bool>& bCanceled) -> std::optional<FCompletion> = 0;
	protected:
		// Game thread. Claims live only for the active submission.
		DURINED_API auto ClaimDestinations(std::unordered_set<FPackagePath> Paths) -> std::optional<FPackagePath>;
	private:
		friend struct FAssetImportTaskAccess;
		FAssetImportTaskAccess* Driver = nullptr;
		std::unordered_set<FPackagePath> Destinations;
	};
}
