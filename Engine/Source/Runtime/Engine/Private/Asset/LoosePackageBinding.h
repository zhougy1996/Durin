#pragma once

#include "CoreMinimal.h"
#include "Asset/PackageResource.h"
#include "Misc/PackageWriter.h"

namespace Durin::AssetPrivate
{
	// Holds the read lease through publication. The descriptors are checked,
	// but only field consumers or an explicit audit verify payload bytes.
	class FLoosePackageBinding
	{
	public:
		static auto Prepare(const std::filesystem::path& PackagePath,
			const FPackageBulkSegmentSummary& Summary, std::span<const FPackageBulkDataEntry> Entries,
			std::shared_ptr<FPackageFileAccess> Access)
			-> std::expected<FLoosePackageBinding, FPackageResourceRegistrationError>;
		auto Register(FPackageResourceManager& Manager, std::string LogicalPackageId,
			bool bAllowReplacement, FPackageResourceHandle* Created = nullptr) const
			-> FPackageResourceRegistrationResult;

		static auto Withdraw(FPackageResourceManager& Manager, const std::string& Id,
			const FPackageResourceHandle& Created) -> void;

	private:
		FLoosePackageBinding() = default;
		std::shared_ptr<FPackageFileAccess> Access;
		std::filesystem::path SegmentPath;
		FPackageBulkSegmentSummary Summary;
	};
}
