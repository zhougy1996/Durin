#pragma once

#include "CoreMinimal.h"
#include "Serialization/StructuredArchive.h"

#include "EngineAPI.h"
#include "Image/Image.h"
#include "Texture/TextureDefines.h"
#include "Texture/Texture2DData.h"
#include "Texture/Texture2DBuildTypes.h"
#include "Texture/TextureBuildOperation.h"
#include "Texture/Texture.h"

#include "Texture2D.gen.h"

namespace Durin
{
	class FArchive;
	struct FTexture2DBuildRequest;
	struct FTexture2DCompilationRequest;
	struct FAssetImportDataState;

	class DTexture2D;
	class FTextureCompilingManager;

#if DURIN_WITH_EDITORONLY_DATA
	struct FTexture2DResultApplicationContext
	{
		// Empty for rebuilds. Authored replacements stay on the GameThread.
		std::optional<FTextureSource> SourceReplacement;
		bool bMarkPackageDirty = true;
		// Derived-only work can publish only for the committed inputs it captured.
		std::optional<uint64> AuthoredBuildRevision;
		// Commit provenance together with a successfully built replacement.
		std::shared_ptr<const FAssetImportDataState> ImportReplacement;
	};

	// Import defaults and explicit overrides use the same recipe as the build.
	using FTexture2DImportSettings = FTexture2DBuildSettings;

	// Prepares detached source on the caller thread; logs failures and returns nullopt.
	ENGINE_API auto PrepareTexture2DSourceMipChain(std::span<const Image::FImageView> Mips,
		uint8 SourceChannelCount, uint8 TransparencyMask) -> std::optional<FTextureSource>;

#endif

	// Adds 2D build settings and typed platform data to the shared texture state.
	DCLASS()
	class DTexture2D : public DTexture
	{
		GENERATED_BODY()
	public:
		ENGINE_API explicit DTexture2D(const FObjectInitializer& ObjectInitializer);
		ENGINE_API ~DTexture2D() override;
		ENGINE_API auto SerializeCooked(FStructuredArchive::FRecord& Record) -> void override;
		ENGINE_API static auto AppendToClassSchema(FObjectCookContext& Context) -> void;

		auto GetUsage() const -> ETextureUsage { return Usage; }
		DPROPERTY()
		ETextureFilter Filter = ETextureFilter::Default;

		DPROPERTY()
		ETextureAddress AddressX = ETextureAddress::Wrap;
		DPROPERTY()
		ETextureAddress AddressY = ETextureAddress::Wrap;

		auto IsSRGB() const -> bool { return bSRGB; }
#if DURIN_WITH_EDITORONLY_DATA
		auto GetMaxResolution() const -> uint32 { return MaxResolution; }
		auto GetCompressionQuality() const -> ETextureCompressionQuality { return CompressionQuality; }
		auto GetAlphaMipMode() const -> ETextureAlphaMipMode { return AlphaMipMode; }
		auto GetAlphaCoverageThreshold() const -> float { return AlphaCoverageThreshold; }
		// GameThread only. Waits for pending builds before assigning validated settings.
		ENGINE_API auto SetBuildSettings(ETextureUsage InUsage, bool bInSRGB,
			uint32 InMaxResolution, ETextureCompressionQuality InCompressionQuality,
			ETextureAlphaMipMode InAlphaMipMode, float InAlphaCoverageThreshold) -> void;
		ENGINE_API auto PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void override;

		// GameThread only. Validates the candidate, completes prior compilation, then commits
		// source/settings/import metadata and marks dirty. Does not build or save.
		ENGINE_API auto SetImportedSource(FTextureSource Value, const FTexture2DBuildSettings& Settings,
			FAssetImportDataState ImportState) -> std::expected<void, std::string>;

