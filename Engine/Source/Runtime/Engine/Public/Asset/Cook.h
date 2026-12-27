#pragma once

#include "CoreMinimal.h"
#include "Misc/UnifiedError.h"
#include "Misc/PackageFilePath.h"
#include "Serialization/SharedByteBuffer.h"
#include "Asset/CookInputResult.h"
#include "Asset/AssetBuildTaskContext.h"
#include "Asset/AssetWriteErrors.h"


#include "EngineAPI.h"
#include "Asset/CookedAsset.h"
#include "Asset/PackageSerialization.h"
#include "Asset/CookDependencies.h"
#include "AssetRegistry/References.h"
#include "Asset/BulkData.h"
#include "DObject/DObjectFwd.h"
#include "DObject/AssetPath.h"
#include "DObject/PackageLinker.h"
#include "HAL/PlatformFile.h"
#include "Plugins/PluginCook.h"

namespace Durin
{
	namespace Testing { struct FCookPlanFixture; }
	struct FCookOutputRootResult;
	struct FCookPublishResult;
	struct FCookCaptureResult;
	struct FProjectGameSettingsResult;

	struct FObjectPathError;
	enum class ECookManifestEntryKind : uint8
	{
		CookedPackage = 1,
		PackageBulk = 3,
		ShaderLibrary = 4,
		PluginSnapshot = 5,
		RegistryIndex = 6,
	};

	struct FCookManifestEntry
	{
		ECookManifestEntryKind Kind = ECookManifestEntryKind::CookedPackage;
		std::string RelativePath;
		uint64 FileSize = 0;
		uint64 HashLow = 0;
		uint64 HashHigh = 0;

		auto operator==(const FCookManifestEntry&) const -> bool = default;
	};

	struct FCookManifest
	{
		ECookTargetPlatform TargetPlatform = ECookTargetPlatform::Invalid;
		ECookTargetProfile TargetProfile = ECookTargetProfile::Invalid;
		std::vector<FCookManifestEntry> Entries;
		ECookLayout Layout = ECookLayout::Workspace;
	};

	enum class ECookManifestError : uint8
	{
		None, Canceled, Target, EntryCount, Entry, RecordLimit, Encoding, Truncated,
		Header, Checksum, Record, PathTruncated, TrailingBytes
	};
	struct FCookManifestResult
	{
		ECookManifestError Error = ECookManifestError::None;
		std::string RelativePath;
		uint64 Offset = 0;
		uint64 Actual = 0;
		uint64 Expected = 0;
		uint64 EntryIndex = 0;
		ECookTargetPlatform TargetPlatform = ECookTargetPlatform::Invalid;
		ECookTargetProfile TargetProfile = ECookTargetProfile::Invalid;
		explicit operator bool() const { return Error == ECookManifestError::None; }
	};
	ENGINE_API auto FormatCookManifestError(const FCookManifestResult& Result) -> std::string;

	ENGINE_API auto EncodeCookManifest(
		const FCookManifest& Manifest,
		FByteBuffer& OutBytes
	) -> FCookManifestResult;
	ENGINE_API auto DecodeCookManifest(
		FByteView Bytes,
		FCookManifest& OutManifest
	) -> FCookManifestResult;

	// Stable machine-readable terminal and per-package outcomes for project Cook.
	enum class ECookPackageStatus : uint8
	{
		CookHit,
		Captured,
		Omitted,
	};

	enum class ECookRunStatus : uint8
	{
		Succeeded,
		Failed,
		Cancelled,
	};

	enum class ECookIncrementalPolicy : uint8
	{
		Enabled,
		Disabled,
	};

	enum class ECookOperationStage : uint8
	{
		Discovery,
		Load,
		Prepare,
		Capture,
		StageSegment,
		StagePackage,
		StageAuxiliary,
		CommitSegment,
		CommitPackage,
		CommitAuxiliary,
		CommitState,
		CommitManifest,
		WriterLock,
	};

	ENGINE_API auto CookPackageStatusName(ECookPackageStatus Status)
		-> std::string_view;
	ENGINE_API auto CookRunStatusName(ECookRunStatus Status) -> std::string_view;
	ENGINE_API auto CookOperationStageName(ECookOperationStage Stage)
		-> std::string_view;

