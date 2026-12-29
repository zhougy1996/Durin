#include "Misc/PackageWriter.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include <cwctype>

namespace Durin
{
	namespace
	{
		auto Failure(UnifiedError::FErrorId Id, std::string Message = {}, EPackageWriteState State = EPackageWriteState::NotCommitted) -> FSavePackageResult
		{ return {.Error = UnifiedError::FError{Id, std::move(Message)}, .State = State}; }
		struct FFileAccessCount { uint32 Readers = 0; bool bWriter = false; };
		std::mutex FileAccessMutex;
		std::unordered_map<std::filesystem::path, FFileAccessCount> FileAccessCounts;
		struct FFileWrite
		{
			FFileReplacement Replacement;
			FFilePublicationStamp Expected;
			FFilePublicationStamp StagedStamp;
			FByteBuffer Bytes;
			bool bOwnsStage = false;
		};

		class FFilePackageWriteOperation final : public IPackageWriteOperation
		{
			std::vector<FFileWrite> Files;
			bool bStaged = false, bCommitted = false, bTerminal = false;
			FSavePackageResult Result;
			std::shared_ptr<FPackageFileAccess> Access;
			auto Cleanup() -> void
			{
				std::error_code Ec;
				for (auto& File : Files)
					if (std::exchange(File.bOwnsStage, false)) std::filesystem::remove(File.Replacement.Staged, Ec);
			}
			auto RecoveryFiles(FSavePackageResult& Out) const -> void
			{
				for (const auto& File : Files)
					if (File.Replacement.bBackedUp) Out.RecoveryFiles.push_back(File.Replacement.Backup);
			}
		public:
			explicit FFilePackageWriteOperation(std::vector<FPackageWriteFile> InFiles)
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
			~FFilePackageWriteOperation() override
			{
				if (bCommitted && !bTerminal) (void)Rollback();
				Cleanup();
			}
			auto Stage() -> FSavePackageResult override
			{
				if (bTerminal || bStaged || bCommitted)
				{
					if (Result.Error) return Result;
					return Failure(PackageWriteErrors::InvalidState, "Writer is no longer available for staging.");
				}
				auto Reject = [&](UnifiedError::FError Error) {
					bTerminal = true;
					Cleanup();
					Result.Error = std::move(Error);
					return Result;
				};
				std::unordered_set<FFilePath> Paths;
				for (auto& File : Files)
				{
					const auto& R = File.Replacement;
					if (R.Destination.empty() || !Paths.insert(R.Destination.lexically_normal()).second)
						return Reject(UnifiedError::FError{PackageWriteErrors::InvalidState, "Writer destinations must be nonempty and distinct."});
					if (R.Staged.empty()) continue;
					auto Saved = FFileHelper::SaveArrayToNewFile(File.Bytes, R.Staged);
					if (!Saved) return Reject(ToError(Saved.error()));
					File.bOwnsStage = true;
					std::optional<FFileSystemError> InspectionError;
					if (!FFilePublicationStamp::Inspect(R.Staged, File.StagedStamp, &InspectionError)
						|| !File.StagedStamp.Exists || File.StagedStamp.Size != File.Bytes.size())
					{
						return Reject(InspectionError ? ToError(*InspectionError)
							: UnifiedError::FError{PackageWriteErrors::CorruptFile, "Cannot verify staged package metadata."});
					}
					FByteBuffer{}.swap(File.Bytes);
				}
				bStaged = true;
				return {};
			}
			auto Commit() -> FSavePackageResult override
			{
				if (bTerminal || bCommitted) return Result;
				if (!bStaged) return Failure(PackageWriteErrors::InvalidState, "Writer has not staged its output.");
				std::vector<FFilePath> Paths;
				Paths.reserve(Files.size());
				for (const auto& File : Files) Paths.push_back(File.Replacement.Destination);
				Access = FPackageFileAccess::TryAcquire(Paths, true);
				if (!Access) return Failure(PackageWriteErrors::InvalidState, "Package output is in use.");
				auto Reject = [&](UnifiedError::FErrorId Error, const char* Message) {
					Access.reset();
					return Failure(Error, Message);
				};
				for (const auto& File : Files)
				{
					FFilePublicationStamp Current;
					std::optional<FFileSystemError> InspectionError;
					if (!FFilePublicationStamp::Inspect(File.Replacement.Destination, Current, &InspectionError))
					{ Access.reset(); return FSavePackageResult{.Error = ToError(*InspectionError)}; }
					if (Current != File.Expected)
						return Reject(PackageWriteErrors::StaleData, "Package destination changed while saving.");
					if (!File.Replacement.Staged.empty())
					{
						if (!FFilePublicationStamp::Inspect(File.Replacement.Staged, Current, &InspectionError))
						{ Access.reset(); return FSavePackageResult{.Error = ToError(*InspectionError)}; }
						if (Current != File.StagedStamp)
							return Reject(PackageWriteErrors::CorruptFile, "Staged package metadata changed.");
					}
				}
				for (auto& File : Files)
				{
					std::optional<FFileSystemError> Error;
					if (!File.Replacement.Publish(&Error))
					{
						auto Restored = Rollback();
						Result = {.Error = ToError(*Error), .State = Restored.State};
						if (Restored.Error)
						{
							Result.Error->PushContext("rollback domain", Restored.Error->GetDomain())
								.PushContext("rollback code", Restored.Error->GetCode());
							for (const auto& Context : Restored.Error->GetContexts())
								Result.Error->PushContext("rollback " + Context.Key, Context.Value);
						}
						Result.RecoveryFiles = std::move(Restored.RecoveryFiles);
						Result.AffectedFiles = std::move(Restored.AffectedFiles);
						return Result;
					}
					File.bOwnsStage = false;
				}
				bCommitted = true;
				return Result = {.State = EPackageWriteState::Committed};
			}
			auto Rollback() -> FSavePackageResult override
			{
				if (bTerminal) return Result;
				Result = {};
				for (auto It = Files.rbegin(); It != Files.rend(); ++It)
				{
					std::optional<FFileSystemError> Error;
					if (!It->Replacement.Rollback(&Error))
					{
						if (!Result.Error) Result.Error = ToError(*Error);
						else Result.Error->PushContext("additional file failure", Error->GetMessage());
						Result.State = EPackageWriteState::RecoveryRequired;
					}
				}
				RecoveryFiles(Result);
				bTerminal = true; bCommitted = false;
				Cleanup();
				Access.reset();
				return Result;
			}
			auto Finalize() -> FSavePackageResult override
			{
				if (bTerminal) return Result;
				if (!bCommitted) return Failure(PackageWriteErrors::InvalidState, "No committed output to finalize.");
				for (auto& File : Files)
				{
					std::optional<FFileSystemError> Error;
					if (!File.Replacement.Finalize(&Error))
					{
						if (!Result.Error) Result.Error = ToError(*Error);
						else Result.Error->PushContext("additional file failure", Error->GetMessage());
					}
				}
				RecoveryFiles(Result);
				bTerminal = true; bCommitted = false;
				Cleanup();
				Access.reset();
				return Result;
			}
		};
		class FFilePackageWriter final : public IPackageWriter
		{
			auto Begin(std::vector<FPackageWriteFile> Files) -> std::unique_ptr<IPackageWriteOperation> override
			{ return std::make_unique<FFilePackageWriteOperation>(std::move(Files)); }
		};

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
#if defined(_WIN32)
			auto Native = Normalized.native();
			std::ranges::transform(Native, Native.begin(), [](wchar_t C) { return static_cast<wchar_t>(std::towlower(C)); });
			Normalized = Native;
#endif
			if (!std::ranges::contains(Access->Paths, Normalized)) Access->Paths.push_back(std::move(Normalized));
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
	auto GetFilePackageWriter() -> std::shared_ptr<IPackageWriter>
	{
		static const auto Writer = std::make_shared<FFilePackageWriter>();
		return Writer;
	}
}