		// GameThread only. Publish the entire candidate only after compilation succeeds.
		ENGINE_API auto ReplaceImportedSource(FTextureSource Value, const FTexture2DBuildSettings& Settings,
			FAssetImportDataState ImportState) -> FTextureOperationResult;
		ENGINE_API auto GetBuildSettings() const -> FTexture2DBuildSettings;

		using DTexture::BeginCachePlatformData;
		using DTexture::CachePlatformData;
		// Accepted asynchronous requests complete once on GameThread; admission errors have no callback.
		ENGINE_API auto BeginCachePlatformData(FTexture2DCompilationRequest Request,
			FTextureCompilationCompletion Completion = {}) -> std::expected<void, FTextureBuildOperationError>;
		// Explicit blocking construction/application for tools and owner-thread operations.
		ENGINE_API auto CachePlatformData(const FTexture2DBuildRequest& Request,
			const FTexture2DResultApplicationContext& Context = {}) -> std::expected<void, FTextureBuildOperationError>;

		// Captures a detached source snapshot without reading or decompressing its payload.
		ENGINE_API auto CreateBuildRequest(const FTexture2DBuildSettings& Settings) const
			-> std::expected<FTexture2DBuildRequest, FTexture2DInputError>;
#endif

		// Returns installed CPU data only; never loads bulk data or updates resources.
		auto GetPlatformData() const -> const FTexturePlatformData*
		{
			return PlatformData.get();
		}
		// Immutable input identity for uploads and CPU previews; replacement leaves existing readers valid.
		auto GetPlatformDataShared() const -> std::shared_ptr<const FTexturePlatformData> { return PlatformData; }
		auto HasPlatformData() const -> bool override
		{
#if DURIN_WITH_EDITORONLY_DATA
			if (PlatformDataRevision != GetAuthoredBuildRevision()) return false;
#endif
			return PlatformData && PlatformData->IsValid();
		}
		// Adopts data already validated by the producer on GameThread; does not update resources.
		ENGINE_API auto SetPlatformData(
			std::unique_ptr<FTexturePlatformData> Data) -> void;

	protected:
		auto CreateResource(
			FTextureReference* TextureReference)
			-> std::unique_ptr<FTextureResource> override;

	private:
		friend class FTextureCompilingManager;

#if DURIN_WITH_EDITORONLY_DATA
		auto ApplyBuildResult(FXxHash128 SourceIdentity, const FTexture2DBuildSettings& Settings,
			std::unique_ptr<FTexturePlatformData> Product, const FTexture2DResultApplicationContext& Context)
			-> std::expected<void, FTextureBuildOperationError>;
#endif

		auto ResetPlatformData() -> void override { PlatformData.reset(); }
#if DURIN_WITH_EDITORONLY_DATA
		auto PrepareCookedPlatformData(FCookedPlatformData& Preparation) const -> void override;
		uint64 PlatformDataRevision = 0;
#endif
		auto BuildPlatformDataForLoad(bool bAsyncCache) -> void override;
		auto LoadCookedPlatformData(bool bAsync) -> void override;

		DPROPERTY()
		ETextureUsage Usage = ETextureUsage::Color;

		DPROPERTY()
		bool bSRGB = true;

#if DURIN_WITH_EDITORONLY_DATA
		// Zero retains the source-sized base mip. Other values select the largest
		// generated mip whose dimensions both fit within the limit.
		DPROPERTY(EditorOnly)
		uint32 MaxResolution = 0;

		DPROPERTY(EditorOnly)
		ETextureCompressionQuality CompressionQuality = ETextureCompressionQuality::Normal;

		DPROPERTY(EditorOnly)
		ETextureAlphaMipMode AlphaMipMode = ETextureAlphaMipMode::Average;

		// Alpha-test threshold used only by PreserveCoverage Color mip generation.
		DPROPERTY(EditorOnly)
		float AlphaCoverageThreshold = 0.5f;
#endif

		// Installed runtime data is rebuilt from Source but has an independent lifetime.
		std::shared_ptr<FTexturePlatformData> PlatformData;
	};
}
