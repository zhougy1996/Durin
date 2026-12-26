#include "AssetImportTask.h"
#include "Texture2DPreparation.h"
#include "TextureDDSImport.h"
#include "Misc/PackageFilePath.h"
#include "Texture/Texture2D.h"
#include "AssetForge/Builtins/Texture2DImport.h"
#include "AssetForge/Builtins/SceneImportData.h"
#include "AssetForge/Builtins/Texture2DFactory.h"
#include "Asset/AssetImportData.h"
#include "DObject/Package.h"
#include "Asset/SourceHint.h"
#include "Asset/Asset.h"
#include "DObject/DObjectGlobals.h"
#include "Misc/ScopedSlowTask.h"
#include "Misc/Paths.h"
#include "Misc/MountPaths.h"
#include "Texture/Texture2DCompilation.h"

namespace Durin::AssetForge::Builtins
{
	using namespace Durin;
	namespace
	{
		auto ResolvePackagePath(const DPackage& Package) -> std::expected<std::filesystem::path, std::string>
		{
			const auto Path = Package.GetPackagePath();
			const auto Resolved = FMountPaths::ResolveAssetPath(Path, EMountPathExistence::AllowMissing);
			if (!Resolved) return std::unexpected("Texture2D package path could not be resolved: " + std::string(Path));
			return PackageFiles::Destination(Resolved->PhysicalPath);
		}

		auto ReimportFailure(std::string Diagnostic) -> FReimportResult
		{
			auto Cause = std::make_shared<FTexture2DFactoryError>(Diagnostic);
			return {EReimportResult::Failed, std::move(Diagnostic), std::move(Cause)};
		}

		auto CommitTexture2DImport(DTexture2D& Texture, const FPreparedTexture2DImport& Input,
			const FTexture2DBuildSettings& Settings, FSourceHint Hint, bool bReplacing) -> FTextureOperationResult
		{
			FAssetImportDataState State;
			State.SourceData.Sources.push_back({
				.Role = "source", .DisplayLabel = std::filesystem::path(Input.Filename).filename().generic_string(),
				.Hint = std::move(Hint.Hint), .HintBase = Hint.Base,
				.ContentHashLow = Input.ContentHash.HashLow, .ContentHashHigh = Input.ContentHash.HashHigh,
				.ByteCount = Input.ByteCount});
			if (bReplacing && Input.bDDS)
				return Texture.ReplaceImportedSource(Input.Source, Settings, std::move(State));

			// New assets and raster reimports commit authored data independently of derived data.
			if (auto Committed = Texture.SetImportedSource(Input.Source, Settings, std::move(State)); !Committed)
				return {.Diagnostic = std::move(Committed.error())};
			Texture.PostEditChange();
			return {.Status = ETextureCompilationStatus::Succeeded};
		}

		auto ReimportSource(DTexture2D& Texture, std::optional<std::string_view> SelectedFile) -> FReimportResult
		{
			if (IsOneTimeModelImportedAsset(Texture)) return ReimportFailure(std::string(ModelOneTimeImportDiagnostic));
			FScopedSlowTask Task(0, "Reimport Texture2D");
			if (Task.ShouldCancel()) return {EReimportResult::Canceled};
			if (!Texture.GetPackage()) return ReimportFailure("Texture2D source capture requires an owning package.");
			const auto PackagePath = ResolvePackagePath(*Texture.GetPackage());
			if (!PackagePath) return ReimportFailure(PackagePath.error());

			FSourceHint Hint;
			std::string Filename;
			if (SelectedFile)
				Filename = *SelectedFile;
			else
			{
				const auto* Data = Texture.GetAssetImportData();
				const auto* Source = Data ? Data->GetSourceData().FindByRole("source") : nullptr;
				if (!Source || Source->Hint.empty()) return ReimportFailure("Texture2D has no source hint to reimport.");
				Hint = {Source->HintBase, Source->Hint};
				auto Path = ResolveSourceHint(Hint.Base, Hint.Hint, PackagePath->generic_string());
				if (!Path) return ReimportFailure(FormatSourceHintError(Path.error()));
				Filename = Path->generic_string();
			}
			auto Input = PrepareTexture2DImport(Filename, Texture.GetSource().GetRetainedDDSSize() != 0);
			if (Task.ShouldCancel()) return {EReimportResult::Canceled};
			if (!Input) return ReimportFailure(std::move(Input.error()));
			if (SelectedFile)
			{
				auto Updated = MakeSourceHint(Input->Filename, PackagePath->generic_string());
				if (!Updated) return ReimportFailure(FormatSourceHintError(Updated.error()));
				Hint = std::move(*Updated);
			}
			auto Result = CommitTexture2DImport(Texture, *Input, Input->ResolveSettings(Texture.GetBuildSettings(), false),
				std::move(Hint), true);
			if (Result.Status == ETextureCompilationStatus::Canceled) return {EReimportResult::Canceled};
			if (!Result.Succeeded()) return ReimportFailure(std::move(Result.Diagnostic));
			return {EReimportResult::Succeeded};
		}
	}

