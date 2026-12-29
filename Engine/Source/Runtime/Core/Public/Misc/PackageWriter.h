#pragma once

#include "Misc/CoreStd.h"
#include "Misc/PackageFilePath.h"
#include "Misc/CoreTypes.h"
#include "Containers/ContainersFwd.h"
#include "Misc/FilePublication.h"
#include "Misc/SavePackageResult.h"

namespace Durin
{
	// Process-local physical file admission. Tokens may cross threads and never
	// block: a conflicting closure is rejected atomically, without partial ownership.
	class CORE_API FPackageFileAccess
	{
	public:
		~FPackageFileAccess();
		static auto TryAcquire(std::span<const std::filesystem::path> Paths, bool bWrite)
			-> std::shared_ptr<FPackageFileAccess>;
		auto GetPathCount() const -> size_t { return Paths.size(); }
		static auto TryReadPackage(const std::filesystem::path& Main) -> std::shared_ptr<FPackageFileAccess>
		{
			auto Bulk = PackageFiles::Bulk(Main);
			const std::array Paths{Main, Bulk};
			return TryAcquire(Paths, false);
		}
	private:
		FPackageFileAccess() = default;
		std::vector<std::filesystem::path> Paths;
		bool bWrite = false;
		bool bAcquired = false;
	};
	namespace PackageWriteErrors
	{
		inline constexpr UnifiedError::FErrorId IoError{"PackageWrite", "IoError"};
		inline constexpr UnifiedError::FErrorId StaleData{"PackageWrite", "StaleData"};
		inline constexpr UnifiedError::FErrorId CorruptFile{"PackageWrite", "CorruptFile"};
		inline constexpr UnifiedError::FErrorId InvalidState{"PackageWrite", "InvalidState"};
	}
	struct FPackageWriteFile
	{
		FFilePath Destination;
		FFilePublicationStamp Expected;
		// nullopt removes the destination. An engaged, empty buffer writes a zero-byte file.
		std::optional<FByteBuffer> Contents;
	};
	// Stage on a worker or inline, then commit once on the owning thread.
	// Commit releases file access and completes recovery or cleanup before returning.
	class FPackageFileTransaction
	{
	public:
		CORE_API explicit FPackageFileTransaction(std::vector<FPackageWriteFile> Files);
		CORE_API ~FPackageFileTransaction();
		FPackageFileTransaction(const FPackageFileTransaction&) = delete;
		auto operator=(const FPackageFileTransaction&) -> FPackageFileTransaction& = delete;
		CORE_API auto Stage() -> FSavePackageResult;
		CORE_API auto Commit() -> FSavePackageResult;

	private:
		struct FFileWrite;
		std::vector<FFileWrite> Files;
		bool bStarted = false, bStaged = false;
		auto Restore(UnifiedError::FError Error) -> FSavePackageResult;
	};
}
