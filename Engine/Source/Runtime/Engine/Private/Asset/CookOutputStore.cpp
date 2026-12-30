#include "CookOutputInternal.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/StringHelper.h"
#include "DObject/PackageFileSummary.h"
namespace Durin
{
	using namespace AssetPrivate;
	auto FormatCookPublishError(const FCookPublishResult& Result) -> std::string
	{
		switch (Result.Error)
		{
		case ECookPublishError::None: return {};
		case ECookPublishError::Root: if (Result.RootCause) return FormatCookOutputRootError(*Result.RootCause); break;
		case ECookPublishError::Path: if (Result.PathCause) return FormatCookedPathError(*Result.PathCause); break;
		case ECookPublishError::Manifest: if (Result.ManifestCause) return FormatCookManifestError(*Result.ManifestCause); break;
		case ECookPublishError::State: if (Result.StateCause) return FormatCookStateError(*Result.StateCause); break;
		case ECookPublishError::Operation: if (Result.OperationCause) return FormatCookPublishOperationError(*Result.OperationCause); break;
		case ECookPublishError::Validation: if (Result.ValidationCause) return FormatCookPublishValidationError(*Result.ValidationCause); break;
		case ECookPublishError::Unspecified: break;
		}
		return "Cook publication failed.";
	}

	auto FormatCookPublishValidationError(const FCookPublishValidationFailure& Failure) -> std::string
	{
		switch (Failure.Error)
		{
		case ECookPublishValidationError::Request: return "CookOutputStoreInvalidRequest: output root or target is invalid.";
		case ECookPublishValidationError::Plan: return "CookOutputStoreInvalidPlan: save plans are invalid, duplicated, or unsorted: " + Failure.Path;
		case ECookPublishValidationError::PackageIdentity: return "CookOutputStoreInvalidPackageIdentity: " + Failure.Path;
		case ECookPublishValidationError::AuxiliaryOutput: return "CookOutputStoreInvalidAuxiliaryOutput: " + Failure.Path;
		case ECookPublishValidationError::ReusedOutput: return "CookOutputStoreChangedReusedOutput: " + Failure.Path;
		}
		return {};
	}

	auto FormatCookPublishOperationError(const FCookPublishOperationFailure& Failure) -> std::string
	{
		std::string_view Code;
		switch (Failure.Error)
		{
		case ECookPublishOperationError::CreateRoot: Code = "CookOutputStoreCreateRootFailed"; break;
		case ECookPublishOperationError::WriterLock: Code = "CookCompetingWriter"; break;
		case ECookPublishOperationError::CreateTransaction: Code = "CookTransactionCreateFailed"; break;
		case ECookPublishOperationError::CancelledStaging: Code = "CookCancelledDuringStaging"; break;
		case ECookPublishOperationError::CancelledCommit: Code = "CookCancelledDuringCommit"; break;
		case ECookPublishOperationError::StageWrite: Code = "CookStageWriteFailed"; break;
		case ECookPublishOperationError::StageValidation: Code = "CookStageValidationFailed"; break;
		case ECookPublishOperationError::CommitDirectory: Code = "CookCommitCreateDirectoryFailed"; break;
		case ECookPublishOperationError::CommitBackup: Code = "CookCommitBackupFailed"; break;
		case ECookPublishOperationError::CommitReplace: Code = "CookCommitReplaceFailed"; break;
		}
		return std::format("{}: {}{}", Code, Failure.Path.generic_string(),
			Failure.SystemError ? ": " + Failure.SystemError.message() : std::string{});
	}

	namespace
	{
		auto IsCancelled(const FCookCancellationCheck& Check) -> bool { return Check && Check(); }

		struct FOutputRecord
		{
			ECookManifestEntryKind Kind = ECookManifestEntryKind::CookedPackage;
			std::string RelativePath;
			std::optional<FByteView> Bytes;
			uint64 Size = 0;
			FXxHash128 Digest;
			ECookOperationStage Stage = ECookOperationStage::StagePackage;
			ECookOperationStage CommitStage = ECookOperationStage::CommitPackage;
			bool bReuse = false;
		};

