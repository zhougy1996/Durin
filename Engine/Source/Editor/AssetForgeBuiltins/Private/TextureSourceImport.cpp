#include "TextureSourceImport.h"

#include "Asset/SourceHint.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/Package.h"
#include "Misc/MountPaths.h"
#include "Misc/PackageFilePath.h"
#include "Texture/TextureDerivedData.h"

namespace Durin::AssetForge::Builtins
{
	auto TexturePackageFilename(const DPackage& Package) -> std::expected<std::string, std::string>
	{
		auto Path = FMountPaths::ResolveAssetPath(Package.GetPackagePath(), EMountPathExistence::AllowMissing);
		if (!Path) return std::unexpected(ToString(Path.error()));
		return PackageFiles::Destination(Path->PhysicalPath).generic_string();
	}

	auto CaptureTextureSource(std::string_view PackageFilename, std::string_view Filename,
		std::string_view Role, uint64 Limit, FAssetImportDataState& Import)
		-> std::expected<FEncodedSourceSnapshot, std::string>
	{
		std::error_code Error;
		const auto Path = std::filesystem::absolute(Filename, Error).lexically_normal();
		if (Error) return std::unexpected(Error.message());
		auto Hint = MakeSourceHint(Path.generic_string(), PackageFilename);
		if (!Hint) return std::unexpected(FormatSourceHintError(Hint.error()));
		auto Snapshot = CaptureEncodedSource(Path.generic_string(), Path, Limit);
		if (!Snapshot) return std::unexpected(FormatEncodedSourceError(Snapshot.error()));
		Import.SourceData.Sources.push_back({.Role = Role, .DisplayLabel = Path.filename().generic_string(),
			.Hint = std::move(Hint->Hint), .HintBase = Hint->Base, .ContentHashLow = Snapshot->ContentHash.HashLow,
			.ContentHashHigh = Snapshot->ContentHash.HashHigh, .ByteCount = Snapshot->FileSize});
		return std::move(*Snapshot);
	}

	auto CommitCubeImport(DTextureCube& Texture, const FTextureCubeBuildRequest& Request,
		FAssetImportDataState Import) -> std::expected<void, std::string>
	{
		auto* Data = Texture.GetAssetImportData();
		if (!Data) Data = NewObject<DAssetImportData>(&Texture, "AssetImportData");
		if (!Data) return std::unexpected("Could not allocate TextureCube import metadata.");
		// MarkPackageDirty broadcasts immediately. Observers need the matching source record.
		auto Built = Texture.CachePlatformData(Request, {.bMarkPackageDirty = false});
		if (!Built) return std::unexpected(FormatTextureBuildOperationError(Built.error()));
		Data->SetState(std::move(Import));
		Texture.SetAssetImportData(*Data);
		Texture.MarkPackageDirty();
		return {};
	}
}
