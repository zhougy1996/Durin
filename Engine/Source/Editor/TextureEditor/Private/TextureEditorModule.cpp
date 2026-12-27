#include "TextureEditorModule.h"
#include "TextureBuildSettingsDetails.h"

#include "ContentBrowser/ContentBrowserContracts.h"
#include "Icons/FontAwesomeIcons.h"
#include "ContentBrowser/TextureCubeDetails.h"
#include "Texture/Texture2D.h"
#include "Texture/TextureCube.h"
#include "Texture/VolumeTexture.h"
#include "Thumbnail/ThumbnailManager.h"
#include "Thumbnail/TextureThumbnailRenderer.h"
#include "Thumbnail/TextureCubeThumbnailRenderer.h"
#include "Import/TextureFileImport.h"
#include "Misc/CoreDelegates.h"
#include "Dialogs/FileDialog.h"
#include "Project/Project.h"
#include "Application/MonaApplication.h"
#include "Window/GenericWindow.h"
#include "Asset/Load.h"
#include "Editor/EditorEngine.h"
#include "Notifications/Notification.h"
#include "DObject/WeakObjectPtr.h"

namespace Durin
{
	using namespace TextureEditor;
	IMPLEMENT_MODULE(FTextureEditorModule, TextureEditor)

	struct FTextureEditorModule::FIntegrationState
	{
		std::vector<ContentBrowser::FScopedExtensionRegistration> TypeExtras;
		ContentBrowser::FScopedExtensionRegistration ImportExtension;
		std::shared_ptr<TextureEditor::FTextureFileImport> FileImport;
		std::string LastSourceDirectory;
		FNotificationId ImportProgress = 0;
		TWeakObjectPtr<DEditorEngine> ImportEditor;
		std::optional<ContentBrowser::FExtensionHost> ImportHost;

		auto StopImport() -> void
		{
			ImportHost.reset();
			if (auto* Owner = ImportEditor.Get(); Owner && ImportProgress)
				Owner->GetNotificationManager().CancelProgress(ImportProgress, "Texture import stopped.");
			ImportProgress = 0;
			FileImport.reset();
		}
	};

	FTextureEditorModule::FTextureEditorModule()
		: Integration(std::make_unique<FIntegrationState>())
	{
	}
	FTextureEditorModule::~FTextureEditorModule() = default;

	auto FTextureEditorModule::StartupModule() -> void
	{
		DetailCustomizationRegistration = FDetailCustomizationRegistry::Get().RegisterDetailCustomization(
			DTexture2D::StaticClass(), TextureEditor::CreateTextureBuildSettingsDetails());
		require(static_cast<bool>(DetailCustomizationRegistration));

		require(RegisterContributions(GetDefaultThumbnailManager()));
		FCoreDelegates::OnPreExit.AddRaw(this, &FTextureEditorModule::StopFileImport);
	}

	auto FTextureEditorModule::ShutdownModule() -> void
	{
		FCoreDelegates::OnPreExit.RemoveAll(this);
		UnregisterContributions();
		FDetailCustomizationRegistry::Get().Unregister(DetailCustomizationRegistration);
		DetailCustomizationRegistration = {};
	}