	DTexture2DFactory::DTexture2DFactory(
		const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer)
	{
		SupportedClass = DTexture2D::StaticClass();
		for (const auto& Format : Texture2DFileFormats) Formats.emplace_back(Format);
	}

	auto DTexture2DFactory::MatchesSourceHeader(std::string_view Extension, FByteView Header) const -> std::expected<bool, std::string>
	{
		if (Extension != "dds") return true;
		return MatchesDDSHeader(Header, Image::EDDSDimension::Texture2D);
	}

	auto DTexture2DFactory::ConfigureImportTask(const DAssetImportTask& Task, const DObject* Existing,
		FFeedbackContext* Warn, std::function<void()>& Restore) -> bool
	{
		if (!Super::ConfigureImportTask(Task, nullptr, Warn, Restore)) return false;
		if (Existing && !Task.bReplaceExistingSettings)
		{
			Restore = [this, Previous = Settings, AutoDetect = bAutoDetectSettings, Preserve = bPreserveBlocks] {
				Settings = Previous;
				bAutoDetectSettings = AutoDetect;
				bPreserveBlocks = Preserve;
			};
			const auto* Texture = Cast<DTexture2D>(Existing);
			Settings = Texture->GetBuildSettings();
			bPreserveBlocks = Texture->GetSource().GetRetainedDDSSize() != 0;
			bAutoDetectSettings = false;
		}
		return true;
	}

	auto DTexture2DFactory::FactoryCreateFile(
		DClass* InClass,
		DObject* InParent,
		FName InName,
		EObjectFlags Flags,
		std::string_view Filename,
		std::string_view Parms,
		FFeedbackContext* Warn, bool& bOutOperationCanceled) -> DObject*
	{
		FFactoryDiagnostics Diagnostics(Warn);
		auto RejectImport = [&](std::string Message) -> DObject* {
			Diagnostics.ReportDomainFailure(std::make_shared<FTexture2DFactoryError>(std::move(Message)));
			return nullptr;
		};
		bOutOperationCanceled = false;
		auto Reject = [&](EFactoryError Code, std::string_view PreparedFilename = {}) -> DObject* {
			Diagnostics.ReportFailure({
				.Code = Code,
				.ExpectedClass = DTexture2D::StaticClass()->GetName(),
				.RequestedClass = InClass ? InClass->GetName() : std::string{},
				.Filename = std::string(Filename), .PreparedFilename = std::string(PreparedFilename)});
			return nullptr;
		};

		if (InClass != DTexture2D::StaticClass())
			return Reject(EFactoryError::ExactClass);
		auto* Package = Cast<DPackage>(InParent);
		if (!Package || !Package->IsAssetPackage())
			return Reject(EFactoryError::AssetPackageParent);
		FPreparedTexture2DImport Captured;
		FScopedSlowTask Task(0, "Prepare Texture2D", Warn ? *Warn : FFeedbackContext::Get());
		auto Canceled = [&] {
			bOutOperationCanceled = Task.ShouldCancel();
			return bOutOperationCanceled;
		};
		if (Canceled()) return nullptr;
		if (!Prepared)
		{
			auto Preparation = PrepareTexture2DImport(Filename, bPreserveBlocks);
			if (Canceled()) return nullptr;
			if (!Preparation) return RejectImport(std::move(Preparation.error()));
			Captured = std::move(*Preparation);
		}
		const auto& InputData = Prepared ? *Prepared : Captured;
		std::error_code Error;
		const auto Input = std::filesystem::absolute(Filename, Error).lexically_normal();
		if (Error || !InputData.Source.IsValid() || Input != std::filesystem::path(InputData.Filename))
			return Reject(EFactoryError::PreparedSourceMismatch, InputData.Filename);
		const auto PackagePath = ResolvePackagePath(*Package);
		if (!PackagePath) return RejectImport(PackagePath.error());
		auto Hint = MakeSourceHint(InputData.Filename, PackagePath->generic_string());
		if (!Hint)
		{
			Diagnostics.ReportFailure({
				.Code = EFactoryError::SourceHint, .Filename = std::string(Filename),
				.SourceHintCause = std::make_shared<FSourceHintError>(Hint.error())});
			return nullptr;
		}
		auto* Texture = NewObject<DTexture2D>(InClass, Package, InName, Flags);
		if (!Texture) return Reject(EFactoryError::ObjectCreation);
		auto Imported = CommitTexture2DImport(*Texture, InputData, InputData.ResolveSettings(Settings, bAutoDetectSettings),
			std::move(*Hint), Texture->GetSource().IsValid());
		if (Imported.Status == ETextureCompilationStatus::Canceled)
		{
			bOutOperationCanceled = true;
			return nullptr;
		}
		return Imported.Succeeded() ? Texture : RejectImport(std::move(Imported.Diagnostic));
	}

