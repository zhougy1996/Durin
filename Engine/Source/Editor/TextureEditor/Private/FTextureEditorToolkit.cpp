#include "FTextureEditorToolkit.h"
#include "Misc/UnifiedError.h"
#include "RenderResource.h"

#include "Asset/AssetCompilingManager.h"
#include "Asset/Asset.h"
#include "DObject/Class.h"
#include "DObject/Package.h"
#include "Dialogs/FileDialog.h"
#include "Editor/EditorEngine.h"
#include "Toolkits/AssetEditor.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Workspace/TextureWorkspace.h"
#include "Texture/Texture2D.h"
#include "Texture/VolumeTexture.h"
#include "Workspace/VolumeTextureEditorWorkspace.h"
#include "Texture/Texture2DCompilation.h"
#include "Import/EditorReimportHandler.h"
#include "Preview/TexturePreview.h"
#include "Workspace/TextureEditorWorkspace.h"

namespace Durin::TextureEditor
{
	FTextureEditorToolkit::FTextureEditorToolkit(ETextureEditorMode InMode) : Mode(InMode)
	{
	}

	FTextureEditorToolkit::~FTextureEditorToolkit() = default;

	auto FTextureEditorToolkit::PostInitAssetEditor() -> void
	{
		FMonaAssetEditorToolkit::PostInitAssetEditor();
		Session.BindEditor(GetAssetEditorSubsystem()->GetEditor());
		const auto Weak = std::weak_ptr(std::static_pointer_cast<FTextureEditorToolkit>(shared_from_this()));
		WorkspaceView = std::make_shared<FTextureEditorWorkspace>(Weak);
	}

	auto FTextureEditorToolkit::OnClose() -> void
	{
		FMonaAssetEditorToolkit::OnClose();
		WorkspaceView.reset();
		for (auto& [ResourceId, State] : VolumePreviewStates) State.Preview->Release();
		for (auto& [ResourceId, State] : PreviewStates) State.Preview->Release();
		PreviewStates.clear();
		VolumePreviewStates.clear();
	}

	auto FTextureEditorToolkit::GetToolkitId() const -> const FAssetEditorToolkitId&
	{
		return Mode == ETextureEditorMode::Volume ? VolumeWorkspace::Type : Workspace::Type;
	}

	auto FTextureEditorToolkit::OnOpenAsset(DObject& Object) -> bool
	{
		const auto Resource = Object.GetObjectPath();
		if (Mode == ETextureEditorMode::Volume)
		{
			if (!Cast<DVolumeTexture>(&Object)) return false;
			VolumePreviewStates.try_emplace(Resource);
		}
		else
		{
			if (!Cast<DTexture2D>(&Object)) return false;
			PreviewStates.try_emplace(Resource);
		}
		return true;
	}

	auto FTextureEditorToolkit::OnCloseAsset(DObject& Object) -> void
	{
		CancelUnobservedCompilation(Cast<DTexture>(&Object));
		const auto Resource = Object.GetObjectPath();
		PreviewStates.erase(Resource);
		VolumePreviewStates.erase(Resource);
	}

	auto FTextureEditorToolkit::OnSaveAsset(DObject& Object) -> bool
	{
		auto* Texture = Cast<DTexture>(&Object);
		return FinishActivePropertyEdit(true) && Session.Save(Texture, [this, Texture] {
			if (Texture->IsAsyncCacheComplete()) return true;
			SetError(
				"This texture is still building. Save when the build finishes, "
				"or cancel the build before saving.");
			return false;
		}, [this](std::string Message) { SetError(std::move(Message)); });
	}

	auto FTextureEditorToolkit::OnDiscardAsset(DObject& Object) -> bool
	{
		auto* Texture = Cast<DTexture>(&Object);
		return FinishActivePropertyEdit(false) && Session.Discard(Texture, [Texture] {
			FAssetCompilingManager::Get().MarkCompilationAsCanceled(*Texture);
		}, [this](std::string Message) { SetError(std::move(Message)); });
	}

	auto FTextureEditorToolkit::OnAssetReloaded(DObject& Asset) -> void
	{
		const auto Resource = Asset.GetObjectPath();
		if (auto It = VolumePreviewStates.find(Resource); It != VolumePreviewStates.end())
		{
			It->second.Preview->Release();
			It->second.PlatformInput.reset();
			It->second.SelectionKey = std::numeric_limits<uint64>::max();
		}
		if (auto It = PreviewStates.find(Resource); It != PreviewStates.end())
		{
			It->second.Preview->Release();
			It->second.PlatformInput.reset();
			It->second.LastUploadedMipIndex = UINT32_MAX;
		}
	}

	auto FTextureEditorToolkit::OnResourceIdRemapped(std::string_view Source, std::string_view Destination) -> void
	{
		if (auto Entry = VolumePreviewStates.extract(std::string(Source)); !Entry.empty())
		{ Entry.key() = Destination; VolumePreviewStates.insert(std::move(Entry)); }
		if (auto Entry = PreviewStates.extract(std::string(Source)); !Entry.empty())
		{ Entry.key() = Destination; PreviewStates.insert(std::move(Entry)); }
	}

	auto FTextureEditorToolkit::OnIsAssetDirty(const DObject& Object) const -> bool
	{
		return Session.IsDirty(&Object);
	}

	auto FTextureEditorToolkit::OnCanSaveAsset(const DObject& Object) const -> bool
	{
		const auto* Texture = Cast<DTexture>(&Object);
		return Texture && Texture->IsAsyncCacheComplete()
			&& Session.CanSave(Texture);
	}

	auto FTextureEditorToolkit::OnCanUndo() const -> bool
	{
		return Session.CanUndo();
	}

