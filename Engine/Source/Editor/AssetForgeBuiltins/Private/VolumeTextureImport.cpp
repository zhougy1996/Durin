#include "AssetImportTask.h"
#include "TextureDDSImport.h"
#include "TextureSourceImport.h"
#include "AssetForge/Builtins/VolumeTextureImport.h"
#include "AssetForge/Builtins/VolumeTextureImportData.h"
#include "AssetForge/Builtins/VolumeTextureFactory.h"

#include "Asset/SourceHint.h"
#include "Asset/Asset.h"
#include "DObject/Package.h"
#include "DObject/DObjectGlobals.h"
#include "EncodedSourceSnapshot.h"
#include "Image/ImageDecoder.h"
#include "Image/Image.h"
#include "Misc/StringHelper.h"
#include "Misc/ScopedSlowTask.h"
#include "Texture/TextureDerivedData.h"
#include "Texture/VolumeTextureBuild.h"

namespace Durin::AssetForge::Builtins
{
	using namespace Durin;
	namespace
	{
		auto AppendPixel(const Image::FDecodedImage& Image, size_t Pixel,
			EVolumeTextureSourceChannels Channels, FByteBuffer& OutVoxels) -> void
		{
			if (Channels == EVolumeTextureSourceChannels::RGBA)
			{
				for (size_t Channel = 0; Channel < 4; ++Channel)
					OutVoxels.push_back(static_cast<std::byte>(Image.Pixels[Pixel + Channel]));
				return;
			}
			uint8 Value = 0;
			switch (Channels)
			{
			case EVolumeTextureSourceChannels::Red: Value = std::to_integer<uint8>(Image.Pixels[Pixel]); break;
			case EVolumeTextureSourceChannels::Green: Value = std::to_integer<uint8>(Image.Pixels[Pixel + 1]); break;
			case EVolumeTextureSourceChannels::Blue: Value = std::to_integer<uint8>(Image.Pixels[Pixel + 2]); break;
			case EVolumeTextureSourceChannels::Alpha: Value = std::to_integer<uint8>(Image.Pixels[Pixel + 3]); break;
			case EVolumeTextureSourceChannels::Luminance:
				Value = static_cast<uint8>((54u * std::to_integer<uint8>(Image.Pixels[Pixel])
					+ 183u * std::to_integer<uint8>(Image.Pixels[Pixel + 1])
					+ 19u * std::to_integer<uint8>(Image.Pixels[Pixel + 2]) + 128u) >> 8u);
				break;
			case EVolumeTextureSourceChannels::RGBA: break;
			}
			OutVoxels.push_back(static_cast<std::byte>(Value));
		}

		auto IsPowerOfTwo(uint32 Value) -> bool
		{
			return Value != 0 && (Value & (Value - 1)) == 0;
		}

		auto SuggestAtlasChannels(const Image::FDecodedImage& Image)
			-> EVolumeTextureSourceChannels
		{
			if (Image.SourceChannelCount <= 2)
				return EVolumeTextureSourceChannels::Red;

			bool bRgbEqual = true;
			bool bRgbWhite = true;
			bool bAlphaVaries = false;
			const size_t PixelCount = Image.Pixels.size() / 4;
			const size_t SampleCount = std::min<size_t>(PixelCount, 65536);
			for (size_t Sample = 0; Sample < SampleCount; ++Sample)
			{
				const size_t PixelIndex = SampleCount == PixelCount
					? Sample : Sample * PixelCount / SampleCount;
				const std::byte* Pixel = Image.Pixels.data() + PixelIndex * 4;
				bRgbEqual &= Pixel[0] == Pixel[1] && Pixel[1] == Pixel[2];
				bRgbWhite &= Pixel[0] == std::byte{255} && Pixel[1] == std::byte{255} && Pixel[2] == std::byte{255};
				bAlphaVaries |= Pixel[3] != std::byte{255};
			}
			if (Image.SourceChannelCount == 4 && bAlphaVaries && bRgbWhite)
				return EVolumeTextureSourceChannels::Alpha;
			return bRgbEqual
				? EVolumeTextureSourceChannels::Red
				: EVolumeTextureSourceChannels::RGBA;
		}

