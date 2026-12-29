#include "AssetTools/AssetCompanionOwnership.h"
#include "Misc/PackageFilePath.h"
#include "AssetDeletionInternal.h"
#include "AssetRegistry/PackageHeader.h"

#include "HAL/PlatformFile.h"

namespace Durin
{
	namespace AssetToolsPrivate
	{
		auto InspectAssetCompanionFiles(
			const FPackageData& Data,
			std::vector<std::filesystem::path>& OutFiles) -> std::optional<UnifiedError::FError>
		{
			OutFiles.clear();
			// Ownership is a package metadata fact, not a payload-integrity check.
			// Read current bounded front matter so external edits cannot hide behind
			// a stale catalog entry; the reader also checks the physical bulk extent.
			FAssetPackageHeader Header;
			const FAssetRegistryResult HeaderResult = ReadAssetPackageHeader(
				Data.PhysicalPath, Data.PackagePath, Header);
			if (!HeaderResult) return Durin::ToError(HeaderResult);
			if (Header.BulkSegmentExtent != 0)
			{
				std::filesystem::path BulkPath =
					std::filesystem::absolute(Data.PhysicalPath).lexically_normal();
				BulkPath.replace_extension(PackageFiles::BulkExtension);
				OutFiles.push_back(std::move(BulkPath));
			}
			return {};
		}

		auto InspectPotentialCompanionOwner(const FPackageData& Data, bool& OwnsBulk)
			-> std::optional<UnifiedError::FError>
		{
			OwnsBulk = false;
			std::error_code Error;
			const auto Status = std::filesystem::symlink_status(Data.PhysicalPath, Error);
			if (Status.type() == std::filesystem::file_type::not_found
				&& (!Error || Error == std::errc::no_such_file_or_directory || Error == std::errc::not_a_directory))
				return {};
			if (!Error && !std::filesystem::is_regular_file(Status))
				Error = std::make_error_code(std::errc::invalid_argument);
			if (Error)
				return ToError(FFileSystemError{"Failed to inspect " + Data.PhysicalPath, Error})
					.PushContext("companion owner", Data.PackagePath.ToString());
			std::vector<std::filesystem::path> Files;
			if (auto Failure = InspectAssetCompanionFiles(Data, Files))
			{
				Failure->PushContext("companion owner", Data.PackagePath.ToString());
				return Failure;
			}
			OwnsBulk = !Files.empty();
			return {};
		}
	}

	auto QueryAssetCompanionOwnership(
		const std::filesystem::path& PhysicalPath,
		FAssetCompanionOwnership& OutOwnership) -> std::optional<UnifiedError::FError>
	{
		OutOwnership = {};
		const std::filesystem::path Candidate =
			std::filesystem::absolute(PhysicalPath).lexically_normal();
		for (const auto& [Path, Data] : CaptureCompanionCandidates(std::span{&Candidate, 1}).Assets)
		{
			bool OwnsBulk;
			if (auto Error = AssetToolsPrivate::InspectPotentialCompanionOwner(Data, OwnsBulk)) return Error;
			if (OwnsBulk) OutOwnership.Owners.push_back(Path);
		}
		std::ranges::sort(
			OutOwnership.Owners,
			[](const FPackagePath& A, const FPackagePath& B) {
				return A.GetView() < B.GetView();
			});
		OutOwnership.State = OutOwnership.Owners.empty()
			? EAssetCompanionOwnershipState::Unclaimed
			: OutOwnership.Owners.size() == 1
			? EAssetCompanionOwnershipState::Owned
			: EAssetCompanionOwnershipState::Ambiguous;
		return {};
	}
}
