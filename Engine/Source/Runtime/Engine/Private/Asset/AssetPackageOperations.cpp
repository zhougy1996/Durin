#include "AssetLiveLoadGuard.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "Asset/Load.h"
#include "Asset/RegistryOperations.h"
#include "AssetRuntimeStateInternal.h"
#include "AssetMutationRegistryInternal.h"
#include "AssetPackageInspectionInternal.h"
#include "AssetRegistry/RegistryResult.h"
#include "Asset/PackageSerialization.h"
#include "AssetPackageCodec.h"
#include "AssetPackageLinker.h"
#include "AssetPackageSaveInternal.h"
#include "Asset/PackageVersionPolicy.h"
#include "Asset/PackageResource.h"
#include "DObject/DefaultDeltaPlan.h"

#include "CoreGlobals.h"
#include "DObject/Package.h"
#include "Misc/FileHelper.h"
#include "DObject/PackagePersistence.h"
#include "Misc/FileTime.h"
#include "Misc/MountPaths.h"
#include "Threading/RunnableThread.h"
#include "Threading/Task.h"
#include "Misc/Guid.h"

namespace Durin
{
	namespace { thread_local const Testing::FPackageSaveFault* ActiveSaveFault = nullptr; }
	Testing::FScopedPackageSaveFault::FScopedPackageSaveFault(FPackageSaveFault InFault)
		: Fault(std::move(InFault)), Previous(ActiveSaveFault)
	{
		check(IsInGameThread());
		ActiveSaveFault = &Fault;
	}
	Testing::FScopedPackageSaveFault::~FScopedPackageSaveFault()
	{
		check(IsInGameThread());
		ActiveSaveFault = Previous;
	}
	auto Testing::CapturePackageSaveFault() -> FPackageSaveFault
	{
		check(IsInGameThread());
		return ActiveSaveFault ? *ActiveSaveFault : FPackageSaveFault{};
	}

	using AssetPrivate::LoadPackageBulkBytes;
	using AssetPrivate::FPreparedPackageSave;
	using AssetPrivate::BuildSavedAssetMetadata;
	using AssetPrivate::CommitPreparedPackageSave;

	namespace
	{
		auto Error(Durin::UnifiedError::FErrorId Id, std::string Message) -> std::expected<void, Durin::UnifiedError::FError> { return std::unexpected(Durin::UnifiedError::FError{Id, std::move(Message)}); }
		auto WriteFailure(UnifiedError::FErrorId Code, std::string Message) -> FSavePackageResult { return {.Error = UnifiedError::FError{Code, std::move(Message)}}; }

		auto GetPhysicalPath(const FPackagePath& Path) -> std::string
		{
			const FAssetRuntimeConfiguration& Context =
				FAssetRuntimeState::Get().GetRuntimeConfiguration();
			if (Context.IsCooked())
			{
				std::filesystem::path CookedPath;
				if (!ResolveCookedPackagePath(
					Context.GetCookRoot(), Path.GetView(), CookedPath)) return {};
				return CookedPath.generic_string();
			}
			const auto Resolved =
				FMountPaths::ResolveAssetPath(Path.GetView(), EMountPathExistence::AllowMissing);
			if (!Resolved)
				DURIN_WARN_CATEGORY(
					"AssetSystem", "Failed to resolve asset path {}: {}", Path.ToString(), (Resolved ? std::string{} : Durin::ToString(Resolved.error())));
			return Resolved ? Resolved->PhysicalPath.generic_string() + ".dasset" : std::string{};
		}

	}

