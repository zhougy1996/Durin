#include "HAL/PlatformFile.h"
#include "Misc/PackageWriter.h"
#include "PackageLoadTransaction.h"
#include "CookOutputInternal.h"
#include "BulkContainerInfrastructure.h"
#include "Serialization/BinaryEnvelope.h"
#include "CookDependencyDiscovery.h"
#include "Asset/OfflinePreparation.h"
#include "Asset/AssetCompilingManager.h"
#include "CoreGlobals.h"
#include "Threading/RunnableThread.h"
#include "Asset/Cook.h"
#include "WorldPartition/WorldPartitionCook.h"
#include "Engine/World.h"
#include "Serialization/BinaryFormat.h"
#include "Shader/IShaderBuildModule.h"
#if DURIN_WITH_EDITOR
#include "TargetPlatform.h"
#endif

#include "Asset/Load.h"
#include "Asset/PackageSerialization.h"
#include "Asset/References.h"
#include "Asset/MutationExtensions.h"
#include "AssetRegistry/Catalog.h"
#include "AssetRegistry/References.h"
#include "DObject/Class.h"
#include "DObject/Object.h"
#include "DObject/Package.h"
#include "Engine/ProjectGameSettings.h"
#include "Engine/GameMapsSettings.h"
#include "Engine/AssetManager.h"
#include "Engine/PrimaryDataAsset.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/StrongObjectPtr.h"
#include "Misc/FileHelper.h"
#include "Project/Project.h"
#include "Plugins/PluginCook.h"
#include "Misc/Paths.h"
#include "Misc/MountPaths.h"

namespace Durin
{
	using namespace AssetPrivate;
	namespace
	{
		const std::thread::id CookBootstrapOwner = std::this_thread::get_id();
		auto IsCancelled(const FCookCancellationCheck& Check) -> bool
		{
			return Check && Check();
		}

		auto ReadBoundedCookFile(const std::filesystem::path& Path, FByteBuffer& Out,
			const std::function<bool()>& Continue = {}) -> bool
		{
			const std::array Paths{Path};
			auto Access = FPackageFileAccess::TryAcquire(Paths, false);
			if (!Access) return false;
			Out.clear();
			auto File = IPlatformFile::GetPlatformPhysical().OpenRead(Path, IPlatformFile::EOpenReadFlags::AllowWrite | IPlatformFile::EOpenReadFlags::AllowDelete);
			if (!File) return false;
			const int64 Size = (*File)->Size();
			if (Size < 0 || static_cast<uint64>(Size) > MaximumCookStateBytes) return false;
			Out.resize(static_cast<size_t>(Size));
			constexpr size_t Chunk = 4 * 1024 * 1024;
			for (size_t Offset = 0; Offset < Out.size(); Offset += Chunk)
				if ((Continue && !Continue()) || !(*File)->ReadAt(reinterpret_cast<uint8*>(Out.data() + Offset),
					static_cast<int64>(std::min(Chunk, Out.size() - Offset)), static_cast<int64>(Offset)))
				{
					Out.clear(); return false;
				}
			return true;
		}

		auto ReadCachedCookPlan(const FCookRequest& Request, const FCookStateEntry& Entry,
			const FCookManifest& Manifest, const std::function<bool()>& Continue, FCookSavePlan& OutPlan, FByteBuffer& FrontMatter) -> bool
		{
			const auto Flags = static_cast<uint8>(CookManifestEntryPresent
				| ((Entry.SegmentFlags & CookStateSegmentRawFieldProjection) ? CookManifestEntryCookedFieldProjection : 0));
			if (!MatchesCookManifestOutput(Manifest, RelativePackagePath(Entry.VirtualPackagePath),
				ECookManifestEntryKind::CookedPackage, Flags, Entry.PackageSize, Entry.PackageDigest)
				|| (Entry.SegmentSize != 0 && !MatchesCookManifestOutput(Manifest, RelativeSegmentPath(Entry.VirtualPackagePath),
					ECookManifestEntryKind::PackageBulk, CookManifestEntryPresent, Entry.SegmentSize, Entry.SegmentDigest)))
				return false;
			// Retain only the header from the same stream whose digest establishes the hit.
			FBinaryEnvelopePreamble Preamble;
			auto CollectHeader = [&](uint64 Offset, FByteView Chunk) {
				if (!Offset && !ParseBinaryEnvelopePrefix(Chunk, Entry.PackageSize, {16ull << 20, 1ull << 30}, Preamble)) return false;
				if (Offset < Preamble.HeaderBytes)
				{
					const auto Part = Chunk.first(static_cast<size_t>(std::min<uint64>(Chunk.size(), Preamble.HeaderBytes - Offset)));
					FrontMatter.insert(FrontMatter.end(), Part.begin(), Part.end());
				}
				return true;
			};
			if (!ValidateCookOutputFile(Request.OutputRoot / RelativePackagePath(Entry.VirtualPackagePath),
				Entry.PackageSize, Entry.PackageDigest, Continue, CollectHeader)
				|| (Entry.SegmentSize == 0 && Entry.SegmentDigest != FXxHash128::HashBuffer(FByteView{}))
				|| (Entry.SegmentSize != 0 && !ValidateCookOutputFile(
					Request.OutputRoot / RelativeSegmentPath(Entry.VirtualPackagePath), Entry.SegmentSize, Entry.SegmentDigest, Continue)))
				return false;
			OutPlan = {.VirtualPath = Entry.VirtualPackagePath,
				.BulkSummary = {Entry.SegmentSize, Entry.SegmentDigest},
				.InputFingerprint = Entry.InputFingerprint, .PackageDigest = Entry.PackageDigest,
				.SegmentDigest = Entry.SegmentDigest, .PackageFileSize = Entry.PackageSize,
				.SegmentFileSize = Entry.SegmentSize, .TargetPlatform = Request.TargetPlatform,
				.TargetProfile = Request.TargetProfile, .SerializerVersion = Entry.SerializerVersion,
				.Serializer = Entry.Serializer,
				.BuildProvenance = Entry.BuildProvenance,
				.bRawBulkSegment = (Entry.SegmentFlags & CookStateSegmentRawFieldProjection) != 0,
				.bOpaqueRawSegment = (Entry.SegmentFlags & CookStateSegmentOpaque) != 0,
				.bReuseExistingOutput = true};
			return true;
		}