	auto DTexture2DFactory::QueryReimportActions(std::string_view AssetClassName) const
		-> FReimportActions
	{
		if (AssetClassName != DTexture2D::StaticClass()->GetQualifiedName().ToString())
			return {};
		return {.bSupportsReimport = true, .bSupportsReimportFromFile = true};
	}

	auto DTexture2DFactory::GetSourceFileDialogs(const DObject& Object) const
		-> std::vector<FReimportSourceFileDialog>
	{
		if (!Cast<DTexture2D>(&Object) || IsOneTimeModelImportedAsset(Object)) return {};
		return {{"Reimport Texture2D From File", "Supported Images", "*.png;*.jpg;*.jpeg;*.bmp;*.tga"}};
	}

	auto DTexture2DFactory::GetReimportCapabilities(const DObject& Object) const
		-> FReimportCapabilities
	{
		if (IsOneTimeModelImportedAsset(Object)) return {.Diagnostic = std::string(ModelOneTimeImportDiagnostic)};
		const auto* Texture = Cast<DTexture2D>(&Object);
		if (!Texture || !Texture->GetPackage())
			return {.Diagnostic = "Only packaged Texture2D assets can be reimported."};
		const DAssetImportData* ImportData = Texture->GetAssetImportData();
		const FSourceFile* Source = ImportData
			? ImportData->GetSourceData().FindByRole("source") : nullptr;
		const bool bHasSource = Source && !Source->Hint.empty();
		return {
			.bCanReimport = bHasSource,
			.bCanReimportFromFile = true,
			.Diagnostic = bHasSource ? std::string{}
				: "Texture2D has no source hint to reimport."};
	}

	auto DTexture2DFactory::Reimport(DObject& Object, FReimportCompletion Completion) const -> void
	{
		auto* Texture = Cast<DTexture2D>(&Object);
		auto Result = Texture ? ReimportTexture2D(*Texture)
			: FReimportResult{EReimportResult::Failed, "Only Texture2D assets can be reimported."};
		if (Completion) Completion(std::move(Result));
	}

	auto DTexture2DFactory::ReimportFromFiles(DObject& Object,
		std::span<const std::string> Filenames, FReimportCompletion Completion) const -> void
	{
		auto* Texture = Cast<DTexture2D>(&Object);
		if (!Texture || Filenames.size() != 1)
		{
			if (Completion) Completion({EReimportResult::Failed, "Texture2D reimport requires exactly one source file."});
			return;
		}
		auto Result = ReimportTexture2DFromFile(*Texture, Filenames.front());
		if (Completion) Completion(std::move(Result));
	}

	auto RebuildTexture2DFromSource(
		DTexture2D& Texture,
		const FTexture2DBuildSettings& Settings,
		ETexture2DCompilationPriority Priority,
		FTextureCompilationCompletion Completion) -> std::expected<void, FTextureBuildOperationError>
	{
		if (!Texture.GetPackage())
			return std::unexpected(FTextureBuildOperationError{ETextureBuildOperationFailure::InvalidInput, "Texture updates require a package."});
		if (!Texture.GetSource().IsValid())
			return std::unexpected(FTextureBuildOperationError{ETextureBuildOperationFailure::InvalidInput, "Texture source is invalid."});
		auto Build = Texture.CreateBuildRequest(Settings);
		if (!Build) return std::unexpected(FTextureBuildOperationError{ETextureBuildOperationFailure::InvalidInput, FormatTexture2DInputError(Build.error())});
		return Texture.BeginCachePlatformData({
			.Build = std::move(*Build),
			.ResultApplication = {
				.bMarkPackageDirty = true},
			.Priority = Priority}, std::move(Completion));
	}