		auto SuggestCubicAtlasLayouts(const Image::FDecodedImage& Image,
			EVolumeTextureSourceChannels Channels)
			-> std::vector<FVolumeTextureImportSettings>
		{
			struct FCandidate
			{
				FVolumeTextureImportSettings Settings;
				double Utilization = 0.0;
				bool bPowerOfTwo = false;
				double Score = 0.0;
			};
			std::vector<FCandidate> Candidates;
			const uint32 MaximumSlice = std::min({Image.Width, Image.Height,
				MaximumVolumeTextureDimension});
			for (uint32 Slice = 1; Slice <= MaximumSlice; ++Slice)
			{
				if (Image.Width % Slice != 0 || Image.Height % Slice != 0) continue;
				const uint32 TilesX = Image.Width / Slice;
				const uint32 TilesY = Image.Height / Slice;
				const uint64 CellCount = static_cast<uint64>(TilesX) * TilesY;
				if (CellCount < Slice) continue;
				FVolumeTextureImportSettings Settings{
					.Channels = Channels,
					.SliceWidth = Slice,
					.SliceHeight = Slice,
					.Depth = Slice,
					.TilesX = TilesX,
					.TilesY = TilesY};
				if (!Settings.Validate()) continue;
				const double Utilization =
					static_cast<double>(Slice) / static_cast<double>(CellCount);
				const bool bPowerOfTwo = IsPowerOfTwo(Slice);
				Candidates.push_back({Settings, Utilization, bPowerOfTwo,
					Utilization + (bPowerOfTwo ? 0.15 : 0.0)});
			}
			std::ranges::sort(Candidates, [](const FCandidate& A, const FCandidate& B) {
				if (A.Score != B.Score) return A.Score > B.Score;
				return A.Settings.SliceWidth > B.Settings.SliceWidth;
			});
			std::vector<FVolumeTextureImportSettings> Result;
			for (const FCandidate& Candidate : Candidates | std::views::take(3))
				Result.push_back(Candidate.Settings);
			return Result;
		}

		auto MakeImportSettings(const FVolumeTextureImportDataState& State)
			-> FVolumeTextureImportSettings
		{
			return {.ImportFormat = EVolumeTextureImportFormat::PngRowMajorAtlas,
				.Channels = State.Channels,
				.SliceWidth = State.SliceWidth, .SliceHeight = State.SliceHeight,
				.Depth = State.Depth, .TilesX = State.TilesX, .TilesY = State.TilesY};
		}
	}

	auto FormatVolumeTextureImportSettingsError(const FVolumeTextureImportSettingsError& Error) -> std::string
	{
		switch (Error.Code)
		{
		case EVolumeTextureImportSettingsError::None: return {};
		case EVolumeTextureImportSettingsError::ImportFormat:
			return "Only PNG row-major atlas volume import is supported.";
		case EVolumeTextureImportSettingsError::Dimensions:
			return std::format("Slice dimensions and depth must be between 1 and {}.", MaximumVolumeTextureDimension);
		case EVolumeTextureImportSettingsError::CellCount:
			return "Atlas tiles do not provide enough row-major cells for depth.";
		case EVolumeTextureImportSettingsError::AtlasBudget:
			return "Decoded RGBA atlas exceeds the 2 GiB image budget.";
		case EVolumeTextureImportSettingsError::VolumeBudget:
			return "Decoded volume texture exceeds the 2 GiB source payload limit.";
		}
		return {};
	}