	struct FCookCapturedPackage
	{
		FByteBuffer PackageBytes;
		FByteBuffer BulkBytes;
		std::map<FXxHash128, FByteBuffer> MaterialShaderCode;

		auto operator==(const FCookCapturedPackage&) const -> bool = default;
	};

	// Verified again under the writer lock. Front matter is only needed to build the index.
	struct FCookPublishedReference
	{
		uint64 PackageFileSize = 0;
		uint64 SegmentFileSize = 0;
		FByteBuffer FrontMatter;

		auto operator==(const FCookPublishedReference&) const -> bool = default;
	};

	// Detached non-package output committed by the same manifest-last transaction.
	struct FCookAuxiliaryOutput
	{
		ECookManifestEntryKind Kind = ECookManifestEntryKind::ShaderLibrary;
		std::string RelativePath;
		FByteBuffer Bytes;
		FXxHash128 Digest;
	};

	using FCookCancellationCheck = std::function<bool()>;

	class FCookSavePlan
	{
		friend class FCookCoordinator;
		friend class FCookContext;
		friend struct Testing::FCookPlanFixture;
		friend ENGINE_API auto BuildCookedRegistryIndex(std::span<FCookSavePlan>, const FCookCancellationCheck&)
			-> std::expected<FCookAuxiliaryOutput, std::string>;

		FCookSavePlan() = default;
		FPackagePath PackagePath;
		std::variant<FCookCapturedPackage, FCookPublishedReference> Source;
		FXxHash128 PackageDigest;
		FXxHash128 SegmentDigest;
		ECookTargetPlatform TargetPlatform = ECookTargetPlatform::Invalid;
		ECookTargetProfile TargetProfile = ECookTargetProfile::Invalid;
		EPackageExtension Extension = EPackageExtension::Asset;

	public:
		auto GetPackagePath() const -> const FPackagePath& { return PackagePath; }
		auto GetSource() const -> const auto& { return Source; }
		auto GetPackageDigest() const -> FXxHash128 { return PackageDigest; }
		auto GetSegmentDigest() const -> FXxHash128 { return SegmentDigest; }
		auto GetTargetPlatform() const -> ECookTargetPlatform { return TargetPlatform; }
		auto GetTargetProfile() const -> ECookTargetProfile { return TargetProfile; }
		auto GetExtension() const -> EPackageExtension { return Extension; }

		auto GetPackageFileSize() const -> uint64
		{
			if (const auto* Capture = std::get_if<FCookCapturedPackage>(&Source)) return Capture->PackageBytes.size();
			return std::get<FCookPublishedReference>(Source).PackageFileSize;
		}

		auto GetSegmentFileSize() const -> uint64
		{
			if (const auto* Capture = std::get_if<FCookCapturedPackage>(&Source)) return Capture->BulkBytes.size();
			return std::get<FCookPublishedReference>(Source).SegmentFileSize;
		}

		auto operator==(const FCookSavePlan&) const -> bool = default;
	};

	struct FCookPackageResult
	{
		FPackagePath PackagePath;
		std::string Serializer;
		ECookPackageStatus Status = ECookPackageStatus::Omitted;
		ECookOperationStage Stage = ECookOperationStage::Discovery;
		uint64 PackageBytes = 0;
		uint64 SegmentBytes = 0;
	};

	ENGINE_API auto FormatCookPackageResult(const FCookPackageResult& Result) -> std::string;

	struct FCookProgress
	{
		ECookOperationStage Stage = ECookOperationStage::Discovery;
		FPackagePath PackagePath;
		uint64 CompletedPackages = 0;
		uint64 TotalPackages = 0;
	};

	using FCookProgressCallback = std::function<void(const FCookProgress&)>;