		class FLocalLooseCookOutputStore final : public ICookOutputStore
		{
		public:
			FLocalLooseCookOutputStore(std::filesystem::path InRoot, ECookTargetPlatform InPlatform, ECookTargetProfile InProfile)
				: Root(std::move(InRoot).lexically_normal())
				, Platform(InPlatform)
				, Profile(InProfile)
			{
			}

			auto Publish(std::span<const FCookSavePlan> Plans,
				std::span<const FCookAuxiliaryOutput> AuxiliaryOutputs,
				const FCookState& State,
				FCookRunResult& InOutResult,
				const FCookCancellationCheck& Cancellation) -> FCookPublishResult override
			{
				FCookPublishResult Failure;
				bool bCancelled = false;
				if (PublishInternal(Plans, AuxiliaryOutputs, State, InOutResult,
					Cancellation, bCancelled, Failure))
					return {.Status = ECookPublishStatus::Succeeded, .Error = ECookPublishError::None};
				Failure.Status = bCancelled ? ECookPublishStatus::Cancelled : ECookPublishStatus::Failed;
				return Failure;
			}

		private:
			auto PublishInternal(std::span<const FCookSavePlan> Plans,
				std::span<const FCookAuxiliaryOutput> AuxiliaryOutputs,
				const FCookState& State,
				FCookRunResult& InOutResult,
				const FCookCancellationCheck& Cancellation,
				bool& bOutCancelled, FCookPublishResult& Failure) -> bool
			{
				bOutCancelled = false;
				auto RejectOperation = [&](ECookPublishOperationError Error, ECookOperationStage Stage,
					const std::filesystem::path& Path, std::error_code SystemError = {}) -> bool {
					Failure.OperationCause = FCookPublishOperationFailure{Error, Stage, Path, SystemError};
					Failure.Error = ECookPublishError::Operation;
					return false;
				};
				auto RejectValidation = [&](ECookPublishValidationError Error, std::string_view Path = {}, uint64 Index = 0) -> bool {
					Failure.ValidationCause = FCookPublishValidationFailure{Error, Root, std::string(Path), Index, State.TargetPlatform, State.TargetProfile};
					Failure.Error = ECookPublishError::Validation;
					return false;
				};
				const auto CommitStart = std::chrono::steady_clock::now();
				if (Root.empty() || !Root.is_absolute()
					|| State.TargetPlatform != Platform || State.TargetProfile != Profile)
					return RejectValidation(ECookPublishValidationError::Request);
				if (const auto Validated = ValidateCookOutputRoot(Root); !Validated)
				{
					Failure.RootCause = std::make_shared<FCookOutputRootResult>(Validated);
					Failure.Error = ECookPublishError::Root;
					return false;
				}
				for (size_t Index = 0; Index < Plans.size(); ++Index)
				{
					const FCookSavePlan& Plan = Plans[Index];
					const auto& Path = Plan.GetPackagePath();
					// Captures are sealed after WritePackage. Check the envelope without rebuilding linker tables.
					if (const auto* Capture = std::get_if<FCookCapturedPackage>(&Plan.GetSource()))
					{
						ObjectPackage::FPackageFileSummary Summary;
						if (!Summary.Read(Capture->PackageBytes, Plan.GetPackageFileSize()) || !Summary.bCooked
							|| !Summary.VerifySavedHash(Capture->PackageBytes)
							|| PackageExtension(Summary.PackageFlags) != Plan.GetExtension()
							|| Summary.BulkDataSize != Plan.GetSegmentFileSize()
							|| (Summary.BulkDataSize && Summary.BulkDataHash != Plan.GetSegmentDigest()))
							return RejectValidation(ECookPublishValidationError::Plan, Path.ToString(), Index);
					}
					std::filesystem::path PackagePath;
					FCookedPathResult PathResult;
					if (Plan.GetTargetPlatform() != Platform || Plan.GetTargetProfile() != Profile
						|| Plan.GetPackageFileSize() == 0
						|| !Path.IsValid()
						|| !(PathResult = ResolveCookedPackagePath(
							Root, Path.GetView(), Plan.GetExtension(), PackagePath
						))
						|| (Index && !(Plans[Index - 1].GetPackagePath() < Path)))
					{
						Failure.VirtualPath = Plan.GetPackagePath().ToString();
						if (!PathResult) Failure.PathCause = PathResult;
						if (!PathResult) { Failure.Error = ECookPublishError::Path; return false; }
						return RejectValidation(ECookPublishValidationError::Plan, Plan.GetPackagePath().ToString(), Index);
					}
				}
				for (size_t Index = 0; Index < AuxiliaryOutputs.size(); ++Index)
				{
					const FCookAuxiliaryOutput& Output = AuxiliaryOutputs[Index];
					const std::filesystem::path Relative(Output.RelativePath);
					if ((Output.Kind != ECookManifestEntryKind::ShaderLibrary && Output.Kind != ECookManifestEntryKind::PluginSnapshot
						&& Output.Kind != ECookManifestEntryKind::RegistryIndex)
						|| ((Output.Kind == ECookManifestEntryKind::RegistryIndex) != (Output.RelativePath == CookRegistryFilename))
						|| Output.RelativePath.empty() || Relative.is_absolute()
						|| Relative.lexically_normal() != Relative
						|| Relative.native().starts_with(std::filesystem::path("..").native())
						|| Output.Bytes.empty()
						|| FXxHash128::HashBuffer(Output.Bytes) != Output.Digest
						|| (Index && !(AuxiliaryOutputs[Index - 1].RelativePath < Output.RelativePath)))
						return RejectValidation(ECookPublishValidationError::AuxiliaryOutput, Output.RelativePath, Index);
				}
				if (std::ranges::count(AuxiliaryOutputs, ECookManifestEntryKind::RegistryIndex, &FCookAuxiliaryOutput::Kind) != 1)
					return RejectValidation(ECookPublishValidationError::AuxiliaryOutput, CookRegistryFilename);
				std::error_code ErrorCode;
				std::filesystem::create_directories(Root, ErrorCode);
				if (ErrorCode) return RejectOperation(ECookPublishOperationError::CreateRoot, ECookOperationStage::Prepare, Root, ErrorCode);

				const std::filesystem::path LockPath = Root / ".durin-cook-writer";
				if (!std::filesystem::create_directory(LockPath, ErrorCode))
					return RejectOperation(ECookPublishOperationError::WriterLock, ECookOperationStage::WriterLock, LockPath, ErrorCode);
				struct FLockCleanup
				{
					std::filesystem::path Path;
					~FLockCleanup()
					{
						std::error_code Error;
						std::filesystem::remove(Path, Error);
					}
				} LockCleanup{LockPath};

				const std::filesystem::path TransactionRoot = Root / std::format(".durin-cook-transaction-{}", FGuid::NewGuid().ToString());
				const std::filesystem::path StagedRoot = TransactionRoot / "staged";
				const std::filesystem::path BackupRoot = TransactionRoot / "backup";
				if (!std::filesystem::create_directory(TransactionRoot, ErrorCode))
					return RejectOperation(ECookPublishOperationError::CreateTransaction, ECookOperationStage::Prepare, TransactionRoot, ErrorCode);
				struct FTransactionCleanup
				{
					std::filesystem::path Path;
					~FTransactionCleanup()
					{
						std::error_code Error;
						std::filesystem::remove_all(Path, Error);
					}
				} TransactionCleanup{TransactionRoot};

				FCookManifest PreviousManifest;
				auto PreviousManifestBytes = FFileHelper::LoadFileToArray(Root / "CookManifest.bin", {.MaximumBytes = MaximumManifestBytes});
				const bool bHasPreviousManifest = PreviousManifestBytes
					&& DecodeCookManifest(*PreviousManifestBytes, PreviousManifest)
					&& PreviousManifest.Layout == ECookLayout::Workspace;
				if (!bHasPreviousManifest && (std::filesystem::exists(Root / "CookManifest.bin", ErrorCode) || ErrorCode))
				{
					Failure.RootCause = std::make_shared<FCookOutputRootResult>(FCookOutputRootResult{
						.Error = ECookOutputRootError::IncompatibleManifest, .OutputRoot = Root});
					Failure.Error = ECookPublishError::Root;
					return false;
				}

				// On a case-insensitive volume, retiring an old spelling could unlink
				// the newly committed file. Reject that rename before staging.
				std::unordered_map<std::string, std::string_view> PriorPaths;
				for (const auto& Entry : PreviousManifest.Entries)
					PriorPaths.emplace(StringUtils::FoldAscii(Entry.RelativePath), Entry.RelativePath);

				std::vector<std::filesystem::path> RetiredPackages;
				std::vector<FOutputRecord> Outputs;
				FCookManifest Manifest{Platform, Profile};
				for (const FCookSavePlan& Plan : Plans)
				{
					const auto* Capture = std::get_if<FCookCapturedPackage>(&Plan.GetSource());
					const auto Relative = RelativePackagePath(Plan.GetPackagePath().GetView(), Plan.GetExtension());
					const auto Prior = PriorPaths.find(StringUtils::FoldAscii(Relative));
					if (Prior != PriorPaths.end() && Prior->second != Relative)
						return RejectValidation(ECookPublishValidationError::PackageIdentity, Plan.GetPackagePath().ToString());
					const auto Alternate = PackageFiles::Alternate(Relative);
					if (std::filesystem::exists(Root / Alternate, ErrorCode))
					{
						const auto* Old = bHasPreviousManifest ? FindCookManifestEntry(PreviousManifest, Alternate.generic_string()) : nullptr;
						if (!Old || Old->Kind != ECookManifestEntryKind::CookedPackage
							|| !ValidateCookOutputFile(Root / Alternate, Old->FileSize, {Old->HashLow, Old->HashHigh})
							|| std::filesystem::exists(Root / Relative, ErrorCode))
							return RejectValidation(ECookPublishValidationError::PackageIdentity, Plan.GetPackagePath().ToString());
						RetiredPackages.push_back(Alternate);
					}
					if (ErrorCode) return RejectOperation(ECookPublishOperationError::CommitBackup,
						ECookOperationStage::Prepare, Root / Relative, ErrorCode);
					Outputs.push_back({ECookManifestEntryKind::CookedPackage, Relative,
						Capture ? std::optional<FByteView>{Capture->PackageBytes} : std::nullopt,
						Plan.GetPackageFileSize(), Plan.GetPackageDigest(), ECookOperationStage::StagePackage, ECookOperationStage::CommitPackage});
					if (Plan.GetSegmentFileSize() == 0) continue;
					Outputs.push_back({ECookManifestEntryKind::PackageBulk,
						RelativeSegmentPath(Plan.GetPackagePath().GetView()),
						Capture ? std::optional<FByteView>{Capture->BulkBytes} : std::nullopt,
						Plan.GetSegmentFileSize(), Plan.GetSegmentDigest(), ECookOperationStage::StageSegment, ECookOperationStage::CommitSegment});
				}
				for (const auto& Auxiliary : AuxiliaryOutputs)
					Outputs.push_back({Auxiliary.Kind, Auxiliary.RelativePath, FByteView(Auxiliary.Bytes),
						Auxiliary.Bytes.size(), Auxiliary.Digest, ECookOperationStage::StageAuxiliary, ECookOperationStage::CommitAuxiliary});
				for (const auto& Output : Outputs)
					Manifest.Entries.push_back({Output.Kind, Output.RelativePath, Output.Size,
						Output.Digest.HashLow, Output.Digest.HashHigh});

				std::ranges::stable_sort(Outputs, [](const FOutputRecord& Left, const FOutputRecord& Right) {
					if (Left.CommitStage != Right.CommitStage)
						return Left.CommitStage < Right.CommitStage;
					return Left.RelativePath < Right.RelativePath;
				});
				FByteBuffer ManifestBytes;
				FByteBuffer StateBytes;
				if (const auto Encoded = EncodeCookManifest(Manifest, ManifestBytes); !Encoded)
				{
					Failure.ManifestCause = Encoded;
					Failure.Error = ECookPublishError::Manifest;
					return false;
				}
				const FXxHash128 ManifestDigest = FXxHash128::HashBuffer(ManifestBytes);
				if (const auto Encoded = EncodeCookState(State, ManifestDigest, StateBytes); !Encoded)
				{
					Failure.StateCause = Encoded;
					Failure.Error = ECookPublishError::State;
					return false;
				}

				auto StageBytes = [&](std::string_view Relative,
									  FByteView Bytes, ECookOperationStage Stage) -> bool {
					if (IsCancelled(Cancellation))
					{
						bOutCancelled = true;
						return RejectOperation(ECookPublishOperationError::CancelledStaging, Stage, Root / Relative);
					}
					const std::filesystem::path Staged = StagedRoot / Relative;
					// Let the destination volume decide whether two spellings alias.
					if (std::filesystem::exists(Staged, ErrorCode) || ErrorCode)
						return RejectValidation(ECookPublishValidationError::PackageIdentity, Relative);
					if (auto Saved = FFileHelper::SaveArrayToFile(Bytes, Staged); !Saved)
						return RejectOperation(ECookPublishOperationError::StageWrite, Stage, Staged, Saved.error().NativeError);
					std::error_code ReadError;
					if (!VisitCookOutputFile(Staged, Bytes.size(), [&] {
							bOutCancelled = IsCancelled(Cancellation);
							return !bOutCancelled;
						}, [&](uint64 Offset, FByteView Chunk) {
							return std::ranges::equal(Chunk, Bytes.subspan(Offset, Chunk.size()));
						}, ReadError))
						return RejectOperation(bOutCancelled ? ECookPublishOperationError::CancelledStaging
							: ECookPublishOperationError::StageValidation, Stage, Staged, ReadError);
					return true;
				};

				for (size_t Index = 0; Index < Outputs.size(); ++Index)
				{
					FOutputRecord& Output = Outputs[Index];
					const bool bReference = !Output.Bytes;
					Output.bReuse = bHasPreviousManifest && PreviousManifest.TargetPlatform == Platform
						&& PreviousManifest.TargetProfile == Profile
						&& MatchesCookManifestOutput(PreviousManifest, Output.RelativePath, Output.Kind, Output.Size, Output.Digest)
						&& ValidateCookOutputFile(Root / Output.RelativePath, Output.Size, Output.Digest,
							[&] { return !IsCancelled(Cancellation); });
					if (IsCancelled(Cancellation)) {
						bOutCancelled = true;
						return RejectOperation(ECookPublishOperationError::CancelledStaging, Output.Stage, Root / Output.RelativePath);
					}
					if (bReference && !Output.bReuse)
						return RejectValidation(ECookPublishValidationError::ReusedOutput, Output.RelativePath, Index);
					if (!Output.bReuse && !StageBytes(Output.RelativePath, *Output.Bytes, Output.Stage)) return false;
				}
				// A staged file must never shadow a reused or retired name. Probe the
				// transaction tree before any live rename, including bulk and auxiliary files.
				const bool HasStagedFiles = !std::ranges::all_of(Outputs, &FOutputRecord::bReuse);
				std::unordered_map<std::string_view, const FOutputRecord*> Current;
				for (const auto& Output : Outputs) Current.emplace(Output.RelativePath, &Output);
				std::vector<std::filesystem::path> Obsolete;
				for (const auto& Entry : PreviousManifest.Entries)
				{
					const auto Match = Current.find(Entry.RelativePath);
					if (Match != Current.end() && !Match->second->bReuse) continue;
					if (HasStagedFiles && (std::filesystem::exists(StagedRoot / Entry.RelativePath, ErrorCode) || ErrorCode))
						return RejectValidation(ECookPublishValidationError::PackageIdentity, Entry.RelativePath);
					if (Match == Current.end()) Obsolete.push_back(Root / Entry.RelativePath);
				}
				const FXxHash128 StateDigest = FXxHash128::HashBuffer(StateBytes);
				const bool bReuseState = ValidateCookOutputFile(
					Root / CookLayout::State, StateBytes.size(), StateDigest
				);
				const bool bReuseManifest = ValidateCookOutputFile(
					Root / "CookManifest.bin", ManifestBytes.size(), ManifestDigest
				);
				if (!bReuseState && !StageBytes(CookLayout::State, StateBytes, ECookOperationStage::CommitState)) return false;
				if (!bReuseManifest && !StageBytes("CookManifest.bin", ManifestBytes, ECookOperationStage::CommitManifest)) return false;

				struct FCommitted
				{
					std::filesystem::path Destination;
					std::filesystem::path Backup;
					bool bHadBackup = false;
				};
				std::vector<FCommitted> Committed;
				auto Rollback = [&]() {
					const auto Start = std::chrono::steady_clock::now();
					for (auto It = Committed.rbegin(); It != Committed.rend(); ++It)
					{
						std::filesystem::remove(It->Destination, ErrorCode);
						if (It->bHadBackup)
							std::filesystem::rename(It->Backup, It->Destination, ErrorCode);
					}
					InOutResult.RollbackTimeNanoseconds += std::chrono::duration_cast<
															   std::chrono::nanoseconds>(std::chrono::steady_clock::now() - Start)
															   .count();
				};
				auto CommitFile = [&](std::string_view Relative,
									  ECookOperationStage Stage) -> bool {
					if (IsCancelled(Cancellation))
					{
						bOutCancelled = true;
						return RejectOperation(ECookPublishOperationError::CancelledCommit, Stage, Root / Relative);
					}
					const std::filesystem::path Destination = Root / Relative;
					const std::filesystem::path Staged = StagedRoot / Relative;
					const std::filesystem::path Backup = BackupRoot / Relative;
					std::filesystem::create_directories(Destination.parent_path(), ErrorCode);
					if (ErrorCode) return RejectOperation(ECookPublishOperationError::CommitDirectory, Stage, Destination.parent_path(), ErrorCode);
					const bool bExists = std::filesystem::exists(Destination, ErrorCode) && !ErrorCode;
					if (bExists)
					{
						std::filesystem::create_directories(Backup.parent_path(), ErrorCode);
						std::filesystem::rename(Destination, Backup, ErrorCode);
						if (ErrorCode) return RejectOperation(ECookPublishOperationError::CommitBackup, Stage, Destination, ErrorCode);
					}
					Committed.push_back({Destination, Backup, bExists});
					std::filesystem::rename(Staged, Destination, ErrorCode);
					if (ErrorCode) return RejectOperation(ECookPublishOperationError::CommitReplace, Stage, Destination, ErrorCode);
					return true;
				};

				// Move a prior manifest-owned alternate into the same rollback transaction.
				for (const auto& Relative : RetiredPackages)
				{
					const auto Backup = BackupRoot / Relative;
					std::filesystem::create_directories(Backup.parent_path(), ErrorCode);
					if (!ErrorCode) std::filesystem::rename(Root / Relative, Backup, ErrorCode);
					if (ErrorCode)
					{
						const auto Cause = ErrorCode;
						Rollback();
						return RejectOperation(ECookPublishOperationError::CommitBackup, ECookOperationStage::CommitPackage, Root / Relative, Cause);
					}
					Committed.push_back({Root / Relative, Backup, true});
				}
				for (const FOutputRecord& Output : Outputs)
					if (!Output.bReuse && !CommitFile(Output.RelativePath, Output.CommitStage))
					{
						Rollback();
						return false;
					}
				if (!bReuseState && !CommitFile(CookLayout::State, ECookOperationStage::CommitState))
				{
					Rollback();
					return false;
				}
				if (!bReuseManifest && !CommitFile("CookManifest.bin", ECookOperationStage::CommitManifest))
				{
					Rollback();
					return false;
				}

				for (const auto& Candidate : Obsolete)
					std::filesystem::remove(Candidate, ErrorCode);
				InOutResult.CommitTimeNanoseconds += std::chrono::duration_cast<
														 std::chrono::nanoseconds>(std::chrono::steady_clock::now() - CommitStart)
														 .count();
				return true;
			}

			std::filesystem::path Root;
			ECookTargetPlatform Platform = ECookTargetPlatform::Invalid;
			ECookTargetProfile Profile = ECookTargetProfile::Invalid;
		};
	}

	auto CreateLocalLooseCookOutputStore(std::filesystem::path OutputRoot, ECookTargetPlatform TargetPlatform, ECookTargetProfile TargetProfile)
		-> std::unique_ptr<ICookOutputStore>
	{
		return std::make_unique<FLocalLooseCookOutputStore>(
			std::move(OutputRoot), TargetPlatform, TargetProfile
		);
	}

}
