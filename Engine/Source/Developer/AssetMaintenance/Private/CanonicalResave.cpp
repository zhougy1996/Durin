#include "Asset/Testing/PackageSaveTesting.h"
#include "Asset/Load.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "Asset/LoadAudit.h"
#include "AssetMaintenance/CanonicalResave.h"
#include "Asset/EditorBulkDataStorage.h"
#include "Asset/PackageSerialization.h"

#include "DObject/PackageFormat.h"
#include "AssetRegistry/Publication.h"
#include "Hash/XxHash.h"
#include "Json/Json.h"
#include "DObject/Package.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/StrongObjectPtr.h"
#include "Misc/FileHelper.h"
#include "Misc/FileTime.h"
#include "Misc/Paths.h"
#include "Misc/MountPaths.h"
#include "Texture/Texture.h"
#include "Texture/Texture2D.h"
#include "Texture/TextureCube.h"
#include "Texture/VolumeTexture.h"

namespace Durin
{
	namespace
	{
		struct FCanonicalResaveFileSnapshot
		{
			std::filesystem::path Path;
			FByteBuffer Bytes;
			bool bExisted = false;
		};

		auto CaptureFileSnapshot(const std::filesystem::path& Path,
			FCanonicalResaveFileSnapshot& OutSnapshot) -> bool
		{
			OutSnapshot = {.Path = Path};
			std::error_code Error;
			const std::filesystem::file_status Status =
				std::filesystem::status(Path, Error);
			if (Error == std::errc::no_such_file_or_directory)
			{
				Error.clear();
				return true;
			}
			if (Error || (!std::filesystem::is_regular_file(Status)
				&& std::filesystem::exists(Status))) return false;
			OutSnapshot.bExisted = std::filesystem::is_regular_file(Status);
			if (!OutSnapshot.bExisted) return true;
			auto Bytes = FFileHelper::LoadFileToArray(Path);
			if (!Bytes) return false;
			OutSnapshot.Bytes = std::move(*Bytes);
			return true;
		}

		auto RestoreFileSnapshot(const FCanonicalResaveFileSnapshot& Snapshot) -> bool
		{
			if (Snapshot.bExisted)
				return FFileHelper::SaveArrayToFileAtomically(Snapshot.Bytes, Snapshot.Path).has_value();
			std::error_code Error;
			const bool bRemoved = std::filesystem::remove(Snapshot.Path, Error);
			return !Error || (!bRemoved && Error == std::errc::no_such_file_or_directory);
		}

		auto StatusName(EAssetCanonicalResavePackageStatus Status) -> std::string_view
		{
			switch (Status)
			{
			case EAssetCanonicalResavePackageStatus::Skipped: return "Skipped";
			case EAssetCanonicalResavePackageStatus::Ready: return "Ready";
			case EAssetCanonicalResavePackageStatus::Resaved: return "Resaved";
			case EAssetCanonicalResavePackageStatus::Blocked: return "Blocked";
			case EAssetCanonicalResavePackageStatus::Failed: return "Failed";
			case EAssetCanonicalResavePackageStatus::Cancelled: return "Cancelled";
			case EAssetCanonicalResavePackageStatus::Stale: return "Stale";
			}
			return "Failed";
		}

		auto KindName(EAssetReflectedIdentityKind Kind) -> std::string_view
		{
			switch (Kind)
			{
			case EAssetReflectedIdentityKind::Class: return "Class";
			case EAssetReflectedIdentityKind::Struct: return "Struct";
			case EAssetReflectedIdentityKind::Enum: return "Enum";
			case EAssetReflectedIdentityKind::Property: return "Property";
			}
			return "Class";
		}

		auto LocationName(EAssetSerializedIdentityLocation Location) -> std::string_view
		{
			switch (Location)
			{
			case EAssetSerializedIdentityLocation::PackageHeader: return "PackageHeader";
			case EAssetSerializedIdentityLocation::ObjectRecord: return "ObjectRecord";
			case EAssetSerializedIdentityLocation::Schema: return "Schema";
			case EAssetSerializedIdentityLocation::TypeDescriptor: return "TypeDescriptor";
			}
			return "PackageHeader";
		}