		auto ExplainInputChanges(const std::vector<FCookBuildDependency>& Previous,
			const std::vector<FCookBuildDependency>& Current, FCookPackageExplanation& Out) -> void
		{
			using FKey = std::pair<ECookBuildDependencyKind, std::string_view>;
			std::map<FKey, std::pair<const FByteBuffer*, const FByteBuffer*>> Inputs;
			for (const auto& Input : Previous) Inputs[{Input.Kind, Input.LogicalName}].first = &Input.Value;
			for (const auto& Input : Current) Inputs[{Input.Kind, Input.LogicalName}].second = &Input.Value;
			for (const auto& [Key, Values] : Inputs)
			{
				const auto [Before, After] = Values;
				if (Before && After && *Before == *After) continue;
				std::string_view Kind;
				switch (Key.first)
				{
				case ECookBuildDependencyKind::SourcePackage: Kind = "source-package"; break;
				case ECookBuildDependencyKind::OwnedBulk: Kind = "owned-bulk"; break;
				case ECookBuildDependencyKind::DirectPackage: Kind = "direct-package"; break;
				case ECookBuildDependencyKind::TransitivePackage: Kind = "transitive-package"; break;
				case ECookBuildDependencyKind::ExternalFile: Kind = "external-file"; break;
				case ECookBuildDependencyKind::ConfigurationValue: Kind = "configuration"; break;
				case ECookBuildDependencyKind::SchemaProducerVersion: Kind = "schema/producer"; break;
				}
				Out.ChangedInputs.push_back(std::format("{} {} {}", !Before ? "added" : !After ? "removed" : "changed", Kind, Key.second));
			}
		}

	} // namespace

	auto CookPackageStatusName(ECookPackageStatus Status) -> std::string_view
	{
		switch (Status)
		{
		case ECookPackageStatus::CookHit: return "cook-hit";
		case ECookPackageStatus::Captured: return "captured";
		case ECookPackageStatus::Omitted: return "omitted";
		case ECookPackageStatus::Failed: return "failed";
		case ECookPackageStatus::Cancelled: return "cancelled";
		}
		return "failed";
	}

	auto FormatCookPackageResult(const FCookPackageResult& Result) -> std::string
	{
		if (Result.Status == ECookPackageStatus::Omitted)
			return "Package has no objects selected for this Cook target; no runtime output was emitted.";
		return Result.Status == ECookPackageStatus::CookHit
			? "Validated unchanged Cook outputs." : "Captured deterministic package save plan.";
	}

	auto CookRunStatusName(ECookRunStatus Status) -> std::string_view
	{
		switch (Status)
		{
		case ECookRunStatus::Succeeded: return "succeeded";
		case ECookRunStatus::Failed: return "failed";
		case ECookRunStatus::Cancelled: return "cancelled";
		}
		return "failed";
	}

	auto CookOperationStageName(ECookOperationStage Stage) -> std::string_view
	{
		switch (Stage)
		{
		case ECookOperationStage::Discovery: return "discovery";
		case ECookOperationStage::Load: return "load";
		case ECookOperationStage::Prepare: return "prepare";
		case ECookOperationStage::Capture: return "capture";
		case ECookOperationStage::StageSegment: return "stage-segment";
		case ECookOperationStage::StagePackage: return "stage-package";
		case ECookOperationStage::StageAuxiliary: return "stage-auxiliary";
		case ECookOperationStage::CommitSegment: return "commit-segment";
		case ECookOperationStage::CommitPackage: return "commit-package";
		case ECookOperationStage::CommitAuxiliary: return "commit-auxiliary";
		case ECookOperationStage::CommitState: return "commit-state";
		case ECookOperationStage::CommitManifest: return "commit-manifest";
		case ECookOperationStage::Rollback: return "rollback";
		case ECookOperationStage::StaleCleanup: return "stale-cleanup";
		case ECookOperationStage::WriterLock: return "writer-lock";
		}
		return "discovery";
	}

	auto FormatCookOutputRootError(const FCookOutputRootResult& Result) -> std::string
	{
		switch (Result.Error)
		{
		case ECookOutputRootError::None: return {};
		case ECookOutputRootError::AbsolutePath: return "Cook output must be an absolute path.";
		case ECookOutputRootError::AuthoredOverlap: return "Cook output overlaps an authored input tree: " + Result.RelatedPath.generic_string();
		case ECookOutputRootError::EntryLimit: return std::format("Cook output tree exceeds its {} entry bound.", Result.MaximumEntries);
		case ECookOutputRootError::AliasEscape: return "Cook output contains an alias outside its writable tree: " + Result.RelatedPath.generic_string();
		default: return Result.SystemError.message();
		}
	}

	auto ValidateCookOutputRoot(const std::filesystem::path& OutputRoot) -> FCookOutputRootResult
	{
		if (OutputRoot.empty() || !OutputRoot.is_absolute())
			return {.Error = ECookOutputRootError::AbsolutePath, .OutputRoot = OutputRoot};
		std::error_code Error;
		const auto Output = std::filesystem::weakly_canonical(OutputRoot, Error);
		if (Error) return {.Error = ECookOutputRootError::CanonicalizeOutput, .OutputRoot = OutputRoot, .SystemError = Error};
		std::vector<std::filesystem::path> Inputs;
		for (const auto& Mount : FMountPaths::GetRegisteredMountPoints())
		{
			Inputs.push_back(Mount.GetContentDir());
			for (const auto* Name : {"Shaders", "Source", "Config", "Configs"})
				Inputs.push_back(Mount.Root / Name);
		}
		for (const auto& Input : Inputs)
		{
			const auto Source = std::filesystem::weakly_canonical(Input, Error);
			if (Error) return {.Error = ECookOutputRootError::CanonicalizeInput, .OutputRoot = OutputRoot, .RelatedPath = Input, .SystemError = Error};
			std::filesystem::path Relative;
			if (FPaths::TryMakeLexicalRelativePath(Output, Source, Relative)
				|| FPaths::TryMakeLexicalRelativePath(Source, Output, Relative))
				return {.Error = ECookOutputRootError::AuthoredOverlap, .OutputRoot = OutputRoot, .RelatedPath = Source};
		}
		// Existing aliases anywhere in the writable tree must not redirect writes
		// outside that tree, including cache/log paths created before package work.
		if (std::filesystem::exists(Output, Error))
		{
			uint64 Entries = 0;
			std::filesystem::recursive_directory_iterator It(Output, Error), End;
			if (Error) return {.Error = ECookOutputRootError::EnumerateTree, .OutputRoot = OutputRoot, .RelatedPath = Output, .SystemError = Error};
			for (; It != End; It.increment(Error))
			{
				if (Error)
					return {.Error = ECookOutputRootError::EnumerateTree, .OutputRoot = OutputRoot, .SystemError = Error, .Entries = Entries};
				if (++Entries > MaximumCookStateEntries)
					return {.Error = ECookOutputRootError::EntryLimit, .OutputRoot = OutputRoot, .Entries = Entries, .MaximumEntries = MaximumCookStateEntries};
				if (!It->is_symlink(Error))
				{
					if (Error) return {.Error = ECookOutputRootError::InspectEntry, .OutputRoot = OutputRoot, .RelatedPath = It->path(), .SystemError = Error};
					continue;
				}
				const auto Resolved = std::filesystem::weakly_canonical(It->path(), Error);
				std::filesystem::path Relative;
				if (Error)
					return {.Error = ECookOutputRootError::ResolveAlias, .OutputRoot = OutputRoot, .RelatedPath = It->path(), .SystemError = Error};
				if (!FPaths::TryMakeLexicalRelativePath(Resolved, Output, Relative))
					return {.Error = ECookOutputRootError::AliasEscape, .OutputRoot = OutputRoot, .RelatedPath = It->path(), .ResolvedPath = Resolved};
			}
			if (Error) return {.Error = ECookOutputRootError::EnumerateTree, .OutputRoot = OutputRoot, .SystemError = Error, .Entries = Entries};
		}
		if (Error) return {.Error = ECookOutputRootError::InspectTree, .OutputRoot = OutputRoot, .SystemError = Error};
		return {};
	}