	auto AssetPrivate::EncodeAssetPackageClosure(DPackage* Package,
		FAssetPackageEncodedClosure& OutClosure,
		const FAssetPackageCaptureOptions& Options) -> ObjectPackage::FPackageWriterResult
	{
		const auto* Codec = FindAssetPackageWriter(OrdinaryAssetPackageWriterVersion);
		if (!Codec)
			return {.Failure = ObjectPackage::EPackageWriterFailure::InvalidInput,
				.Reason = ObjectPackage::EPackageWriterReason::UnsupportedVersion,
				.Message = "The ordinary asset package writer is unavailable."};
		ObjectPackage::FLinkerTables Linker;
		if (auto Capture = CaptureLivePackageLinker(Package, Options, Linker, Codec->FormatVersion); !Capture)
		{
			const auto& Error = Capture.error();
			return {.Failure = ObjectPackage::EPackageWriterFailure::InvalidInput,
				.Reason = Error.ArchiveCode == EArchiveFailureCode::UnsupportedVersion
					? ObjectPackage::EPackageWriterReason::UnsupportedVersion : ObjectPackage::EPackageWriterReason::None,
				.Cause = ToError(Error)};
		}
		return Codec->Write(Linker, OutClosure);
	}

	auto SerializeAssetPackageBytes(
		DPackage* Package,
		FByteBuffer& OutBytes,
		const FAssetPackageSerializationOptions& Options) -> ObjectPackage::FPackageWriterResult
	{
		AssetPrivate::FAssetPackageEncodedClosure Closure;
		auto Result = AssetPrivate::EncodeAssetPackageClosure(Package, Closure, {Options});
		if (Result) OutBytes = std::move(Closure.PackageBytes);
		return Result;
	}

	auto SerializeAssetPackageClosure(
		DPackage* Package,
		FByteBuffer& OutBytes,
		FByteBuffer& OutBulkBytes,
		const FAssetPackageSerializationOptions& Options) -> ObjectPackage::FPackageWriterResult
	{
		AssetPrivate::FAssetPackageEncodedClosure Closure;
		auto Result = AssetPrivate::EncodeAssetPackageClosure(Package, Closure, {Options});
		if (!Result) return Result;
		OutBytes = std::move(Closure.PackageBytes);
		OutBulkBytes = std::move(Closure.BulkBytes);
		return {};
	}