		auto IsSelected(const FPackagePath& Path, const FAssetCanonicalResaveSelection& Selection) -> bool
		{
			if (Selection.bWholeProject || (Selection.Mounts.empty() && Selection.Folders.empty()
				&& Selection.Packages.empty())) return true;
			if (std::ranges::contains(Selection.Packages, Path)) return true;
			if (std::ranges::any_of(Selection.Folders, [&](const std::string& Folder) {
				const std::string_view Value = Path.GetView();
				return Value.starts_with(Folder) && Value.size() > Folder.size()
					&& Value[Folder.size()] == '/';
			})) return true;
			return std::ranges::any_of(Selection.Mounts, [&](const std::string& Mount) {
				const std::string_view Value = Path.GetView();
				return Value.starts_with(Mount) && Value.size() > Mount.size() && Value[Mount.size()] == '/';
			});
		}

		auto FingerprintMatches(const FAssetPackageFingerprint& Fingerprint,
			FByteView Bytes, std::string_view PhysicalPath) -> bool
		{
			std::error_code Error;
			const auto Time = std::filesystem::last_write_time(PhysicalPath, Error);
			return !Error && Fingerprint.FileSize == Bytes.size()
				&& Fingerprint.LastWriteTimeTicks == FileTime::ToStableTicks(Time)
				&& Fingerprint.ContentHash == FXxHash128::HashBuffer(Bytes);
		}

		auto AppendPackages(FJsonNodeRef Packages, const FAssetCanonicalResavePlan& Plan) -> void
		{
			for (const auto& Package : Plan.Packages)
			{
				FJsonNodeRef Node = Packages.AppendObject();
				Node.SetChildValue("packagePath", Package.PackagePath.GetView());
				Node.SetChildValue("physicalPath", Package.PhysicalPath);
				Node.SetChildValue("status", StatusName(Package.Status));
				Node.SetChildValue("loaded", Package.bLoaded);
				Node.SetChildValue("dirty", Package.bDirty);
				Node.SetChildValue("plainResave", Package.bPlainResaveRequested);
				Node.SetChildValue("recompressTextureSources", Package.bRecompressTextureSources);
				FJsonNodeRef Sources = Node.AddArray("textureSources");
				for (const auto& Source : Package.TextureSources)
				{
					auto Item = Sources.AppendObject();
					Item.SetChildValue("objectPath", Source.ObjectPath);
					Item.SetChildValue("identity", Source.Identity);
					Item.SetChildValue("decodedHash", Source.DecodedHash);
					Item.SetChildValue("bulkInstance", Source.BulkInstance);
					Item.SetChildValue("descriptor", Source.Descriptor);
					Item.SetChildValue("decodedBytes", Source.DecodedBytes);
					Item.SetChildValue("storedBytesBefore", Source.StoredBytesBefore);
					Item.SetChildValue("storedBytesAfter", Source.StoredBytesAfter);
					Item.SetChildValue("changed", Source.bChanged);
				}
				FJsonNodeRef EvidenceArray = Node.AddArray("evidence");
				for (const auto& Evidence : Package.Evidence)
				{
					FJsonNodeRef EvidenceNode = EvidenceArray.AppendObject();
					EvidenceNode.SetChildValue("storedIdentity", Evidence.StoredIdentity);
					EvidenceNode.SetChildValue("currentIdentity", Evidence.CurrentIdentity);
					EvidenceNode.SetChildValue("kind", KindName(Evidence.Kind));
					EvidenceNode.SetChildValue("location", LocationName(Evidence.Location));
					EvidenceNode.SetChildValue("logicalPath", Evidence.LogicalPath);
				}
				FJsonNodeRef DeprecatedRouteEvidence = Node.AddArray("deprecatedRouteEvidence");
				for (const auto& Evidence : Package.DeprecatedRouteEvidence)
				{
					FJsonNodeRef EvidenceNode = DeprecatedRouteEvidence.AppendObject();
					EvidenceNode.SetChildValue("objectPath", Evidence.ObjectPath);
					EvidenceNode.SetChildValue("declaringType", Evidence.DeclaringType);
					EvidenceNode.SetChildValue("storedFieldName", Evidence.StoredFieldName);
					EvidenceNode.SetChildValue("deprecatedPropertyName", Evidence.DeprecatedPropertyName);
				}
				FJsonNodeRef Diagnostics = Node.AddArray("diagnostics");
				for (const auto& Diagnostic : Package.Diagnostics)
					Diagnostics.AppendValue(Diagnostic);
			}
		}
	}

