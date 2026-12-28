#pragma once

#include "CoreMinimal.h"
#include "Asset/PackageResource.h"
#include "Misc/PackageWriter.h"

namespace Durin::AssetPrivate
{
	inline constexpr size_t PackageValidationScratchBytes = 64 * 1024;

	// Only a successful segment and field validation can create this registration.
	// Its lease bridges worker validation and owner-thread publication.
	class FValidatedLoosePackage
	{
	public:
		static auto Prepare(const std::filesystem::path& PackagePath,
			const FPackageBulkSegmentSummary& Summary, std::span<const FPackageBulkDataEntry> Entries)
			-> std::expected<FValidatedLoosePackage, FPackageResourceRegistrationError>;
		auto Register(FPackageResourceManager& Manager, std::string LogicalPackageId,
			bool bAllowReplacement, FPackageResourceHandle* Created = nullptr) const
			-> FPackageResourceRegistrationResult;

		static auto Withdraw(FPackageResourceManager& Manager, const std::string& Id,
			const FPackageResourceHandle& Created) -> void;

	private:
		FValidatedLoosePackage() = default;
		std::shared_ptr<FPackageFileAccess> Access;
		std::filesystem::path SegmentPath;
		FPackageBulkSegmentSummary Summary;
	};
}