	auto FVolumeTextureImportSettings::Validate() const -> FVolumeTextureImportSettingsResult
	{
		auto Fail = [&](EVolumeTextureImportSettingsError Code) -> FVolumeTextureImportSettingsResult {
			return std::unexpected(FVolumeTextureImportSettingsError{.Code = Code, .Settings = *this});
		};
		if (ImportFormat != EVolumeTextureImportFormat::PngRowMajorAtlas)
			return Fail(EVolumeTextureImportSettingsError::ImportFormat);
		if (SliceWidth == 0 || SliceHeight == 0 || Depth == 0
			|| TilesX == 0 || TilesY == 0
			|| SliceWidth > MaximumVolumeTextureDimension
			|| SliceHeight > MaximumVolumeTextureDimension
			|| Depth > MaximumVolumeTextureDimension)
			return Fail(EVolumeTextureImportSettingsError::Dimensions);
		const uint64 CellCount = static_cast<uint64>(TilesX) * TilesY;
		if (CellCount < Depth)
			return Fail(EVolumeTextureImportSettingsError::CellCount);
		const uint64 AtlasWidth = static_cast<uint64>(SliceWidth) * TilesX;
		const uint64 AtlasHeight = static_cast<uint64>(SliceHeight) * TilesY;
		if (AtlasWidth > std::numeric_limits<uint32>::max()
			|| AtlasHeight > std::numeric_limits<uint32>::max()
			|| AtlasWidth > std::numeric_limits<uint64>::max() / AtlasHeight
			|| AtlasWidth * AtlasHeight > MaximumTexturePayloadBytes / 4u)
			return Fail(EVolumeTextureImportSettingsError::AtlasBudget);
		const uint64 BytesPerVoxel = GetOutputFormat() == EVolumeTextureFormat::RGBA8_UNORM ? 4u : 1u;
		const uint64 VoxelCount = static_cast<uint64>(SliceWidth) * SliceHeight * Depth;
		if (VoxelCount > MaximumTexturePayloadBytes / BytesPerVoxel)
			return Fail(EVolumeTextureImportSettingsError::VolumeBudget);
		return {};
	}

	auto FormatVolumeTextureAtlasInspection(const std::expected<FVolumeTextureAtlasInspection, Image::FImageDecodeError>& Inspection) -> std::string
	{
		if (!Inspection)
			return std::format("Failed to inspect the volume atlas: {}", Image::ToString(Inspection.error()));
		if (Inspection->SuggestedLayouts.empty())
			return "No cubic atlas layout could be inferred from the PNG dimensions.";
		return Inspection->bHasConfidentLayout
			? "A high-confidence cubic layout was inferred from the PNG dimensions."
			: "Several cubic layouts fit the PNG dimensions; review the suggested layouts.";
	}

	auto InspectVolumeTextureAtlasSource(
		std::string_view FilePath) -> std::expected<FVolumeTextureAtlasInspection, Image::FImageDecodeError>
	{
		auto DecodeResult = Image::DecodeImageFromFile(FilePath);
		if (!DecodeResult)
			return std::unexpected(DecodeResult.error());
		auto Image = std::move(*DecodeResult);

		FVolumeTextureAtlasInspection Result;
		Result.AtlasWidth = Image.Width;
		Result.AtlasHeight = Image.Height;
		Result.SourceChannelCount = Image.SourceChannelCount;
		Result.SuggestedChannels = SuggestAtlasChannels(Image);
		Result.SuggestedLayouts = SuggestCubicAtlasLayouts(
			Image, Result.SuggestedChannels);
		if (Result.SuggestedLayouts.empty()) return Result;

		const FVolumeTextureImportSettings& Best = Result.SuggestedLayouts.front();
		const double BestUtilization = static_cast<double>(Best.Depth)
			/ (static_cast<double>(Best.TilesX) * Best.TilesY);
		bool bClearlyBetter = Result.SuggestedLayouts.size() == 1;
		if (!bClearlyBetter)
		{
			const FVolumeTextureImportSettings& Second = Result.SuggestedLayouts[1];
			const double SecondUtilization = static_cast<double>(Second.Depth)
				/ (static_cast<double>(Second.TilesX) * Second.TilesY);
			bClearlyBetter = BestUtilization - SecondUtilization >= 0.2;
		}
		Result.bHasConfidentLayout = IsPowerOfTwo(Best.SliceWidth)
			&& BestUtilization >= 0.75 && bClearlyBetter;
		return Result;
	}

