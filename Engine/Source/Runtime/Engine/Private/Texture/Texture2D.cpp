#include "Texture/Texture2D.h"
#include "Asset/Cook.h"
#include "TextureBuildInternal.h"
#include "Logging/LogMacros.h"
#include "Texture/TextureCookedData.h"
#include "Texture2DBuildDiagnostics.h"

#include "DObject/Package.h"
#include "DObject/PropertyChange.h"
#include "Asset/Asset.h"
#include "Asset/Load.h"

#include "DObject/DurinPropertyTypes.h"
#include "Hash/XxHash.h"
#include "Serialization/Archive.h"
#include "DynamicRHI.h"
#include "Texture/Texture2DRenderResource.h"
#include "Texture/Texture2DCompilation.h"
#include "Asset/AssetImportData.h"
#include "DObject/DObjectGlobals.h"
#include "Texture/TextureDerivedData.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	auto IsValidTextureUsage(ETextureUsage Usage) -> bool
	{
		return Usage == ETextureUsage::Color || Usage == ETextureUsage::Normal
			|| Usage == ETextureUsage::DataMask;
	}

	auto GetDefaultTextureSRGB(ETextureUsage Usage) -> bool
	{
		return Usage == ETextureUsage::Color;
	}

	auto IsValidTextureCompressionQuality(
		ETextureCompressionQuality Quality) -> bool
	{
		return Quality == ETextureCompressionQuality::Low
			|| Quality == ETextureCompressionQuality::Normal
			|| Quality == ETextureCompressionQuality::High;
	}

	auto IsValidTextureAlphaMipMode(ETextureAlphaMipMode Mode) -> bool
	{
		return Mode == ETextureAlphaMipMode::Average
			|| Mode == ETextureAlphaMipMode::PreserveCoverage;
	}

	auto IsValidTextureAlphaCoverageThreshold(float Threshold) -> bool
	{
		return std::isfinite(Threshold) && Threshold > 0.0f && Threshold < 1.0f;
	}

	auto FTexture2DMipData::IsValid(EPixelFormat PixelFormat) const -> bool
	{
		if (PixelFormat == EPixelFormat::Unknown || Width == 0 || Height == 0) return false;
		const FPixelFormatLayout Layout = GetPixelFormatLayout(PixelFormat, Width, Height);
		return Layout.DataSize > 0 && RowPitch == Layout.RowPitch && Pixels.size() == Layout.DataSize;
	}

	auto FTexturePlatformData::IsValid() const -> bool
	{
		if (PixelFormat == EPixelFormat::Unknown || Mips.empty() || Mips.size() > std::numeric_limits<uint8>::max()) return false;
		for (size_t MipIndex = 0; MipIndex < Mips.size(); ++MipIndex)
		{
			if (!Mips[MipIndex].IsValid(PixelFormat)) return false;
			if (MipIndex > 0)
			{
				const FTexture2DMipData& Previous = Mips[MipIndex - 1];
				if (Mips[MipIndex].Width != std::max(Previous.Width / 2, 1u)
					|| Mips[MipIndex].Height != std::max(Previous.Height / 2, 1u)) return false;
			}
		}
		return true;
	}

	DTexture2D::DTexture2D(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer)
	{}

	DTexture2D::~DTexture2D() = default;

	auto DTexture2D::SerializeCooked(FStructuredArchive::FRecord& Record) -> void
	{
		Super::SerializeCooked(Record);
		TexturePrivate::SerializeCookedPlatformData(Record, GetMutableCookedPlatformData(),
			*this, FName("Durin::DTexture2D"), "Texture2D");
	}

#if DURIN_WITH_EDITORONLY_DATA
	auto DTexture2D::CreateBuildRequest(const FTexture2DBuildSettings& Settings) const
		-> std::expected<FTexture2DBuildRequest, FTexture2DInputError>
	{
		return MakeTexture2DBuildRequest(GetSource(), Settings);
	}
#endif

	auto DTexture2D::SetPlatformData(
		std::unique_ptr<FTexturePlatformData> Data) -> void
	{
		CheckGameThread();
		BlockOnAnyAsyncBuild();
		if (IsPendingKill()) return;
		InvalidateRenderResource();
		PlatformData = std::move(Data);
#if DURIN_WITH_EDITORONLY_DATA
		PlatformDataRevision = GetAuthoredBuildRevision();
#endif
	}

	auto DTexture2D::CreateResource(
		FTextureReference* TextureReference)
		-> std::unique_ptr<FTextureResource>
	{
		if (!HasPlatformData())
			return std::make_unique<FTexture2DResource>(TextureReference, FTexture2DResource::GetDefaultResource(Usage));
		return std::make_unique<FTexture2DResource>(
			TextureReference,
			PlatformData, *this);
	}

