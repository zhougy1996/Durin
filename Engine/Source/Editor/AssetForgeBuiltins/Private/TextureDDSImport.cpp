#include "TextureDDSImport.h"
#include "TextureSourceImport.h"

#include "Asset/SourceHint.h"
#include "Texture/TextureCubeBuild.h"
#include "Texture/VolumeTextureBuild.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/Package.h"
#include "EncodedSourceSnapshot.h"
#include "Misc/ScopedSlowTask.h"
#include "Misc/StringHelper.h"
#include "Texture/TextureDerivedData.h"

namespace Durin::AssetForge::Builtins
{
	using Image::EDDSDimension;
	namespace
	{
		auto VolumeFormat(Image::ERawImageFormat Format) -> std::optional<EVolumeTextureFormat>
		{
			switch (Format)
			{
			case Image::ERawImageFormat::G8: return EVolumeTextureFormat::R8_UNORM;
			case Image::ERawImageFormat::RG8: return EVolumeTextureFormat::RG8_UNORM;
			case Image::ERawImageFormat::RGBA8: return EVolumeTextureFormat::RGBA8_UNORM;
			case Image::ERawImageFormat::R16F: return EVolumeTextureFormat::R16_FLOAT;
			case Image::ERawImageFormat::RGBA16F: return EVolumeTextureFormat::RGBA16_FLOAT;
			default: return {};
			}
		}
	}

	auto MatchesDDSHeader(FByteView Header, EDDSDimension Dimension) -> std::expected<bool, std::string>
	{
		const auto Info = Image::FDDSFile::Inspect(Header);
		if (!Info) return std::unexpected(Info.error().ToString());
		if (Info->ArrayCount != 1 || Info->Dimension == EDDSDimension::Texture1D)
			return std::unexpected("DDS import requires a single 2D texture, cube or volume.");
		return Info->Dimension == Dimension;
	}

	auto IsDDSFile(std::string_view Filename) -> bool
	{
		return StringUtils::FoldAscii(std::filesystem::path(Filename).extension().generic_string()) == ".dds";
	}

	static auto DecodeSlicedDDS(const FEncodedSourceSnapshot& Snapshot, EDDSDimension Dimension)
		-> std::expected<Image::FDecodedDDS, std::string>
	{
		auto File = Image::FDDSFile::Open(FSharedByteBuffer::Share(Snapshot.Bytes));
		if (!File) return std::unexpected(File.error().ToString());
		const auto& Info = File->GetInfo();
		if (Info.Dimension != Dimension || Info.ArrayCount != 1)
			return std::unexpected("DDS must contain a single texture matching the requested asset dimension.");
		const uint32 Limit = Dimension == EDDSDimension::Cube ? MaximumTextureCubeDimension : MaximumVolumeTextureDimension;
		if (std::max({Info.Extent.Width, Info.Extent.Height, Info.Extent.Depth}) > Limit)
			return std::unexpected(std::format("DDS exceeds the {} pixel dimension limit.", Limit));
		if (Dimension == EDDSDimension::Cube && Info.DecodedFormat != Image::ERawImageFormat::RGBA8)
			return std::unexpected("TextureCube DDS requires six RGBA8 faces.");
		if (Dimension == EDDSDimension::Volume && (!VolumeFormat(Info.DecodedFormat) || Info.Gamma == Image::EImageGammaSpace::SRGB))
			return std::unexpected("Volume DDS requires linear R8, RG8, RGBA8, R16F or RGBA16F.");
		auto Decoded = File->Decode({.MaximumDecodedBytes = MaximumTextureSourceBytes});
		if (!Decoded) return std::unexpected(Decoded.error().ToString());
		return std::move(*Decoded);
	}

	struct FPreparedSlicedDDS
	{
		FAssetImportDataState Import;
		std::variant<FTextureCubeFaceImages, FVolumeTextureBuildRequest> Pixels;
		bool bSRGB = false;
	};

	static auto PrepareSlicedDDS(std::string_view Base, std::string_view Filename, EDDSDimension Dimension)
		-> std::expected<FPreparedSlicedDDS, std::string>
	{
		if (!IsDDSFile(Filename)) return std::unexpected("Expected one DDS source file.");
		FPreparedSlicedDDS Result;
		auto Snapshot = CaptureTextureSource(Base, Filename, "dds", MaximumTextureSourceBytes, Result.Import);
		if (!Snapshot) return std::unexpected(std::move(Snapshot.error()));
		auto DDS = DecodeSlicedDDS(*Snapshot, Dimension);
		if (!DDS) return std::unexpected(std::move(DDS.error()));
		Result.Import.SourceData.Normalize();
		if (auto Valid = Result.Import.Validate(); !Valid) return std::unexpected(FormatAssetImportDataError(Valid.error()));

		if (Dimension == EDDSDimension::Volume)
		{
			auto Source = PrepareVolumeSourceMipChain(DDS->Mips);
			if (!Source) return std::unexpected("Invalid volume DDS mip chain.");
			Result.Pixels = FVolumeTextureBuildRequest{.Source = std::move(*Source),
				.Settings = {.OutputFormat = *VolumeFormat(DDS->Source.DecodedFormat)}};
		}
		else
		{
			auto& Faces = std::get<FTextureCubeFaceImages>(Result.Pixels);
			Faces.SourceChannelCount = DDS->Source.Format == Image::EDDSFormat::BGRX8 ? 3 : 4;
			Result.bSRGB = DDS->Source.Gamma != Image::EImageGammaSpace::Linear;
			uint64 Offset = 0;
			for (const auto& Level : DDS->Mips)
			{
				const auto Size = Level.GetPixels().size();
				if (!Faces.AppendLevel(Level.GetInfo().Width, Level.GetBuffer().MakeView(Offset, Size)))
					return std::unexpected("Invalid cube DDS face layout.");
				Offset += Size;
				if (!DDS->bHasTransparency) continue;
				const auto& Images = Faces.LowerMips.empty() ? Faces.Faces : Faces.LowerMips.back();
				for (uint32 Face = 0; Face < TextureCubeFaceCount; ++Face)
				{
					const auto Bytes = Images[Face].GetPixels();
					for (size_t I = 3; I < Bytes.size(); I += 4)
						if (Bytes[I] != std::byte{255}) { Faces.TransparencyMask |= uint8(1u << Face); break; }
				}
			}
			if (!Faces.IsValid()) return std::unexpected("Invalid cube DDS mip chain.");
		}
		return Result;
	}