	auto FormatVolumeTextureTranslationError(const FVolumeTextureTranslationError& Error) -> std::string
	{
		switch (Error.Code)
		{
		case EVolumeTextureTranslationError::None: return {};
		case EVolumeTextureTranslationError::Settings:
			return Error.SettingsCause ? FormatVolumeTextureImportSettingsError(*Error.SettingsCause) : "Invalid volume import settings.";
		case EVolumeTextureTranslationError::Signature: return "Volume texture atlas is not PNG data.";
		case EVolumeTextureTranslationError::Decode:
			return std::format("Failed to decode volume atlas '{}': {}", Error.Filename,
				Error.DecodeCause ? Image::ToString(*Error.DecodeCause) : "Image decode failed.");
		case EVolumeTextureTranslationError::Dimensions:
			return std::format("Volume atlas is {}x{}; expected {}x{} from slice size and tiles.",
				Error.ActualWidth, Error.ActualHeight, Error.ExpectedWidth, Error.ExpectedHeight);
		case EVolumeTextureTranslationError::Publication:
			return "Volume source payload could not be published as authored bulk data.";
		case EVolumeTextureTranslationError::Layout:
			return "Decoded volume texture source failed normalized layout validation.";
		}
		return {};
	}

	auto TranslateVolumeTextureAtlasSource(FByteView Bytes,
		const FVolumeTextureImportSettings& Settings, const std::string& Filename) -> FVolumeTextureTranslationResult
	{
		if (const auto Validation = Settings.Validate(); !Validation)
			return std::unexpected(FVolumeTextureTranslationError{.Code = EVolumeTextureTranslationError::Settings,
				.Filename = Filename, .SettingsCause = Validation.error()});
		constexpr std::array<std::byte, 8> PngSignature = {
			std::byte{137}, std::byte{80}, std::byte{78}, std::byte{71},
			std::byte{13}, std::byte{10}, std::byte{26}, std::byte{10}};
		if (Bytes.size() < PngSignature.size()
			|| !std::ranges::equal(PngSignature, Bytes.first(PngSignature.size())))
		{
			return std::unexpected(FVolumeTextureTranslationError{.Code = EVolumeTextureTranslationError::Signature, .Filename = Filename});
		}
		const uint64 ExpectedWidth = static_cast<uint64>(Settings.SliceWidth) * Settings.TilesX;
		const uint64 ExpectedHeight = static_cast<uint64>(Settings.SliceHeight) * Settings.TilesY;
		auto DecodeResult = Image::DecodeImageFromMemory(Bytes, {.MaximumDecodedPixels = ExpectedWidth * ExpectedHeight});
		if (!DecodeResult)
		{
			return std::unexpected(FVolumeTextureTranslationError{.Code = EVolumeTextureTranslationError::Decode, .Filename = Filename,
				.ExpectedWidth = ExpectedWidth, .ExpectedHeight = ExpectedHeight, .DecodeCause = DecodeResult.error()});
		}
		auto Image = std::move(*DecodeResult);
		if (Image.Width != ExpectedWidth || Image.Height != ExpectedHeight)
		{
			return std::unexpected(FVolumeTextureTranslationError{.Code = EVolumeTextureTranslationError::Dimensions, .Filename = Filename,
				.ExpectedWidth = ExpectedWidth, .ExpectedHeight = ExpectedHeight,
				.ActualWidth = Image.Width, .ActualHeight = Image.Height});
		}
		const uint32 BytesPerVoxel = Settings.GetOutputFormat()
			== EVolumeTextureFormat::RGBA8_UNORM ? 4u : 1u;
		const uint64 TotalBytes = static_cast<uint64>(Settings.SliceWidth)
			* Settings.SliceHeight * Settings.Depth * BytesPerVoxel;
		FByteBuffer Voxels;
		Voxels.reserve(static_cast<size_t>(TotalBytes));
		for (uint32 Z = 0; Z < Settings.Depth; ++Z)
		{
			const uint32 TileX = Z % Settings.TilesX;
			const uint32 TileY = Z / Settings.TilesX;
			for (uint32 Y = 0; Y < Settings.SliceHeight; ++Y)
				for (uint32 X = 0; X < Settings.SliceWidth; ++X)
				{
					const size_t Pixel = (static_cast<size_t>(TileY * Settings.SliceHeight + Y)
						* Image.Width + TileX * Settings.SliceWidth + X) * 4;
					AppendPixel(Image, Pixel, Settings.Channels, Voxels);
				}
		}
		Image = {};
		auto Volume = Image::FImage::TryCreate({.Width = Settings.SliceWidth, .Height = Settings.SliceHeight,
			.Depth = Settings.Depth, .Format = BytesPerVoxel == 4 ? Image::ERawImageFormat::RGBA8 : Image::ERawImageFormat::G8,
			.GammaSpace = Image::EImageGammaSpace::Linear}, std::move(Voxels));
		if (!Volume)
			return std::unexpected(FVolumeTextureTranslationError{.Code = EVolumeTextureTranslationError::Layout, .Filename = Filename});
		FTextureSource Source;
		if (!Source.InitVolume(Volume->GetView()))
			return std::unexpected(FVolumeTextureTranslationError{.Code = EVolumeTextureTranslationError::Publication, .Filename = Filename});
		return Source;
	}