	auto PlanAssetCanonicalResaves(std::span<const FAssetPackageCompatibilityRecord> Records,
		const FAssetCanonicalResaveSelection& Selection,
		const FAssetCompatibilityCancellationCheck& IsCancellationRequested)
		-> FAssetCanonicalResavePlan
	{
		FAssetCanonicalResavePlan Plan;
		Plan.RegistryRevision = GetAssetCatalogRevision();
		std::vector<const FAssetPackageCompatibilityRecord*> Sorted;
		for (const auto& Record : Records)
			if (IsSelected(Record.PackagePath, Selection)) Sorted.push_back(&Record);
		std::ranges::sort(Sorted, [](const auto* Left, const auto* Right) {
			return Left->PackagePath.GetView() < Right->PackagePath.GetView();
		});
		for (const auto* Record : Sorted)
		{
			if (IsCancellationRequested && IsCancellationRequested())
			{
				Plan.Status = EAssetCanonicalResavePlanStatus::Cancelled;
				break;
			}
			DPackage* Loaded = FindResidentPackage(Record->PackagePath);
			FAssetCanonicalResavePackagePlan& Package = Plan.Packages.emplace_back();
			Package.PackagePath = Record->PackagePath;
			Package.PhysicalPath = Record->PhysicalPath;
			Package.Fingerprint = Record->Fingerprint;
			Package.bLoaded = Loaded != nullptr;
			Package.bDirty = Loaded && Loaded->IsDirty();
			const bool bHasAsset = std::ranges::any_of(Record->TopLevelAssets,
				[](const FAssetData& Asset) { return !Asset.IsRedirector(); });
			Package.bPlainResaveRequested = bHasAsset
				&& Selection.bAllowPlainResave
				&& std::ranges::contains(Selection.Packages, Record->PackagePath);
			Package.bRecompressTextureSources = Selection.bRecompressTextureSources
				&& bHasAsset;
			Package.Evidence = Record->CanonicalizationEvidence;
			Package.DeprecatedRouteEvidence = Record->DeprecatedRouteEvidence;
			if (Record->Inspection != EAssetCompatibilityInspection::Ready
				|| Record->Compatibility != EAssetPackageCompatibility::Compatible)
				Package.Diagnostics.push_back("CompatibilityBlocked: package inspection is not compatible and ready.");
			if (Record->Freshness != EAssetCompatibilityFreshness::Current)
				Package.Diagnostics.push_back("StaleFingerprint: package changed during inspection.");
			const auto Mount =
				FMountPaths::FindMountForVirtualPath(Record->PackagePath.GetView());
			if (!Mount || !Mount->Mount->bContentWritable)
				Package.Diagnostics.push_back("ReadOnlyMount: package is not on an content-writable mount.");
			if (Package.bDirty)
				Package.Diagnostics.push_back("DirtyConflict: loaded package has authored changes.");
			if (!Package.Diagnostics.empty()) Package.Status = EAssetCanonicalResavePackageStatus::Blocked;
			else if (Package.Evidence.empty() && Package.DeprecatedRouteEvidence.empty()
				&& !Package.bPlainResaveRequested && !Package.bRecompressTextureSources)
				Package.Status = EAssetCanonicalResavePackageStatus::Skipped;
			else Package.Status = EAssetCanonicalResavePackageStatus::Ready;
		}
		return Plan;
	}

