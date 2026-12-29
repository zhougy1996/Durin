#pragma once

#include "CoreMinimal.h"
#include "DObject/PackagePersistence.h"

namespace Durin
{
	struct FCommittedPackage
	{
		ObjectPackage::FPackageMetadata Metadata;
		FFilePublicationStamp Stamp;
	};

	// Optional per-save policy. All callbacks run on GameThread. Publication
	// receives the verified revision even if releasing a backup failed.
	class IPackageSavePolicy
	{
	public:
		virtual ~IPackageSavePolicy() = default;
		virtual auto ValidateMetadata(const ObjectPackage::FPackageMetadata& Metadata) -> FSavePackageResult = 0;
		virtual auto ValidateDestination(const ObjectPackage::FPackageMetadata& Metadata,
			const std::filesystem::path& Destination) -> FSavePackageResult = 0;
		virtual auto Publish(DPackage* Package, const std::filesystem::path& Destination,
			FCommittedPackage&& Revision) -> void = 0;
	};
}