	namespace
	{
		auto PrepareAtlas(const DPackage& Package, std::optional<std::string_view> SelectedFile,
			FVolumeTextureImportDataState& State) -> std::expected<FVolumeTextureBuildRequest, std::string>
		{
			const auto Base = TexturePackageFilename(Package);
			if (!Base) return std::unexpected(Base.error());
			std::string Filename;
			std::optional<ESourceHintBase> HintBase;
			if (SelectedFile) Filename = *SelectedFile;
			else
			{
				const auto* Stored = State.SourceData.FindByRole("source");
				if (!Stored || Stored->Hint.empty()) return std::unexpected("VolumeTexture has no source hint to reimport.");
				auto Path = ResolveSourceHint(Stored->HintBase, Stored->Hint, *Base);
				if (!Path) return std::unexpected(FormatSourceHintError(Path.error()));
				Filename = Path->generic_string();
				HintBase = Stored->HintBase;
			}
			if (StringUtils::FoldAscii(std::filesystem::path(Filename).extension().generic_string()) != ".png")
				return std::unexpected("VolumeTexture source must be a PNG file.");
			State.SourceData.Sources.clear();
			auto Snapshot = CaptureTextureSource(*Base, Filename, "source", MaximumTexturePayloadBytes, State, HintBase);
			if (!Snapshot) return std::unexpected(std::move(Snapshot.error()));
			State.SourceData.Normalize();
			if (auto Valid = State.Validate(); !Valid) return std::unexpected(FormatAssetImportDataError(Valid.error()));
			const auto Settings = MakeImportSettings(State);
			auto Source = TranslateVolumeTextureAtlasSource(Snapshot->GetBytes(), Settings, State.SourceData.Sources.front().Hint);
			if (!Source) return std::unexpected(FormatVolumeTextureTranslationError(Source.error()));
			return FVolumeTextureBuildRequest{.Source = std::move(*Source), .Settings = {.OutputFormat = Settings.GetOutputFormat()}};
		}