	struct FCookRequest
	{
		std::filesystem::path OutputRoot;
		ECookTargetPlatform TargetPlatform = ECookTargetPlatform::Invalid;
		ECookTargetProfile TargetProfile = ECookTargetProfile::Invalid;
		std::vector<FPackagePath> ExplicitRoots;
		ECookIncrementalPolicy IncrementalPolicy = ECookIncrementalPolicy::Enabled;
		bool bRetainEditorOnlyData = false;
		bool bDryRun = false;
		FCookCancellationCheck IsCancelled;
		FCookProgressCallback ReportProgress;
        // Tool-hosted Cook binds plugin selection/configuration into the same transaction.
        bool bCapturePluginSnapshot = false;
        std::optional<FGameCookTarget> TargetGame;
		// Observe this package during the normal run, without adding a root.
		FPackagePath ExplainPackage;
	};


	enum class ECookInputError : uint8
	{
		None, ShaderInput, Cancelled, WriteConflict, FileIo, ByteLimit, PackageLimit, UnknownPackage,
		DeclarationCount, DeclarationName, DuplicateDeclaration,
		PackageDeclaration, ExternalDeclaration, ValueDeclaration, ReservedKind,
		BulkIdentity, SchemaClass, SchemaDepth, SchemaFields, SchemaField, SchemaType, SchemaEncoding,
		SchemaStorage, RootLimit, RuntimeEdgeLimit, ReferenceClass, DependencyStorage
	};
	struct FCookPlanError;
	struct FCookInputFailure
	{
		ECookInputError Error = ECookInputError::None;
		FPackagePath Package;
		ECookBuildDependencyKind Kind = ECookBuildDependencyKind::ExternalFile;
		std::string Name;
		std::filesystem::path File;
		uint64 Actual = 0;
		uint64 Maximum = 0;
		uint64 Retained = 0;
		uint64 MaximumRetained = 0;
		std::optional<FFileSystemError> FileCause;
		std::shared_ptr<const FObjectPathError> PathCause;
		std::string Member;
		uint64 Expected = 0;
		FXxHash128 ExpectedDigest;
		FXxHash128 ActualDigest;
		std::string ShaderDiagnostic;
		ENGINE_API auto ToInputResult() const -> FCookInputResult;
	};
	ENGINE_API auto FormatCookInputError(const FCookInputFailure& Failure) -> std::string;

	enum class ECookRunError : uint8
	{
		None, Unspecified,
		InvalidRequest,
		InvalidOutputRoot,
		WrongThread,
		CookInUse,
		Cancelled,
		ProjectSettingsFailed,
		InvalidDefaultLevel,
		InputFailed,
		StaleRegistry,
		MissingTopLevelAsset,
		FingerprintFailed,
		OutputLimit,
		InvalidTopLevelAsset,
		MissingPackage,
		PreparationFailed,
		CaptureFailed,
		ShaderLibraryFailed,
		PublicationFailed,
	};

	struct FCookExplanationStep
	{
		FPackagePath Package;
		std::string Via;
	};

	struct FCookPackageExplanation
	{
		FPackagePath Package;
		std::string Selection = "not-evaluated";
		std::string PolicyRule;
		std::vector<FCookExplanationStep> Chain;
		std::string ReuseDecision;
		std::vector<std::string> ChangedInputs;
	};

	struct FCookRunResult
	{
		ECookRunStatus Status = ECookRunStatus::Failed;
		ECookTargetPlatform TargetPlatform = ECookTargetPlatform::Invalid;
		ECookTargetProfile TargetProfile = ECookTargetProfile::Invalid;
		ECookRunError Error = ECookRunError::Unspecified;
		bool bDryRun = false;
		std::filesystem::path OutputRoot;
		FPackagePath CurrentPackage;
		std::string CurrentSerializer;
		std::string AssetIdentity;
		ECookOperationStage Stage = ECookOperationStage::Discovery;
		uint64 RetainedOutputBytes = 0;
		uint64 RequestedPackageBytes = 0;
		uint64 RequestedBulkBytes = 0;
		uint64 MaximumOutputBytes = 0;
		std::optional<FCookDependencyCodecResult> FingerprintCause;
		std::vector<FCookPackageResult> Packages;
		std::optional<FCookPackageExplanation> Explanation;
		uint64 ChangedBytes = 0;
		uint64 ReusedBytes = 0;
		// Accounted retained dependency values plus detached outputs; excludes process RSS,
		// transient codec/compiler buffers, and ordinary loader/resource allocations.
		uint64 PeakRetainedBytes = 0;
		uint64 ReusedSourceProjections = 0;
		uint64 WallTimeNanoseconds = 0;
		uint64 CommitTimeNanoseconds = 0;
		uint64 RollbackTimeNanoseconds = 0;
		FCookInputResult InputFailure;
		std::shared_ptr<const FCookPublishResult> PublicationCause;
		std::shared_ptr<const FCookOutputRootResult> OutputRootCause;
		std::shared_ptr<const FProjectGameSettingsResult> SettingsCause;
		std::shared_ptr<const FObjectPathError> DefaultLevelCause;
		std::string ShaderDiagnostic;
		std::shared_ptr<const FCookCaptureResult> CaptureCause;
		std::shared_ptr<const FCookPlanError> PreparationCause;
		explicit operator bool() const { return Error == ECookRunError::None; }
	};

