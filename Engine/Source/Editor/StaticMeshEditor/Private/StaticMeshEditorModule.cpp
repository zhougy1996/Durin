#include "StaticMeshEditorModule.h"

#include "ContentBrowser/ContentBrowserContracts.h"
#include "StaticMesh/StaticMesh.h"
#include "Thumbnail/ThumbnailManager.h"
#include "Thumbnail/StaticMeshThumbnailRenderer.h"
#include "Import/StaticMeshImportDialog.h"

namespace Durin
{
	using namespace StaticMeshEditor;
	IMPLEMENT_MODULE(FStaticMeshEditorModule, StaticMeshEditor)

	struct FStaticMeshEditorModule::FIntegrationState
	{
		ContentBrowser::FScopedExtensionRegistration ImportExtension;
		std::shared_ptr<StaticMeshEditor::FStaticMeshImportDialog> ImportDialog;
		ContentBrowser::FScopedHostPresentation Presentation;
	};

	FStaticMeshEditorModule::FStaticMeshEditorModule()
		: Integration(std::make_unique<FIntegrationState>())
	{
	}
	FStaticMeshEditorModule::~FStaticMeshEditorModule() = default;

	auto FStaticMeshEditorModule::StartupModule() -> void
	{
		require(RegisterContributions(GetDefaultThumbnailManager()));
	}

	auto FStaticMeshEditorModule::ShutdownModule() -> void
	{
		UnregisterContributions();
	}

	auto FStaticMeshEditorModule::RegisterContributions(DThumbnailManager& ThumbnailManager) -> bool
	{
		check(!ThumbnailRegistration);
		auto ThumbnailHandle = ThumbnailManager.RegisterCustomRenderer(DStaticMesh::StaticClass(), DStaticMeshThumbnailRenderer::StaticClass());
		if (!ThumbnailHandle)
		{
			UnregisterContributions();
			return false;
		}
		ThumbnailRegistration =
			std::make_unique<FThumbnailRendererRegistrationHandle>(
				std::move(ThumbnailHandle));
		std::string Error;
		auto ImportExtension = ContentBrowser::RegisterExtension({
			.Id = "static-mesh.import-static-mesh",
			.Label = "Static Mesh (Geometry Only)...",
			.Category = ContentBrowser::EExtensionCategory::Import,
			.Order = 400,
			.Mutation = ContentBrowser::EContentMutation::MutatesContent,
			.IsApplicable = [this](const auto& Context) {
				return !Integration->ImportDialog && !Context.VirtualDirectory.empty();
			},
			.Invoke = [this](const auto& Invocation) {
				if (Integration->ImportDialog) return;
				Integration->ImportDialog = std::make_shared<FStaticMeshImportDialog>(
					ContentBrowser::MakeImportDialogCallbacks(Invocation, {}));
				Integration->ImportDialog->Open(Invocation.Context.VirtualDirectory);
				Integration->Presentation.Bind(Invocation.Host, [this](const ContentBrowser::FExtensionHost& Host) {
					auto Dialog = Integration->ImportDialog;
					const auto CanMutate = [&] {
						return !Host.IsExpired() && Integration->ImportDialog == Dialog
							&& Host.CanMutateContent && Host.CanMutateContent();
					};
					if (!Dialog->Tick(CanMutate(), CanMutate) && Integration->ImportDialog == Dialog)
					{
						Integration->Presentation.Reset();
						Integration->ImportDialog.reset();
					}
				});
			},
			.StopHostPresentation = [this](const std::weak_ptr<void>& Lifetime) {
				if (Integration->Presentation.Stop(Lifetime)) Integration->ImportDialog.reset();
			},
			}, Error);
		if (!ImportExtension.IsValid())
		{
			DURIN_ERROR("Could not register Content Browser Static Mesh import: {}", Error);
			UnregisterContributions();
			return false;
		}
		Integration->ImportExtension = std::move(ImportExtension);

		return true;
	}

	auto FStaticMeshEditorModule::UnregisterContributions() -> void
	{
		Integration->ImportExtension.Reset();
		Integration->Presentation.Reset();
		Integration->ImportDialog.reset();
		ThumbnailRegistration.reset();
	}

}
