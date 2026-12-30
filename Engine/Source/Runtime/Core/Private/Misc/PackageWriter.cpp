#include "Misc/PackageWriter.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Logging/LogMacros.h"
#include "Misc/Paths.h"

namespace Durin
{
	namespace
	{
		auto Failure(UnifiedError::FErrorId Id, std::string Message) -> FSavePackageResult
		{ return {.Error = UnifiedError::FError{Id, std::move(Message)}}; }
		struct FFileAccessCount { uint32 Readers = 0; bool bWriter = false; };
		std::mutex FileAccessMutex;
		std::unordered_map<std::filesystem::path, FFileAccessCount> FileAccessCounts;
	}

	struct FPackageFileTransaction::FFileWrite
	{
		FFileReplacement Replacement;
		FFilePublicationStamp Expected;
		FFilePublicationStamp StagedStamp;
		FByteBuffer Bytes;
		bool bOwnsStage = false;
	};

	FPackageFileTransaction::FPackageFileTransaction(std::vector<FPackageWriteFile> InFiles)
	{
		const auto Suffix = ".package-save-" + FGuid::NewGuid().ToString();
		Files.reserve(InFiles.size());
		for (auto& Input : InFiles)
		{
			auto& File = Files.emplace_back();
			File.Expected = Input.Expected;
			auto& R = File.Replacement;
			R.Destination = std::move(Input.Destination);
			R.Backup = R.Destination;
			R.Backup += Suffix + ".backup.tmp";
			if (Input.Contents)
			{
				R.Staged = R.Destination;
				R.Staged += Suffix + ".stage.tmp";
				File.Bytes = std::move(*Input.Contents);
			}
		}
	}

	FPackageFileTransaction::~FPackageFileTransaction()
	{
		std::error_code Ec;
		for (auto& File : Files)
			if (File.bOwnsStage) std::filesystem::remove(File.Replacement.Staged, Ec);
	}

	auto FPackageFileTransaction::Stage() -> FSavePackageResult
	{
		if (std::exchange(bStarted, true)) return Failure(PackageWriteErrors::InvalidState, "Already staged.");
		std::unordered_set<FFilePath> Paths;
		for (auto& File : Files)
		{
			const auto& R = File.Replacement;
			if (R.Destination.empty()) return Failure(PackageWriteErrors::InvalidState, "Writer destination is empty.");
			std::error_code Error;
			const auto Absolute = std::filesystem::absolute(R.Destination, Error);
			if (Error) return {.Error = ToError(FFileSystemError{"Cannot make writer destination absolute", Error})};
			if (!Paths.insert(FPaths::MakePathComparisonKey(Absolute.lexically_normal())).second)
				return Failure(PackageWriteErrors::InvalidState, "Writer destinations must be distinct.");
			if (R.Staged.empty()) continue;
			auto Saved = FFileHelper::SaveArrayToNewFile(File.Bytes, R.Staged);
			if (!Saved) return {.Error = ToError(Saved.error())};
			File.bOwnsStage = true;
			std::optional<FFileSystemError> InspectionError;
			if (!FFilePublicationStamp::Inspect(R.Staged, File.StagedStamp, &InspectionError)
				|| !File.StagedStamp.Exists || File.StagedStamp.Size != File.Bytes.size())
			{
				return {.Error = InspectionError ? ToError(*InspectionError)
					: UnifiedError::FError{PackageWriteErrors::CorruptFile, "Cannot verify staged package metadata."}};
			}
			FByteBuffer{}.swap(File.Bytes);
		}
		bStaged = true;
		return {};
	}