	namespace
	{
		auto BeginAssetWrite(const std::filesystem::path& Destination, FByteBuffer Bytes, FByteBuffer Bulk,
			const FFilePublicationStamp& MainStamp, const FFilePublicationStamp& BulkStamp)
			-> std::unique_ptr<IPackageWriteOperation>
		{
			// Each writer owns only its transaction's siblings; abandoned files from
			// earlier saves neither participate in recovery nor reserve these paths.
			const auto Suffix = ".save-" + FGuid::NewGuid().ToString();
			auto Companion = Destination; Companion.replace_extension(".dbulk");
			const auto MainPrefix = Destination.string() + Suffix;
			const auto BulkPrefix = Companion.string() + Suffix;
			std::vector<FPackageWriteFile> Files;
			Files.push_back({{Companion, Bulk.empty() ? std::filesystem::path{} : std::filesystem::path{BulkPrefix + ".stage.tmp"},
				BulkPrefix + ".backup.tmp"}, BulkStamp, std::move(Bulk)});
			Files.push_back({{Destination, MainPrefix + ".stage.tmp", MainPrefix + ".backup.tmp"}, MainStamp, std::move(Bytes)});
			return GetFilePackageWriter()->Begin(std::move(Files));
		}
		auto EncodeAssetSave(DPackage* Package, const FPackagePath& Path, const FAssetPackageSaveArgs& Args,
			const std::filesystem::path& Destination, AssetPrivate::FAssetPackageEncodedClosure& Closure,
			std::vector<FObjectKey>& DiskExports, FAssetPackageHeader& Header) -> FSavePackageResult
		{
			const auto* Codec = AssetPrivate::FindAssetPackageWriter(OrdinaryAssetPackageWriterVersion);
			if (!Codec) return WriteFailure({"PackageEncoding", "UnsupportedVersion"}, "The ordinary asset package writer is unavailable.");
			ObjectPackage::FLinkerTables Linker;
			const AssetPrivate::FAssetPackageCaptureOptions Capture{.Serialization = {.Mode = Args.Mode}, .OutExports = &DiskExports};
			if (auto Captured = AssetPrivate::CaptureLivePackageLinker(Package, Capture, Linker, Codec->FormatVersion); !Captured)
				return {.Error = ToError(Captured.error())};
			if (auto Result = Codec->Write(Linker, Closure); !Result)
				return {.Error = ObjectPackage::ToError(Result)};
			// The codec validates the closure. Capture its canonical header once;
			// publication never rebuilds metadata from mutable live objects.
			const AssetPrivate::FAssetPackageReadContext Context{
				.PackageBytes = Closure.PackageBytes, .BulkBytes = Closure.BulkBytes,
				.PackagePath = Path, .PhysicalPackageBytes = Closure.PackageBytes.size()};
			if (auto Result = Codec->ReadHeader(Context, Header); !Result) return {.Error = std::move(Result.error())};
			if (Package->GetPackagePathIdentity() != Header.PackagePath
				|| GetPhysicalPath(Header.PackagePath) != Destination.generic_string())
				return WriteFailure(AssetLoadErrors::StaleData, "Package or destination changed during capture.");
			return {};
		}
		// Snapshot by value: callers may pass the package's mutable identity member.
		auto PreparePackageSave(DPackage* Package, const FPackagePath Path,
			const FAssetPackageSaveArgs& Args, FPreparedPackageSave& Out) -> FSavePackageResult
		{
			if (auto Result = AssetPrivate::ValidatePackageSaveAdmission(Path); !Result) return Result;
			if (!Package->IsFullyLoaded())
				return WriteFailure(AssetLoadErrors::InUse, "Load the complete package before saving its exports.");
			FPreparedPackageSave Prepared;
			Prepared.Package = Package;
			for (DObject* Asset : Package->GetTopLevelAssets()) Prepared.Exports.emplace_back(Asset);
			Prepared.Destination = GetPhysicalPath(Path);
			if (Prepared.Destination.empty()) return WriteFailure(AssetLoadErrors::InvalidPath, "Cannot resolve package destination.");
			auto ReadAccess = FPackageFileAccess::TryReadPackage(Prepared.Destination);
			if (!ReadAccess) return WriteFailure(AssetLoadErrors::InUse, "Package output is being written.");
			auto Companion = Prepared.Destination; Companion.replace_extension(".dbulk");
			FFilePublicationStamp MainStamp, BulkStamp;
			std::optional<FFileSystemError> InspectionError;
			if (!FFilePublicationStamp::Inspect(Prepared.Destination, MainStamp, &InspectionError)
				|| !FFilePublicationStamp::Inspect(Companion, BulkStamp, &InspectionError))
				return {.Error = ToError(*InspectionError)};
			AssetPrivate::FAssetPackageEncodedClosure Closure;
			Prepared.bClearDirtyOnCommit = !Args.bKeepDirty;
			if (auto Result = EncodeAssetSave(Package, Path, Args, Prepared.Destination, Closure, Prepared.DiskExports, Prepared.Header); !Result) return Result;
			Prepared.MainDigest = FXxHash128::HashBuffer(Closure.PackageBytes);
			Prepared.Write = BeginAssetWrite(Prepared.Destination, std::move(Closure.PackageBytes), std::move(Closure.BulkBytes),
				MainStamp, BulkStamp);
			Out = std::move(Prepared);
			return {};
		}

		using FSaveParticipants = std::unordered_map<FPackagePath, std::optional<FPackageData>>;
		auto SaveParticipantsChanged(const FSaveParticipants& Participants, const FPackagePath& Path) -> bool
		{
			return std::ranges::any_of(Participants, [&](const auto& Entry) {
				const auto Current = FindPackageExact(Entry.first).Data;
				// The saved package remains an exact participant. Dependencies only need
				// stable identities and reference routing, not unchanged content metadata.
				if (Entry.first == Path) return Current != Entry.second;
				if (IsAssetRegistryProjectionFenced(Entry.first)) return true;
				if (Current.has_value() != Entry.second.has_value()) return true;
				if (!Current) return false;
				return Current->PhysicalPath != Entry.second->PhysicalPath
					|| !std::ranges::is_permutation(Current->TopLevelAssets, Entry.second->TopLevelAssets);
			});
		}
	}