	ENGINE_API auto CookRunCodeName(const FCookRunResult& Result) -> std::string_view;
	ENGINE_API auto FormatCookRunError(const FCookRunResult& Result) -> std::string;

	struct FCookStateEntry
	{
		std::string VirtualPackagePath;
		FXxHash128 InputFingerprint;
		uint32 SerializerVersion = 1;
		std::string Serializer;
		std::vector<FXxHash128> MaterialShaderHashes;
		std::vector<FCookBuildDependency> BuildDependencies;
	};

	struct FCookPackageDigest
	{
		FXxHash128 Source;
		FXxHash128 Bulk;
		FXxHash128 Schema;

		auto operator==(const FCookPackageDigest&) const -> bool = default;
	};

	// Preserve unresolved object paths and export order. Platform filtering, redirect
	// resolution and asset-manager policy run against the current snapshot.
	struct FCookSource
	{
		struct FExport
		{
			std::string Path;
			bool bTopLevel = false;
			bool bIncluded = false;
		};
		struct FReference
		{
			uint32 SourceObjectId = 0;
			EAssetReferenceKind Kind = EAssetReferenceKind::HardObject;
			FSoftObjectPath TargetPath;
			std::string ExpectedClass;
			std::string FieldName;
			std::string DisplayRoute;
			bool bEditorOnly = false;
		};
		std::vector<FExport> Exports;
		std::vector<FReference> References;
		std::vector<FPackagePath> HardPackages;
		std::vector<FPackagePath> BuildPackages;
	};

	struct FCookInputProjection
	{
		std::string VirtualPackagePath;
		FCookPackageDigest Digest;
		FCookSource Source;
		// Reevaluable instance declarations. ExternalFile values are locators.
		std::vector<FCookBuildDependency> Records;
	};

	struct FCookState
	{
		ECookTargetPlatform TargetPlatform = ECookTargetPlatform::Invalid;
		ECookTargetProfile TargetProfile = ECookTargetProfile::Invalid;
		std::vector<FCookStateEntry> Entries;
		std::vector<FCookInputProjection> Inputs;
	};

	// Consumes referenced front matter row by row, including completed rows on failure.
	ENGINE_API auto BuildCookedRegistryIndex(std::span<FCookSavePlan> Plans,
		const FCookCancellationCheck& IsCancelled = {})
		-> std::expected<FCookAuxiliaryOutput, std::string>;

	enum class ECookStateError : uint8 { None, Header, DuplicatePath, String, ByteLimit, Entry, DependencyFrame, Dependency, TrailingBytes };
	struct FCookStateResult
	{
		ECookStateError Error = ECookStateError::None;
		std::string VirtualPath;
		uint64 EntryIndex = 0;
		uint64 Actual = 0;
		uint64 Maximum = 0;
		uint64 RemainingBytes = 0;
		uint32 Version = 0;
		ECookTargetPlatform TargetPlatform = ECookTargetPlatform::Invalid;
		ECookTargetProfile TargetProfile = ECookTargetProfile::Invalid;
		std::optional<FCookDependencyCodecResult> DependencyCause;
		explicit operator bool() const { return Error == ECookStateError::None; }
	};
	ENGINE_API auto FormatCookStateError(const FCookStateResult& Result) -> std::string;
	ENGINE_API auto EncodeCookState(const FCookState& State, FXxHash128 ManifestDigest, FByteBuffer& OutBytes) -> FCookStateResult;
	ENGINE_API auto DecodeCookState(FByteView Bytes, FXxHash128 ManifestDigest, FCookState& OutState) -> FCookStateResult;