	auto FPackageFileTransaction::Commit() -> FSavePackageResult
	{
		if (!bStaged) return Failure(PackageWriteErrors::InvalidState, "Writer has not staged its output.");
		std::vector<FFilePath> Paths;
		Paths.reserve(Files.size());
		for (const auto& File : Files) Paths.push_back(File.Replacement.Destination);
		auto Access = FPackageFileAccess::TryAcquire(Paths, true);
		if (!Access) return Failure(PackageWriteErrors::InvalidState, "Package output is in use.");
		if (Access->GetPathCount() != Files.size())
			return Failure(PackageWriteErrors::InvalidState, "Multiple outputs resolve to the same destination.");
		for (const auto& File : Files)
		{
			FFilePublicationStamp Current;
			std::optional<FFileSystemError> InspectionError;
			if (!FFilePublicationStamp::Inspect(File.Replacement.Destination, Current, &InspectionError))
				return {.Error = ToError(*InspectionError)};
			if (Current != File.Expected)
				return Failure(PackageWriteErrors::StaleData, "Package destination changed while saving.");
			if (!File.Replacement.Staged.empty())
			{
				if (!FFilePublicationStamp::Inspect(File.Replacement.Staged, Current, &InspectionError))
					return {.Error = ToError(*InspectionError)};
				if (Current != File.StagedStamp)
					return Failure(PackageWriteErrors::CorruptFile, "Staged package metadata changed.");
			}
		}
		for (auto& File : Files)
		{
			std::optional<FFileSystemError> Error;
			if (!File.Replacement.Publish(&Error)) return Restore(ToError(*Error));
			File.bOwnsStage = false;
		}
		bStaged = false;
		FSavePackageResult Result{.State = EPackageWriteState::Committed};
		for (auto& File : Files)
		{
			std::optional<FFileSystemError> Error;
			if (!File.Replacement.Finalize(&Error))
			{
				Result.RecoveryFiles.push_back(File.Replacement.Backup);
				DURIN_WARN("Saved package but could not remove backup: {}", Error->GetMessage());
			}
		}
		return Result;
	}

	auto FPackageFileTransaction::Restore(UnifiedError::FError Error) -> FSavePackageResult
	{
		bStaged = false;
		FSavePackageResult Result{.Error = std::move(Error)};
		for (auto It = Files.rbegin(); It != Files.rend(); ++It)
		{
			std::optional<FFileSystemError> Failure;
			if (It->Replacement.Rollback(&Failure)) continue;
			Result.State = EPackageWriteState::RecoveryRequired;
			Result.Error->PushContext("rollback", Failure->GetMessage());
			Result.AffectedFiles.push_back(It->Replacement.Destination);
			if (It->Replacement.bBackedUp) Result.RecoveryFiles.push_back(It->Replacement.Backup);
		}
		return Result;
	}

	auto FPackageFileAccess::TryAcquire(std::span<const std::filesystem::path> InPaths, bool bInWrite)
		-> std::shared_ptr<FPackageFileAccess>
	{
		auto Access = std::shared_ptr<FPackageFileAccess>(new FPackageFileAccess());
		for (const auto& Path : InPaths)
		{
			if (Path.empty()) return {};
			std::error_code Ec;
			const auto Absolute = std::filesystem::absolute(Path, Ec);
			if (Ec) return {};
			auto Normalized = std::filesystem::weakly_canonical(Absolute, Ec);
			if (Ec) return {};
			// Hard-linked outputs cannot be represented by one canonical path key.
			// Reject them rather than admitting aliases under independent locks.
			if (std::filesystem::exists(Normalized, Ec)
				&& std::filesystem::hard_link_count(Normalized, Ec) > 1) return {};
			if (Ec) return {};
			auto Key = FPaths::MakePathComparisonKey(Normalized);
			if (!std::ranges::contains(Access->Paths, Key)) Access->Paths.push_back(std::move(Key));
		}
		std::lock_guard Lock(FileAccessMutex);
		for (const auto& Path : Access->Paths)
		{
			const auto It = FileAccessCounts.find(Path);
			if (It != FileAccessCounts.end() && (It->second.bWriter || (bInWrite && It->second.Readers)))
			{
				Access->Paths.clear();
				return {};
			}
		}
		Access->bWrite = bInWrite;
		for (const auto& Path : Access->Paths)
		{
			auto& Count = FileAccessCounts[Path];
			if (bInWrite) Count.bWriter = true; else ++Count.Readers;
		}
		Access->bAcquired = true;
		return Access;
	}
	FPackageFileAccess::~FPackageFileAccess()
	{
		if (!bAcquired || Paths.empty()) return;
		std::lock_guard Lock(FileAccessMutex);
		for (const auto& Path : Paths)
		{
			auto It = FileAccessCounts.find(Path);
			if (It == FileAccessCounts.end()) continue;
			if (bWrite) It->second.bWriter = false; else --It->second.Readers;
			if (!It->second.bWriter && !It->second.Readers) FileAccessCounts.erase(It);
		}
	}
}