	auto SavePackageAsync(DPackage* Package, const FAssetPackageSaveArgs& Args) -> Tasks::TTask<FSavePackageResult>
	{
		auto Reject = [](UnifiedError::FError Error) {
			return Tasks::MakeCompletedTask(FSavePackageResult{.Error = std::move(Error)});
		};
		if (auto Ready = PackageSavePrivate::CheckAsyncAdmission(); !Ready) return Tasks::MakeCompletedTask(std::move(Ready));
		if (!FAssetRuntimeState::Get().IsAcceptingRequests())
			return Reject(UnifiedError::FError{AssetWriteErrors::StaleData, "Asset saves are not accepting asynchronous work."});
		if (!Package || !Package->IsAssetPackage() || Package->IsGraphPrivate())
			return Reject(UnifiedError::FError{AssetWriteErrors::InvalidData, "Async save requires a loaded asset package."});
		if (auto Guard = AssetPrivate::FAssetLiveLoadGuard::Check("save", ""); !Guard) return Reject(std::move(Guard.error()));
		if (FAssetRuntimeState::Get().GetRuntimeConfiguration().IsCooked())
			return Reject(UnifiedError::FError{AssetWriteErrors::ReadOnlyMode, "Cooked packages cannot be saved."});
		const auto Path = Package->GetPackagePathIdentity();
		if (FindResidentPackage(Path) != Package)
			return Reject(UnifiedError::FError{AssetWriteErrors::StaleData, "Package destination is unavailable."});
		if (auto Ready = AssetPrivate::ValidatePackageSaveAdmission(Path); !Ready) return Tasks::MakeCompletedTask(std::move(Ready));
		if (!Package->IsFullyLoaded()) return Reject(UnifiedError::FError{AssetLoadErrors::InUse, "Load the complete package before saving its exports."});
		struct FAssetPublication
		{
			FAssetPackageHeader Header;
			std::filesystem::path Destination;
			FSaveParticipants Participants;
			AssetPrivate::FPackageSaveCommitContext Commit;
			FAssetRegistryPublication Expected;
			bool bRestoreDirtyOnFailure = false;
		};
		auto State = std::make_shared<FAssetPublication>();
		State->Destination = GetPhysicalPath(Path);
		if (State->Destination.empty()) return Reject(UnifiedError::FError{AssetLoadErrors::InvalidPath, "Cannot resolve package destination."});
		State->Commit.Fault = Testing::CapturePackageSaveFault();
		FSavePackageContext Context;
		Context.Options.Destination = State->Destination;
		Context.Options.bKeepDirty = true; // The asset save acknowledges this snapshot at submission.
		FStagedPackageSavePolicy Policy;
		Policy.Encode = [Package, Path, Args, State](FByteBuffer& Bytes, FByteBuffer& Bulk, std::vector<FObjectKey>& Exports)
			-> FSavePackageResult {
			AssetPrivate::FAssetPackageEncodedClosure Closure;
			if (auto Result = EncodeAssetSave(Package, Path, Args, State->Destination, Closure, Exports, State->Header); !Result) return Result;
			Bytes = std::move(Closure.PackageBytes);
			Bulk = std::move(Closure.BulkBytes);
			State->Participants.emplace(Path, FindPackageExact(Path).Data);
			for (const auto& Dependency : State->Header.Dependencies)
				State->Participants.emplace(Dependency, FindPackageExact(Dependency).Data);
			return {};
		};
		if (!Args.bKeepDirty)
		{
			Policy.OnSubmitted = [Package, State] {
				State->bRestoreDirtyOnFailure = Package->IsDirty();
				Package->ClearDirty();
			};
		}
		Policy.BeforeCommit = [Package, Path, State]() -> FSavePackageResult {
			if (FindResidentPackage(Path) != Package || Package->GetPackagePathIdentity() != Path
				|| SaveParticipantsChanged(State->Participants, Path) || GetPhysicalPath(Path) != State->Destination.generic_string())
				return WriteFailure(AssetWriteErrors::StaleData, "Asset or destination changed while saving; retry the current version.");
			State->Expected = CaptureAssetRegistryPublication();
			return AssetPrivate::ValidateAssetCommit(Package, State->Header, State->Commit);
		};
		return Context.SaveAsync(Package, std::move(Policy), [Package, State](FStagedPackageSaveResult Result) {
			auto& Outcome = Result.Write;
			if (Result.Stamp.Exists)
				AssetPrivate::PublishSavedPackage(Package, State->Header, State->Destination,
					State->Commit, State->Expected, Result.Stamp, Outcome);
			if (State->bRestoreDirtyOnFailure && !IsPackageSaveCommitted(Outcome)) Package->SetDirtyFlag(true);
			return std::move(Outcome);
		});
	}