	// Publication disposition remains separate from its typed error.
	enum class ECookPublishStatus : uint8
	{
		Succeeded,
		Failed,
		Cancelled
	};

	enum class ECookPublishOperationError : uint8
	{
		CreateRoot, WriterLock, CreateTransaction, CancelledStaging, CancelledCommit,
		StageWrite, StageValidation, CommitDirectory, CommitBackup, CommitReplace
	};
	struct FCookPublishOperationFailure
	{
		ECookPublishOperationError Error = ECookPublishOperationError::CreateRoot;
		ECookOperationStage Stage = ECookOperationStage::Prepare;
		std::filesystem::path Path;
		std::error_code SystemError;
	};
	ENGINE_API auto FormatCookPublishOperationError(const FCookPublishOperationFailure& Failure) -> std::string;

	enum class ECookPublishValidationError : uint8
	{
		Request, Plan, PackageIdentity, AuxiliaryOutput, ReusedOutput
	};
	struct FCookPublishValidationFailure
	{
		ECookPublishValidationError Error = ECookPublishValidationError::Request;
		std::filesystem::path OutputRoot;
		std::string Path;
		uint64 Index = 0;
		ECookTargetPlatform TargetPlatform = ECookTargetPlatform::Invalid;
		ECookTargetProfile TargetProfile = ECookTargetProfile::Invalid;
	};
	ENGINE_API auto FormatCookPublishValidationError(const FCookPublishValidationFailure& Failure) -> std::string;

	enum class ECookPublishError : uint8 { None, Unspecified, Root, Path, Manifest, State, Operation, Validation };
	struct FCookPublishResult
	{
		ECookPublishStatus Status = ECookPublishStatus::Failed;
		ECookPublishError Error = ECookPublishError::Unspecified;
		std::string VirtualPath;
		std::shared_ptr<const FCookOutputRootResult> RootCause;
		std::optional<FCookedPathResult> PathCause;
		std::optional<FCookManifestResult> ManifestCause;
		std::optional<FCookStateResult> StateCause;
		std::optional<FCookPublishOperationFailure> OperationCause;
		std::optional<FCookPublishValidationFailure> ValidationCause;

		explicit operator bool() const
		{
			return Error == ECookPublishError::None;
		}
	};

	ENGINE_API auto FormatCookPublishError(const FCookPublishResult& Result) -> std::string;

	// Store transaction boundary; contributors never receive a store or path.
	class ICookOutputStore
	{
	public:
		virtual ~ICookOutputStore() = default;
		virtual auto Publish(std::span<const FCookSavePlan> Plans,
			std::span<const FCookAuxiliaryOutput> AuxiliaryOutputs,
			const FCookState& State,
			FCookRunResult& InOutResult,
			const FCookCancellationCheck& IsCancelled = {}) -> FCookPublishResult = 0;
	};

	ENGINE_API auto CreateLocalLooseCookOutputStore(
		std::filesystem::path OutputRoot,
		ECookTargetPlatform TargetPlatform,
		ECookTargetProfile TargetProfile
	) -> std::unique_ptr<ICookOutputStore>;

	enum class ECookPlanError : uint8 { None, Canceled, DuplicatePath, InvalidPackage, Projection, Target, Canonicalization };
	struct FCookPlanError
	{
		ECookPlanError Code = ECookPlanError::None;
		std::string VirtualPath;
		std::string ProjectionDiagnostic;
		ECookTargetPlatform TargetPlatform = ECookTargetPlatform::Invalid;
		ECookTargetProfile TargetProfile = ECookTargetProfile::Invalid;
		std::string CanonicalizationDiagnostic;
	};
	struct FCookPlanResult
	{
		FCookPlanError Error;
		explicit operator bool() const { return Error.Code == ECookPlanError::None; }
	};
	ENGINE_API auto FormatCookPlanError(const FCookPlanError& Error) -> std::string;

