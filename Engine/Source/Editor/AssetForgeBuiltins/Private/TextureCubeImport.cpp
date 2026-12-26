#include "AssetImportTask.h"
#include "TextureDDSImport.h"
#include "Misc/StringHelper.h"
#include "TextureSourceImport.h"
#include "Texture/TextureCube.h"
#include "AssetForge/Builtins/TextureCubeImport.h"
#include "AssetForge/Builtins/TextureCubeFactory.h"
#include "Asset/AssetImportData.h"
#include "Asset/SourceHint.h"
#include "Asset/Asset.h"
#include "DObject/Package.h"
#include "DObject/DObjectGlobals.h"
#include "EncodedSourceSnapshot.h"
#include "Image/ImageDecoder.h"
#include "Misc/FileHelper.h"
#include "Texture/TextureDerivedData.h"
#include "AssetForge/Builtins/Texture2DImport.h"

namespace Durin::AssetForge::Builtins
{
	using namespace Durin;
	namespace
	{
		constexpr std::array<std::string_view, TextureCubeFaceCount> FaceNames = {
			"PositiveX", "NegativeX", "PositiveY", "NegativeY", "PositiveZ", "NegativeZ"};
		constexpr std::array<std::string_view, TextureCubeFaceCount> FaceRoles = {
			"positive-x", "negative-x", "positive-y", "negative-y", "positive-z", "negative-z"};
		constexpr std::array<std::string_view, 1> PanoramaRole{"panorama"};
		constexpr std::array<std::string_view, 1> DDSRole{"dds"};
		constexpr uint64 MaximumTextureCubeEncodedBytes = 256ull * 1024ull * 1024ull;

		auto CubeRoles(ETextureCubeSourceLayout Layout, bool bDDS) -> std::span<const std::string_view>
		{
			if (bDDS) return DDSRole;
			if (Layout == ETextureCubeSourceLayout::EquirectangularPanorama) return PanoramaRole;
			if (Layout == ETextureCubeSourceLayout::SixFaces) return FaceRoles;
			return {};
		}

		auto CubeRoles(const DTextureCube& Texture) -> std::span<const std::string_view>
		{
			return CubeRoles(Texture.GetSourceLayout(), GetSlicedDDSSource(Texture) != nullptr);
		}

		auto PanoramaSettingsFor(const DTextureCube& Texture) -> FTextureCubePanoramaImportSettings
		{
			return {Texture.GetPanoramaFaceDimension(), Texture.GetPanoramaExposureEV(), Texture.GetOutput()};
		}

		auto ImportImages(DTextureCube& Texture, ETextureCubeSourceLayout Layout,
			std::optional<std::span<const std::string>> Files, const FTextureCubeImportSettings& Faces,
			const FTextureCubePanoramaImportSettings& Panorama) -> std::expected<void, std::string>
		{
			const auto Roles = CubeRoles(Layout, false);
			if (Roles.empty() || (Files && Files->size() != Roles.size()))
				return std::unexpected("TextureCube reimport sources do not match its source layout.");
			auto Base = TexturePackageFilename(*Texture.GetPackage());
			if (!Base) return std::unexpected(Base.error());

			FAssetImportDataState Import;
			const auto* Data = Texture.GetAssetImportData();
			std::array<FEncodedSourceSnapshot, TextureCubeFaceCount> Sources;
			std::array<FByteView, TextureCubeFaceCount> Encoded{};
			for (size_t Index = 0; Index < Roles.size(); ++Index)
			{
				std::string Filename;
				if (Files) Filename = (*Files)[Index];
				else
				{
					const auto* Stored = Data ? Data->GetSourceData().FindByRole(Roles[Index]) : nullptr;
					if (!Stored || Stored->Hint.empty()) return std::unexpected("TextureCube source import data is incomplete.");
					auto Path = ResolveSourceHint(Stored->HintBase, Stored->Hint, *Base);
					if (!Path) return std::unexpected(FormatSourceHintError(Path.error()));
					Filename = Path->generic_string();
				}
				if (Layout == ETextureCubeSourceLayout::SixFaces &&
					!IsTextureCubeFaceSourceExtension(std::filesystem::path(Filename).extension().generic_string()))
					return std::unexpected(std::format("{} TextureCube face source is unsupported.", FaceNames[Index]));
				auto Source = CaptureTextureSource(*Base, Filename, Roles[Index], MaximumTextureCubeEncodedBytes, Import);
				if (!Source) return std::unexpected(std::move(Source.error()));
				Sources[Index] = std::move(*Source);
				Encoded[Index] = Sources[Index].GetBytes();
			}

			Import.SourceData.Normalize();
			if (auto Valid = Import.Validate(); !Valid) return std::unexpected(FormatAssetImportDataError(Valid.error()));
			if (Layout == ETextureCubeSourceLayout::EquirectangularPanorama)
			{
				auto Input = TranslateTextureCubePanoramaSource(Encoded.front(),
					Sources.front().PhysicalPath.extension().generic_string(), Panorama);
				if (!Input) return std::unexpected(std::format("TextureCube panorama decode failed: {}", Input.error()));
				return CommitTextureImport(Texture, FTextureCubeBuildRequest{.Input = std::move(*Input)}, std::move(Import));
			}

			FTextureCubeFaceImages Images;
			std::string Error;
			if (!TranslateTextureCubeFaceSources(Encoded, Images, Error)) return std::unexpected(std::move(Error));
			return CommitTextureImport(Texture, FTextureCubeBuildRequest{.Input = FTextureCubeFacesBuildInput{std::cref(Images), Faces}}, std::move(Import));
		}

