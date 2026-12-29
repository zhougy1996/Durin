#if DURIN_WITH_EDITOR
#include "TargetPlatform.h"
#include "Misc/PackageFilePath.h"
#endif
#include "Asset/RegistryOperations.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "Asset/Cook.h"
#include "Misc/StringHelper.h"
#include "Shader/ShaderCookedLibrary.h"
#include "CookOutputInternal.h"
#include "CookedPreparation.h"
#include "AssetRegistry/Catalog.h"
#include "DObject/PackageFormat.h"
#include "CookedAssetRegistry.h"
#include "AssetRegistry/RegistryResult.h"
#include "AssetRegistry/PackageHeader.h"
#include "AssetRegistry/Publication.h"
#include "Asset/PackageSerialization.h"
#include "DObject/PackageLinker.h"

#include "AssetRegistryOperationsInternal.h"
#include "BulkContainerInfrastructure.h"
#include "DObject/Package.h"
#include "Hash/XxHash.h"
#include "Misc/Paths.h"
#include "Misc/FilePathPolicy.h"
#include "Misc/FileHelper.h"

namespace Durin
{
	namespace
	{
		constexpr uint32 ManifestMagic = 0x464e4d43;
		constexpr uint32 DeliveryMagic = 0x444e4d43;
		constexpr uint32 ManifestVersion = 4;

		auto LayoutMagic(ECookLayout Layout) -> uint32
		{
			return Layout == ECookLayout::Delivery ? DeliveryMagic : ManifestMagic;
		}
		using AssetPrivate::ManifestHeaderSize;
		using AssetPrivate::MaximumManifestRecordBytes;
		constexpr uint32 MaximumManifestEntries = 1'000'000;

		struct FManifestHeader
		{
			uint32 Magic = 0;
			uint32 Version = 0;
			uint32 Platform = 0;
			uint32 Profile = 0;
			uint32 Count = 0;
			uint32 HeaderSize = 0;
			uint64 RecordBytes = 0;
			uint64 RecordHash = 0;
			uint64 FileSize = 0;
		};

		struct FManifestRecordHeader
		{
			uint8 Kind = 0;
			uint16 PathBytes = 0;
			uint64 FileSize = 0;
			uint64 HashLow = 0;
			uint64 HashHigh = 0;
		};

		auto ReadManifestHeader(
			BulkContainer::FBoundedReader& Reader,
			FManifestHeader& OutHeader
		) -> bool
		{
			FManifestHeader Header;
			Reader.Read(Header.Magic);
			Reader.Read(Header.Version);
			Reader.Read(Header.Platform);
			Reader.Read(Header.Profile);
			Reader.Read(Header.Count);
			Reader.Read(Header.HeaderSize);
			Reader.Read(Header.RecordBytes);
			Reader.Read(Header.RecordHash);
			Reader.Read(Header.FileSize);
			if (!Reader.IsValid()) return false;
			OutHeader = Header;
			return true;
		}

		auto WriteManifestHeader(
			BulkContainer::FBoundedWriter& Writer,
			const FManifestHeader& Header
		) -> bool
		{
			Writer.Write(Header.Magic);
			Writer.Write(Header.Version);
			Writer.Write(Header.Platform);
			Writer.Write(Header.Profile);
			Writer.Write(Header.Count);
			Writer.Write(Header.HeaderSize);
			Writer.Write(Header.RecordBytes);
			Writer.Write(Header.RecordHash);
			Writer.Write(Header.FileSize);
			return Writer.IsValid();
		}

		auto ReadManifestRecordHeader(
			BulkContainer::FBoundedReader& Reader,
			FManifestRecordHeader& OutHeader
		) -> bool
		{
			FManifestRecordHeader Header;
			Reader.Read(Header.Kind);
			Reader.Read(Header.PathBytes);
			Reader.Read(Header.FileSize);
			Reader.Read(Header.HashLow);
			Reader.Read(Header.HashHigh);
			if (!Reader.IsValid()) return false;
			OutHeader = Header;
			return true;
		}

		auto WriteManifestRecord(
			BulkContainer::FBoundedWriter& Writer,
			const FCookManifestEntry& Entry
		) -> bool
		{
			Writer.Write(static_cast<uint8>(Entry.Kind));
			Writer.Write(static_cast<uint16>(Entry.RelativePath.size()));
			Writer.Write(Entry.FileSize);
			Writer.Write(Entry.HashLow);
			Writer.Write(Entry.HashHigh);
			Writer.Write(std::as_bytes(std::span(Entry.RelativePath)));
			return Writer.IsValid();
		}

		auto IsValidTarget(ECookTargetPlatform Platform, ECookTargetProfile Profile) -> bool
		{
			return (Platform == ECookTargetPlatform::Win64
				|| Platform == ECookTargetPlatform::MacOS)
				   && (Profile == ECookTargetProfile::Game || Profile == ECookTargetProfile::EditorValidation);
		}

