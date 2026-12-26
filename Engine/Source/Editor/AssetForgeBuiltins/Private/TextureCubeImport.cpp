#include "AssetImportTask.h"
#include "TextureDDSImport.h"
#include "Misc/StringHelper.h"
#include "Misc/PackageFilePath.h"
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
#include "Misc/Paths.h"
#include "Misc/MountPaths.h"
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
		constexpr uint64 MaximumTextureCubeEncodedBytes = 256ull * 1024ull * 1024ull;
		auto ResolveOwningPackagePhysicalPath(const DTextureCube& Texture,
			std::filesystem::path& OutPath, std::string& OutError) -> bool
		{
			if (!Texture.GetPackage())
			{
				OutError = "TextureCube source capture requires an owning package.";
				return false;
			}
			const auto Resolved =
				FMountPaths::ResolveAssetPath(Texture.GetPackage()->GetPackagePath(),
					EMountPathExistence::AllowMissing);
			if (!Resolved) { OutError = (Resolved ? std::string{} : ToString(Resolved.error())); return false; }
			OutPath = PackageFiles::Destination(Resolved->PhysicalPath);
			return true;
		}

		struct FCapturedCubeSource
		{
			std::string Filename;
			ESourceHintBase HintBase =
				ESourceHintBase::AssetRelative;
			std::filesystem::path PhysicalPath;
			FEncodedSourceSnapshot Snapshot;
		};

		auto CaptureCubeSource(const DTextureCube& Texture, std::string_view FilePath,
			FCapturedCubeSource& OutSource, std::string& OutError) -> bool
		{
			std::filesystem::path OwningPackagePath;
			if (!ResolveOwningPackagePhysicalPath(Texture, OwningPackagePath, OutError))
				return false;
			OutSource.PhysicalPath = std::filesystem::absolute(FilePath).lexically_normal();
			if (!std::filesystem::is_regular_file(OutSource.PhysicalPath)) return false;
			if (auto Hint = MakeSourceHint(OutSource.PhysicalPath.generic_string(), OwningPackagePath.generic_string()); !Hint)
			{ OutError = FormatSourceHintError(Hint.error()); return false; }
			else { OutSource.HintBase = Hint->Base; OutSource.Filename = std::move(Hint->Hint); }
			auto Captured = CaptureEncodedSource(OutSource.Filename, OutSource.PhysicalPath,
				MaximumTextureCubeEncodedBytes);
			if (!Captured) { OutError = FormatEncodedSourceError(Captured.error()); return false; }
			OutSource.Snapshot = std::move(*Captured);
			OutError.clear();
			return true;
		}

		auto PublishCubeImportData(DTextureCube& Texture,
			const std::span<const FCapturedCubeSource> Sources,
			ETextureCubeSourceLayout Layout, std::string& OutError) -> bool
		{
			FAssetImportDataState State;
			for (size_t Index = 0; Index < Sources.size(); ++Index)
			{
				const auto& Source = Sources[Index];
				State.SourceData.Sources.push_back({
					.Role = Layout == ETextureCubeSourceLayout::EquirectangularPanorama
						? "panorama" : std::string(FaceRoles[Index]),
					.DisplayLabel = Source.PhysicalPath.filename().generic_string(),
					.Hint = Source.Filename,
					.HintBase = Source.HintBase,
					.ContentHashLow = Source.Snapshot.ContentHash.HashLow,
					.ContentHashHigh = Source.Snapshot.ContentHash.HashHigh,
					.ByteCount = Source.Snapshot.FileSize});
			}
			auto* Data = Texture.GetAssetImportData();
			if (!Data) Data = NewObject<DAssetImportData>(&Texture, "AssetImportData");
			State.SourceData.Normalize();
			if (const auto Validation = State.Validate(); !Validation)
			{ OutError = FormatAssetImportDataError(Validation.error()); return false; }
			if (!Data) { OutError = "Could not allocate asset import data."; return false; }
			Data->SetState(std::move(State));
			Texture.SetAssetImportData(*Data);
			Texture.MarkPackageDirty();
			return true;
		}

		auto RebuildPanorama(DTextureCube& Texture, std::string_view FilePath,
			const FTextureCubePanoramaImportSettings& Settings, std::string& OutError) -> bool
		{
			FCapturedCubeSource Source;
			if (!CaptureCubeSource(Texture, FilePath, Source, OutError)
				|| !IsTextureCubePanoramaSourceExtension(
					Source.PhysicalPath.extension().generic_string())) return false;
			auto Panorama = TranslateTextureCubePanoramaSource(Source.Snapshot.GetBytes(),
				Source.PhysicalPath.extension().generic_string(), Settings);
			if (!Panorama)
			{
				OutError = std::format("TextureCube panorama decode failed: {}", Panorama.error());
				return false;
			}
			auto Built = Texture.CachePlatformData({.Input = std::move(*Panorama)});
			if (!Built)
			{
				OutError = FormatTextureBuildOperationError(Built.error());
				return false;
			}
			return PublishCubeImportData(Texture, std::span(&Source, 1),
				ETextureCubeSourceLayout::EquirectangularPanorama, OutError);
		}

		auto RebuildFaces(DTextureCube& Texture,
			const std::array<std::string, TextureCubeFaceCount>& FaceFiles,
			const FTextureCubeImportSettings& Settings, std::string& OutError) -> bool
		{
			std::array<FCapturedCubeSource, TextureCubeFaceCount> Sources;
			std::array<FByteView, TextureCubeFaceCount> Encoded;
			for (size_t Index = 0; Index < TextureCubeFaceCount; ++Index)
			{
				if (!CaptureCubeSource(Texture, FaceFiles[Index], Sources[Index], OutError)
					|| !IsTextureCubeFaceSourceExtension(
						Sources[Index].PhysicalPath.extension().generic_string()))
				{
					if (OutError.empty()) OutError = std::format(
						"{} TextureCube face source is unsupported.", FaceNames[Index]);
					return false;
				}
				Encoded[Index] = Sources[Index].Snapshot.GetBytes();
			}
			FTextureCubeFaceImages SourceData;
			if (!TranslateTextureCubeFaceSources(Encoded, SourceData, OutError))
				return false;
			auto Built = Texture.CachePlatformData({.Input = FTextureCubeFacesBuildInput{std::cref(SourceData), Settings}});
			if (!Built)
			{
				OutError = FormatTextureBuildOperationError(Built.error());
				return false;
			}
			return PublishCubeImportData(Texture, Sources, ETextureCubeSourceLayout::SixFaces, OutError);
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
			if (DDS != (GetSlicedDDSSource(*Texture) != nullptr) || (!DDS && SourceLayout != Texture->GetSourceLayout()))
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
			PanoramaSettings = {Texture->GetPanoramaFaceDimension(), Texture->GetPanoramaExposureEV(), Texture->GetOutput()};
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
		FFactoryDiagnostics DiagnosticStorage(Warn);
		auto* Diagnostics = &DiagnosticStorage;
		bOutOperationCanceled = false;
		auto Failed = [&](std::string Message) -> DObject* {
			if (Diagnostics) Diagnostics->Report(Message);
			return nullptr;
		};
		auto Reject = [&](EFactoryError Code, std::string_view SourceRole = {}) -> DObject* {
			if (Diagnostics) Diagnostics->ReportFailure({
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

		std::string Error;
		if (SourceLayout == ETextureCubeSourceLayout::SixFaces)
		{
			for (size_t Index = 0; Index < FaceFiles.size(); ++Index)
				if (FaceFiles[Index].empty())
					return Reject(EFactoryError::SourceRoleMissing, FaceNames[Index]);
			if (!RebuildFaces(*Texture, FaceFiles, FaceSettings, Error))
				return Failed(std::move(Error));
			return Texture;
		}
		if (SourceLayout != ETextureCubeSourceLayout::EquirectangularPanorama)
			return Reject(EFactoryError::SourceLayout);
		const std::filesystem::path Input =
			std::filesystem::absolute(Filename).lexically_normal();
		if (!std::filesystem::is_regular_file(Input))
			return Reject(EFactoryError::SourceMissing);
		if (!IsTextureCubePanoramaSourceExtension(
				Input.extension().generic_string()))
			return Reject(EFactoryError::SourceFormat);
		if (!RebuildPanorama(
			*Texture, Input.generic_string(), PanoramaSettings, Error))
			return Failed(std::move(Error));
		return Texture;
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
		if (Texture && Texture->GetPackage())
			if (const auto* DDS = GetSlicedDDSSource(*Texture))
				return {.bCanReimport = !DDS->Hint.empty(), .bCanReimportFromFile = true};
		if (!Texture || !Texture->GetPackage())
			return {.Diagnostic = "Only packaged TextureCube assets can be reimported."};
		const DAssetImportData* Data = Texture->GetAssetImportData();
		bool bHasSource = false;
		if (Data && Texture->GetSourceLayout()
			== ETextureCubeSourceLayout::EquirectangularPanorama)
		{
			const FSourceFile* Source = Data->GetSourceData().FindByRole("panorama");
			bHasSource = Source && !Source->Hint.empty();
		}
		else if (Data && Texture->GetSourceLayout() == ETextureCubeSourceLayout::SixFaces)
		{
			bHasSource = std::ranges::all_of(FaceRoles, [&](std::string_view Role) {
				const FSourceFile* Source = Data->GetSourceData().FindByRole(Role);
				return Source && !Source->Hint.empty();
			});
		}
		return {.bCanReimport = bHasSource, .bCanReimportFromFile = true,
			.Diagnostic = bHasSource ? std::string{}
				: "TextureCube source import data is incomplete."};
	}

	auto DTextureCubeFactory::Reimport(
		DObject& Object, FReimportCompletion Completion) const -> void
	{
		auto* Texture = Cast<DTextureCube>(&Object);
		if (Texture && GetSlicedDDSSource(*Texture))
		{
			auto Result = ReimportSlicedDDS(*Texture);
			if (Completion) Completion(std::move(Result));
			return;
		}
		std::string Error;
		bool bSucceeded = false;
		if (Texture && Texture->GetSourceLayout()
			== ETextureCubeSourceLayout::EquirectangularPanorama)
		{
			std::filesystem::path OwningPackagePath;
			const DAssetImportData* Data = Texture->GetAssetImportData();
			const FSourceFile* Source = Data
				? Data->GetSourceData().FindByRole("panorama") : nullptr;
			std::string SourcePath;
			if (Source && ResolveOwningPackagePhysicalPath(*Texture, OwningPackagePath, Error))
			{
				auto Resolved = ResolveSourceHint(Source->HintBase, Source->Hint, OwningPackagePath.generic_string());
				if (Resolved) { SourcePath = Resolved->generic_string(); }
				if (!Resolved) Error = FormatSourceHintError(Resolved.error());
				else bSucceeded = RebuildPanorama(*Texture, SourcePath,
					{.FaceDimension = Texture->GetPanoramaFaceDimension(),
						.ExposureEV = Texture->GetPanoramaExposureEV(), .Output = Texture->GetOutput()}, Error);
			}
		}
		else if (Texture && Texture->GetSourceLayout() == ETextureCubeSourceLayout::SixFaces)
		{
			std::filesystem::path OwningPackagePath;
			std::array<std::string, TextureCubeFaceCount> Sources;
			const DAssetImportData* Data = Texture->GetAssetImportData();
			bSucceeded = ResolveOwningPackagePhysicalPath(*Texture, OwningPackagePath, Error);
			for (size_t Index = 0; bSucceeded && Index < Sources.size(); ++Index)
			{
				const FSourceFile* Source = Data
					? Data->GetSourceData().FindByRole(FaceRoles[Index]) : nullptr;
				bSucceeded = Source != nullptr;
				if (Source)
				{
					auto Resolved = ResolveSourceHint(Source->HintBase, Source->Hint, OwningPackagePath.generic_string());
					bSucceeded = Resolved.has_value();
					if (Resolved) Sources[Index] = Resolved->generic_string();
					else Error = FormatSourceHintError(Resolved.error());
				}
			}
			if (bSucceeded) bSucceeded = RebuildFaces(
				*Texture, Sources, {.bSRGB = Texture->IsSRGB()}, Error);
		}
		if (!bSucceeded && Error.empty()) Error = "TextureCube source import data is incomplete.";
		if (Completion) Completion(bSucceeded
			? FReimportResult{EReimportResult::Succeeded, {}}
			: FReimportResult{EReimportResult::Failed, std::move(Error)});
	}

	auto DTextureCubeFactory::ReimportFromFiles(DObject& Object,
		std::span<const std::string> Filenames, FReimportCompletion Completion) const
		-> void
	{
		auto* Texture = Cast<DTextureCube>(&Object);
		if (Texture && GetSlicedDDSSource(*Texture))
		{
			auto Result = ReimportSlicedDDS(*Texture, Filenames);
			if (Completion) Completion(std::move(Result));
			return;
		}
		std::string Error;
		bool bSucceeded = false;
		if (Texture && Texture->GetSourceLayout()
			== ETextureCubeSourceLayout::EquirectangularPanorama
			&& Filenames.size() == 1 && !Filenames.front().empty())
		{
			const std::filesystem::path Requested =
				std::filesystem::absolute(Filenames.front()).lexically_normal();
			bSucceeded = RebuildPanorama(*Texture, Requested.generic_string(),
				{.FaceDimension = Texture->GetPanoramaFaceDimension(),
					.ExposureEV = Texture->GetPanoramaExposureEV(), .Output = Texture->GetOutput()}, Error);
		}
		else if (Texture && Texture->GetSourceLayout() == ETextureCubeSourceLayout::SixFaces
			&& Filenames.size() == TextureCubeFaceCount)
		{
			std::array<std::string, TextureCubeFaceCount> Sources;
			for (size_t Index = 0; Index < Sources.size(); ++Index)
				Sources[Index] = std::filesystem::absolute(Filenames[Index])
					.lexically_normal().generic_string();
			bSucceeded = RebuildFaces(
				*Texture, Sources, {.bSRGB = Texture->IsSRGB()}, Error);
		}
		else Error = "TextureCube reimport sources do not match its source layout.";
		if (Completion) Completion(bSucceeded
			? FReimportResult{EReimportResult::Succeeded, {}}
			: FReimportResult{EReimportResult::Failed, std::move(Error)});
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