		auto ReimportCube(DObject& Object, std::optional<std::span<const std::string>> Files) -> FReimportResult
		{
			auto* Texture = Cast<DTextureCube>(&Object);
			if (!Texture || !Texture->GetPackage())
				return {EReimportResult::Failed, "Only packaged TextureCube assets can be reimported."};
			if (const auto* DDS = GetSlicedDDSSource(*Texture)) return ReimportSlicedDDS(*Texture, *DDS, Files);
			auto Result = ImportImages(*Texture, Texture->GetSourceLayout(), Files,
				{Texture->IsSRGB()}, PanoramaSettingsFor(*Texture));
			if (!Result) return {EReimportResult::Failed, std::move(Result.error())};
			return {EReimportResult::Succeeded};
		}

		auto ValidateCube(const FTextureCubeBuildRequest& Request) -> FTextureCubeImportValidation
		{
			auto Product = BuildTextureCubeDetached(Request);
			if (!Product) return {false, FormatTextureBuildOperationError(Product.error())};
			const auto& Mips = Product->Faces[0].Mips;
			FTextureCubeImportValidation Result{.bValid = true, .Dimension = Mips.front().Width,
				.MipCount = static_cast<uint32>(Mips.size()), .PixelFormat = Product->PixelFormat};
			if (const auto* Faces = std::get_if<FTextureCubeFacesBuildInput>(&Request.Input))
			{
				const auto& Info = Faces->FaceImages.get().Faces[0].GetInfo();
				Result.SourceWidth = Info.Width;
				Result.SourceHeight = Info.Height;
			}
			else
			{
				const auto& Info = std::get<FTextureCubePanoramaBuildInput>(Request.Input).Image.GetInfo();
				Result.SourceLayout = ETextureCubeSourceLayout::EquirectangularPanorama;
				Result.bHDR = Info.Format == Image::ERawImageFormat::RGBA32F;
				Result.SourceWidth = Info.Width;
				Result.SourceHeight = Info.Height;
			}
			return Result;
		}
	}

	DTextureCubeFactory::DTextureCubeFactory(
		const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer)
	{
		SupportedClass = DTextureCube::StaticClass();
		Formats = {"png", "jpg", "jpeg", "bmp", "tga", "hdr", "dds"};
	}

	auto DTextureCubeFactory::MatchesSourceHeader(std::string_view Extension, FByteView Header) const -> std::expected<bool, std::string>
	{
		if (Extension != "dds") return true;
		return MatchesDDSHeader(Header, Image::EDDSDimension::Cube);
	}

