#pragma once

#include "CoreMinimal.h"
#include "HAL/PlatformFile.h"
#include "Misc/PackageFilePath.h"
#include "Asset/Cook.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageWriter.h"
namespace Durin::AssetPrivate
{
	auto CanonicalizeCookLinker(ObjectPackage::FLinkerTables& Linker,
		const std::map<FPackagePath, std::pair<FSoftObjectPath, const DClass*>>& GeneratedExports)
		-> std::expected<void, UnifiedError::FError>;
	inline constexpr std::string_view CookPackageSerializer = "engine-package";
	inline constexpr uint32 CookPackageSerializerVersion = 9;
	inline constexpr uint32 CookMapSerializerVersion = 10;
	inline constexpr char CookRegistryFilename[] = "Content/CookedRegistry.bin";
	inline constexpr uint32 CookRegistryMagic = 0x47455243; // CREG
	inline constexpr uint32 CookRegistryVersion = 1;
	inline constexpr uint64 MaximumCookRegistryBytes = 256ull * 1024 * 1024;
	inline constexpr uint32 ManifestHeaderSize = 48;
	inline constexpr uint64 MaximumManifestRecordBytes = 256ull * 1024 * 1024;
	inline constexpr uint64 MaximumManifestBytes = ManifestHeaderSize + MaximumManifestRecordBytes;
	inline constexpr uint32 CookStateMagic = 0x54414e53; // SNAT
	inline constexpr uint32 CookStateVersion = 11;
	inline constexpr uint64 MaximumCookStateBytes = 256ull * 1024 * 1024;
	inline constexpr uint32 MaximumCookStateEntries = 1'000'000;

	// Decoded manifests have unique, sorted paths. Reuse references must identify
	// an artifact accepted by a prior publication, including its kind.
	inline auto FindCookManifestEntry(const FCookManifest& Manifest, std::string_view Path) -> const FCookManifestEntry*
	{
		const auto Entry = std::ranges::lower_bound(Manifest.Entries, Path, {}, &FCookManifestEntry::RelativePath);
		return Entry != Manifest.Entries.end() && Entry->RelativePath == Path ? &*Entry : nullptr;
	}

	inline auto MatchesCookManifestOutput(const FCookManifest& Manifest, std::string_view Path,
		ECookManifestEntryKind Kind, uint64 Size, const FXxHash128& Digest) -> bool
	{
		const auto* Entry = FindCookManifestEntry(Manifest, Path);
		return Entry && Entry->Kind == Kind
			&& Entry->FileSize == Size
			&& Entry->HashLow == Digest.HashLow && Entry->HashHigh == Digest.HashHigh;
	}

	template<class FVisitor>
	auto VisitCookOutputFile(const std::filesystem::path& Path, uint64 Size, const std::function<bool()>& Continue,
		FVisitor&& Visit, std::error_code& Error) -> bool
	{
		if (!std::filesystem::is_regular_file(Path, Error) || Error) return false;
		const std::array Paths{Path};
		auto Access = FPackageFileAccess::TryAcquire(Paths, false);
		if (!Access) return false;
		auto File = IPlatformFile::GetPlatformPhysical().OpenRead(Path, IPlatformFile::EOpenReadFlags::AllowWrite | IPlatformFile::EOpenReadFlags::AllowDelete);
		if (!File) { Error = File.error().NativeError; return false; }
		if ((*File)->Size() != Size) return false;
		FByteBuffer Buffer(static_cast<size_t>(std::min<uint64>(Size, 1024 * 1024)));
		for (uint64 Offset = 0; Offset < Size; Offset += Buffer.size())
		{
			if (Continue && !Continue()) return false;
			const auto Chunk = std::span(Buffer).first(static_cast<size_t>(std::min<uint64>(Buffer.size(), Size - Offset)));
			if (!(*File)->ReadAt(reinterpret_cast<uint8*>(Chunk.data()), static_cast<int64>(Chunk.size_bytes()), static_cast<int64>(Offset)))
			{
				Error = std::make_error_code(std::errc::io_error);
				return false;
			}
			if (!Visit(Offset, Chunk)) return false;
		}
		return (!Continue || Continue()) && (*File)->Size() == Size;
	}

	// A discovery hit is advisory. Verify again under the writer lock.
	inline auto ValidateCookOutputFile(const std::filesystem::path& Path, uint64 Size,
		const FXxHash128& Digest, const std::function<bool()>& Continue = {},
		const std::function<bool(uint64, FByteView)>& ObserveChunk = {}) -> bool
	{
		FXxHash128Builder Hash;
		std::error_code Error;
		return VisitCookOutputFile(Path, Size, Continue, [&](uint64 Offset, FByteView Chunk) {
			if (ObserveChunk && !ObserveChunk(Offset, Chunk)) return false;
			Hash.Update(Chunk);
			return true;
		}, Error) && Hash.Finalize() == Digest;
	}

	inline auto RelativePackagePath(std::string_view VirtualPath, EPackageExtension Extension) -> std::string
	{
		return CookLayout::Prefix + PackageFiles::Destination(VirtualPath.substr(1), Extension).generic_string();
	}

	inline auto RelativeSegmentPath(std::string_view VirtualPath) -> std::string
	{
		return CookLayout::Prefix + std::string(VirtualPath.substr(1)) + PackageFiles::BulkExtension;
	}
}