	enum class ECookCaptureError : uint8 { None, Finalization, PlanCount };
	struct FCookCaptureResult
	{
		ECookCaptureError Error = ECookCaptureError::None;
		FPackagePath Package;
		std::string Serializer;
		uint64 ActualPlans = 0;
		uint64 ExpectedPlans = 1;
		std::optional<FCookPlanError> PlanCause;
		explicit operator bool() const { return Error == ECookCaptureError::None; }
	};
	ENGINE_API auto FormatCookCaptureError(const FCookCaptureResult& Result) -> std::string;


	// Inputs to platform-data preparation, independent of package encoding rules.
	struct FCookPackagePreparationOptions
	{
		ECookTargetPlatform TargetPlatform = ECookTargetPlatform::Invalid;
		ECookTargetProfile TargetProfile = ECookTargetProfile::Invalid;
		std::function<bool()> IsCancelled;
		// Scheduling envelopes do not participate in cooked identities.
		uint32 MaximumConcurrentPreparation = 4;
		uint64 MaximumPreparationWorkingSetBytes = 512ull * 1024 * 1024;
	};
	// Owner-thread observations of reservations, not physical allocator peaks.
	struct FCookPreparationMetrics
	{
		uint32 AdmittedOperations = 0;
		uint32 PeakAdmittedOperations = 0;
		uint64 PeakReservedBytes = 0;
		uint64 RetainedProductBytes = 0;
	};
	struct FCookPackagePreparationReport
	{
		FCookPreparationMetrics Metrics;
		std::map<FXxHash128, FByteBuffer> MaterialShaderCode;
	};
	// Builds detached package plans without owning a disk publication destination.
	class FCookContext
	{
	public:
		ENGINE_API FCookContext(
			ECookTargetPlatform InTargetPlatform,
			ECookTargetProfile InTargetProfile,
			bool bInRetainEditorOnlyData = false
		);
		ENGINE_API auto AddPackage(DPackage* Package) -> FCookPlanResult;
		// Consumes pending packages even on failure. Failed calls leave OutPlans empty.
		ENGINE_API auto TakeSavePlans(std::vector<FCookSavePlan>& OutPlans) -> FCookPlanResult;
		auto GetPendingPackageCount() const -> size_t { return PendingPackages.size(); }
		auto GetTargetPlatform() const -> ECookTargetPlatform { return TargetPlatform; }
		auto GetTargetProfile() const -> ECookTargetProfile { return TargetProfile; }
		auto IsRetainingEditorOnlyData() const -> bool { return bRetainEditorOnlyData; }
		auto SetCancellationCheck(FCookCancellationCheck Check) -> void { IsCancelled = std::move(Check); }
		ENGINE_API auto MakePackagePreparationOptions() const
			-> FCookPackagePreparationOptions;

	private:
		friend class FWorldPartitionCook;
		// Exact exports supplied by the current generation, including verified cache hits.
		std::map<FPackagePath, std::pair<FSoftObjectPath, const DClass*>> GeneratedExports;
		ECookTargetPlatform TargetPlatform = ECookTargetPlatform::Invalid;
		ECookTargetProfile TargetProfile = ECookTargetProfile::Invalid;
		bool bRetainEditorOnlyData = false;
		struct FPendingPackage
		{
			ObjectPackage::FLinkerTables Linker;
			std::map<FXxHash128, FByteBuffer> MaterialShaderCode;
		};
		std::vector<FPendingPackage> PendingPackages;
		FCookCancellationCheck IsCancelled;
	};

	struct FCookPreparationProducts
	{
		FBulkData Primary;
		FBulkData Collision;
	};
	using FCookDetachedWork = TMoveOnlyFunction<std::expected<FCookPreparationProducts, std::string>(const FAssetBuildTaskContext&)>;