#if DURIN_WITH_EDITORONLY_DATA
	auto DTexture2D::GetBuildSettings() const -> FTexture2DBuildSettings
	{
		return {.Usage = Usage, .CompressionQuality = CompressionQuality, .AlphaMipMode = AlphaMipMode,
			.AlphaCoverageThreshold = AlphaCoverageThreshold, .MaxResolution = MaxResolution, .bSRGB = bSRGB};
	}

	auto DTexture2D::PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void
	{
		// Replay ends with one full-object update after all recorded fields are restored.
		if (Event.MemberProperty)
		{
			Super::PostEditChangeProperty(Event);
			if (Event.Origin != EPropertyChangeOrigin::Edit) return;
			const FName Name = Event.MemberProperty->NamePrivate;
			if (Name != FName("Usage") && Name != FName("bSRGB") && Name != FName("MaxResolution")
				&& Name != FName("CompressionQuality") && Name != FName("AlphaMipMode")
				&& Name != FName("AlphaCoverageThreshold")) return;
		}
		else DObject::PostEditChangeProperty(Event);

		CheckGameThread();
		const FTexture2DBuildSettings Defaults;
		if (!IsValidTextureUsage(Usage)) Usage = Defaults.Usage;
		if (!IsValidTextureCompressionQuality(CompressionQuality)) CompressionQuality = Defaults.CompressionQuality;
		if (!IsValidTextureAlphaMipMode(AlphaMipMode)) AlphaMipMode = Defaults.AlphaMipMode;
		if (!IsValidTextureAlphaCoverageThreshold(AlphaCoverageThreshold)) AlphaCoverageThreshold = Defaults.AlphaCoverageThreshold;
		if ((Event.ChangeType & EPropertyChangeType::Interactive) || IsPendingKill()
			|| IsTemplateObject() || GetAssetRuntimeConfiguration().RequiresCookedPayload()) return;
		if (Event.MemberProperty && Event.MemberProperty->NamePrivate == FName("Usage"))
			bSRGB = GetDefaultTextureSRGB(Usage);
		InvalidateAuthoredBuild(true);
		auto Request = CreateBuildRequest(GetBuildSettings());
		if (!Request)
		{
			DURIN_ERROR("Texture2D '{}': {}", GetObjectPath(), FormatTexture2DInputError(Request.error()));
			return;
		}
		if (const auto Submitted = BeginCachePlatformData({.Build = std::move(*Request),
			.ResultApplication = {.bMarkPackageDirty = false, .AuthoredBuildRevision = GetAuthoredBuildRevision()},
			.Priority = ETexture2DCompilationPriority::Interactive}); !Submitted)
			DURIN_ERROR("Texture2D '{}': {}", GetObjectPath(), FormatTextureBuildOperationError(Submitted.error()));
	}

	auto DTexture2D::PrepareCookedPlatformData(FCookedPlatformData& Preparation) const -> void
	{
		if (!Preparation.ReserveWorkingSet(std::max<uint64>(1, TexturePrivate::GetTexture2DBuildInputSize(GetSource()) * 4 + GetSource().GetRetainedDDSSize()))) return;
		FTexture2DBuildRequest Request{.Source = GetSource().CopyTornOff(), .Settings = GetBuildSettings(),
			.TargetPlatform = Preparation.GetTargetPlatform(), .TargetProfile = Preparation.GetTargetProfile()};
		TexturePrivate::StartTextureCook(Preparation, [Request = std::move(Request)](const FAssetBuildTaskContext& Control)
			-> std::expected<FTexturePlatformData, std::string> {
			auto Built = BuildTexture2DPlatformData(Request, Control.RequestOwner);
			if (!Built) return std::unexpected(FormatTexture2DBuildError(Built.error()));
			return std::move(*Built);
		});
	}
#endif

	auto DTexture2D::BuildPlatformDataForLoad(bool bAsyncCache) -> void
	{
#if DURIN_WITH_EDITORONLY_DATA
		if (!GetSource().IsValid())
		{
			DURIN_ERROR("PostLoad '{}': Texture2D source data is missing or invalid.", GetObjectPath());
			return;
		}
		FTexture2DCompilationRequest Request{.Build = {.Source = GetSource().CopyTornOff(), .Settings = GetBuildSettings()}, .ResultApplication = {
			.bMarkPackageDirty = false}};
		const auto Built = bAsyncCache ? this->BeginCachePlatformData(std::move(Request))
			: this->CachePlatformData(std::move(Request.Build), Request.ResultApplication);
		if (!Built)
			DURIN_ERROR("PostLoad '{}': {}", GetObjectPath(), FormatTextureBuildOperationError(Built.error()));
#else
		DURIN_ERROR("PostLoad '{}': authored Texture2D builds require editor-only data support.", GetObjectPath());
#endif
	}

	auto DTexture2D::LoadCookedPlatformData(bool bAsync) -> void
	{
		TexturePrivate::LoadCookedPlatformData<FTexturePlatformData>(*this, bAsync);
		if (CookedLoad) InitPendingResource();
	}