	auto FTextureEditorToolkit::OnCanRedo() const -> bool
	{
		return Session.CanRedo();
	}

	auto FTextureEditorToolkit::GetUndoDescription() const -> std::string
	{
		return Session.GetUndoDescription();
	}

	auto FTextureEditorToolkit::GetRedoDescription() const -> std::string
	{
		return Session.GetRedoDescription();
	}

	auto FTextureEditorToolkit::OnUndo() -> bool
	{
		return FinishActivePropertyEdit(true) && Session.Undo();
	}

	auto FTextureEditorToolkit::OnRedo() -> bool
	{
		return FinishActivePropertyEdit(true) && Session.Redo();
	}

	auto FTextureEditorToolkit::CreatePanels() -> FAssetEditorPanels
	{
		return WorkspaceView->BuildContent(*this);
	}

	auto FTextureEditorToolkit::UpdatePanels(DObject& Asset) -> void
	{
		WorkspaceView->Refresh(*this, Cast<DTexture>(&Asset));
	}

	auto FTextureEditorToolkit::ResetLayout() -> void
	{
		for (auto& [ResourceId, State] : VolumePreviewStates)
		{
			State.Axis = EVolumeTexturePreviewAxis::XY; State.Channel = ETexturePreviewChannel::RGBA;
			State.Mip = 0; State.Slice = 0; State.Zoom = 0.0f;
		}
		FMonaAssetEditorToolkit::ResetLayout();
		if (WorkspaceView) WorkspaceView->ResetPan();
		for (auto& [ResourceId, State] : PreviewStates)
		{
			State.SelectedMipIndex = 0;
			State.Zoom = 0.0f;
			State.bShowCheckerboard = true;
			State.bPreviewSource = false;
			State.SelectedChannel = ETexturePreviewChannel::RGBA;
			State.Interpretation = ETexturePreviewInterpretation::Auto;
		}
	}

	auto FTextureEditorToolkit::GetActiveTexture() const -> DTexture*
	{
		return Cast<DTexture>(GetActiveAsset());
	}

	auto FTextureEditorToolkit::CancelUnobservedCompilation(DTexture* Texture) -> void
	{
		if (!Texture || IsReadOnly()) return;
		auto* Owner = GetOwningAssetEditor();
		auto* AssetEditorSubsystem = GetAssetEditorSubsystem();
		if (AssetEditorSubsystem)
		{
			const auto Observers = AssetEditorSubsystem->FindEditorsForAsset(Texture);
			if (!Owner && !Observers.empty()) return;
			if (Owner)
				for (auto* Instance : Observers) if (Instance != Owner) return;
		}
		FAssetCompilingManager::Get().MarkCompilationAsCanceled(*Texture);
	}

	auto FTextureEditorToolkit::ReimportSource(DTexture2D* Texture) -> void
	{
		if (!Texture || IsReadOnly()) return;
		FReimportManager::Reimport(*Texture, {}, [Weak = weak_from_this()](FReimportResult Result) {
			const auto Toolkit = Weak.lock();
			if (!Toolkit || !Toolkit->IsEditorOpen()) return;
			auto* Self = static_cast<FTextureEditorToolkit*>(Toolkit.get());
			if (Result.Interrupted()) return;
			if (!Result) Self->SetError(Result.Message.empty()
				? "Texture2D reimport failed." : std::move(Result.Message));
			else
			{
				Self->SourceReferenceIndex.Invalidate();
				if (Result.SaveResult && !*Result.SaveResult)
					Self->SetError("Reimport succeeded; save failed: " + (Result.SaveResult->Error ? Result.SaveResult->Error->ToString() : std::string{}));
			}
		});
	}

	auto FTextureEditorToolkit::ReimportFromFile(DTexture2D* Texture) -> void
	{
		if (!Texture || !Texture->GetPackage() || IsReadOnly()) return;
		FFileDialogRequest Request;
		Request.ParentWindowHandle = GetNativeHandle();
		Request.Title = "Reimport Texture From File";
		Request.Filters = {
			{"All Supported Images", "*.png;*.jpg;*.jpeg;*.bmp;*.tga"},
			{"PNG", "*.png"}, {"JPEG", "*.jpg;*.jpeg"}, {"Bitmap", "*.bmp"},
			{"Targa", "*.tga"}};
		const FFileDialogResult Result = OpenFileDialog(Request);
		if (Result.Status == EFileDialogStatus::Cancelled) return;
		if (Result.Status == EFileDialogStatus::Error)
		{
			SetError(Result.ErrorMessage);
			return;
		}
		if (!IsEditorOpen() || GetActiveTexture() != Texture || IsReadOnly()) return;
		const std::array Files{Result.FilePath};
		FReimportManager::ReimportFromFiles(*Texture, Files, {},
			[Weak = weak_from_this()](FReimportResult Reimported) {
				const auto Toolkit = Weak.lock();
				if (!Toolkit || !Toolkit->IsEditorOpen()) return;
				auto* Self = static_cast<FTextureEditorToolkit*>(Toolkit.get());
				if (Reimported.Interrupted()) return;
				if (!Reimported) Self->SetError(Reimported.Message.empty()
					? "Texture2D reimport from file failed."
					: std::move(Reimported.Message));
				else
				{
					Self->SourceReferenceIndex.Invalidate();
					if (Reimported.SaveResult && !*Reimported.SaveResult)
						Self->SetError("Reimport succeeded; save failed: " + (Reimported.SaveResult->Error ? Reimported.SaveResult->Error->ToString() : std::string{}));
				}
			});
	}

	auto FTextureEditorToolkit::SetError(std::string Message) -> void
	{
		ErrorMessage = std::move(Message);
		DURIN_ERROR("Texture editor: {}", ErrorMessage);
	}
}