	auto DTextureCubeFactory::ConfigureImportTask(const DAssetImportTask& Task, const DObject* Existing,
		FFeedbackContext* Warn, std::function<void()>& Restore) -> bool
	{
		if (!Super::ConfigureImportTask(Task, nullptr, Warn, Restore)) return false;
		if (Existing && !Task.bReplaceExistingSettings)
		{
			const auto* Texture = Cast<DTextureCube>(Existing);
			const bool DDS = IsDDSFile(Task.Filename);
			const auto Requested = CubeRoles(SourceLayout, DDS);
			if (!Texture || Requested.empty() || !std::ranges::equal(Requested, CubeRoles(*Texture)))
			{
				(Warn ? *Warn : FFeedbackContext::Get()).Error("Retaining cube import settings requires the same source layout.");
				return false;
			}
			Restore = [this, Faces = FaceSettings, Panorama = PanoramaSettings, Override = DDSOverride] {
				FaceSettings = Faces;
				PanoramaSettings = Panorama;
				DDSOverride = Override;
			};
			if (DDS) DDSOverride = Texture->IsSRGB();
			FaceSettings.bSRGB = Texture->IsSRGB();
			PanoramaSettings = PanoramaSettingsFor(*Texture);
		}
		return true;
	}

	auto DTextureCubeFactory::FactoryCreateFile(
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
		auto Failed = [&](std::string Message) -> DObject* {
			Diagnostics.Report(Message);
			return nullptr;
		};
		auto Reject = [&](EFactoryError Code, std::string_view SourceRole = {}) -> DObject* {
			Diagnostics.ReportFailure({
				.Code = Code,
				.ExpectedClass = DTextureCube::StaticClass()->GetName(),
				.RequestedClass = InClass ? InClass->GetName() : std::string{},
				.Filename = std::string(Filename), .SourceRole = std::string(SourceRole),
				.SourceLayout = static_cast<uint32>(SourceLayout)});
			return nullptr;
		};
		if (InClass != DTextureCube::StaticClass())
			return Reject(EFactoryError::ExactClass);
		auto* Package = Cast<DPackage>(InParent);
		if (!Package || !Package->IsAssetPackage())
			return Reject(EFactoryError::AssetPackageParent);
		if (IsDDSFile(Filename))
		{
			auto Imported = ImportSlicedDDS(InClass, *Package, InName, Flags, Filename,
				Warn ? *Warn : FFeedbackContext::Get(), bOutOperationCanceled, DDSOverride);
			return Imported ? *Imported : Failed(std::move(Imported.error()));
		}
		auto* Texture = NewObject<DTextureCube>(InClass, Package, InName, Flags);
		if (!Texture) return Reject(EFactoryError::ObjectCreation);

		const std::string PanoramaFile(Filename);
		std::span<const std::string> Files;
		if (SourceLayout == ETextureCubeSourceLayout::SixFaces)
		{
			for (size_t Index = 0; Index < FaceFiles.size(); ++Index)
				if (FaceFiles[Index].empty())
					return Reject(EFactoryError::SourceRoleMissing, FaceNames[Index]);
			Files = FaceFiles;
		}
		else if (SourceLayout == ETextureCubeSourceLayout::EquirectangularPanorama)
		{
			if (!std::filesystem::is_regular_file(PanoramaFile)) return Reject(EFactoryError::SourceMissing);
			if (!IsTextureCubePanoramaSourceExtension(std::filesystem::path(Filename).extension().generic_string()))
				return Reject(EFactoryError::SourceFormat);
			Files = std::span(&PanoramaFile, 1);
		}
		else return Reject(EFactoryError::SourceLayout);
		auto Imported = ImportImages(*Texture, SourceLayout, Files, FaceSettings, PanoramaSettings);
		return Imported ? Texture : Failed(std::move(Imported.error()));
	}

	auto DTextureCubeFactory::QueryReimportActions(std::string_view AssetClassName) const
		-> FReimportActions
	{
		if (AssetClassName != DTextureCube::StaticClass()->GetQualifiedName().ToString())
			return {};
		return {.bSupportsReimport = true, .bSupportsReimportFromFile = true};
	}

