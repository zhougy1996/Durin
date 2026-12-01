#pragma once
#include "CoreMinimal.h"
#include "DurinEdAPI.h"
#include "Import/AssetImportResults.h"
#include "DObject/StrongObjectPtr.h"

namespace Durin
{
	class IAsyncAssetImportResult
	{
	public:
		// A blocking task wait cannot drive a different owner past its next editor tick.
		DURINED_API static auto IsInBlockingWait() -> bool;
		DURINED_API IAsyncAssetImportResult();
		auto GetImportResult() const -> std::shared_ptr<FImportResult> { return Status; }
		virtual ~IAsyncAssetImportResult() = default;
		using FOnComplete = std::function<void(FAssetImportReport, std::vector<TStrongObjectPtr<DObject>>)>;
		// Owner-thread step. Call OnComplete once on the final step, before returning.
		// The driver publishes both values after Advance returns. Do not retain the callback.
		virtual auto Advance(const FOnComplete& OnComplete) -> void = 0;
		auto Cancel() -> void { Status->Cancel(); }
	protected:
		const std::shared_ptr<FImportResult> Status;
		auto MutableProgress() -> FAssetImportProgress& { return Status->Progress; }
	};
}