	auto SavePackages(
		std::span<DPackage* const> Packages,
		const FAssetPackageSaveArgs& Args) -> FAssetBatchSaveResult
	{
		return FAssetRuntimeState::Get().GetMutationCoordinator().SavePackages(Packages, Args);
	}

	auto FAssetMutationCoordinator::SavePackages(
		std::span<DPackage* const> Packages, const FAssetPackageSaveArgs& Args) -> FAssetBatchSaveResult
	{
		FAssetBatchSaveResult Batch;
		auto Fail = [&](FSavePackageResult Result, const FPackagePath& Path = {}) {
			Batch.FailedPackage = Path;
			Batch.Result = std::move(Result);
			return std::move(Batch);
		};
		if (auto Guard = AssetPrivate::FAssetLiveLoadGuard::Check("save", ""); !Guard) return Fail(FSavePackageResult{.Error = Guard.error()});
		if (Packages.empty()) return Fail(WriteFailure(AssetWriteErrors::InvalidData, "A save batch must contain at least one package."));
		if (RuntimeConfiguration.IsCooked()) return Fail(WriteFailure(AssetWriteErrors::ReadOnlyMode, "Cooked packages cannot be saved."));
		const auto Fault = Testing::CapturePackageSaveFault();
		const std::vector<DPackage*> Ordered(Packages.begin(), Packages.end());
		std::unordered_set<FPackagePath> Paths;
		for (size_t Index = 0; Index < Ordered.size(); ++Index)
		{
			DPackage* Package = Ordered[Index];
			FPackagePath Path;
			if (!Package || !Package->IsAssetPackage() || Package->IsGraphPrivate()
				|| !FPackagePath::TryCreate(Package->GetPackagePath(), Path))
				return Fail(WriteFailure(AssetWriteErrors::InvalidData, "The save batch contains an invalid package."));
			if (!Paths.insert(Path).second) return Fail(WriteFailure(AssetWriteErrors::AlreadyExists, "The save batch contains a duplicate package."), Path);
			const auto Expected = CaptureAssetRegistryPublication();

			FPreparedPackageSave Staged;
			if (auto Result = PreparePackageSave(Package, Path, Args, Staged); !Result) return Fail(std::move(Result), Path);
			if (auto Stage = Staged.Write->Stage(); !Stage)
				return Fail(std::move(Stage), Path);
			Batch.Result = CommitPreparedPackageSave(Staged, {.Fault = Fault, .PackageIndex = Index}, Expected);
			if (!Batch.Result)
			{
				Batch.FailedPackage = Path;
				return Batch;
			}
			Batch.SavedPackages.push_back(Path);
		}
		return Batch;
	}

	auto AdmitAssetPackageToCatalog(const FPackagePath& Path) -> std::expected<void, UnifiedError::FError>
	{
		return FAssetRuntimeState::Get().GetMutationCoordinator().AdmitAssetPackageToCatalog(Path);
	}