	auto DTextureCubeFactory::GetSourceFileDialogs(const DObject& Object) const
		-> std::vector<FReimportSourceFileDialog>
	{
		const auto* Cube = Cast<DTextureCube>(&Object);
		if (!Cube) return {};
		const std::string Pattern = "*.png;*.jpg;*.jpeg;*.bmp;*.tga;*.hdr";
		if (Cube->GetSourceLayout() == ETextureCubeSourceLayout::EquirectangularPanorama)
			return {{"Reimport TextureCube Panorama From File", "Supported Images", Pattern}};
		std::vector<FReimportSourceFileDialog> Dialogs;
		for (const auto Face : FaceNames)
			Dialogs.push_back({std::format("Reimport TextureCube {} Face From File", Face),
				"Supported Images", Pattern});
		return Dialogs;
	}

	auto DTextureCubeFactory::GetReimportCapabilities(
		const DObject& Object) const -> FReimportCapabilities
	{
		const auto* Texture = Cast<DTextureCube>(&Object);
		if (!Texture || !Texture->GetPackage())
			return {.Diagnostic = "Only packaged TextureCube assets can be reimported."};
		const auto* Data = Texture->GetAssetImportData();
		const auto Roles = CubeRoles(*Texture);
		const bool bHasSource = Data && !Roles.empty() && std::ranges::all_of(Roles, [&](std::string_view Role) {
			const auto* Source = Data->GetSourceData().FindByRole(Role);
			return Source && !Source->Hint.empty();
		});
		return {.bCanReimport = bHasSource, .bCanReimportFromFile = true,
			.Diagnostic = bHasSource ? std::string{} : "TextureCube source import data is incomplete."};
	}

	auto DTextureCubeFactory::Reimport(DObject& Object, FReimportCompletion Completion) const -> void
	{
		auto Result = ReimportCube(Object, std::nullopt);
		if (Completion) Completion(std::move(Result));
	}

	auto DTextureCubeFactory::ReimportFromFiles(DObject& Object,
		std::span<const std::string> Filenames, FReimportCompletion Completion) const -> void
	{
		auto Result = ReimportCube(Object, Filenames);
		if (Completion) Completion(std::move(Result));
	}

	auto IsTextureCubeFaceSourceExtension(std::string_view Extension) -> bool
	{
		return IsTexture2DSourceExtension(Extension) && StringUtils::FoldAscii(Extension) != ".dds";
	}

	auto IsTextureCubePanoramaSourceExtension(std::string_view Extension) -> bool
	{
		return IsTextureCubeFaceSourceExtension(Extension)
			|| Image::IsRadianceHDRExtension(Extension);
	}

	auto TranslateTextureCubePanoramaSource(FByteView EncodedBytes, std::string_view ExtensionHint,
		const FTextureCubePanoramaImportSettings& Settings) -> std::expected<FTextureCubePanoramaBuildInput, std::string>
	{
		if (!IsTextureCubePanoramaSourceExtension(ExtensionHint))
			return std::unexpected("Unsupported TextureCube panorama source format.");
		if (Image::IsRadianceHDRExtension(ExtensionHint))
		{
			auto HDR = Image::DecodeRadianceRGBA32FFromMemory(EncodedBytes,
				{.MaximumDecodedPixels = MaximumTextureCubePanoramaPixels});
			if (!HDR) return std::unexpected(Image::ToString(HDR.error()));
			return FTextureCubePanoramaBuildInput{HDR->GetView(), Settings};
		}
		auto LDR = Image::DecodeImageFromMemory(EncodedBytes, {.MaximumDecodedPixels = MaximumTextureCubePanoramaPixels});
		if (!LDR) return std::unexpected(Image::ToString(LDR.error()));
		auto Panorama = Image::FImage::TryCreate({.Width = LDR->Width, .Height = LDR->Height,
			.Format = Image::ERawImageFormat::RGBA8, .GammaSpace = Image::EImageGammaSpace::SRGB}, std::move(LDR->Pixels));
		if (!Panorama) return std::unexpected(Panorama.error().ToString());
		return FTextureCubePanoramaBuildInput{Panorama->GetView(), Settings, LDR->SourceChannelCount, LDR->bHasTransparency};
	}