	auto ReimportTexture2D(DTexture2D& Texture) -> FReimportResult
	{
		return ReimportSource(Texture, std::nullopt);
	}

	auto ReimportTexture2DFromFile(DTexture2D& Texture, std::string_view FilePath) -> FReimportResult
	{
		return ReimportSource(Texture, FilePath);
	}

	namespace
	{
		auto RejectTextureSettings(ETexture2DInputError Code,
			const FTexture2DBuildSettings& Settings) -> std::expected<void, FTextureBuildOperationError>
		{
			return std::unexpected(FTextureBuildOperationError{ETextureBuildOperationFailure::InvalidInput,
				FormatTexture2DInputError(FTexture2DInputError{.Code = Code, .Settings = Settings})});
		}
	}

	auto SetTexture2DUsage(DTexture2D& Texture, ETextureUsage Usage) -> std::expected<void, FTextureBuildOperationError>
	{
		FTexture2DBuildSettings Settings = Texture.GetBuildSettings();
		Settings.Usage = Usage;
		if (!IsValidTextureUsage(Usage)) return RejectTextureSettings(ETexture2DInputError::InvalidUsage, Settings);
		if (Texture.GetUsage() == Usage) return {};
		Settings.bSRGB = GetDefaultTextureSRGB(Usage);
		return RebuildTexture2DFromSource(Texture, Settings);
	}

	auto SetTexture2DSRGB(DTexture2D& Texture, bool bSRGB) -> std::expected<void, FTextureBuildOperationError>
	{
		if (Texture.IsSRGB() == bSRGB) return {};
		FTexture2DBuildSettings Settings = Texture.GetBuildSettings();
		Settings.bSRGB = bSRGB;
		return RebuildTexture2DFromSource(Texture, Settings);
	}

	auto SetTexture2DMaxResolution(DTexture2D& Texture, uint32 MaxResolution) -> std::expected<void, FTextureBuildOperationError>
	{
		if (Texture.GetMaxResolution() == MaxResolution) return {};
		FTexture2DBuildSettings Settings = Texture.GetBuildSettings();
		Settings.MaxResolution = MaxResolution;
		return RebuildTexture2DFromSource(Texture, Settings);
	}

	auto SetTexture2DCompressionQuality(DTexture2D& Texture,
		ETextureCompressionQuality Quality) -> std::expected<void, FTextureBuildOperationError>
	{
		FTexture2DBuildSettings Settings = Texture.GetBuildSettings();
		Settings.CompressionQuality = Quality;
		if (!IsValidTextureCompressionQuality(Quality)) return RejectTextureSettings(ETexture2DInputError::InvalidCompressionQuality, Settings);
		if (Texture.GetCompressionQuality() == Quality) return {};
		return RebuildTexture2DFromSource(Texture, Settings);
	}

	auto SetTexture2DAlphaMipMode(DTexture2D& Texture, ETextureAlphaMipMode Mode) -> std::expected<void, FTextureBuildOperationError>
	{
		FTexture2DBuildSettings Settings = Texture.GetBuildSettings();
		Settings.AlphaMipMode = Mode;
		if (!IsValidTextureAlphaMipMode(Mode)) return RejectTextureSettings(ETexture2DInputError::InvalidAlphaMipMode, Settings);
		if (Texture.GetAlphaMipMode() == Mode) return {};
		return RebuildTexture2DFromSource(Texture, Settings);
	}

	auto SetTexture2DAlphaCoverageThreshold(DTexture2D& Texture, float Threshold) -> std::expected<void, FTextureBuildOperationError>
	{
		FTexture2DBuildSettings Settings = Texture.GetBuildSettings();
		Settings.AlphaCoverageThreshold = Threshold;
		if (!IsValidTextureAlphaCoverageThreshold(Threshold)) return RejectTextureSettings(ETexture2DInputError::InvalidAlphaCoverageThreshold, Settings);
		if (Texture.GetAlphaCoverageThreshold() == Threshold) return {};
		return RebuildTexture2DFromSource(Texture, Settings);
	}
}