	auto FTextureEditorModule::RegisterContributions(DThumbnailManager& ThumbnailManager) -> bool
	{
		check(!Texture2DThumbnailRegistration && !TextureCubeThumbnailRegistration);

		auto Texture2DHandle = ThumbnailManager.RegisterCustomRenderer(DTexture2D::StaticClass(), DTextureThumbnailRenderer::StaticClass());
		if (!Texture2DHandle)
		{
			UnregisterContributions();
			return false;
		}
		Texture2DThumbnailRegistration =
			std::make_unique<FThumbnailRendererRegistrationHandle>(
				std::move(Texture2DHandle));
		auto TextureCubeHandle = ThumbnailManager.RegisterCustomRenderer(DTextureCube::StaticClass(), DTextureCubeThumbnailRenderer::StaticClass());
		if (!TextureCubeHandle)
		{
			UnregisterContributions();
			return false;
		}
		TextureCubeThumbnailRegistration =
			std::make_unique<FThumbnailRendererRegistrationHandle>(
				std::move(TextureCubeHandle));
		std::string Error;
		auto ImportExtension = ContentBrowser::RegisterExtension({
			.Id = "texture.import-texture",
			.Label = "From File...",
			.Category = ContentBrowser::EExtensionCategory::Import,
			.Order = 100,
			.Mutation = ContentBrowser::EContentMutation::MutatesContent,
			.IsApplicable = [this](const auto& Context) {
				return !Context.VirtualDirectory.empty() && !Integration->ImportHost;
			},
			.Invoke = [this](const auto& Invocation) {
				const auto ImportCallbacks = ContentBrowser::MakeImportDialogCallbacks(Invocation, {});
				if (Integration->ImportHost) return;
				Integration->ImportHost = Invocation.Host;
				Integration->ImportEditor = GetTransactionEditor();
				FFileDialogRequest Request;
				if (Mona::FMonaApplication::IsInitialized())
					if (const auto Window = Mona::FMonaApplication::Get().GetFocusedWindow())
						Request.ParentWindowHandle = Window->GetOSNativeWindowHandle();
				Request.Title = "Import Textures From Files";
				Request.bAllowMultiple = true;
				Request.Filters = {{"Texture Images", "*.png;*.jpg;*.jpeg;*.bmp;*.tga"}};
				if (const FProjectInfo* Project = GetCurrentProject())
					Request.InitialDirectory = Project->ProjectDir;
				if (!Integration->LastSourceDirectory.empty())
					Request.InitialDirectory = Integration->LastSourceDirectory;
				const auto Selected = OpenFileDialog(Request);
				if (!Integration->ImportHost || !Integration->ImportHost->Matches(Invocation.Host.Lifetime)) return;
				if (Invocation.Host.IsExpired()) return Integration->StopImport();
				if (Selected.Status != EFileDialogStatus::Selected || Selected.FilePaths.empty()
					|| (Invocation.Host.CanMutateContent && !Invocation.Host.CanMutateContent()))
				{
					Integration->StopImport();
					if (Selected.Status == EFileDialogStatus::Error) ImportCallbacks.Report(Selected.ErrorMessage);
					return;
				}
				Integration->LastSourceDirectory = std::filesystem::path(Selected.FilePaths.front()).parent_path().generic_string();
				Integration->FileImport = std::make_shared<FTextureFileImport>(ImportCallbacks);
				if (!Integration->FileImport->Begin(Selected.FilePaths, Invocation.Context.VirtualDirectory))
					return Integration->StopImport();
				if (auto* Owner = Integration->ImportEditor.Get())
					Integration->ImportProgress = Owner->GetNotificationManager().BeginProgress({
						.Message = "Importing textures...", .Progress = 0.0f,
						.Cancel = [Weak = std::weak_ptr(Integration->FileImport)] {
							if (auto Importer = Weak.lock()) Importer->Cancel();
						},
						.Presentation = ENotificationPresentation::StatusBar, .bRecordInHistory = false});
			},
			.HostPhase = ContentBrowser::EHostPhase::Tick,
			.PresentHost = [this](const ContentBrowser::FExtensionHost& Host, bool bAllowMutation) {
				if (!Integration->ImportHost) return;
				if (Integration->ImportHost->IsExpired() || !Integration->ImportEditor.IsValid()) return Integration->StopImport();
				if (!Integration->ImportHost->Matches(Host.Lifetime) || !Integration->FileImport) return;
				auto Batch = Integration->FileImport;
				auto& Importer = *Batch;
				const auto& Allow = Integration->ImportHost->CanMutateContent;
				bAllowMutation = bAllowMutation && (!Allow || Allow());
				Importer.Tick(bAllowMutation);
				if (Integration->FileImport != Batch) return;
				auto* Owner = Integration->ImportEditor.Get();
				if (!Owner) return Integration->StopImport();
				auto& Notifications = Owner->GetNotificationManager();
				if (Importer.IsRunning())
				{
					Notifications.UpdateProgress(Integration->ImportProgress,
						static_cast<float>(Importer.GetCompletedCount()) / Importer.GetTotalCount(),
						bAllowMutation ? Importer.GetActivity() : "Texture import paused");
					return;
				}
				const auto Summary = std::format("Textures: {} imported, {} failed, {} canceled.",
					Importer.GetSavedCount(), Importer.GetFailedCount(), Importer.GetCanceledCount());
				if (Importer.GetFailedCount()) Notifications.FailProgress(Integration->ImportProgress, Summary);
				else if (Importer.GetCanceledCount()) Notifications.CancelProgress(Integration->ImportProgress, Summary);
				else Notifications.CompleteProgress(Integration->ImportProgress, Summary);
				Integration->ImportProgress = 0;
				std::string Details;
				for (const auto& Error : Importer.GetErrors()) Details += Error + "\n";
				Details += Importer.GetTimingDetails();
				FNotificationDesc Result{
					.Type = Importer.GetFailedCount() ? ENotificationType::Warning
						: Importer.GetCanceledCount() ? ENotificationType::Info : ENotificationType::Success,
					.Message = Summary, .Details = std::move(Details)};
				Integration->StopImport();
				Notifications.Post(std::move(Result));
			},
			.StopHostPresentation = [this](const std::weak_ptr<void>& Lifetime) {
				if (Integration->ImportHost && Integration->ImportHost->Matches(Lifetime)) Integration->StopImport();
			},
			}, Error);
		if (!ImportExtension.IsValid())
		{
			DURIN_ERROR("Could not register Content Browser Texture import: {}", Error);
			UnregisterContributions();
			return false;
		}
		Integration->ImportExtension = std::move(ImportExtension);
		std::string PresentationError;

		{
			auto Handle = ContentBrowser::RegisterAssetTypeExtras({
				.AssetClassName = DTextureCube::StaticClass()->GetQualifiedName().ToString(),
				.ThumbnailBadgeIcon = Icons::Cube,
				.Details = TextureEditor::MakeTextureCubeDetailsProvider(),
			}, PresentationError);
			if (!Handle.IsValid())
			{
				DURIN_ERROR("Could not register browser type presentation: {}", PresentationError);
				UnregisterContributions();
				return false;
			}
			Integration->TypeExtras.push_back(std::move(Handle));
		}

		return true;
	}

	auto FTextureEditorModule::StopFileImport() -> void
	{
		Integration->ImportExtension.Reset();
		Integration->StopImport();
	}

	auto FTextureEditorModule::UnregisterContributions() -> void
	{
		StopFileImport();
		Integration->TypeExtras.clear();
		TextureCubeThumbnailRegistration.reset();
		Texture2DThumbnailRegistration.reset();
	}

}