	auto CookRunCodeName(const FCookRunResult& Result) -> std::string_view
	{
		switch (Result.Error)
		{
		case ECookRunError::None: return Result.bDryRun ? "dry-run" : "succeeded";
		case ECookRunError::Unspecified: return "unspecified";
		case ECookRunError::InvalidRequest: return "invalid-request";
		case ECookRunError::InvalidOutputRoot: return "invalid-output-root";
		case ECookRunError::WrongThread: return "wrong-thread";
		case ECookRunError::CookInUse: return "cook-in-use";
		case ECookRunError::Cancelled: return "cancelled";
		case ECookRunError::ProjectSettingsFailed: return "project-settings-failed";
		case ECookRunError::InvalidDefaultLevel: return "invalid-default-level";
		case ECookRunError::InputFailed: return "input-failed";
		case ECookRunError::LoadInjectedFailure: return "load-injected-failure";
		case ECookRunError::StaleRegistry: return "stale-registry";
		case ECookRunError::MissingTopLevelAsset: return "missing-top-level-asset";
		case ECookRunError::FingerprintFailed: return "fingerprint-failed";
		case ECookRunError::OutputLimit: return "output-limit";
		case ECookRunError::InvalidTopLevelAsset: return "invalid-top-level-asset";
		case ECookRunError::PrepareInjectedFailure: return "prepare-injected-failure";
		case ECookRunError::MissingPackage: return "missing-package";
		case ECookRunError::PreparationFailed: return "preparation-failed";
		case ECookRunError::CaptureInjectedFailure: return "capture-injected-failure";
		case ECookRunError::CaptureFailed: return "capture-failed";
		case ECookRunError::AuxiliaryInjectedFailure: return "auxiliary-injected-failure";
		case ECookRunError::ShaderLibraryFailed: return "shader-library-failed";
		case ECookRunError::PublicationFailed: return "publication-failed";
		}
		return "unknown";
	}

	auto FormatCookCaptureError(const FCookCaptureResult& Result) -> std::string
	{
		if (Result) return {};
		const auto Detail = Result.Error == ECookCaptureError::PlanCount
			? std::format("Expected {} Cook save plan, got {}.", Result.ExpectedPlans, Result.ActualPlans)
			: Result.PlanCause ? FormatCookPlanError(*Result.PlanCause) : "Cook plan finalization failed.";
		return std::format("CookCaptureFailed: package={}, serializer={}: {}",
			Result.Package.ToString(), Result.Serializer, Detail);
	}

	auto FormatCookRunError(const FCookRunResult& Result) -> std::string
	{
		switch (Result.Error)
		{
		case ECookRunError::None: return Result.bDryRun ? "Cook dry-run captured package and auxiliary outputs." : "Cook published a validated manifest-last output generation.";
		case ECookRunError::Unspecified: return "Cook run has no terminal result.";
		case ECookRunError::InvalidRequest: return "CookInvalidRequest: target/profile or output root is invalid.";
		case ECookRunError::InvalidOutputRoot: return Result.OutputRootCause ? FormatCookOutputRootError(*Result.OutputRootCause) : "Cook output root is invalid.";
		case ECookRunError::WrongThread: return "Cook requires the object owner thread.";
		case ECookRunError::CookInUse: return "A Cook run is already active.";
		case ECookRunError::Cancelled:
			if (Result.PublicationCause) return FormatCookPublishError(*Result.PublicationCause);
			if (!Result.ShaderDiagnostic.empty()) return Result.ShaderDiagnostic;
			return Result.Stage == ECookOperationStage::Discovery ? "CookCancelledBeforeDiscovery" : "CookCancelledBeforePackagePreparation";
		case ECookRunError::ProjectSettingsFailed: return Result.SettingsCause ? std::format("CookProjectSettingsFailed: {}", Result.SettingsCause->Message) : "Cook project settings failed.";
		case ECookRunError::InvalidDefaultLevel: return std::format("CookInvalidDefaultLevel: {}: {}", Result.AssetIdentity, Result.DefaultLevelCause ? ToString(*Result.DefaultLevelCause) : "Invalid path");
		case ECookRunError::InputFailed: return Result.InputFailure.ToString();
		case ECookRunError::LoadInjectedFailure:
		case ECookRunError::PrepareInjectedFailure:
		case ECookRunError::CaptureInjectedFailure:
		case ECookRunError::AuxiliaryInjectedFailure: return Result.InjectionCause ? Result.InjectionCause->ExternalDiagnostic : "Cook injected failure.";
		case ECookRunError::StaleRegistry: return std::format("CookStaleRegistry: {} disappeared from the captured catalog.", Result.CurrentPackage.ToString());
		case ECookRunError::MissingTopLevelAsset: return std::format("CookMissingTopLevelAsset: {} has no independently addressable asset.", Result.CurrentPackage.ToString());
		case ECookRunError::FingerprintFailed: return Result.FingerprintCause ? FormatCookDependencyCodecError(*Result.FingerprintCause) : "Cook fingerprint failed.";
		case ECookRunError::OutputLimit: return std::format("Cook detached output byte limit exceeded: retained={}, package={}, bulk={}, maximum={}.", Result.RetainedOutputBytes, Result.RequestedPackageBytes, Result.RequestedBulkBytes, Result.MaximumOutputBytes);
		case ECookRunError::InvalidTopLevelAsset: return std::format("CookInvalidTopLevelAsset: {}.", Result.AssetIdentity);
		case ECookRunError::MissingPackage: return std::format("CookMissingPackage: package={}, serializer={}", Result.CurrentPackage.ToString(), Result.CurrentSerializer);
		case ECookRunError::PreparationFailed: return Result.PreparationCause ? FormatCookPlanError(*Result.PreparationCause) : "Cook preparation failed";
		case ECookRunError::CaptureFailed: return Result.CaptureCause ? FormatCookCaptureError(*Result.CaptureCause) : "Cook capture failed.";
		case ECookRunError::ShaderLibraryFailed: return !Result.ShaderDiagnostic.empty() ? Result.ShaderDiagnostic : "Cook shader library failed.";
		case ECookRunError::PublicationFailed: return Result.PublicationCause ? FormatCookPublishError(*Result.PublicationCause) : "Cook publication failed.";
		}
		return "Unknown Cook failure.";
	}