	static auto CommitSlicedDDS(DTexture& Texture, FPreparedSlicedDDS Prepared) -> std::expected<void, std::string>
	{
		if (const auto* Faces = std::get_if<FTextureCubeFaceImages>(&Prepared.Pixels))
			return CommitCubeImport(*Cast<DTextureCube>(&Texture),
				{.Input = FTextureCubeFacesBuildInput{std::cref(*Faces), {Prepared.bSRGB}}}, std::move(Prepared.Import));

		auto* Data = Texture.GetAssetImportData();
		if (!Data) Data = NewObject<DAssetImportData>(&Texture, "AssetImportData");
		if (!Data) return std::unexpected("Could not allocate DDS import metadata.");
		auto Built = Cast<DVolumeTexture>(&Texture)->CachePlatformData(std::get<FVolumeTextureBuildRequest>(Prepared.Pixels));
		if (!Built) return std::unexpected(FormatTextureBuildOperationError(Built.error()));
		Data->SetState(std::move(Prepared.Import));
		Texture.SetAssetImportData(*Data);
		return {};
	}

	auto ImportSlicedDDS(DClass* Class, DPackage& Package, FName Name, EObjectFlags Flags,
		std::string_view Filename, FFeedbackContext& Feedback, bool& Canceled,
		std::optional<bool> SRGBOverride) -> std::expected<DObject*, std::string>
	{
		FScopedSlowTask Task(0, "Prepare DDS", Feedback);
		Canceled = Task.ShouldCancel();
		if (Canceled) return nullptr;
		const bool Cube = Class == DTextureCube::StaticClass();
		if (!Cube && Class != DVolumeTexture::StaticClass()) return std::unexpected("Invalid sliced texture class.");
		auto Base = TexturePackageFilename(Package);
		if (!Base) return std::unexpected(Base.error());
		auto Prepared = PrepareSlicedDDS(*Base, Filename, Cube ? EDDSDimension::Cube : EDDSDimension::Volume);
		Canceled = Task.ShouldCancel();
		if (Canceled) return nullptr;
		if (!Prepared) return std::unexpected(std::move(Prepared.error()));
		if (SRGBOverride) Prepared->bSRGB = *SRGBOverride;
		auto* Texture = Cast<DTexture>(NewObject(Class, &Package, Name, Flags));
		if (!Texture) return std::unexpected("Could not create DDS texture.");
		if (auto Applied = CommitSlicedDDS(*Texture, std::move(*Prepared)); !Applied)
			return std::unexpected(std::move(Applied.error()));
		return Texture;
	}

	auto GetSlicedDDSSource(const DTexture& Texture) -> const FSourceFile*
	{
		const auto* Data = Texture.GetAssetImportData();
		return Data ? Data->GetSourceData().FindByRole("dds") : nullptr;
	}

	auto ReimportSlicedDDS(DTexture& Texture, const FSourceFile& Source,
		std::optional<std::span<const std::string>> Files) -> FReimportResult
	{
		FScopedSlowTask Task(0, "Reimport DDS");
		if (Task.ShouldCancel()) return {EReimportResult::Canceled};
		if (!Texture.GetPackage() || (Files && Files->size() != 1))
			return {EReimportResult::Failed, "DDS reimport requires a packaged texture and one source."};
		const auto Base = TexturePackageFilename(*Texture.GetPackage());
		if (!Base) return {EReimportResult::Failed, Base.error()};
		std::string Filename;
		if (Files) Filename = Files->front();
		else
		{
			auto Path = ResolveSourceHint(Source.HintBase, Source.Hint, *Base);
			if (!Path) return {EReimportResult::Failed, FormatSourceHintError(Path.error())};
			Filename = Path->generic_string();
		}
		auto* Cube = Cast<DTextureCube>(&Texture);
		auto Prepared = PrepareSlicedDDS(*Base, Filename, Cube ? EDDSDimension::Cube : EDDSDimension::Volume);
		if (Task.ShouldCancel()) return {EReimportResult::Canceled};
		if (!Prepared) return {EReimportResult::Failed, std::move(Prepared.error())};
		if (Cube) Prepared->bSRGB = Cube->IsSRGB();
		if (auto Applied = CommitSlicedDDS(Texture, std::move(*Prepared)); !Applied)
			return {EReimportResult::Failed, std::move(Applied.error())};
		return {EReimportResult::Succeeded};
	}
}