		auto IsValidRelativeManifestPath(std::string_view Value) -> bool
		{
			return Value.size() <= 1024 && IsPortableRelativePath(Value);
		}

		auto IsValidManifestEntry(const FCookManifestEntry& Entry, ECookLayout Layout,
			std::unordered_set<std::string>& Paths) -> bool
		{
			if (!IsValidRelativeManifestPath(Entry.RelativePath) || !Entry.FileSize
				|| !Paths.insert(StringUtils::FoldAscii(Entry.RelativePath)).second) return false;
			std::string_view Path = Entry.RelativePath;
			if (Layout == ECookLayout::Workspace)
			{
				if (Path == CookLayout::Evidence) return Entry.Kind == ECookManifestEntryKind::PluginSnapshot;
				if (!Path.starts_with(CookLayout::Prefix)) return false;
				Path.remove_prefix(std::string_view(CookLayout::Prefix).size());
			}
			switch (Entry.Kind)
			{
			case ECookManifestEntryKind::RegistryIndex: return Path == "CookedRegistry.bin";
			case ECookManifestEntryKind::PluginSnapshot: return Path == "RuntimeCook.json";
			case ECookManifestEntryKind::ShaderLibrary: return Path == ShaderCookedLibraryRelativePath;
			case ECookManifestEntryKind::CookedPackage:
			case ECookManifestEntryKind::PackageBulk:
			{
				const auto Slash = Path.find('/');
				if (Slash == Path.npos || StringUtils::FoldAscii(Path.substr(0, Slash)) == "shaders") return false;
				return Entry.Kind == ECookManifestEntryKind::PackageBulk
					? Path.ends_with(PackageFiles::BulkExtension) : PackageFiles::IsPackage(FilePathFromUtf8(Path));
			}
			default: return false;
			}
		}

		auto ValidateManifestEnvelope(FByteView Bytes, FManifestHeader& Header) -> FCookManifestResult
		{
			if (Bytes.size() < ManifestHeaderSize) return {.Error = ECookManifestError::Truncated, .Actual = Bytes.size(), .Expected = ManifestHeaderSize};
			BulkContainer::FBoundedReader Reader(
				Bytes, ManifestHeaderSize + MaximumManifestRecordBytes
			);
			if (!ReadManifestHeader(Reader, Header))
				return {.Error = ECookManifestError::Truncated, .Offset = Reader.Tell(), .Actual = Bytes.size(), .Expected = ManifestHeaderSize};
			if ((Header.Magic != ManifestMagic && Header.Magic != DeliveryMagic) || Header.Version != ManifestVersion
				|| Header.HeaderSize != ManifestHeaderSize
				|| Header.Count > MaximumManifestEntries
				|| Header.RecordBytes > MaximumManifestRecordBytes
				|| Header.FileSize != Bytes.size()
				|| Header.RecordBytes != Bytes.size() - ManifestHeaderSize
				|| !IsValidTarget(static_cast<ECookTargetPlatform>(Header.Platform), static_cast<ECookTargetProfile>(Header.Profile)))
				return {.Error = ECookManifestError::Header, .Actual = Bytes.size(), .Expected = Header.FileSize,
					.TargetPlatform = static_cast<ECookTargetPlatform>(Header.Platform), .TargetProfile = static_cast<ECookTargetProfile>(Header.Profile)};
			const FByteView Records = Bytes.subspan(ManifestHeaderSize);
			const auto Hash = FXxHash64::HashBuffer(Records).HashValue;
			if (Hash != Header.RecordHash)
				return {.Error = ECookManifestError::Checksum, .Offset = ManifestHeaderSize,
					.Actual = Hash, .Expected = Header.RecordHash};
			return {};
		}

		auto LoadManifestBytes(const std::filesystem::path& Root)
			-> std::expected<FByteBuffer, UnifiedError::FError>
		{
			auto Bytes = FFileHelper::LoadFileToArray(Root / "CookManifest.bin",
				{.MaximumBytes = ManifestHeaderSize + MaximumManifestRecordBytes});
			if (!Bytes) return std::unexpected(ToError(Bytes.error()));
			return std::move(*Bytes);
		}
	} // namespace

	auto FAssetRuntimeConfiguration::Authored() -> FAssetRuntimeConfiguration
	{
		return {};
	}