	auto FCookCoordinator::Run(const FCookRequest& InRequest, FCookRunResult& OutResult, ICookOutputStore* OutputStore, FCookFailureInjection ShouldFail) -> bool
	{
		// Callbacks may edit the caller's request; this run keeps its admitted values.
		FCookRequest Request = InRequest;
		const auto Start = std::chrono::steady_clock::now();
		OutResult = {};
		std::optional<FCookDiscoveryTrace> Trace;
		if (Request.ExplainPackage.IsValid())
		{
			auto& Explanation = OutResult.Explanation.emplace();
			Explanation.Package = Request.ExplainPackage;
			Trace.emplace(FCookDiscoveryTrace{{}, Explanation});
		}
		OutResult.bDryRun = Request.bDryRun;
		OutResult.OutputRoot = Request.OutputRoot;
		OutResult.TargetPlatform = Request.TargetPlatform;
		OutResult.TargetProfile = Request.TargetProfile;
		auto Finish = [&](ECookRunStatus Status, ECookRunError Error) -> bool {
			std::ranges::sort(OutResult.Packages, {}, &FCookPackageResult::PackagePath);
			OutResult.Status = Status;
			if (Status == ECookRunStatus::Cancelled) OutResult.InputFailure.Status = ECookInputStatus::Cancelled;
			OutResult.Error = Error;
			OutResult.WallTimeNanoseconds = std::chrono::duration_cast<
												std::chrono::nanoseconds>(std::chrono::steady_clock::now() - Start)
												.count();
			return static_cast<bool>(OutResult);
		};
		auto Injected = [&](ECookOperationStage Stage, size_t Index) -> bool {
			OutResult.Stage = Stage;
			std::string ExternalDiagnostic;
			if (!ShouldFail || !ShouldFail(Stage, Index, ExternalDiagnostic)) return false;
			if (ExternalDiagnostic.size() > 2048) ExternalDiagnostic.resize(2048);
			OutResult.InjectionCause = FCookRunInjectionCause{Stage, Index, std::move(ExternalDiagnostic)};
			return true;
		};
#if DURIN_WITH_EDITOR
		const auto ResolvedTarget = ResolveTargetPlatform(Request.TargetPlatform);
		if (!ResolvedTarget || Request.TargetProfile != ECookTargetProfile::Game)
			return Finish(ECookRunStatus::Failed, ECookRunError::InvalidRequest);
#else
		if (GetTargetPlatformName(Request.TargetPlatform).empty() || Request.TargetProfile != ECookTargetProfile::Game)
			return Finish(ECookRunStatus::Failed, ECookRunError::InvalidRequest);
#endif
		if (!Request.bDryRun && (Request.OutputRoot.empty() || !Request.OutputRoot.is_absolute()))
			return Finish(ECookRunStatus::Failed, ECookRunError::InvalidRequest);
		if (!Request.OutputRoot.empty())
			if (const auto Validated = ValidateCookOutputRoot(Request.OutputRoot); !Validated)
			{
				OutResult.OutputRootCause = std::make_shared<FCookOutputRootResult>(Validated);
				return Finish(ECookRunStatus::Failed, ECookRunError::InvalidOutputRoot);
			}
		if (GIsGameThreadIdInitialized ? !IsInGameThread() : std::this_thread::get_id() != CookBootstrapOwner)
			return Finish(ECookRunStatus::Failed, ECookRunError::WrongThread);
		static std::atomic_flag Running = ATOMIC_FLAG_INIT;
		if (Running.test_and_set()) return Finish(ECookRunStatus::Failed, ECookRunError::CookInUse);
		struct FRunGuard { std::atomic_flag& Flag; ~FRunGuard() { Flag.clear(); } } RunGuard{Running};
		if (IsCancelled(Request.IsCancelled))
			return Finish(ECookRunStatus::Cancelled, ECookRunError::Cancelled);

		std::vector<FPackagePath> Roots = Request.ExplicitRoots;
		if (Trace)
			for (const auto& Root : Roots) Trace->Parents.try_emplace(Root, FPackagePath{}, "request root");
		FAssetManagerSettings Management;
		auto PolicyFailure = [&](std::string Message) -> bool {
			OutResult.InputFailure = {ECookInputStatus::InvalidDependency, std::move(Message)};
			return Finish(ECookRunStatus::Failed, ECookRunError::InputFailed);
		};
        std::string PluginSnapshot;
        if (Request.bCapturePluginSnapshot
            && (!Request.TargetGame || !CapturePluginCookSnapshot(Request.TargetPlatform==ECookTargetPlatform::Win64?"Win64":"MacOS",*Request.TargetGame,PluginSnapshot,OutResult.ShaderDiagnostic)))
            return PolicyFailure(OutResult.ShaderDiagnostic.empty()?"Game Cook requires an admitted target receipt":OutResult.ShaderDiagnostic);
        if (PluginSnapshot.size()>16*1024*1024) return PolicyFailure("Plugin Cook snapshot exceeds 16 MiB");
		if (const FProjectInfo* Project = GetCurrentProject())
		{
			if (const auto Loaded = FProjectAssetManagerSettingsStore(std::filesystem::path(Project->ProjectDir) / "Configs" / "Project.yaml").Load(Management); !Loaded)
				return PolicyFailure(Loaded.error());
			FProjectGameSettings Settings;
			const FProjectGameSettingsResult SettingsResult =
				FProjectGameSettingsStore::ForProject(*Project).Load(Settings);
			if (!SettingsResult)
			{
				OutResult.SettingsCause = std::make_shared<FProjectGameSettingsResult>(SettingsResult);
				return Finish(ECookRunStatus::Failed, ECookRunError::ProjectSettingsFailed);
			}
			if (!Settings.DefaultData.empty())
			{
				FSoftObjectPath DefaultData;
				if (!FSoftObjectPath::TryCreate(Settings.DefaultData, DefaultData) || !DefaultData.IsTopLevelAsset()
					|| !LoadObject<DPrimaryDataAsset>(DefaultData))
					return PolicyFailure("Game.DefaultData must resolve to a primary data asset: " + Settings.DefaultData);
				Roots.push_back(DefaultData.GetPackagePath());
				if (Trace) Trace->Parents.try_emplace(Roots.back(), FPackagePath{}, "Game.DefaultData");
			}
			FPackagePath DefaultLevel;
			if (const auto PathValidation = DGameMapsSettings::ParseGameDefaultMap(Settings, DefaultLevel); !PathValidation)
			{
				OutResult.AssetIdentity = Settings.DefaultLevel;
				OutResult.DefaultLevelCause = std::make_shared<FObjectPathError>(PathValidation.error());
				return Finish(ECookRunStatus::Failed, ECookRunError::InvalidDefaultLevel);
			}
			if (DefaultLevel.IsValid())
			{
				Roots.push_back(std::move(DefaultLevel));
				if (Trace) Trace->Parents.try_emplace(Roots.back(), FPackagePath{}, "Game.DefaultLevel");
			}
		}
		DClass* ManagerClass = Management.AssetManagerClass.empty() ? DAssetManager::StaticClass()
			: FindClassByQualifiedName(FName(Management.AssetManagerClass));
		if (!ManagerClass || !CanConstructObjectOfClass(ManagerClass, DAssetManager::StaticClass()))
			return PolicyFailure("AssetManager.Class must name an exact registered DAssetManager subclass.");
		TStrongObjectPtr<DAssetManager> AssetManager(Cast<DAssetManager>(NewObject(ManagerClass, GetTransientPackage(), NAME_None)));
		if (const auto Initialized = AssetManager->StartInitialLoading(std::move(Management)); !Initialized)
			return PolicyFailure(Initialized.error());
		struct FStopManager { DAssetManager& Manager; ~FStopManager() { Manager.Shutdown(); } } StopManager{*AssetManager};
		std::vector<FPackagePath> NeverCook;
		std::map<FPackagePath, std::string> RuleSources;
		const auto Modified = Trace ? AssetManager->ExplainCookRules(Roots, NeverCook, RuleSources) : AssetManager->ModifyCook(Roots, NeverCook);
		if (!Modified) return PolicyFailure(Modified.error());
		std::ranges::sort(Roots, [](const FPackagePath& Left, const FPackagePath& Right) {
			return Left.GetView() < Right.GetView();
		});
		Roots.erase(std::unique(Roots.begin(), Roots.end()), Roots.end());
		if (Trace)
		{
			std::erase_if(Trace->Parents, [&](const auto& Item) { return !std::ranges::binary_search(Roots, Item.first.GetView(), {}, &FPackagePath::GetView); });
			for (const auto& Root : Roots)
			{
				const auto Rule = RuleSources.find(Root);
				Trace->Parents.try_emplace(Root, FPackagePath{}, Rule == RuleSources.end() ? "AssetManager.ModifyCook root" : Rule->second);
			}
		}
		FCookState PreviousState;
		FCookManifest PreviousManifest;
		bool bHasPreviousState = false;
		if (Request.IncrementalPolicy == ECookIncrementalPolicy::Enabled
			&& !Request.OutputRoot.empty())
		{
			FByteBuffer Bytes;
			bHasPreviousState = ReadBoundedCookFile(Request.OutputRoot / "CookState.bin", Bytes)
								&& DecodeCookState(Bytes, PreviousState)
								&& PreviousState.TargetPlatform == Request.TargetPlatform
								&& PreviousState.TargetProfile == Request.TargetProfile;
			bHasPreviousState = bHasPreviousState
				&& ReadBoundedCookFile(Request.OutputRoot / "CookManifest.bin", Bytes)
				&& DecodeCookManifest(Bytes, PreviousManifest)
				&& PreviousManifest.TargetPlatform == Request.TargetPlatform
				&& PreviousManifest.TargetProfile == Request.TargetProfile;
		}
		std::unordered_map<std::string, const FCookStateEntry*> PriorEntries;
		if (bHasPreviousState)
			for (const FCookStateEntry& Entry : PreviousState.Entries)
				PriorEntries.emplace(Entry.VirtualPackagePath, &Entry);

		const auto ShaderPlatform = ToShaderTargetPlatform(Request.TargetPlatform).value();
		FMaterialShaderCodeTable MaterialCode;
		FShaderCookedLibrary PreviousLibrary;
		bool TriedPreviousLibrary = false;
		auto HasPriorCode = [&](const FCookStateEntry& Entry) {
			if (Entry.MaterialShaderHashes.empty()) return true;
			if (!TriedPreviousLibrary)
			{
				TriedPreviousLibrary = true;
				if (!FShaderCookedLibrary::Open(Request.OutputRoot / ShaderCookedLibraryRelativePath, ShaderPlatform,
					EShaderTargetProfile::Game, {}, PreviousLibrary)) return false;
			}
			return std::ranges::all_of(Entry.MaterialShaderHashes,
				[&](auto Hash) { return !PreviousLibrary.FindMaterialCode(Hash).IsEmpty(); });
		};
		std::vector<FCookSavePlan> Plans;
		FCookState NewState{Request.TargetPlatform, Request.TargetProfile};
		std::map<std::string, FByteBuffer> ReusedHeaders;
		uint64 ReusedHeaderBytes = 0;
		std::vector<FCookAuxiliaryOutput> AuxiliaryOutputs;
        uint64 RetainedOutputBytes = PluginSnapshot.size();
        if (!PluginSnapshot.empty())
        {
            const auto Bytes=std::as_bytes(std::span(PluginSnapshot.data(),PluginSnapshot.size()));
            AuxiliaryOutputs.push_back({ECookManifestEntryKind::PluginSnapshot,"ExportEvidence.json",FByteBuffer(Bytes.begin(),Bytes.end()),FXxHash128::HashBuffer(Bytes)});
            std::string RuntimeSnapshot;
            if (!MakeRuntimeCookSnapshot(PluginSnapshot,RuntimeSnapshot,OutResult.ShaderDiagnostic)) return PolicyFailure(OutResult.ShaderDiagnostic);
            const auto RuntimeBytes=std::as_bytes(std::span(RuntimeSnapshot.data(),RuntimeSnapshot.size()));
            RetainedOutputBytes+=RuntimeBytes.size();
            AuxiliaryOutputs.push_back({ECookManifestEntryKind::PluginSnapshot,"RuntimeCook.json",FByteBuffer(RuntimeBytes.begin(),RuntimeBytes.end()),FXxHash128::HashBuffer(RuntimeBytes)});
        }
		FAssetCompilingManager::Get().FinishAllCompilation();
		{
			FScopedOfflinePreparation Preparation;
			FPackageLoadTransaction LoadScope;
			struct FReleaseLoads
			{
				FPackageLoadTransaction& Scope;
				~FReleaseLoads()
				{
					FAssetCompilingManager::Get().FinishAllCompilation();
					(void)Scope.Unload();
				}
			} ReleaseLoads{LoadScope};
			AssetPrivate::FCookDependencyDiscovery Inputs(Request, CaptureAssetRegistrySnapshot(), LoadScope,
				bHasPreviousState ? &PreviousState : nullptr);
			auto CheckInputs = [&]() -> FCookInputResult { return Inputs.CheckCancellation(); };
			auto RetainOutput = [&](uint64 PackageBytes, uint64 BulkBytes) -> bool {
				constexpr uint64 MaximumOutputBytes = 1024ull * 1024 * 1024;
				if (PackageBytes > MaximumOutputBytes - RetainedOutputBytes
					|| BulkBytes > MaximumOutputBytes - RetainedOutputBytes - PackageBytes)
				{
					OutResult.InputFailure.Status = ECookInputStatus::LimitExceeded;

					OutResult.RetainedOutputBytes = RetainedOutputBytes;
					OutResult.RequestedPackageBytes = PackageBytes;
					OutResult.RequestedBulkBytes = BulkBytes;
					OutResult.MaximumOutputBytes = MaximumOutputBytes;
					return false;
				}
				RetainedOutputBytes += PackageBytes + BulkBytes;
				OutResult.PeakRetainedBytes = std::max(OutResult.PeakRetainedBytes, RetainedOutputBytes + Inputs.GetRetainedBytes());
				return true;
			};
			uint64 MaterialCodeBytes = 0;
			auto RetainMaterialCode = [&](FXxHash128 Hash, FSharedByteBuffer Code) -> bool {
				if (MaterialCode.contains(Hash)) return true;
				if (!RetainOutput(Code.size(), 0)) return false;
				MaterialCodeBytes += Code.size();
				MaterialCode.emplace(Hash, std::move(Code));
				return true;
			};
			auto InputFailure = [&](const FCookInputResult& Result) -> bool {
				OutResult.InputFailure = Result;

				return Finish(Result.Status == ECookInputStatus::Cancelled
					? ECookRunStatus::Cancelled : ECookRunStatus::Failed,
					Result.Status == ECookInputStatus::Cancelled ? ECookRunError::Cancelled : ECookRunError::InputFailed);
			};
			bool bPrepared = false;
			try
			{
				bPrepared = [&]() -> bool {
					FAssetReferenceStoreCapture ExternalRoots;
					if (auto Result = CaptureAssetReferenceStores(ExternalRoots); !Result) return InputFailure(ToCookInputResult(Result));
					const auto Acquired = Inputs.Acquire(Roots, ExternalRoots, *AssetManager, NeverCook, Trace ? &*Trace : nullptr);
					if (Trace)
					{
						if (Acquired && Trace->Result.Selection == "not-evaluated")
							Trace->Result.Selection = std::ranges::contains(NeverCook, Request.ExplainPackage) ? "NeverCook"
								: Inputs.GetRegistry().Catalog.FindExact(Request.ExplainPackage) ? "not reached from retained roots" : "not in authored catalog";
						const auto Rule = RuleSources.find(Request.ExplainPackage);
						if (Rule != RuleSources.end() && std::ranges::contains(NeverCook, Request.ExplainPackage))
							Trace->Result.PolicyRule = Rule->second;
					}
					if (!Acquired) return InputFailure(Acquired);
					for (const auto& Path : Inputs.GetOmittedPackages())
						OutResult.Packages.push_back({{}, Path, std::string(CookPackageSerializer), ECookPackageStatus::Omitted, ECookOperationStage::Discovery});
					const auto& Packages = Inputs.GetPackages();
					const auto& Catalog = Inputs.GetRegistry().Catalog;
					for (size_t Index = 0; Index < Packages.size(); ++Index)
					{
						OutResult.Stage = ECookOperationStage::Prepare;
						if (IsCancelled(Request.IsCancelled))
							return Finish(ECookRunStatus::Cancelled, ECookRunError::Cancelled);
						const FPackagePath& Path = Packages[Index];
						OutResult.CurrentPackage = Path;
						OutResult.Stage = ECookOperationStage::Load;
						if (Request.ReportProgress) Request.ReportProgress({ECookOperationStage::Load, Path, Index, Packages.size()});
						if (Injected(ECookOperationStage::Load, Index))
							return Finish(ECookRunStatus::Failed, ECookRunError::LoadInjectedFailure);
						if (auto Result = CheckInputs(); !Result) return InputFailure(Result);
						const FPackageData* Data = Catalog.FindExact(Path);
						if (!Data) return Finish(ECookRunStatus::Failed, ECookRunError::StaleRegistry);
						if (Data->TopLevelAssets.empty())
							return Finish(ECookRunStatus::Failed, ECookRunError::MissingTopLevelAsset);
						OutResult.CurrentSerializer = CookPackageSerializer;
						OutResult.AssetIdentity = Path.ToString();
						const auto& Dependencies = Inputs.GetDependencies(Path);
						FXxHash128 Fingerprint;
						if (const auto Fingerprinted = FingerprintCookBuildDependencies(Dependencies, Fingerprint); !Fingerprinted)
						{
							OutResult.FingerprintCause = Fingerprinted;
							return Finish(ECookRunStatus::Failed, ECookRunError::FingerprintFailed);
						}
						const bool Complete = Inputs.CanReuseOutput(Path);
						auto TryReuse = [&](const FPackagePath& Output, std::string_view Serializer,
							const std::vector<FCookBuildDependency>& Current, const FXxHash128* ExpectedFingerprint, FCookSavePlan& Cached) {
							const auto Found = PriorEntries.find(Output.ToString());
							const auto* Prior = Found == PriorEntries.end() ? nullptr : Found->second;
							auto* Why = Trace && Request.ExplainPackage == Output ? &Trace->Result : nullptr;
							if (Why && Prior) ExplainInputChanges(Prior->BuildDependencies, Current, *Why);
							FByteBuffer Header;
							std::string_view Reason;
							if (Request.IncrementalPolicy == ECookIncrementalPolicy::Disabled) Reason = "incremental disabled";
							else if (!bHasPreviousState) Reason = "no compatible prior state and manifest";
							else if (!Prior) Reason = "no previous output for package";
							else if (!Complete) Reason = "incomplete build dependency declarations";
							else if (Prior->Serializer != Serializer || Prior->SerializerVersion != CookPackageSerializerVersion) Reason = "serializer changed or requires capture";
							else if (Prior->BuildDependencies != Current) Reason = "build inputs changed";
							else if (ExpectedFingerprint && Prior->InputFingerprint != *ExpectedFingerprint) Reason = "input fingerprint mismatch";
							else if (!HasPriorCode(*Prior)) Reason = "prior shader library is missing required material code";
							else if (!ReadCachedCookPlan(Request, *Prior, PreviousManifest, [&] { return CheckInputs().Succeeded(); }, Cached, Header))
								Reason = "prior output failed manifest or file validation";
							else
							{
								if (Header.size() > MaximumCookRegistryBytes - ReusedHeaderBytes)
									throw std::runtime_error("Reused package headers exceed the Cooked Registry size limit.");
								ReusedHeaderBytes += Header.size();
								ReusedHeaders.emplace(Cached.VirtualPath, std::move(Header));
								Reason = "cook-hit";
							}
							if (Why) Why->ReuseDecision = Reason;
							return Reason == "cook-hit";
						};
						FCookSavePlan CachedPlan;
						const bool bCookHit = TryReuse(Path, CookPackageSerializer, Dependencies, &Fingerprint, CachedPlan);
						if (auto Result = CheckInputs(); !Result) return InputFailure(Result);
						if (bCookHit)
						{
							const FCookStateEntry& Hit = *PriorEntries.at(Path.ToString());
							Plans.push_back(std::move(CachedPlan));
							NewState.Entries.push_back(Hit);
							OutResult.ReusedBytes += Hit.PackageSize + Hit.SegmentSize;
							OutResult.Packages.push_back({{}, Path, Hit.Serializer, ECookPackageStatus::CookHit, ECookOperationStage::Capture, Hit.PackageSize, Hit.SegmentSize});
							continue;
						}

						const auto LoadResult = LoadScope.LoadPackageDetailed(Path);
						if (!LoadResult) return InputFailure(IsCancelled(Request.IsCancelled)
							? FCookInputResult{ECookInputStatus::Cancelled, LoadResult.error()}
							: ToCookInputResult(std::unexpected(LoadResult.error())));
						DPackage* AuthoredPackage = *LoadResult;
						FCookContext Context(Request.TargetPlatform, Request.TargetProfile, Request.bRetainEditorOnlyData);
						Context.SetCancellationCheck(Request.IsCancelled);
						Context.SetInputReader([&](auto Kind, auto Name, FByteBuffer& Bytes) {
							return Inputs.ReadInput(Path, Kind, Name, Bytes);
						});

						if (Injected(ECookOperationStage::Prepare, Index))
							return Finish(ECookRunStatus::Failed, ECookRunError::PrepareInjectedFailure);
						if (!AuthoredPackage)
							return Finish(ECookRunStatus::Failed, ECookRunError::MissingPackage);
						DWorld* PartitionWorld = nullptr;
						for (auto* Export : AuthoredPackage->GetTopLevelAssets())
							if (auto* Candidate = Cast<DWorld>(Export); Candidate && Candidate->GetWorldPartition())
							{
								if (PartitionWorld) return PolicyFailure("Multiple partition Worlds in one package.");
								PartitionWorld = Candidate;
							}
						std::map<std::string, std::vector<FCookBuildDependency>> CellInputs;
						std::vector<FCookSavePlan> ReusedCells;
						auto TryReuseCell = [&](const FPackagePath& CellPath, FXxHash128 Key) {
							auto& Local = CellInputs[CellPath.ToString()];
							Local = Dependencies;
							// Replace only this owning map's source bytes. Keep target, native
							// schema, owned bulk and all external dependency identities.
							auto Source = std::ranges::find_if(Local, [&](const auto& Input) {
								return Input.Kind == ECookBuildDependencyKind::SourcePackage && Input.LogicalName == Path.ToString();
							});
							if (Source == Local.end()) throw std::runtime_error("Missing map source dependency.");
							FBinaryWriter Writer;
							Writer.WriteHash128(Key);
							Source->Value = Writer.TakeBytes();
							if (Trace && Request.ExplainPackage == CellPath)
							{
								Trace->Select(Path, "included");
								Trace->Result.Chain.push_back({CellPath, "generated partition cell"});
							}
							FCookSavePlan Cached;
							if (!TryReuse(CellPath, "partition-cell", Local, nullptr, Cached)) return false;
							Cached.SourcePackagePath = CellPath;
							ReusedCells.push_back(std::move(Cached));
							return true;
						};
						const auto Prepared = PartitionWorld ? FWorldPartitionCook::Capture(*PartitionWorld, Context, TryReuseCell)
							: Context.AddPackage(Path.ToString(), AuthoredPackage);
						if (auto Result = CheckInputs(); !Result) return InputFailure(Result);
						if (Prepared.Error.Code == ECookPlanError::Canceled)
							return Finish(ECookRunStatus::Cancelled, ECookRunError::Cancelled);
						if (!Prepared)
						{
							OutResult.PreparationCause = std::make_shared<FCookPlanError>(Prepared.Error);
							return Finish(ECookRunStatus::Failed, ECookRunError::PreparationFailed);
						}
						if (Injected(ECookOperationStage::Capture, Index))
							return Finish(ECookRunStatus::Failed, ECookRunError::CaptureInjectedFailure);
						std::vector<FCookSavePlan> PackagePlans;
						const auto Captured = Context.TakeSavePlans(PackagePlans);
						if (!Captured || (!PartitionWorld && PackagePlans.size() != 1)
							|| std::ranges::count(PackagePlans, Path.ToString(), &FCookSavePlan::VirtualPath) != 1)
						{
							FCookCaptureResult Failure{.Error = Captured ? ECookCaptureError::PlanCount : ECookCaptureError::Finalization,
								.Package = Path, .Serializer = std::string(CookPackageSerializer), .ActualPlans = PackagePlans.size()};
							if (!Captured) Failure.PlanCause = Captured.Error;
							OutResult.CaptureCause = std::make_shared<FCookCaptureResult>(std::move(Failure));
							return Finish(ECookRunStatus::Failed, ECookRunError::CaptureFailed);
						}
						PackagePlans.append_range(std::move(ReusedCells) | std::views::as_rvalue);
						for (auto& Plan : PackagePlans)
						{
							const auto& OutputPath = Plan.SourcePackagePath;
							if (OutputPath != Path && Catalog.FindExact(OutputPath))
								return InputFailure({ECookInputStatus::InvalidDependency, "Generated package shadows " + OutputPath.ToString()});
							if (Plan.bReuseExistingOutput)
							{
								const auto& Hit = *PriorEntries.at(Plan.VirtualPath);
								NewState.Entries.push_back(Hit);
								OutResult.ReusedBytes += Hit.PackageSize + Hit.SegmentSize;
								OutResult.Packages.push_back({{}, OutputPath, Hit.Serializer, ECookPackageStatus::CookHit,
									ECookOperationStage::Capture, Hit.PackageSize, Hit.SegmentSize});
								Plans.push_back(std::move(Plan));
								continue;
							}
							const bool IsCell = OutputPath != Path;
							const auto& OutputInputs = IsCell ? CellInputs.at(Plan.VirtualPath) : Dependencies;
							if (!FingerprintCookBuildDependencies(OutputInputs, Plan.InputFingerprint))
								return Finish(ECookRunStatus::Failed, ECookRunError::FingerprintFailed);
							Plan.Serializer = IsCell ? "partition-cell" : PartitionWorld ? "partition-world" : CookPackageSerializer;
							Plan.SerializerVersion = CookPackageSerializerVersion;
							Plan.BuildProvenance = CookPackageStatusName(ECookPackageStatus::Captured);
							if (!RetainOutput(Plan.PackageFileSize, Plan.SegmentFileSize)) return Finish(ECookRunStatus::Failed, ECookRunError::OutputLimit);
							OutResult.ChangedBytes += Plan.PackageFileSize + Plan.SegmentFileSize;
							NewState.Entries.push_back(MakeCookStateEntry(Plan));
							for (auto& [Hash, Code] : Plan.MaterialShaderCode)
							{
								if (!RetainMaterialCode(Hash, FSharedByteBuffer::Take(std::move(Code))))
									return Finish(ECookRunStatus::Failed, ECookRunError::OutputLimit);
							}
							Plan.MaterialShaderCode.clear();
							OutResult.Packages.push_back({{}, OutputPath, Plan.Serializer, ECookPackageStatus::Captured, ECookOperationStage::Capture, Plan.PackageFileSize, Plan.SegmentFileSize});
							NewState.Entries.back().BuildDependencies = OutputInputs;
							if (auto Result = CheckInputs(); !Result) return InputFailure(Result);
							Plans.push_back(std::move(Plan));
						}
					}
					NewState.Inputs = Inputs.TakeProjections();
					// Native runtime programs are needed even when no asset retains them.
					if (Packages.empty() && !Request.bCapturePluginSnapshot) return true;
					if (Request.ReportProgress) Request.ReportProgress({ECookOperationStage::StageAuxiliary, {}, Packages.size(), Packages.size()});
					if (Injected(ECookOperationStage::StageAuxiliary, 0))
						return Finish(ECookRunStatus::Failed, ECookRunError::AuxiliaryInjectedFailure);
					// Hits carry references in CookState. Copy only code still reachable in this generation.
					for (const auto& Entry : NewState.Entries)
						for (const auto& Hash : Entry.MaterialShaderHashes)
							if (!MaterialCode.contains(Hash) && !RetainMaterialCode(Hash, PreviousLibrary.FindMaterialCode(Hash)))
								return Finish(ECookRunStatus::Failed, ECookRunError::OutputLimit);
					FByteBuffer ShaderBytes;
					if (const auto ShaderResult = BuildCookedShaderLibrary(ShaderPlatform, EShaderTargetProfile::Game, ShaderBytes, Request.IsCancelled, MaterialCode); !ShaderResult)
					{
						OutResult.ShaderDiagnostic = ShaderResult.Error;
						return ShaderResult.Status == EShaderBuildStatus::Canceled
							? Finish(ECookRunStatus::Cancelled, ECookRunError::Cancelled)
							: Finish(ECookRunStatus::Failed, ECookRunError::ShaderLibraryFailed);
					}
					MaterialCode.clear();
					PreviousLibrary = {};
					RetainedOutputBytes -= MaterialCodeBytes;
					if (!RetainOutput(ShaderBytes.size(), 0)) return Finish(ECookRunStatus::Failed, ECookRunError::OutputLimit);
					AuxiliaryOutputs.push_back({ECookManifestEntryKind::ShaderLibrary,
						std::string(ShaderCookedLibraryRelativePath), std::move(ShaderBytes)});
					AuxiliaryOutputs.back().Digest = FXxHash128::HashBuffer(AuxiliaryOutputs.back().Bytes);
					if (auto Result = CheckInputs(); !Result) return InputFailure(Result);
					OutResult.PeakRetainedBytes = std::max(OutResult.PeakRetainedBytes,
						RetainedOutputBytes + Inputs.GetRetainedBytes());
					return true;
				}();
			}
			catch (const std::exception& Error)
			{
				return InputFailure({ECookInputStatus::InvalidDependency, Error.what()});
			}
			if (!bPrepared) return false;

			// Rows follow the encoded manifest's relative-file ordering, including generated packages.
			std::map<std::string, const FCookSavePlan*> Ordered;
			for (const auto& Plan : Plans)
				if (!Ordered.emplace(RelativePackagePath(Plan.VirtualPath), &Plan).second)
					return PolicyFailure("Cook generators produced colliding package paths.");
			BulkContainer::FBoundedWriter Index(MaximumCookRegistryBytes);
			Index.Write(CookRegistryMagic);
			Index.Write(CookRegistryVersion);
			Index.Write(static_cast<uint64>(Ordered.size()));
			for (const auto& [Relative, Plan] : Ordered)
			{
				if (auto Check = CheckInputs(); !Check) return InputFailure(Check);
				const FByteView Bytes = Plan->bReuseExistingOutput
					? FByteView(ReusedHeaders.at(Plan->VirtualPath)) : FByteView(Plan->PackageBytes);
				FBinaryEnvelopePreamble Preamble;
				if (!ParseBinaryEnvelopePrefix(Bytes, Plan->PackageFileSize, {16ull << 20, 1ull << 30}, Preamble)
					|| Preamble.HeaderBytes > Bytes.size())
					return PolicyFailure("Invalid Cook registry front matter in " + Relative);
				Index.Write(Plan->PackageDigest.HashLow);
				Index.Write(Plan->PackageDigest.HashHigh);
				Index.Write(Preamble.HeaderBytes);
				if (!Index.Write(Bytes.first(static_cast<size_t>(Preamble.HeaderBytes))))
					return PolicyFailure("Cooked registry index exceeds its size limit.");
				ReusedHeaders.erase(Plan->VirtualPath);
			}
			FCookAuxiliaryOutput Output{ECookManifestEntryKind::RegistryIndex, CookRegistryFilename};
			if (!RetainOutput(Index.Tell(), 0)) return Finish(ECookRunStatus::Failed, ECookRunError::OutputLimit);
			if (!Index.TryTake(Output.Bytes)) return PolicyFailure("Failed to encode Cook registry index.");
			Output.Digest = FXxHash128::HashBuffer(Output.Bytes);
			AuxiliaryOutputs.push_back(std::move(Output));
			std::ranges::sort(AuxiliaryOutputs, {}, &FCookAuxiliaryOutput::RelativePath);
		}
		std::ranges::sort(Plans, {}, &FCookSavePlan::VirtualPath);
		std::ranges::sort(NewState.Entries, {}, &FCookStateEntry::VirtualPackagePath);
		if (Request.bDryRun) return Finish(ECookRunStatus::Succeeded, ECookRunError::None);
		std::unique_ptr<ICookOutputStore> OwnedStore;
		if (!OutputStore)
		{
			OwnedStore = CreateLocalLooseCookOutputStore(Request.OutputRoot, Request.TargetPlatform, Request.TargetProfile);
			OutputStore = OwnedStore.get();
		}
		FCookPublishResult PublishResult = OutputStore->Publish(
			Plans, AuxiliaryOutputs, NewState, OutResult, Request.IsCancelled, ShouldFail);
		if (!PublishResult)
		{
			OutResult.PublicationCause = std::make_shared<FCookPublishResult>(PublishResult);
			if (PublishResult.Status == ECookPublishStatus::Cancelled)
				return Finish(ECookRunStatus::Cancelled, ECookRunError::Cancelled);
			return Finish(ECookRunStatus::Failed, ECookRunError::PublicationFailed);
		}
		return Finish(ECookRunStatus::Succeeded, ECookRunError::None);
	}
} // namespace Durin