	auto TranslateTextureCubeFaceSources(
		const std::array<FByteView, TextureCubeFaceCount>& EncodedFaces,
		FTextureCubeFaceImages& OutSource,
		std::string& OutError) -> bool
	{
		OutSource = {};
		for (uint32 Index = 0; Index < TextureCubeFaceCount; ++Index)
		{
			auto DecodeResult = Image::DecodeImageFromMemory(EncodedFaces[Index], {.MaximumDecodedPixels = 16384ull * 16384ull});
			OutError = DecodeResult ? std::string{} : Image::ToString(DecodeResult.error());
			if (!DecodeResult)
			{
				OutError = std::format("{} TextureCube face decode failed: {}", FaceNames[Index], OutError);
				OutSource = {};
				return false;
			}
			auto ImageResult1 = Image::FImage::TryCreate({.Width = DecodeResult->Width, .Height = DecodeResult->Height,
					.Format = Image::ERawImageFormat::RGBA8}, std::move(DecodeResult->Pixels));
			OutError = ImageResult1 ? std::string{} : ImageResult1.error().ToString();
			if (!ImageResult1)
			{
				OutError = std::format("{} TextureCube face decode failed: {}",
					FaceNames[Index], OutError);
				OutSource = {};
				return false;
			}
			OutSource.Faces[Index] = std::move(*ImageResult1);
			if (DecodeResult->Width > 16384 || DecodeResult->Height > 16384)
			{
				OutError = std::format("{} TextureCube face dimensions {}x{} exceed the 16384 pixel limit.",
					FaceNames[Index], DecodeResult->Width, DecodeResult->Height);
				OutSource = {};
				return false;
			}
			if (Index == 0)
				OutSource.SourceChannelCount = DecodeResult->SourceChannelCount;
			else if (DecodeResult->SourceChannelCount != OutSource.SourceChannelCount)
			{
				OutError = std::format("{} face source channel count {} does not match PositiveX {}; all faces must use an identical source format.",
					FaceNames[Index], DecodeResult->SourceChannelCount, OutSource.SourceChannelCount);
				OutSource = {};
				return false;
			}
			if (DecodeResult->bHasTransparency)
				OutSource.TransparencyMask |= static_cast<uint8>(1u << Index);
		}
		return true;
	}

	auto ValidateTextureCubeFaces(
		const std::array<std::string, TextureCubeFaceCount>& FaceFiles,
		const FTextureCubeImportSettings& Settings) -> FTextureCubeImportValidation
	{
		FTextureCubeFaceImages SourceData;
		{
			std::array<FByteBuffer, TextureCubeFaceCount> Bytes;
			std::array<FByteView, TextureCubeFaceCount> EncodedFaces;
			std::string Error;
			for (uint32 Index = 0; Index < TextureCubeFaceCount; ++Index)
			{
				if (!IsTextureCubeFaceSourceExtension(
					std::filesystem::path(FaceFiles[Index]).extension().generic_string()))
					return {false, std::format("{} face source format is unsupported.", FaceNames[Index])};
				auto Loaded = FFileHelper::LoadFileToArray(FaceFiles[Index]);
				if (!Loaded)
					return {false, std::format("{} face read failed: {}", FaceNames[Index], Loaded.error().GetMessage())};
				Bytes[Index] = std::move(*Loaded);
				EncodedFaces[Index] = Bytes[Index];
			}
			if (!TranslateTextureCubeFaceSources(EncodedFaces, SourceData, Error))
				return {false, std::move(Error)};
		}
		return ValidateCube({.Input = FTextureCubeFacesBuildInput{std::cref(SourceData), Settings}});
	}

	auto ValidateTextureCubePanorama(
		std::string_view PanoramaFile,
		const FTextureCubePanoramaImportSettings& Settings) -> FTextureCubeImportValidation
	{
		const auto Extension = std::filesystem::path(PanoramaFile).extension().generic_string();
		if (!IsTextureCubePanoramaSourceExtension(Extension))
			return {false, "Panorama source format is unsupported."};
		FTextureCubePanoramaBuildInput Panorama;
		{
			auto Loaded = FFileHelper::LoadFileToArray(PanoramaFile);
			if (!Loaded) return {false, std::format("Panorama source read failed: {}", Loaded.error().GetMessage())};
			auto Decoded = TranslateTextureCubePanoramaSource(*Loaded, Extension, Settings);
			if (!Decoded) return {false, std::move(Decoded.error())};
			Panorama = std::move(*Decoded);
		}
		return ValidateCube({.Input = std::move(Panorama)});
	}
}