	auto ApplyAssetCanonicalResaves(FAssetCanonicalResavePlan Plan,
		const FReflectionCompatibilityCatalog& Catalog,
		const FAssetCanonicalResaveApplyOptions& Options,
		const FAssetCompatibilityCancellationCheck& IsCancellationRequested)
		-> FAssetCanonicalResaveApplyResult
	{
		FAssetCanonicalResaveApplyResult Result{.Plan = std::move(Plan)};
		if (Result.Plan.Status != EAssetCanonicalResavePlanStatus::Completed)
		{
			Result.Status = EAssetCanonicalResaveApplyStatus::Cancelled;
			Result.Diagnostic = "CanonicalResaveCancelled: planning did not complete.";
			return Result;
		}
		if (Result.Plan.RegistryRevision != GetAssetCatalogRevision())
		{
			Result.Status = EAssetCanonicalResaveApplyStatus::Blocked;
			Result.Diagnostic = "CanonicalResaveRegistryStale: registry changed after planning.";
			return Result;
		}
		if (Options.MaximumPackagesPerBatch == 0
			|| Options.MaximumPackagesPerBatch > MaximumCanonicalResaveBatchPackages)
		{
			Result.Status = EAssetCanonicalResaveApplyStatus::Blocked;
			Result.Diagnostic = "CanonicalResaveBatchLimitInvalid: requested batch size is outside the supported bound.";
			return Result;
		}
		if (std::ranges::any_of(Result.Plan.Packages, [](const auto& Package) {
			return Package.Status == EAssetCanonicalResavePackageStatus::Blocked; }))
		{
			Result.Status = EAssetCanonicalResaveApplyStatus::Blocked;
			Result.Diagnostic = "CanonicalResaveApplyBlocked: selected plan contains blockers.";
			return Result;
		}

		size_t Completed = 0;
		for (size_t Index = 0; Index < Result.Plan.Packages.size(); ++Index)
		{
			auto& PackagePlan = Result.Plan.Packages[Index];
			if (PackagePlan.Status != EAssetCanonicalResavePackageStatus::Ready) continue;
			if (IsCancellationRequested && IsCancellationRequested())
			{
				PackagePlan.Status = EAssetCanonicalResavePackageStatus::Cancelled;
				Result.Status = Completed ? EAssetCanonicalResaveApplyStatus::Partial
					: EAssetCanonicalResaveApplyStatus::Cancelled;
				Result.Diagnostic = "CanonicalResaveCancelled: admission stopped before the next package.";
				return Result;
			}
			if (Options.ShouldFail && Options.ShouldFail(EAssetCanonicalResaveApplyPhase::Revalidate, Index))
			{
				PackagePlan.Status = EAssetCanonicalResavePackageStatus::Failed;
				Result.Status = Completed ? EAssetCanonicalResaveApplyStatus::Partial : EAssetCanonicalResaveApplyStatus::Failed;
				Result.Diagnostic = "Injected canonical-resave revalidation failure.";
				return Result;
			}
			auto BeforeBytes = FFileHelper::LoadFileToArray(PackagePlan.PhysicalPath);
			if (!BeforeBytes
				|| !FingerprintMatches(PackagePlan.Fingerprint, *BeforeBytes, PackagePlan.PhysicalPath))
			{
				PackagePlan.Status = EAssetCanonicalResavePackageStatus::Stale;
				PackagePlan.Diagnostics.push_back("StaleFingerprint: package changed after planning.");
				Result.Status = Completed ? EAssetCanonicalResaveApplyStatus::Partial
					: EAssetCanonicalResaveApplyStatus::Failed;
				Result.Diagnostic = PackagePlan.Diagnostics.back();
				return Result;
			}
			std::filesystem::path BulkPath(PackagePlan.PhysicalPath);
			BulkPath.replace_extension(".dbulk");
			FCanonicalResaveFileSnapshot BulkSnapshot;
			if (!CaptureFileSnapshot(BulkPath, BulkSnapshot))
			{
				PackagePlan.Status = EAssetCanonicalResavePackageStatus::Failed;
				PackagePlan.Diagnostics.push_back(
					"CanonicalResaveSnapshotFailed: authored companion closure is unreadable.");
				Result.Status = Completed
					? EAssetCanonicalResaveApplyStatus::Partial
					: EAssetCanonicalResaveApplyStatus::Failed;
				Result.Diagnostic = PackagePlan.Diagnostics.back();
				return Result;
			}
			FAssetRegistryPublication RegistrySnapshot =
				CaptureAssetRegistryPublication();
			const auto RestorePriorClosure = [&]() {
				const auto PackageRestored = FFileHelper::SaveArrayToFileAtomically(*BeforeBytes, PackagePlan.PhysicalPath);
				const bool bBulkRestored = RestoreFileSnapshot(BulkSnapshot);
				RegistrySnapshot.ExpectedRevision = GetAssetCatalogRevision();
				const FAssetRegistryResult RegistryRestored =
					PublishAssetRegistryPublication(std::move(RegistrySnapshot));
				return PackageRestored && bBulkRestored
					&& static_cast<bool>(RegistryRestored);
			};

			DPackage* Package = FindResidentPackage(PackagePlan.PackagePath);
			const bool bWasLoaded = Package != nullptr;
			std::vector<FStrongObjectPtr> Residency;
			std::vector<std::pair<DTexture*, FTextureSource>> Originals;
			bool bStorageCommitted = false;
			const auto ReleaseLoaded = [&]() {
				if (!bStorageCommitted)
					for (auto& [Texture, Source] : Originals)
						(void)Texture->ReplaceSourceStorage(std::move(Source));
				Originals.clear();
				Residency.clear();
				if (!bWasLoaded)
					CollectGarbage(Durin::EObjectFlags::Standalone); // Explicit offline batch boundary, after dropping local source values.
				return std::expected<void, Durin::UnifiedError::FError>{};
			};
			if (!Package || !Package->IsFullyLoaded())
			{
				if (Options.ShouldFail && Options.ShouldFail(EAssetCanonicalResaveApplyPhase::LoadPackageDetailed, Index))
				{
					PackagePlan.Status = EAssetCanonicalResavePackageStatus::Failed;
					Result.Status = Completed ? EAssetCanonicalResaveApplyStatus::Partial : EAssetCanonicalResaveApplyStatus::Failed;
					Result.Diagnostic = "Injected canonical-resave load failure.";
					return Result;
				}
				FAssetLoadAudit Audit;
				std::optional<UnifiedError::FError> LoadError;
				{
					FScopedAssetLoadAudit Scope(Audit);
					Package = LoadPackage(PackagePlan.PackagePath, nullptr, &LoadError);
				}
				const bool bHasNonUpgradeMutation = std::ranges::any_of(Audit.Mutations, [](const FAssetLoadMutation& Mutation)
				{
					return Mutation.Kind == EAssetLoadMutationKind::NonUpgrade;
				});
				if (!Package || !Package->IsFullyLoaded() || bHasNonUpgradeMutation)
				{
					(void)ReleaseLoaded();
					PackagePlan.Status = EAssetCanonicalResavePackageStatus::Failed;
					Result.Status = Completed ? EAssetCanonicalResaveApplyStatus::Partial : EAssetCanonicalResaveApplyStatus::Failed;
					Result.Diagnostic = std::format("CanonicalResaveLoadRejected: {}",
						LoadError ? LoadError->ToString() : "load reported compatibility or mutation risk");
					Result.Cause = std::move(LoadError);
					return Result;
				}
			}
			Residency.emplace_back(Package);
			for (DObject* Asset : Package->GetTopLevelAssets()) Residency.emplace_back(Asset);
			if (Options.PrepareLoadedAsset)
			{
				std::expected<void, UnifiedError::FError> Prepared;
				for (DObject* Asset : Package->GetTopLevelAssets())
				{
					Prepared = Options.PrepareLoadedAsset(
						PackagePlan.PackagePath, Asset);
					if (!Prepared) break;
				}
				if (!Prepared)
				{
					(void)ReleaseLoaded();
					PackagePlan.Status = EAssetCanonicalResavePackageStatus::Failed;
					PackagePlan.Diagnostics.push_back(std::format(
						"CanonicalResavePrepareRejected: {}", Prepared.error().ToString()));
					Result.Status = Completed
						? EAssetCanonicalResaveApplyStatus::Partial
						: EAssetCanonicalResaveApplyStatus::Failed;
					Result.Diagnostic = PackagePlan.Diagnostics.back();
					return Result;
				}
			}
			if (Package->IsDirty())
			{
				(void)ReleaseLoaded();
				PackagePlan.Status = EAssetCanonicalResavePackageStatus::Blocked;
				PackagePlan.Diagnostics.push_back("DirtyConflict: package became dirty after planning.");
				Result.Status = Completed ? EAssetCanonicalResaveApplyStatus::Partial : EAssetCanonicalResaveApplyStatus::Blocked;
				Result.Diagnostic = PackagePlan.Diagnostics.back();
				return Result;
			}
			if (PackagePlan.bRecompressTextureSources)
			{
				std::vector<std::pair<DTexture*, FTextureSource>> Candidates;
				PackagePlan.TextureSources.clear();
				for (DObject* Asset : Package->GetTopLevelAssets())
				{
					auto* Texture = Cast<DTexture>(Asset);
					if (!Texture) continue;
					const auto& Source = Texture->GetSource();
					FTextureSource Candidate = Source;
					if (!Candidate.Recompress())
					{
						(void)ReleaseLoaded();
						PackagePlan.Status = EAssetCanonicalResavePackageStatus::Failed;
						Result.Status = Completed ? EAssetCanonicalResaveApplyStatus::Partial
							: EAssetCanonicalResaveApplyStatus::Failed;
						Result.Diagnostic = "TextureSourceRecompressionFailed: source validation or codec failed.";
						return Result;
					}
					auto& Record = PackagePlan.TextureSources.emplace_back();
					Record.ObjectPath = Texture->GetObjectPath();
					Record.Identity = Source.GetIdentity().ToString();
					Record.BulkInstance = Source.GetBulkData().GetInstanceId().ToString();
					Record.DecodedHash = FXxHash128::HashBuffer(Candidate.GetMipData().GetData().GetBytes()).ToString();
					Record.Descriptor = std::format("kind={} gamma={} channels={} transparency={}",
						static_cast<uint8>(Source.GetKind()), static_cast<uint8>(Source.GetGammaSpace()),
						Source.GetSourceChannelCount(), Source.GetTransparencyMask());
					for (const auto& Block : Source.GetBlocks())
						Record.Descriptor += std::format(" block={},{},{},{}", Block.Width, Block.Height, Block.Depth, Block.NumSlices);
					for (const auto& Layer : Source.GetLayers())
						Record.Descriptor += std::format(" layer={},{}", static_cast<uint8>(Layer.Format), Layer.NumMips);
					if (const auto* Image = Cast<DTexture2D>(Texture))
						Record.Descriptor += std::format(" build2d={},{},{},{},{},{}",
							static_cast<uint8>(Image->GetUsage()), Image->IsSRGB(), Image->GetMaxResolution(),
							static_cast<uint8>(Image->GetCompressionQuality()), static_cast<uint8>(Image->GetAlphaMipMode()),
							Image->GetAlphaCoverageThreshold());
					if (const auto* Cube = Cast<DTextureCube>(Texture))
						Record.Descriptor += std::format(" buildcube={},{},{},{},{},{}",
							static_cast<uint8>(Cube->GetSourceLayout()), Cube->IsSRGB(), Cube->GetPanoramaFaceDimension(),
							Cube->GetPanoramaExposureEV(), Cube->GetOriginalSourceWidth(), Cube->GetOriginalSourceHeight());
					if (const auto* Volume = Cast<DVolumeTexture>(Texture))
						Record.Descriptor += std::format(" buildvolume={},{}",
							static_cast<uint8>(Volume->GetBuildSettings().OutputFormat), static_cast<uint8>(Volume->GetBuildSettings().MipFilter));
					Record.DecodedBytes = Source.GetDecodedPayloadSize();
					Record.StoredBytesBefore = Source.GetBulkData().GetPayloadSize();
					Record.StoredBytesAfter = Candidate.GetBulkData().GetPayloadSize();
					Record.bChanged = Source.GetCompression() != Candidate.GetCompression()
						|| Source.GetBulkData().GetPayloadId() != Candidate.GetBulkData().GetPayloadId();
					if (Record.bChanged) Candidates.emplace_back(Texture, std::move(Candidate));
				}
				if (Options.bPreview || Candidates.empty())
				{
					const auto Released = ReleaseLoaded();
					if (!Released)
					{
						Result.Status = EAssetCanonicalResaveApplyStatus::Failed;
						Result.Diagnostic = Released.error().ToString();
						Result.Cause = Released.error();
						return Result;
					}
					PackagePlan.Status = Candidates.empty() ? EAssetCanonicalResavePackageStatus::Skipped
						: EAssetCanonicalResavePackageStatus::Ready;
					continue;
				}
				if (IsCancellationRequested && IsCancellationRequested())
				{
					(void)ReleaseLoaded();
					PackagePlan.Status = EAssetCanonicalResavePackageStatus::Cancelled;
					Result.Status = Completed ? EAssetCanonicalResaveApplyStatus::Partial
						: EAssetCanonicalResaveApplyStatus::Cancelled;
					return Result;
				}
				for (auto& [Texture, Candidate] : Candidates)
				{
					Originals.emplace_back(Texture, Texture->GetSource());
					if (!Texture->ReplaceSourceStorage(std::move(Candidate)))
					{
						(void)ReleaseLoaded();
						PackagePlan.Status = EAssetCanonicalResavePackageStatus::Failed;
						Result.Status = EAssetCanonicalResaveApplyStatus::Failed;
						Result.Diagnostic = "TextureSourceCommitRejected: source changed during preparation.";
						return Result;
					}
				}
			}
			else if (Options.bPreview)
			{
				(void)ReleaseLoaded();
				continue;
			}
			if (Options.ShouldFail && Options.ShouldFail(EAssetCanonicalResaveApplyPhase::SerializePackage, Index))
			{
				(void)ReleaseLoaded();
				PackagePlan.Status = EAssetCanonicalResavePackageStatus::Failed;
				Result.Status = Completed ? EAssetCanonicalResaveApplyStatus::Partial
					: EAssetCanonicalResaveApplyStatus::Failed;
				Result.Diagnostic = "Injected canonical-resave serialization failure.";
				return Result;
			}
			Testing::FScopedPackageSaveFault SaveFault([&](Testing::EPackageSaveFaultPoint Phase, size_t) {
				if (!Options.ShouldFail) return false;
				if (Phase == Testing::EPackageSaveFaultPoint::StagePackage)
					return Options.ShouldFail(EAssetCanonicalResaveApplyPhase::StagePackage, Index);
				if (Phase == Testing::EPackageSaveFaultPoint::PublishPackage)
					return Options.ShouldFail(EAssetCanonicalResaveApplyPhase::PublishPackage, Index);
				if (Phase == Testing::EPackageSaveFaultPoint::PublishRegistry)
					return Options.ShouldFail(EAssetCanonicalResaveApplyPhase::PublishRegistry, Index);
				return false;
			});
			const auto Save = SavePackageDetailed(Package);
			if (!Save)
			{
				(void)ReleaseLoaded();
				PackagePlan.Status = EAssetCanonicalResavePackageStatus::Failed;
				PackagePlan.Diagnostics.push_back((Save.Error ? Save.Error->ToString() : std::string{}));
				Result.Status = Completed ? EAssetCanonicalResaveApplyStatus::Partial
					: EAssetCanonicalResaveApplyStatus::Failed;
				Result.Diagnostic = (Save.Error ? Save.Error->ToString() : std::string{});
				return Result;
			}

			FAssetPackageCompatibilityRecord Verification;
			const bool bInjectedVerificationFailure = Options.ShouldFail
				&& Options.ShouldFail(EAssetCanonicalResaveApplyPhase::VerifyPackage, Index);
			std::expected<void, Durin::UnifiedError::FError> Verify = std::unexpected(Durin::UnifiedError::FError{Durin::PackageReadErrors::IoError, "Published package could not be reread."});
			if (FFileHelper::LoadFileToArray(PackagePlan.PhysicalPath))
			{
				FAssetPackageInspection Inspection;
				Verify = InspectAssetPackage(PackagePlan.PhysicalPath, Inspection);
				Verification.FormatVersion = Inspection.Header.FormatVersion;
				Verification.Compatibility = Verify
					? EAssetPackageCompatibility::Compatible
					: EAssetPackageCompatibility::Incompatible;
			}
			if (bInjectedVerificationFailure || !Verify
				|| Verification.Compatibility != EAssetPackageCompatibility::Compatible
				|| !Verification.CanonicalizationEvidence.empty()
				|| !Verification.DeprecatedRouteEvidence.empty())
			{
				const bool bRestored = RestorePriorClosure();
				Package->SetCanonicalResaveRecommended(true);
				PackagePlan.Status = EAssetCanonicalResavePackageStatus::Failed;
				PackagePlan.Diagnostics.push_back(bRestored
					? "CanonicalResaveVerificationFailed: prior package closure and registry were restored."
					: "CanonicalResaveRecoveryRequired: verification failed and the prior package closure or registry could not be restored.");
				(void)ReleaseLoaded();
				Result.Status = bRestored
					? (Completed ? EAssetCanonicalResaveApplyStatus::Partial : EAssetCanonicalResaveApplyStatus::Failed)
					: EAssetCanonicalResaveApplyStatus::RecoveryRequired;
				Result.Diagnostic = PackagePlan.Diagnostics.back();
				if (!Verify) Result.Cause = Verify.error();
				return Result;
			}
			if (Options.ShouldFail && Options.ShouldFail(EAssetCanonicalResaveApplyPhase::ReconcileRegistry, Index))
			{
				const bool bRestored = RestorePriorClosure();
				Package->SetCanonicalResaveRecommended(true);
				(void)ReleaseLoaded();
				PackagePlan.Status = EAssetCanonicalResavePackageStatus::Failed;
				PackagePlan.Diagnostics.push_back(bRestored
					? "CanonicalResaveRegistryReconciliationFailed: prior package closure and registry were restored."
					: "CanonicalResaveRecoveryRequired: registry reconciliation failed and the prior package closure or registry could not be restored.");
				Result.Status = bRestored
					? (Completed ? EAssetCanonicalResaveApplyStatus::Partial : EAssetCanonicalResaveApplyStatus::Failed)
					: EAssetCanonicalResaveApplyStatus::RecoveryRequired;
				Result.Diagnostic = PackagePlan.Diagnostics.back();
				return Result;
			}
			bStorageCommitted = true;
			Package->SetCanonicalResaveRecommended(false);
			if (!bWasLoaded)
			{
				auto Release = ReleaseLoaded();
				if (!Release)
				{
					PackagePlan.Status = EAssetCanonicalResavePackageStatus::Failed;
					Result.Status = EAssetCanonicalResaveApplyStatus::Partial;
					Result.Diagnostic = Release.error().ToString();
					Result.Cause = Release.error();
					return Result;
				}
			}
			PackagePlan.Status = EAssetCanonicalResavePackageStatus::Resaved;
			Result.ChangedPaths.push_back(PackagePlan.PhysicalPath);
			std::error_code CompanionError;
			if (BulkSnapshot.bExisted || std::filesystem::is_regular_file(BulkPath, CompanionError))
				Result.ChangedPaths.push_back(BulkPath.generic_string());
			++Completed;
		}
		Result.Status = EAssetCanonicalResaveApplyStatus::Succeeded;
		return Result;
	}

