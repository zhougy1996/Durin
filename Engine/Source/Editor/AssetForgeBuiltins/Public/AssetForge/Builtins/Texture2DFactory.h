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

		auto SetImportSettings(const FTexture2DImportSettings& InSettings) -> void { Settings = InSettings; }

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

		// An overwrite builds a fresh candidate in a private package.
		bool bReplacing = false;
		bool bPreserveBlocks = false;
		// Unconfigured factories infer DDS usage and keep legacy raster defaults.
		std::optional<FTexture2DImportSettings> Settings;
		std::shared_ptr<const FPreparedTexture2DImport> Prepared;
	};
}