	auto FAssetMutationCoordinator::AdmitAssetPackageToCatalog(
		const FPackagePath& Path) -> std::expected<void, UnifiedError::FError>
	{
		if (auto Guard = AssetPrivate::FAssetLiveLoadGuard::Check("mutation", ""); !Guard) return std::unexpected(Guard.error());
		if (!Path.IsValid())
			return Error(AssetWriteErrors::InvalidPath, "The asset admission path is invalid.");
		if (Durin::FindPackageExact(Path) || FindResidentPackage(Path))
			return Error(AssetWriteErrors::AlreadyExists,
				"The asset admission path is already occupied.");
		const std::string PhysicalPath = GetPhysicalPath(Path);
		if (PhysicalPath.empty())
			return Error(AssetWriteErrors::InvalidPath,
				"The asset admission path is outside mounted package content.");
		FAssetPackageHeader Header;
		if (FAssetRegistryResult Result = ReadAssetPackageHeader(
			PhysicalPath, Path, Header); !Result)
			return std::unexpected(Durin::ToError(Result));
		auto ReadAccess = FPackageFileAccess::TryReadPackage(std::filesystem::path(PhysicalPath));
		if (!ReadAccess) return Error(AssetWriteErrors::InUse, "Package output is being written.");
		auto Loaded = FFileHelper::LoadFileToArray(PhysicalPath);
		if (!Loaded) return std::unexpected(ToError(Loaded.error()));
		FByteBuffer Bytes = std::move(*Loaded);
		FByteBuffer BulkBytes;
		if (auto Result = LoadPackageBulkBytes(PhysicalPath, BulkBytes); !Result)
			return std::unexpected(Result.error());
		if (auto Result = ValidateAssetPackageBytes(Bytes, Path, BulkBytes); !Result)
			return std::unexpected(Result.error());
		std::error_code ErrorCode;
		const auto LastWriteTime = std::filesystem::last_write_time(
			PhysicalPath, ErrorCode);
		if (ErrorCode)
			return Error(AssetWriteErrors::IoError,
				"The asset package timestamp could not be read for admission.");
		const uintmax_t FileSize = std::filesystem::file_size(
			PhysicalPath, ErrorCode);
		if (ErrorCode)
			return Error(AssetWriteErrors::IoError,
				"The asset package size could not be read for admission.");
		const auto Expected = CaptureAssetRegistryPublication();
		if (!Expected.bReferenceIndexComplete || !Expected.ReferenceErrors.empty())
			return Error(AssetWriteErrors::StaleData, "Asset metadata cannot publish while the reference index is incomplete.");
		if (auto Published = AssetsSaved({
			BuildSavedAssetMetadata(Header, PhysicalPath, FileSize, LastWriteTime)}, Expected); !Published)
			return std::unexpected(Durin::ToError(Published));
		return {};
	}


	auto FAssetMutationCoordinator::SavePackage(DPackage* Package, const FAssetPackageSaveArgs& Args) -> FSavePackageResult
	{
		if (auto Guard = AssetPrivate::FAssetLiveLoadGuard::Check("mutation", ""); !Guard) return {.Error = Guard.error()};
		if (auto Admission = FAssetRuntimeState::Get().CheckRequestAdmission(); !Admission)
			return {.Error = Admission.error()};
		if (RuntimeConfiguration.IsCooked()) return WriteFailure(AssetWriteErrors::ReadOnlyMode, "Cooked packages cannot be saved.");
		if (!Package || !Package->IsAssetPackage() || Package->IsGraphPrivate())
			return WriteFailure(AssetWriteErrors::InvalidData, "A live persistent package is required.");
		const auto Expected = CaptureAssetRegistryPublication();
		FPreparedPackageSave Prepared;
		if (auto Result = PreparePackageSave(Package, Package->GetPackagePathIdentity(), Args, Prepared); !Result) return Result;
		if (auto Stage = Prepared.Write->Stage(); !Stage)
			return Stage;
		return CommitPreparedPackageSave(Prepared, {.Fault = Testing::CapturePackageSaveFault()}, Expected);
	}

}
