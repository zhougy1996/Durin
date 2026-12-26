#pragma once

#include "CoreMinimal.h"

#include "AssetForgeBuiltinsAPI.h"
#include "Import/EditorReimportHandler.h"
#include "Factories/Factory.h"
#include "AssetForge/Builtins/Texture2DImport.h"

#include "Texture2DFactory.gen.h"

namespace Durin::AssetForge::Builtins
{
	class ASSETFORGEBUILTINS_API FTexture2DFactoryError final : public IFactoryErrorDetail
	{
	public:
		explicit FTexture2DFactoryError(std::string Diagnostic) : Diagnostic(std::move(Diagnostic)) {}
		auto Format() const -> std::string override { return Diagnostic; }
		std::string Diagnostic;
	};

	DCLASS()
	class DTexture2DFactory final : public DFactory, public FReimportHandler
	{
		GENERATED_BODY()

	public:
		// Reuses worker-prepared source; Factory commits it on the GameThread.
		auto SetPreparedImport(std::shared_ptr<const FPreparedTexture2DImport> InPrepared) -> void
		{
			Prepared = std::move(InPrepared);
		}
		// Applies to factory capture only. Prepared sources already own their storage policy.
		auto SetPreserveDDSBlocks(bool Enabled) -> void { bPreserveBlocks = Enabled; }

		// Opt-in first-import inference after capture/decode; explicit callers and
		// reimport retain their configured settings.
		auto SetAutoDetectSettings(bool bEnabled) -> void { bAutoDetectSettings = bEnabled; }
		auto SetImportSettings(const FTexture2DImportSettings& InSettings) -> void
		{
			Settings = InSettings;
			bAutoDetectSettings = false;
		}
		auto GetImportSettings() const -> const FTexture2DImportSettings&
		{
			return Settings;
		}

		ASSETFORGEBUILTINS_API auto ConfigureImportTask(const DAssetImportTask& Task,
			const DObject* Existing, FFeedbackContext* Warn, std::function<void()>& Restore) -> bool override;

		ASSETFORGEBUILTINS_API auto FactoryCreateFile(
			DClass* InClass,
			DObject* InParent,
			FName InName,
			EObjectFlags Flags,
			std::string_view Filename,
			std::string_view Parms,
			FFeedbackContext* Warn, bool& bOutOperationCanceled) -> DObject* override;
		ASSETFORGEBUILTINS_API auto QueryReimportActions(std::string_view AssetClassName) const
			-> FReimportActions override;
		ASSETFORGEBUILTINS_API auto GetSourceFileDialogs(const DObject& Object) const
			-> std::vector<FReimportSourceFileDialog> override;
		ASSETFORGEBUILTINS_API auto GetReimportCapabilities(
			const DObject& Object) const -> FReimportCapabilities override;
		ASSETFORGEBUILTINS_API auto Reimport(
			DObject& Object,
			FReimportCompletion Completion) const -> void override;
		ASSETFORGEBUILTINS_API auto ReimportFromFiles(
			DObject& Object,
			std::span<const std::string> Filenames,
			FReimportCompletion Completion) const -> void override;

	private:
		auto MatchesSourceHeader(std::string_view Extension, FByteView Header) const -> std::expected<bool, std::string> override;
		ASSETFORGEBUILTINS_API explicit DTexture2DFactory(
			const FObjectInitializer& ObjectInitializer);

		bool bPreserveBlocks = false;
		FTexture2DImportSettings Settings;
		// Without an explicit policy, use DDS semantics and keep legacy image defaults.
		std::optional<bool> bAutoDetectSettings;
		std::shared_ptr<const FPreparedTexture2DImport> Prepared;
	};
}