		auto ReimportVolume(DObject& Object, std::optional<std::span<const std::string>> Files) -> FReimportResult
		{
			auto* Texture = Cast<DVolumeTexture>(&Object);
			if (!Texture || !Texture->GetPackage())
				return {EReimportResult::Failed, "Only packaged VolumeTexture assets can be reimported."};
			if (const auto* DDS = GetSlicedDDSSource(*Texture)) return ReimportSlicedDDS(*Texture, *DDS, Files);
			const auto* Data = dynamic_cast<const DVolumeTextureImportData*>(Texture->GetAssetImportData());
			if (!Data || (Files && (Files->size() != 1 || Files->front().empty())))
				return {EReimportResult::Failed, "VolumeTexture reimport requires one source file and current import data."};
			FScopedSlowTask Task(0, "Reimport volume atlas");
			if (Task.ShouldCancel()) return {EReimportResult::Canceled};
			auto State = Data->GetVolumeTextureState();
			std::optional<std::string_view> SelectedFile;
			if (Files) SelectedFile = Files->front();
			auto Request = PrepareAtlas(*Texture->GetPackage(), SelectedFile, State);
			if (Task.ShouldCancel()) return {EReimportResult::Canceled};
			const auto Failed = [](const std::string& Error) {
				return FReimportResult{EReimportResult::Failed, Error, std::make_shared<FVolumeTextureFactoryError>(Error)};
			};
			if (!Request) return Failed(Request.error());
			if (auto Built = CommitTextureImport<DVolumeTextureImportData>(*Texture, *Request, std::move(State)); !Built)
				return Failed(Built.error());
			return {EReimportResult::Succeeded};
		}
	}

	DVolumeTextureFactory::DVolumeTextureFactory(
		const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer)
	{
		SupportedClass = DVolumeTexture::StaticClass();
		Formats = {"png", "dds"};
	}

	auto DVolumeTextureFactory::MatchesSourceHeader(std::string_view Extension, FByteView Header) const -> std::expected<bool, std::string>
	{
		if (Extension != "dds") return true;
		return MatchesDDSHeader(Header, Image::EDDSDimension::Volume);
	}

	auto DVolumeTextureFactory::ConfigureImportTask(const DAssetImportTask& Task, const DObject* Existing,
		FFeedbackContext* Warn, std::function<void()>& Restore) -> bool
	{
		if (!Super::ConfigureImportTask(Task, nullptr, Warn, Restore)) return false;
		if (Existing && !Task.bReplaceExistingSettings)
		{
			const auto* Texture = Cast<DVolumeTexture>(Existing);
			const bool DDS = IsDDSFile(Task.Filename);
			if (!Texture || DDS != (GetSlicedDDSSource(*Texture) != nullptr))
			{
				(Warn ? *Warn : FFeedbackContext::Get()).Error("Retaining volume import settings requires the same source layout.");
				return false;
			}
			if (DDS) return true;
			const auto* Data = dynamic_cast<const DVolumeTextureImportData*>(Texture->GetAssetImportData());
			if (!Data) { (Warn ? *Warn : FFeedbackContext::Get()).Error("The existing volume has no import settings to retain."); return false; }
			Restore = [this, Settings = Settings] { this->Settings = Settings; };
			Settings = MakeImportSettings(Data->GetVolumeTextureState());
		}
		return true;
	}

