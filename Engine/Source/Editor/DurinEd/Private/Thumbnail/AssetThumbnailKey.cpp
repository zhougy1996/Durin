#include "Thumbnail/AssetThumbnailKey.h"
#include "Serialization/MemoryArchive.h"
#include "Hash/XxHash.h"
#include "DObject/Class.h"

namespace Durin
{
	auto CaptureThumbnailKeyInput(const FAssetData& Asset,
		const DClass* RendererClass)
		-> std::expected<FAssetThumbnailKeyInput, std::string>
	{
		if (!RendererClass) return std::unexpected("The thumbnail renderer class is unavailable.");
		auto Closure = CaptureAssetDependencyClosure(Asset.AssetPath.GetPackagePath());
		if (!Closure) return std::unexpected(FormatAssetRegistryError(Closure.Result));
		const auto Root = std::ranges::find(Closure.Assets, Asset.AssetPath.GetPackagePath(), &FPackageData::PackagePath);
		if (Root == Closure.Assets.end()) return std::unexpected("The thumbnail package is unavailable.");
		const auto Current = std::ranges::find(Root->TopLevelAssets, Asset.AssetPath, &FAssetData::AssetPath);
		if (Current == Root->TopLevelAssets.end() || Current->AssetClassName != Asset.AssetClassName)
			return std::unexpected("The thumbnail asset no longer matches its registry data.");
		return FAssetThumbnailKeyInput{
			.Asset = *Current, .RendererClassName = RendererClass->GetQualifiedName().ToString(),
			.Packages = std::move(Closure.Assets)};
	}

	auto BuildAssetThumbnailCacheKey(const FAssetThumbnailKeyInput& Input) -> std::string
	{
		FByteBuffer WriterStorage;
		FMemoryWriter Writer(WriterStorage);
		Writer.WriteString("DurinAssetThumbnailKey");
		// Bump for changes to preview output or persistent key encoding.
		constexpr uint32 ThumbnailCacheVersion = 9;
		Writer.WriteInteger<uint32>(ThumbnailCacheVersion);
		Writer.WriteString(Input.Asset.AssetPath.ToString());
		Writer.WriteString(Input.Asset.AssetClassName);
		Writer.WriteString(Input.RendererClassName);
		Writer.WriteInteger<uint32>(Input.Output.Width);
		Writer.WriteInteger<uint32>(Input.Output.Height);
		Writer.WriteInteger<uint32>(Input.Output.ColorSpaceVersion);
		Writer.WriteInteger<uint32>(Input.Output.EncodingVersion);
		std::vector<const FPackageData*> Packages;
		for (const auto& Package : Input.Packages) Packages.push_back(&Package);
		std::ranges::sort(Packages, {}, [](const auto* Package) { return Package->PackagePath.GetView(); });
		Writer.WriteInteger<uint64>(Packages.size());
		for (const auto* Package : Packages)
		{
			Writer.WriteString(Package->PackagePath.GetView());
			Writer.WriteInteger<uint32>(Package->FormatVersion);
			Writer.WriteInteger<uint64>(Package->FileSize);
			Writer.WriteInteger<int64>(Package->LastWriteTimeTicks);
		}
		return FXxHash128::HashBuffer(WriterStorage).ToString();
	}
}
