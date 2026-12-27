#include "AssetTools/AssetImportAdapter.h"
#include "Modules/ModuleManager.h"
#include "AssetForgeBuiltinsAssetFeatures.h"
#include "AssetForge/Builtins/SceneImportDialogState.h"
#include "ContentBrowser/ContentBrowserContracts.h"

namespace Durin::AssetForge::Builtins { auto MakeSceneImportAdapter() -> std::unique_ptr<FAssetImportAdapterRegistration>; }
namespace Durin
{
	class FAssetForgeBuiltinsModule final : public IModuleInterface
	{
	public:
		auto StartupModule() -> void override
		{
			ImportAdapter = AssetForge::Builtins::MakeSceneImportAdapter();
			SaveReadinessRegistration = RegisterModularFeature<
				IAssetSaveReadinessFeature>(AssetFeatures);
			require(SaveReadinessRegistration.IsValid());
			std::string Error;
			ImportExtension = ContentBrowser::RegisterExtension({
				.Id = "gltf.import-assets", .Label = "glTF / GLB Assets...",
				.Category = ContentBrowser::EExtensionCategory::Import, .Order = 310,
				.Mutation = ContentBrowser::EContentMutation::MutatesContent,
				.IsApplicable = [this](const auto& Context) { return !ImportDialog && !Context.VirtualDirectory.empty(); },
				.Invoke = [this](const auto& Invocation) {
					Presentation.Bind(Invocation.Host);
					ImportDialog = AssetForge::Builtins::ISceneImportWindow::Open(AssetForge::Builtins::ESceneSource::Gltf,
						Invocation.Context.VirtualDirectory, ContentBrowser::MakeImportDialogCallbacks(Invocation, {}), {});
				},
				.HostPhase = ContentBrowser::EHostPhase::Tick,
				.PresentHost = [this](const ContentBrowser::FExtensionHost& Host, bool Allowed) {
					Presentation.Draw(Host, [&] {
						auto Dialog = ImportDialog;
						if (Dialog && !Dialog->Tick([&] {
							return Allowed && !Host.IsExpired() && Dialog == ImportDialog && Host.CanMutateContent && Host.CanMutateContent();
						}) && Dialog == ImportDialog) ImportDialog.reset();
					}, [&] { ImportDialog.reset(); });
				},
				.StopHostPresentation = [this](const std::weak_ptr<void>& Lifetime) {
					Presentation.Stop(Lifetime, [&] { ImportDialog.reset(); });
				}}, Error);
			require(ImportExtension.IsValid());

		}

		auto ShutdownModule() -> void override
		{
			ImportExtension.Reset();
			ImportDialog.reset();
			ImportAdapter.reset();
			SaveReadinessRegistration.Reset();
		}

	private:
		std::unique_ptr<FAssetImportAdapterRegistration> ImportAdapter;
		AssetForge::Builtins::FAssetForgeBuiltinsAssetFeatures AssetFeatures;
		FModularFeatureRegistration SaveReadinessRegistration;
		ContentBrowser::FScopedHostPresentation Presentation;
		std::shared_ptr<AssetForge::Builtins::ISceneImportWindow> ImportDialog;
		ContentBrowser::FScopedExtensionRegistration ImportExtension;
	};

	IMPLEMENT_MODULE(FAssetForgeBuiltinsModule, AssetForgeBuiltins)
}