	auto DVolumeTextureFactory::FactoryCreateFile(
		DClass* InClass,
		DObject* InParent,
		FName InName,
		EObjectFlags Flags,
		std::string_view Filename,
		std::string_view Parms,
		FFeedbackContext* Warn, bool& bOutOperationCanceled) -> DObject*
	{
		FFactoryDiagnostics Diagnostics(Warn);
		bOutOperationCanceled = false;
		auto Failed = [&](std::string Diagnostic) -> DObject* {
			Diagnostics.ReportDomainFailure(std::make_shared<FVolumeTextureFactoryError>(std::move(Diagnostic)));
			return nullptr;
		};
		auto Reject = [&](EFactoryError Code) -> DObject* {
			Diagnostics.ReportFailure({
				.Code = Code,
				.ExpectedClass = DVolumeTexture::StaticClass()->GetName(),
				.RequestedClass = InClass ? InClass->GetName() : std::string{},
				.Filename = std::string(Filename)});
			return nullptr;
		};
		if (InClass != DVolumeTexture::StaticClass())
			return Reject(EFactoryError::ExactClass);
		auto* Package = Cast<DPackage>(InParent);
		if (!Package || !Package->IsAssetPackage())
			return Reject(EFactoryError::AssetPackageParent);
		if (IsDDSFile(Filename))
		{
			auto Imported = ImportSlicedDDS(InClass, *Package, InName, Flags, Filename,
				Warn ? *Warn : FFeedbackContext::Get(), bOutOperationCanceled);
			return Imported ? *Imported : Failed(std::move(Imported.error()));
		}
		const std::filesystem::path Input =
			std::filesystem::absolute(Filename).lexically_normal();
		if (!std::filesystem::is_regular_file(Input))
			return Reject(EFactoryError::SourceMissing);
		if (StringUtils::FoldAscii(Input.extension().generic_string()) != ".png")
			return Reject(EFactoryError::SourceFormat);
		if (const auto Validation = Settings.Validate(); !Validation)
			return Failed(FormatVolumeTextureImportSettingsError(Validation.error()));
		FScopedSlowTask Task(0, "Import volume atlas", Warn ? *Warn : FFeedbackContext::Get());
		if (Task.ShouldCancel()) { bOutOperationCanceled = true; return nullptr; }
		FVolumeTextureImportDataState State;
		State.Channels = Settings.Channels;
		State.SliceWidth = Settings.SliceWidth;
		State.SliceHeight = Settings.SliceHeight;
		State.Depth = Settings.Depth;
		State.TilesX = Settings.TilesX;
		State.TilesY = Settings.TilesY;
		auto Request = PrepareAtlas(*Package, Filename, State);
		if (Task.ShouldCancel()) { bOutOperationCanceled = true; return nullptr; }
		if (!Request) return Failed(std::move(Request.error()));
		auto* Texture = NewObject<DVolumeTexture>(InClass, Package, InName, Flags);
		if (!Texture) return Reject(EFactoryError::ObjectCreation);
		if (auto Built = CommitTextureImport<DVolumeTextureImportData>(*Texture, *Request, std::move(State)); !Built)
			return Failed(std::move(Built.error()));
		return Texture;
	}

	auto DVolumeTextureFactory::QueryReimportActions(std::string_view AssetClassName) const
		-> FReimportActions
	{
		if (AssetClassName != DVolumeTexture::StaticClass()->GetQualifiedName().ToString())
			return {};
		return {.bSupportsReimport = true, .bSupportsReimportFromFile = true};
	}

	auto DVolumeTextureFactory::GetSourceFileDialogs(const DObject& Object) const
		-> std::vector<FReimportSourceFileDialog>
	{
		if (!Cast<DVolumeTexture>(&Object)) return {};
		return {{"Reimport VolumeTexture Atlas From File", "PNG", "*.png"}};
	}

	auto DVolumeTextureFactory::GetReimportCapabilities(
		const DObject& Object) const -> FReimportCapabilities
	{
		const auto* Texture = Cast<DVolumeTexture>(&Object);
		if (!Texture || !Texture->GetPackage())
			return {.Diagnostic = "Only packaged VolumeTexture assets can be reimported."};
		const auto* Source = GetSlicedDDSSource(*Texture);
		if (!Source)
		{
			const auto* Data = dynamic_cast<const DVolumeTextureImportData*>(Texture->GetAssetImportData());
			if (!Data) return {.Diagnostic = "VolumeTexture has no current family import data."};
			Source = Data->GetSourceData().FindByRole("source");
		}
		const bool bHasSource = Source && !Source->Hint.empty();
		return {.bCanReimport = bHasSource, .bCanReimportFromFile = true,
			.Diagnostic = bHasSource ? std::string{} : "VolumeTexture has no source hint to reimport."};
	}

	auto DVolumeTextureFactory::Reimport(DObject& Object, FReimportCompletion Completion) const -> void
	{
		auto Result = ReimportVolume(Object, std::nullopt);
		if (Completion) Completion(std::move(Result));
	}

	auto DVolumeTextureFactory::ReimportFromFiles(DObject& Object,
		std::span<const std::string> Filenames, FReimportCompletion Completion) const -> void
	{
		auto Result = ReimportVolume(Object, Filenames);
		if (Completion) Completion(std::move(Result));
	}
}
