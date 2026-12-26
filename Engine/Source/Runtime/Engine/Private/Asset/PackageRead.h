#pragma once

#include "CoreMinimal.h"
#include "DObject/AssetPath.h"
#include "DObject/StrongObjectPtr.h"
#include "Misc/PackageWriter.h"
#include "Misc/UnifiedError.h"
#include "Threading/ThreadEvent.h"

namespace Durin
{
	// One physical read. Only active roots own the result and its file lease.
	struct FPackageRead
	{
		std::string PhysicalPath;
		std::shared_ptr<FPackageFileAccess> Access;
		FByteBuffer Bytes;
		uint64 BulkBytes = 0;
		std::expected<void, UnifiedError::FError> Result;
		FThreadEvent Done;
		std::atomic_bool Canceled = false;

		FPackageRead(const FPackagePath& Path, std::string File, uint64 MaximumBytes, bool bBlocking);
		~FPackageRead();
	private:
		auto Read(const FPackagePath& Path, uint64 MaximumBytes) -> std::expected<void, UnifiedError::FError>;
	};

	class FPackageLoadInputs
	{
	public:
		FPackageLoadInputs();
		auto Prefetch(const FPackagePath& Root) -> void;
		auto IsReady() const -> bool;
		auto Cancel() -> void;
		auto Wait() const -> void;
		auto Get(const FPackagePath& Path) -> std::expected<const FPackageRead*, UnifiedError::FError>;

	private:
		friend class FAssetLoadRequestService;
		uint64 CatalogRevision;
		bool bBlocking = false;
		std::unordered_map<FPackagePath, std::shared_ptr<FPackageRead>> Reads;
		std::vector<TStrongObjectPtr<DObject>> ResidentDependencyPins;
		auto FindOrStart(const FPackagePath& Path, const std::string& PhysicalPath, uint64 MaximumBytes)
			-> std::shared_ptr<FPackageRead>;
	};
}