	auto FAssetRuntimeConfiguration::Cooked(
		std::filesystem::path InCookRoot,
		FAssetRuntimeConfiguration& OutConfiguration, ECookLayout Layout
	) -> std::expected<void, Durin::UnifiedError::FError>
	{
		if (InCookRoot.empty() || !InCookRoot.is_absolute()
			|| InCookRoot.lexically_normal() != InCookRoot)
		{
			return std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::InvalidPath, "Cooked asset execution requires an absolute normalized cook root."});
		}
		FAssetRuntimeConfiguration Result;
		Result.ExecutionDomain = EAssetExecutionDomain::Cooked;
		Result.PayloadPolicy = EAssetPayloadPolicy::CookedPayloadRequired;
		Result.CookRoot = std::move(InCookRoot);
		Result.Layout = Layout;
		auto Bytes = LoadManifestBytes(Result.CookRoot);
		if (!Bytes) return std::unexpected(std::move(Bytes.error()));
		FManifestHeader Header;
		if (!ValidateManifestEnvelope(*Bytes, Header) || Header.Magic != LayoutMagic(Layout) || Header.Profile != static_cast<uint32>(ECookTargetProfile::Game))
			return std::unexpected(UnifiedError::FError{PackageReadErrors::CorruptFile,
				"Expected a v4 Game manifest matching the selected layout. Recook into a fresh root."});
		Result.CookManifestDigest = FXxHash128::HashBuffer(*Bytes);
		Result.CookTargetPlatform = static_cast<ECookTargetPlatform>(Header.Platform);
		OutConfiguration = std::move(Result);
		return {};
	}

	auto AssetPrivate::InitializeCookedAssetRegistry(const FAssetRuntimeConfiguration& Configuration, std::shared_ptr<const FCookedPackageIndex>& OutPackageIndex) -> std::expected<void, Durin::UnifiedError::FError>
	{
		auto InvalidIndex = [](std::string Message) {
			return std::unexpected(UnifiedError::FError{PackageReadErrors::CorruptFile, std::move(Message)});
		};
		FCookManifest Manifest;
		{
			auto Bytes = LoadManifestBytes(Configuration.GetCookRoot());
			if (!Bytes) return std::unexpected(std::move(Bytes.error()));
			if (FXxHash128::HashBuffer(*Bytes) != Configuration.GetCookManifestDigest())
				return InvalidIndex("CookManifest changed since configuration.");
			if (!DecodeCookManifest(*Bytes, Manifest))
				return InvalidIndex("Invalid v4 Cook manifest. Recook the project with CookedRegistry.bin.");
		}
		const auto& IndexEntry = *std::ranges::find(Manifest.Entries, ECookManifestEntryKind::RegistryIndex, &FCookManifestEntry::Kind);
		auto IndexBytes = FFileHelper::LoadFileToArray(Configuration.GetCookRoot() / IndexEntry.RelativePath,
			{.MaximumBytes = std::min(IndexEntry.FileSize, MaximumCookRegistryBytes)});
		if (!IndexBytes || IndexBytes->size() != IndexEntry.FileSize
			|| FXxHash128::HashBuffer(*IndexBytes) != FXxHash128{IndexEntry.HashLow, IndexEntry.HashHigh})
			return InvalidIndex("Cooked registry index is missing or differs from CookManifest.");
		BulkContainer::FBoundedReader Index(*IndexBytes, MaximumCookRegistryBytes);
		uint32 Magic, Version;
		uint64 Count;
		if (!Index.Read(Magic) || Magic != CookRegistryMagic || !Index.Read(Version) || Version != CookRegistryVersion
			|| !Index.Read(Count) || Count != std::ranges::count(Manifest.Entries, ECookManifestEntryKind::CookedPackage, &FCookManifestEntry::Kind))
			return InvalidIndex("Invalid Cooked Registry index header or package count.");
		auto PackageIndex = std::make_shared<FCookedPackageIndex>(Count);
		FAssetRegistryPublication Publication;
		Publication.ExpectedRevision = GetAssetCatalogRevision();
		for (const auto& Entry : Manifest.Entries)
		{
            if (Entry.Kind==ECookManifestEntryKind::PluginSnapshot)
            {
                const auto Data=FFileHelper::LoadFileToArray(Configuration.GetCookRoot()/Entry.RelativePath);
                if (!Data || Data->size()!=Entry.FileSize || FXxHash128::HashBuffer(*Data)!=FXxHash128{Entry.HashLow,Entry.HashHigh})
                    return std::unexpected(Durin::UnifiedError::FError{Durin::PackageReadErrors::CorruptFile, "Cooked plugin snapshot is missing or modified."});
            }
			if (Entry.Kind != ECookManifestEntryKind::CookedPackage) continue;
			const std::filesystem::path Relative(Entry.RelativePath);
			const auto Physical = Configuration.GetCookRoot() / Relative;
			FPackagePath Path;
			if (!PackageFiles::IsPackage(Relative) || !FPackagePath::TryCreate("/" + std::filesystem::path(Physical.lexically_relative(Configuration.GetCookContentRoot())).replace_extension().generic_string(), Path))
				return std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::InvalidPath, "Invalid cooked package identity: " + Entry.RelativePath});
			FAssetPackageHeader Header;
			FXxHash128 Digest;
			uint64 HeaderBytes;
			FByteView FrontMatter;
			if (!Index.Read(Digest.HashLow) || !Index.Read(Digest.HashHigh) || Digest != FXxHash128{Entry.HashLow, Entry.HashHigh}
				|| !Index.Read(HeaderBytes) || !Index.ReadBytes(HeaderBytes, FrontMatter))
				return InvalidIndex("Invalid Cooked Registry row for " + Entry.RelativePath);
			const auto BulkPath = PackageFiles::Bulk(Relative).generic_string();
			const auto Bulk = std::ranges::lower_bound(Manifest.Entries, BulkPath, {}, &FCookManifestEntry::RelativePath);
			const bool HasBulk = Bulk != Manifest.Entries.end() && Bulk->RelativePath == BulkPath;
			if (auto Result = ReadAssetPackageHeaderBytes(FrontMatter, Entry.FileSize, HasBulk ? Bulk->FileSize : 0, Path, Header, true); !Result)
				return std::unexpected(Durin::ToError(Result));
			if (Header.BytesRead != HeaderBytes || (Header.BulkSegmentExtent != 0) != HasBulk || (HasBulk && (Bulk->Kind != ECookManifestEntryKind::PackageBulk
				|| Header.BulkSegmentDigest != FXxHash128{Bulk->HashLow, Bulk->HashHigh})))
				return InvalidIndex("Cooked Registry package extent or bulk identity mismatch for " + Entry.RelativePath);
			if (auto Added = PackageIndex->Add(Path.GetPackageId(), Path, {Digest, PackageExtension(Header.PackageFlags)}); !Added)
				return InvalidIndex(Added.error());
			if (!MatchesPackageExtension(Physical, Header.PackageFlags))
				return InvalidIndex("Cooked package extension or flag mismatch for " + Entry.RelativePath);
			Publication.Assets.emplace(Path, FPackageData{
				.PackagePath = Path, .PhysicalPath = Physical.generic_string(),
				.TopLevelAssets = std::move(Header.TopLevelAssets),
				.PackageFlags = Header.PackageFlags,
				.FormatVersion = Header.FormatVersion,
				.Dependencies = std::move(Header.Dependencies), .SoftDependencies = std::move(Header.SoftDependencies),
				.BuildDependencies = std::move(Header.BuildDependencies), .SearchableNames = std::move(Header.SearchableNames),
				.ObjectCount = Header.ObjectCount, .BulkSegmentExtent = Header.BulkSegmentExtent,
				.BulkSegmentDigest = Header.BulkSegmentDigest,
				.SourceMetadata = Header.SourceMetadata, .FileSize = Entry.FileSize});
			const auto& Data = Publication.Assets.at(Path);
			const FAssetPackageFingerprint Fingerprint{.FileSize = Data.FileSize, .ReaderVersion = Data.FormatVersion};
			Publication.ReferenceFingerprints.emplace(Path, Fingerprint);
			VisitAssetPackageReferences(Data, [&](EAssetReferenceKind Kind, const FPackagePath& Target) {
				Publication.ReferenceEdges.push_back({Path, Fingerprint, Kind, Target});
			});
		}
		std::ranges::sort(Publication.ReferenceEdges, [](const auto& Left, const auto& Right) {
			return std::tuple(Left.TargetPath.GetView(), Left.SourcePackage.GetView(), Left.Kind)
				< std::tuple(Right.TargetPath.GetView(), Right.SourcePackage.GetView(), Right.Kind);
		});
		Publication.ReferenceEdges.erase(std::unique(Publication.ReferenceEdges.begin(), Publication.ReferenceEdges.end()), Publication.ReferenceEdges.end());
		if (Index.Remaining()) return InvalidIndex("Trailing Cooked Registry rows.");
		Publication.bReferenceIndexComplete = true;
		if (auto Published = PublishAssetRegistryPublication(std::move(Publication)); !Published) return std::unexpected(Durin::ToError(Published));
		OutPackageIndex = std::move(PackageIndex);
		return {};
	}

	auto FormatCookedPathError(const FCookedPathResult& Result) -> std::string
	{
		switch (Result.Error)
		{
		case ECookedPathError::None: return {};
		case ECookedPathError::Root: return "Cook root must be a nonempty absolute path.";
		case ECookedPathError::VirtualPath: return "Cooked package virtual path is invalid: " + Result.VirtualPath;
		case ECookedPathError::Mount: return "Cooked package mount is invalid: " + Result.VirtualPath;
		case ECookedPathError::NotNormalized: return "Cooked package path is not normalized: " + Result.VirtualPath;
		case ECookedPathError::Escape: return "Cooked package path escapes the cook root: " + Result.PackagePath.generic_string();
		case ECookedPathError::PackageExtension: return "Invalid cooked package extension: " + Result.PackagePath.generic_string();
		}
		return {};
	}

	auto ResolveCookedPackagePath(
		const std::filesystem::path& CookRoot,
		std::string_view VirtualPackagePath,
		EPackageExtension Extension,
		std::filesystem::path& OutPackagePath
	) -> FCookedPathResult
	{
		OutPackagePath.clear();
		auto Reject = [&](ECookedPathError Error) -> FCookedPathResult {
			return {.Error = Error, .CookRoot = CookRoot, .VirtualPath = std::string(VirtualPackagePath)};
		};
		if (CookRoot.empty() || !CookRoot.is_absolute()) return Reject(ECookedPathError::Root);
		if (VirtualPackagePath.empty() || VirtualPackagePath.front() != '/'
			|| VirtualPackagePath.back() == '/' || VirtualPackagePath.find('\\') != std::string_view::npos)
			return Reject(ECookedPathError::VirtualPath);
		const size_t Slash = VirtualPackagePath.find('/', 1);
		const std::string_view Mount = Slash == std::string_view::npos ? VirtualPackagePath.substr(1) : VirtualPackagePath.substr(1, Slash - 1);
		if (Mount.empty() || Slash == std::string_view::npos) return Reject(ECookedPathError::Mount);
		const std::string Relative(VirtualPackagePath.substr(1));
		if (!IsValidRelativeManifestPath(Relative)) return Reject(ECookedPathError::NotNormalized);
		const std::filesystem::path Root = CookRoot.lexically_normal();
		if (Extension != EPackageExtension::Asset && Extension != EPackageExtension::Map)
			return Reject(ECookedPathError::PackageExtension);
		const auto Candidate = PackageFiles::Destination(Root / Relative, Extension).lexically_normal();
		if (!FPaths::IsLexicalDescendantPath(Candidate, Root, true))
			return {.Error = ECookedPathError::Escape, .CookRoot = CookRoot,
				.VirtualPath = std::string(VirtualPackagePath), .PackagePath = Candidate};
		OutPackagePath = std::move(Candidate);
		return {};
	}

	auto ResolveCookedCompanionPath(
		const std::filesystem::path& CookRoot,
		const std::filesystem::path& PackagePath,
		std::filesystem::path& OutCompanionPath
	) -> FCookedPathResult
	{
		OutCompanionPath.clear();
		auto Reject = [&](ECookedPathError Error) -> FCookedPathResult {
			return {.Error = Error, .CookRoot = CookRoot, .PackagePath = PackagePath};
		};
		const std::filesystem::path Root = CookRoot.lexically_normal();
		const std::filesystem::path Normalized = PackagePath.lexically_normal();
		if (Root.empty() || !Root.is_absolute()) return Reject(ECookedPathError::Root);
		if (!PackageFiles::IsPackage(PackagePath)) return Reject(ECookedPathError::PackageExtension);
		if (!FPaths::IsLexicalDescendantPath(Normalized, Root, true)) return Reject(ECookedPathError::Escape);
		auto Candidate = PackageFiles::Bulk(Normalized);
		if (!FPaths::IsLexicalDescendantPath(Candidate, Root, true)) return Reject(ECookedPathError::Escape);
		OutCompanionPath = std::move(Candidate);
		return {};
	}

	auto FormatCookManifestError(const FCookManifestResult& Result) -> std::string
	{
		switch (Result.Error)
		{
		case ECookManifestError::None: return {};
		case ECookManifestError::Canceled: return "Cook was cancelled.";
		case ECookManifestError::Target: return "Cook manifest target is invalid.";
		case ECookManifestError::EntryCount: return "Cook manifest entry count exceeds its bound.";
		case ECookManifestError::Entry: return "Cook manifest entry is invalid: " + Result.RelativePath;
		case ECookManifestError::RecordLimit: return "Cook manifest records exceed their byte bound.";
		case ECookManifestError::Encoding: return "Cook manifest encoding failed.";
		case ECookManifestError::Truncated: return "Cook manifest is truncated.";
		case ECookManifestError::Header: return "Cook manifest header is invalid.";
		case ECookManifestError::Checksum: return "Cook manifest record checksum is invalid.";
		case ECookManifestError::Record: return "Cook manifest record is invalid.";
		case ECookManifestError::PathTruncated: return "Cook manifest path is truncated.";
		case ECookManifestError::TrailingBytes: return "Cook manifest has trailing record bytes.";
		}
		return {};
	}

	auto EncodeCookManifest(const FCookManifest& Manifest, FByteBuffer& OutBytes) -> FCookManifestResult
	{
		OutBytes.clear();
		if (!IsValidTarget(Manifest.TargetPlatform, Manifest.TargetProfile))
			return {.Error = ECookManifestError::Target, .TargetPlatform = Manifest.TargetPlatform, .TargetProfile = Manifest.TargetProfile};
		if (Manifest.Entries.size() > MaximumManifestEntries)
			return {.Error = ECookManifestError::EntryCount, .Actual = Manifest.Entries.size(), .Expected = MaximumManifestEntries};
		std::vector<const FCookManifestEntry*> Entries;
		if (!BulkContainer::TryMakeSortedProjection<FCookManifestEntry>(
				Manifest.Entries, &FCookManifestEntry::RelativePath, Entries
			))
			return {.Error = ECookManifestError::Entry};
		std::unordered_set<std::string> Paths;
		bool HasIndex = false;
		BulkContainer::FBoundedWriter Records(MaximumManifestRecordBytes);
		for (const FCookManifestEntry* EntryPointer : Entries)
		{
			const FCookManifestEntry& Entry = *EntryPointer;
			if (!IsValidManifestEntry(Entry, Manifest.Layout, Paths))
				return {.Error = ECookManifestError::Entry, .RelativePath = Entry.RelativePath, .Offset = Records.Tell()};
			HasIndex |= Entry.Kind == ECookManifestEntryKind::RegistryIndex;
			if (!WriteManifestRecord(Records, Entry))
				return {.Error = ECookManifestError::RecordLimit, .Actual = Records.Tell(), .Expected = MaximumManifestRecordBytes};
		}
		if (!HasIndex) return {.Error = ECookManifestError::Entry};
		using AssetPrivate::MaximumManifestBytes;
		BulkContainer::FBoundedWriter Writer(MaximumManifestBytes);
		const uint64 RecordBytes = Records.Tell();
		uint64 FileSize = 0;
		FByteBuffer Candidate;
		if (!BulkContainer::TryAdd(
				ManifestHeaderSize, RecordBytes, MaximumManifestBytes, FileSize
			))
			return {.Error = ECookManifestError::Encoding, .Actual = RecordBytes, .Expected = MaximumManifestBytes};
		const FManifestHeader Header{
			.Magic = LayoutMagic(Manifest.Layout),
			.Version = ManifestVersion,
			.Platform = static_cast<uint32>(Manifest.TargetPlatform),
			.Profile = static_cast<uint32>(Manifest.TargetProfile),
			.Count = static_cast<uint32>(Entries.size()),
			.HeaderSize = ManifestHeaderSize,
			.RecordBytes = RecordBytes,
			.RecordHash = FXxHash64::HashBuffer(Records.View()).HashValue,
			.FileSize = FileSize
		};
		if (!WriteManifestHeader(Writer, Header)
			|| !Writer.Write(Records.View()) || !Writer.TryTake(Candidate))
			return {.Error = ECookManifestError::Encoding, .Actual = RecordBytes, .Expected = MaximumManifestBytes};
		OutBytes = std::move(Candidate);
		return {};
	}

	auto DecodeCookManifest(FByteView Bytes, FCookManifest& OutManifest) -> FCookManifestResult
	{
		OutManifest = {};
		FManifestHeader Header;
		if (auto Result = ValidateManifestEnvelope(Bytes, Header); !Result) return Result;
		const FByteView Records = Bytes.subspan(ManifestHeaderSize);
		BulkContainer::FBoundedReader RecordReader(Records, MaximumManifestRecordBytes);
		std::vector<FCookManifestEntry> Entries;
		Entries.reserve(Header.Count);
		std::unordered_set<std::string> Paths;
		const auto Layout = Header.Magic == DeliveryMagic ? ECookLayout::Delivery : ECookLayout::Workspace;
		for (uint32 Index = 0; Index < Header.Count; ++Index)
		{
			FManifestRecordHeader RecordHeader;
			FCookManifestEntry Entry;
			if (!ReadManifestRecordHeader(RecordReader, RecordHeader)
				|| RecordHeader.PathBytes == 0
				|| RecordHeader.PathBytes > 1024)
				return {.Error = ECookManifestError::Record, .Offset = RecordReader.Tell(), .Actual = RecordHeader.PathBytes, .Expected = 1024, .EntryIndex = Index};
			FByteView Path;
			if (!RecordReader.ReadBytes(RecordHeader.PathBytes, Path))
				return {.Error = ECookManifestError::PathTruncated, .Offset = RecordReader.Tell(), .Actual = Records.size() - RecordReader.Tell(), .Expected = RecordHeader.PathBytes, .EntryIndex = Index};
			Entry.Kind = static_cast<ECookManifestEntryKind>(RecordHeader.Kind);
			Entry.FileSize = RecordHeader.FileSize;
			Entry.HashLow = RecordHeader.HashLow;
			Entry.HashHigh = RecordHeader.HashHigh;
			Entry.RelativePath.assign(reinterpret_cast<const char*>(Path.data()), Path.size());
			if (!IsValidManifestEntry(Entry, Layout, Paths) || (Index && !(Entries.back().RelativePath < Entry.RelativePath)))
				return {.Error = ECookManifestError::Entry, .RelativePath = Entry.RelativePath, .Offset = RecordReader.Tell(), .EntryIndex = Index};
			Entries.push_back(std::move(Entry));
		}
		if (RecordReader.Tell() != Records.size()) return {.Error = ECookManifestError::TrailingBytes, .Offset = RecordReader.Tell(), .Actual = Records.size(), .Expected = RecordReader.Tell()};
		const bool HasIndex = std::ranges::find(Entries, ECookManifestEntryKind::RegistryIndex, &FCookManifestEntry::Kind) != Entries.end();
		if (!HasIndex) return {.Error = ECookManifestError::Entry};
		OutManifest.TargetPlatform = static_cast<ECookTargetPlatform>(Header.Platform);
		OutManifest.TargetProfile = static_cast<ECookTargetProfile>(Header.Profile);
		OutManifest.Layout = Layout;
		OutManifest.Entries = std::move(Entries);
		return {};
	}

	FCookContext::FCookContext(
		ECookTargetPlatform InTargetPlatform,
		ECookTargetProfile InTargetProfile,
		bool bInRetainEditorOnlyData
	)
		: TargetPlatform(InTargetPlatform)
		, TargetProfile(InTargetProfile)
		, bRetainEditorOnlyData(bInRetainEditorOnlyData)
	{
	}

	auto FormatCookPlanError(const FCookPlanError& Error) -> std::string
	{
		switch (Error.Code)
		{
		case ECookPlanError::None: return {};
		case ECookPlanError::Canceled: return "Cook was cancelled.";
		case ECookPlanError::Target: return "Cook save-plan target is invalid.";
		case ECookPlanError::Canonicalization: return "Cook package " + Error.VirtualPath + " could not be canonicalized: " + Error.CanonicalizationDiagnostic;
		case ECookPlanError::DuplicatePath: return "Cook package path is duplicated: " + Error.VirtualPath;
		case ECookPlanError::InvalidPackage: return "Cook package projection requires a valid asset package.";
		case ECookPlanError::Projection: return !Error.ProjectionDiagnostic.empty() ? "Cook package projection failed: " + Error.ProjectionDiagnostic : "Cook package projection failed.";
		}
		return {};
	}

	auto FCookContext::MakePackagePreparationOptions() const
		-> FCookPackagePreparationOptions
	{
		return {
			.TargetPlatform = TargetPlatform,
			.TargetProfile = TargetProfile,
			.IsCancelled = IsCancelled
		};
	}

	auto FCookContext::AddPackage(DPackage* Package) -> FCookPlanResult
	{
		if (!IsValidTarget(TargetPlatform, TargetProfile))
			return {.Error = {.Code = ECookPlanError::Target, .TargetPlatform = TargetPlatform, .TargetProfile = TargetProfile}};
		if (!Package || !Package->IsAssetPackage() || Package->GetTopLevelAssets().empty())
			return {{.Code = ECookPlanError::InvalidPackage}};
		const auto Path = Package->GetPackagePathIdentity();
		if (std::ranges::any_of(PendingPackages, [&](const auto& Pending) { return Pending.Linker.Metadata.PackagePath == Path; }))
			return {{.Code = ECookPlanError::DuplicatePath, .VirtualPath = Path.ToString()}};

		const auto Options = MakePackagePreparationOptions();
		FCookPackagePreparationReport Report;
		const ITargetPlatform* Target = nullptr;
#if DURIN_WITH_EDITOR
		Target = ResolveTargetPlatform(TargetPlatform);
#endif
		if (std::ranges::none_of(Package->GetTopLevelAssets(), [&](const auto* Object) { return IsObjectIncludedForCook(Object, Target); })) return {};
		ObjectPackage::FLinkerTables Linker;
		const auto Result = AssetPrivate::CaptureCookedLinker(
			Package, Linker, Options, Report,
			{.bRetainEditorOnlyData = bRetainEditorOnlyData});
		if (!Result)
			return {{.Code = Result.Error == EObjectCookError::Cancelled ? ECookPlanError::Canceled : ECookPlanError::Projection,
				.VirtualPath = Path.ToString(), .ProjectionDiagnostic = Result.Diagnostic}};
		if (Linker.Metadata.PackagePath != Path)
			return {{.Code = ECookPlanError::InvalidPackage, .VirtualPath = Path.ToString()}};
		PendingPackages.push_back({std::move(Linker), std::move(Report.MaterialShaderCode)});
		return {};
	}

	auto FCookContext::TakeSavePlans(
		std::vector<FCookSavePlan>& OutPlans
	) -> FCookPlanResult
	{
		OutPlans.clear();
		auto Pending = std::exchange(PendingPackages, {});
		const auto Exports = std::exchange(GeneratedExports, {});
		if (!IsValidTarget(TargetPlatform, TargetProfile))
			return {.Error = {.Code = ECookPlanError::Target, .TargetPlatform = TargetPlatform, .TargetProfile = TargetProfile}};
		std::vector<FCookSavePlan> Plans;
		Plans.reserve(Pending.size());
		for (auto& Package : Pending)
		{
			auto Linker = std::move(Package.Linker);
			auto Failed = [&](std::string Diagnostic) -> FCookPlanResult {
				return {.Error = {.Code = ECookPlanError::Canonicalization, .VirtualPath = Linker.Metadata.PackagePath.ToString(),
					.CanonicalizationDiagnostic = std::move(Diagnostic)}};
			};
			if (auto Result = AssetPrivate::CanonicalizeCookLinker(Linker, Exports); !Result)
				return Failed(Result.error().ToString());

			FCookSavePlan Plan;
			auto& Capture = std::get<FCookCapturedPackage>(Plan.Source);
			if (auto Write = ObjectPackage::WritePackage(Linker, Capture.PackageBytes, Capture.BulkBytes); !Write)
				return Failed(ObjectPackage::FormatPackageError(Write));
			// The registry copies only front matter. Prove that its hard package list
			// is the projection of the final, remapped export commands before reuse.
			ObjectPackage::FPackageDirectory Directory;
			if (auto Read = ObjectPackage::ReadPackageDirectory(Capture.PackageBytes, Capture.PackageBytes.size(),
				Capture.BulkBytes.size(), Linker.Metadata.PackagePath, Directory); !Read)
				return Failed(ObjectPackage::FormatPackageError(Read));
			std::set<FPackagePath> Imports;
			for (const auto& Range : Directory.Ranges)
				for (const auto& Use : Range.Dependencies)
					if (Use.Target.IsImport())
						Imports.insert(Directory.Tables.Imports[Use.Target.GetTableIndex()].ObjectPath.GetPackagePath());
			const auto& Hard = Directory.Tables.Metadata.HardPackageDependencies;
			if (Imports.size() != Hard.size() || !std::ranges::all_of(Hard, [&](const auto& Path) { return Imports.contains(Path); }))
				return Failed("Cooked package dependencies disagree with the export directory.");
			Capture.MaterialShaderCode = std::move(Package.MaterialShaderCode);
			Plan.PackagePath = std::move(Linker.Metadata.PackagePath);
			Plan.PackageDigest = FXxHash128::HashBuffer(Capture.PackageBytes);
			Plan.SegmentDigest = FXxHash128::HashBuffer(Capture.BulkBytes);
			Plan.Extension = PackageExtension(Linker.Metadata.Summary.PackageFlags);
			Plan.TargetPlatform = TargetPlatform;
			Plan.TargetProfile = TargetProfile;
			Plans.push_back(std::move(Plan));
		}
		std::ranges::sort(Plans, {}, &FCookSavePlan::GetPackagePath);
		OutPlans = std::move(Plans);
		return {};
	}

	auto BuildCookedRegistryIndex(std::span<FCookSavePlan> Plans,
		const FCookCancellationCheck& IsCancelled)
		-> std::expected<FCookAuxiliaryOutput, std::string>
	{
		using namespace AssetPrivate;
		// Rows follow the encoded manifest's relative-file ordering, including generated packages.
		std::map<std::string, FCookSavePlan*> Ordered;
		for (auto& Plan : Plans)
			if (!Ordered.emplace(RelativePackagePath(Plan.PackagePath.GetView(), Plan.Extension), &Plan).second)
				return std::unexpected("Cook generators produced colliding package paths.");
		BulkContainer::FBoundedWriter Index(MaximumCookRegistryBytes);
		Index.Write(CookRegistryMagic);
		Index.Write(CookRegistryVersion);
		Index.Write(static_cast<uint64>(Ordered.size()));
		for (const auto& [Relative, Plan] : Ordered)
		{
			if (IsCancelled && IsCancelled()) return std::unexpected("Cook registry construction cancelled.");
			auto* Reference = std::get_if<FCookPublishedReference>(&Plan->Source);
			const FByteView Bytes = Reference ? Reference->FrontMatter : std::get<FCookCapturedPackage>(Plan->Source).PackageBytes;
			ObjectPackage::FPackageFileSummary Summary;
			if (!Summary.Read(Bytes, Plan->GetPackageFileSize()) || !Summary.bCooked || PackageExtension(Summary.PackageFlags) != Plan->Extension
				|| Summary.BulkDataSize != Plan->GetSegmentFileSize()
				|| (Plan->GetSegmentFileSize() && Summary.BulkDataHash != Plan->SegmentDigest)
				|| Summary.ImportOffset > Bytes.size())
				return std::unexpected("Invalid Cook registry front matter in " + Relative);
			Index.Write(Plan->PackageDigest.HashLow);
			Index.Write(Plan->PackageDigest.HashHigh);
			Index.Write(static_cast<uint64>(Summary.ImportOffset));
			if (!Index.Write(Bytes.first(static_cast<size_t>(Summary.ImportOffset))))
				return std::unexpected("Cooked registry index exceeds its size limit.");
			if (Reference) FByteBuffer{}.swap(Reference->FrontMatter);
		}
		FCookAuxiliaryOutput Output{ECookManifestEntryKind::RegistryIndex, CookRegistryFilename};
		if (!Index.TryTake(Output.Bytes)) return std::unexpected("Failed to encode Cook registry index.");
		Output.Digest = FXxHash128::HashBuffer(Output.Bytes);
		return Output;
	}
} // namespace Durin