	auto SerializeAssetCanonicalResavePlanReport(const FAssetCanonicalResavePlan& Plan) -> std::string
	{
		FJsonDocument Document;
		FJsonNodeRef Root = Document.GetMutableRoot();
		Root.EnsureObject();
		Root.SetChildValue("schemaVersion", AssetCanonicalResaveReportSchemaVersion);
		Root.SetChildValue("operation", "canonical-resave");
		Root.SetChildValue("mode", "plan");
		Root.SetChildValue("status",
			Plan.Status == EAssetCanonicalResavePlanStatus::Completed ? "Completed" : "Cancelled");
		Root.SetChildValue("registryRevision", Plan.RegistryRevision);
		AppendPackages(Root.AddArray("packages"), Plan);
		return Document.ToString();
	}

	auto SerializeAssetCanonicalResaveApplyReport(const FAssetCanonicalResaveApplyResult& Result) -> std::string
	{
		auto ApplyStatusName = [](EAssetCanonicalResaveApplyStatus Status) -> std::string_view {
			switch (Status)
			{
			case EAssetCanonicalResaveApplyStatus::Succeeded: return "Succeeded";
			case EAssetCanonicalResaveApplyStatus::Partial: return "Partial";
			case EAssetCanonicalResaveApplyStatus::Cancelled: return "Cancelled";
			case EAssetCanonicalResaveApplyStatus::Blocked: return "Blocked";
			case EAssetCanonicalResaveApplyStatus::Failed: return "Failed";
			case EAssetCanonicalResaveApplyStatus::RecoveryRequired: return "RecoveryRequired";
			}
			return "Failed";
		};
		FJsonDocument Document;
		FJsonNodeRef Root = Document.GetMutableRoot();
		Root.EnsureObject();
		Root.SetChildValue("schemaVersion", AssetCanonicalResaveReportSchemaVersion);
		Root.SetChildValue("operation", "canonical-resave");
		Root.SetChildValue("mode", "apply");
		Root.SetChildValue("status", ApplyStatusName(Result.Status));
		Root.SetChildValue("diagnostic", Result.Diagnostic);
		AppendPackages(Root.AddArray("packages"), Result.Plan);
		return Document.ToString();
	}
}
