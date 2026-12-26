#include "TextureSourceImport.h"

#include "Asset/SourceHint.h"
#include "DObject/Package.h"
#include "Misc/MountPaths.h"
#include "Misc/PackageFilePath.h"

namespace Durin::AssetForge::Builtins
{
	auto TexturePackageFilename(const DPackage& Package) -> std::expected<std::string, std::string>
	{
		auto Path = FMountPaths::ResolveAssetPath(Package.GetPackagePath(), EMountPathExistence::AllowMissing);
		if (!Path) return std::unexpected(ToString(Path.error()));
		return PackageFiles::Destination(Path->PhysicalPath).generic_string();
	}

	auto CaptureTextureSource(std::string_view PackageFilename, std::string_view Filename,
		std::string_view Role, uint64 Limit, FAssetImportDataState& Import,
		std::optional<ESourceHintBase> HintBase)
		-> std::expected<FEncodedSourceSnapshot, std::string>
	{
		std::error_code Error;
		const auto Path = std::filesystem::absolute(Filename, Error).lexically_normal();
		if (Error) return std::unexpected(Error.message());
		auto Hint = MakeSourceHint(Path.generic_string(), PackageFilename, HintBase);
		if (!Hint) return std::unexpected(FormatSourceHintError(Hint.error()));
		auto Snapshot = CaptureEncodedSource(Path.generic_string(), Path, Limit);
		if (!Snapshot) return std::unexpected(FormatEncodedSourceError(Snapshot.error()));
		Import.SourceData.Sources.push_back({.Role = Role, .DisplayLabel = Path.filename().generic_string(),
			.Hint = std::move(Hint->Hint), .HintBase = Hint->Base, .ContentHashLow = Snapshot->ContentHash.HashLow,
			.ContentHashHigh = Snapshot->ContentHash.HashHigh, .ByteCount = Snapshot->FileSize});
		return std::move(*Snapshot);
	}
}