	// Asset-owned per-target build state and products. Begin queues work; polling
	// admits it before snapshot capture. Package capture only borrows these products.
	struct FCookedPlatformData final : ICookedPlatformData
	{
		FCookPackagePreparationOptions Options;
		FBulkData Primary;
		FBulkData Collision;
		std::map<FXxHash128, FSharedByteBuffer> MaterialShaderCode;
		FObjectCookResult Result;
		std::string Package;
		DObject* Object = nullptr;
		// Reserve before capturing inputs. Only the capture owner invokes this adapter.
		std::function<bool(uint64)> TryReserveWorkingSet;
		ENGINE_API auto ReserveWorkingSet(uint64 Bytes) -> bool;
		uint64 WorkingSetBytes = 0;
		bool bInUse = false;
		std::function<void()> CancelWork;
		std::function<bool()> PollWork;
		std::function<void()> WaitWork;
		std::function<void(FCookedPlatformData&)> StartWork;
		ENGINE_API explicit FCookedPlatformData(const FCookPackagePreparationOptions& InOptions);
		ENGINE_API ~FCookedPlatformData() override;
		ENGINE_API auto Poll() -> bool override;
		ENGINE_API auto Cancel() -> void override;
		auto GetResult() const -> const FObjectCookResult& override { return Result; }
		ENGINE_API auto CheckCancellation() -> bool;
		auto GetPlatform() const -> const ITargetPlatform* { return Platform; }
		ENGINE_API auto GetArchiveTarget() const -> FArchiveTarget;
		ENGINE_API auto Wait() -> void override;
		auto IsReady() const -> bool { return bReady; }
		auto HasStarted() const -> bool { return bStarted; }
		ENGINE_API static auto Begin(DObject& Object, const ITargetPlatform* Target, std::function<void(FCookedPlatformData&)> Start) -> void;
		ENGINE_API static auto Find(const DObject& Object, const FArchiveTarget& Target) -> FCookedPlatformData*;
		// Owner-thread guard, also checked after PreSave before prepared data is read.
		std::function<bool()> ValidatePreparedInputs;
		ENGINE_API auto StartDetachedWork(FCookDetachedWork Work) -> void;
		// Finds the object's cache entry for this target, independently of capture scopes.
		ENGINE_API static auto Get(const DObject& Object, const ITargetPlatform* Target) -> FCookedPlatformData*;
		ENGINE_API auto GetTargetPlatform() const -> ECookTargetPlatform;
		ENGINE_API auto GetTargetProfile() const -> ECookTargetProfile;
	private:
		const ITargetPlatform* Platform = nullptr;
		bool bCancelled = false;
		bool bReady = false;
		bool bStarted = false;
		bool bAwaitingBudget = false;
	};

	enum class ECookOutputRootError : uint8
	{
		None, AbsolutePath, CanonicalizeOutput, CanonicalizeInput, AuthoredOverlap,
		InspectTree, EnumerateTree, InspectEntry, EntryLimit, Redirect, IncompatibleManifest
	};
	struct FCookOutputRootResult
	{
		ECookOutputRootError Error = ECookOutputRootError::None;
		std::filesystem::path OutputRoot;
		std::filesystem::path RelatedPath;
		std::error_code SystemError;
		uint64 Entries = 0;
		uint64 MaximumEntries = 0;
		explicit operator bool() const { return Error == ECookOutputRootError::None; }
	};
	ENGINE_API auto FormatCookOutputRootError(const FCookOutputRootResult& Result) -> std::string;

	// Validates the write destination against mounted authored trees, resolving existing
	// filesystem aliases. Performs no writes. Hosts call this before starting services.
	ENGINE_API auto ValidateCookWriteRoot(const std::filesystem::path& OutputRoot) -> FCookOutputRootResult;
	// Additionally validates workspace ownership and the committed layout.
	ENGINE_API auto ValidateCookOutputRoot(const std::filesystem::path& OutputRoot) -> FCookOutputRootResult;

#if DURIN_WITH_EDITOR
	// Internal owner-thread orchestration. Production callers launch DurinAssetTool cook
	// once against stable saved inputs; live-editor use is unsupported.
	class FCookCoordinator
	{
	public:
		ENGINE_API auto Run(const FCookRequest& Request, FCookRunResult& OutResult, ICookOutputStore* OutputStore = nullptr) -> bool;
	};
#endif
} // namespace Durin
