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

	static auto DecodeSlicedDDS(std::string_view Base, std::string_view Filename,
		EDDSDimension Dimension, FAssetImportDataState& Import)
		-> std::expected<Image::FDecodedDDS, std::string>
	{
		if (!IsDDSFile(Filename)) return std::unexpected("Expected one DDS source file.");
		auto Snapshot = CaptureTextureSource(Base, Filename, "dds", MaximumTextureSourceBytes, Import);
		if (!Snapshot) return std::unexpected(std::move(Snapshot.error()));
		Import.SourceData.Normalize();
		if (auto Valid = Import.Validate(); !Valid) return std::unexpected(FormatAssetImportDataError(Valid.error()));
		auto File = Image::FDDSFile::Open(FSharedByteBuffer::Share(Snapshot->Bytes));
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

	static auto CubeFaces(const Image::FDecodedDDS& DDS) -> std::expected<FTextureCubeFaceImages, std::string>
	{
		FTextureCubeFaceImages Faces;
		Faces.SourceChannelCount = DDS.Source.Format == Image::EDDSFormat::BGRX8 ? 3 : 4;
		uint64 Offset = 0;
		for (const auto& Level : DDS.Mips)
		{
			const auto Size = Level.GetPixels().size();
			if (!Faces.AppendLevel(Level.GetInfo().Width, Level.GetBuffer().MakeView(Offset, Size)))
				return std::unexpected("Invalid cube DDS face layout.");
			Offset += Size;
			if (!DDS.bHasTransparency) continue;
			const auto& Images = Faces.LowerMips.empty() ? Faces.Faces : Faces.LowerMips.back();
			for (uint32 Face = 0; Face < TextureCubeFaceCount; ++Face)
			{
				const auto Bytes = Images[Face].GetPixels();
				for (size_t I = 3; I < Bytes.size(); I += 4)
					if (Bytes[I] != std::byte{255}) { Faces.TransparencyMask |= uint8(1u << Face); break; }
			}
		}
		if (!Faces.IsValid()) return std::unexpected("Invalid cube DDS mip chain.");
		return Faces;
	}

	// Acquire the destination only after the complete typed input passes validation.
	static auto ApplySlicedDDS(std::string_view Base, std::string_view Filename, EDDSDimension Dimension,
		std::optional<bool> SRGBOverride, FScopedSlowTask& Task, auto Acquire) -> std::expected<DTexture*, std::string>
	{
		FAssetImportDataState Import;
		auto DDS = DecodeSlicedDDS(Base, Filename, Dimension, Import);
		if (Task.ShouldCancel()) return nullptr;
		if (!DDS) return std::unexpected(std::move(DDS.error()));

		if (Dimension == EDDSDimension::Volume)
		{
			auto Source = PrepareVolumeSourceMipChain(DDS->Mips);
			DDS->Mips.clear();
			if (Task.ShouldCancel()) return nullptr;
			if (!Source) return std::unexpected("Invalid volume DDS mip chain.");
			const auto Format = *VolumeFormat(DDS->Source.DecodedFormat);
			auto* Texture = Cast<DVolumeTexture>(Acquire());
			if (!Texture) return std::unexpected("Could not create volume texture.");
			FVolumeTextureBuildRequest Request{.Source = std::move(*Source), .Settings = {.OutputFormat = Format}};
			if (auto Built = CommitTextureImport(*Texture, Request, std::move(Import)); !Built)
				return std::unexpected(std::move(Built.error()));
			return Texture;
		}

		auto Faces = CubeFaces(*DDS);
		if (Task.ShouldCancel()) return nullptr;
		if (!Faces) return std::unexpected(std::move(Faces.error()));
		const bool bSRGB = SRGBOverride.value_or(DDS->Source.Gamma != Image::EImageGammaSpace::Linear);
		auto* Texture = Cast<DTextureCube>(Acquire());
		if (!Texture) return std::unexpected("Could not create cube texture.");
		FTextureCubeBuildRequest Request{.Input = FTextureCubeFacesBuildInput{std::cref(*Faces), {bSRGB}}};
		if (auto Built = CommitTextureImport(*Texture, Request, std::move(Import)); !Built)
			return std::unexpected(std::move(Built.error()));
		return Texture;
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
		auto Result = ApplySlicedDDS(*Base, Filename, Cube ? EDDSDimension::Cube : EDDSDimension::Volume,
			SRGBOverride, Task, [&] { return NewObject(Class, &Package, Name, Flags); });
		Canceled = Result && !*Result;
		return Result;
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
		auto Applied = ApplySlicedDDS(*Base, Filename, Cube ? EDDSDimension::Cube : EDDSDimension::Volume,
			Cube ? std::optional(Cube->IsSRGB()) : std::nullopt, Task, [&] { return &Texture; });
		if (!Applied) return {EReimportResult::Failed, std::move(Applied.error())};
		return {*Applied ? EReimportResult::Succeeded : EReimportResult::Canceled};
	}
}
