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
	// Exclusive per-save state. Drain Stage before any other call or destruction.
	class CORE_API IPackageWriteOperation
	{
	public:
		virtual ~IPackageWriteOperation() = default;
		// Staging publishes no content.
		virtual auto Stage() -> FSavePackageResult = 0;
		virtual auto Commit() -> FSavePackageResult = 0;
		virtual auto Finalize() -> FSavePackageResult = 0;
		virtual auto Rollback() -> FSavePackageResult = 0;
	};
	// Reusable configuration; Begin returns isolated operation state. No scheduler,
	// object, package-format or registry knowledge belongs in this boundary.
	class CORE_API IPackageWriter
	{
	public:
		virtual ~IPackageWriter() = default;
		virtual auto Begin(std::vector<FPackageWriteFile> Files)
			-> std::unique_ptr<IPackageWriteOperation> = 0;
	};
	CORE_API auto GetFilePackageWriter() -> std::shared_ptr<IPackageWriter>;
}