#if DURIN_WITH_EDITORONLY_DATA
	static auto ValidateImportCandidate(const FTextureSource& Value, const FTexture2DBuildSettings& Settings,
		FAssetImportDataState& ImportState) -> std::expected<void, std::string>
	{
		if (const auto Input = ValidateTexture2DBuildSource(Value); !Input)
			return std::unexpected(FormatTexture2DInputError(Input.error()));
		if (const auto Input = TexturePrivate::ValidateTexture2DRecipe(Value, Settings); !Input)
			return std::unexpected(FormatTexture2DInputError(Input.error()));
		ImportState.SourceData.Normalize();
		if (const auto Validation = ImportState.Validate(); !Validation)
			return std::unexpected(FormatAssetImportDataError(Validation.error()));
		return {};
	}

	auto DTexture2D::ReplaceImportedSource(FTextureSource Value, const FTexture2DBuildSettings& Settings,
		FAssetImportDataState ImportState) -> FTextureOperationResult
	{
		CheckGameThread();
		if (auto Valid = ValidateImportCandidate(Value, Settings, ImportState); !Valid)
			return {.Diagnostic = std::move(Valid.error())};

		// A previous product can remain usable on failure. Wait for this request's own result.
		FTextureOperationResult Result;
		auto Submitted = BeginCachePlatformData({
			.Build = {.Source = Value.CopyTornOff(), .Settings = Settings},
			.ResultApplication = {.SourceReplacement = std::move(Value),
				.ImportReplacement = std::make_shared<FAssetImportDataState>(std::move(ImportState))},
			.Priority = ETexture2DCompilationPriority::Interactive},
			[&Result](FTextureOperationResult Completed) { Result = std::move(Completed); });
		if (!Submitted) return {.Diagnostic = FormatTextureBuildOperationError(Submitted.error())};
		BlockOnAnyAsyncBuild();
		return Result;
	}

	auto DTexture2D::SetImportedSource(FTextureSource Value, const FTexture2DBuildSettings& Settings,
		FAssetImportDataState ImportState) -> std::expected<void, std::string>
	{
		CheckGameThread();
		if (auto Valid = ValidateImportCandidate(Value, Settings, ImportState); !Valid) return Valid;
		BlockOnAnyAsyncBuild();
		if (IsPendingKill()) return std::unexpected(std::string("Texture import owner is being destroyed."));
		auto* ImportData = GetAssetImportData();
		if (!ImportData) ImportData = NewObject<DAssetImportData>(this, "AssetImportData");
		if (!ImportData) return std::unexpected(std::string("Could not allocate Texture2D import metadata."));
		// All validation and allocation precede installation of the authored candidate.
		AdoptBuildSource(std::move(Value));
		Usage = Settings.Usage;
		bSRGB = ResolveTexture2DSRGB(Settings);
		MaxResolution = Settings.MaxResolution;
		CompressionQuality = Settings.CompressionQuality;
		AlphaMipMode = Settings.AlphaMipMode;
		AlphaCoverageThreshold = Settings.AlphaCoverageThreshold;
		ImportData->SetState(std::move(ImportState));
		SetAssetImportData(*ImportData);
		InvalidateAuthoredBuild();
		MarkPackageDirty();
		return {};
	}

	auto DTexture2D::SetBuildSettings(ETextureUsage InUsage, bool bInSRGB,
		uint32 InMaxResolution, ETextureCompressionQuality InCompressionQuality,
		ETextureAlphaMipMode InAlphaMipMode, float InAlphaCoverageThreshold) -> void
	{
		CheckGameThread();
		BlockOnAnyAsyncBuild();
		if (IsPendingKill()) return;
		Usage = InUsage;
		bSRGB = bInSRGB;
		MaxResolution = InMaxResolution;
		CompressionQuality = InCompressionQuality;
		AlphaMipMode = InAlphaMipMode;
		AlphaCoverageThreshold = InAlphaCoverageThreshold;
		InvalidateAuthoredBuild();
	}
#endif

}
