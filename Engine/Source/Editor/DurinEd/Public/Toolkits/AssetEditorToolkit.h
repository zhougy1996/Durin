#pragma once

#include "CoreMinimal.h"

#include "DurinEdAPI.h"
#include "Editor/EditorHistoryCommands.h"
#include "Toolkits/AssetEditorTypes.h"
#include "AssetDefinition/AssetOpenTypes.h"
#include "DObject/WeakObjectPtr.h"
#include "DObject/StrongObjectPtr.h"
#include "Toolkits/IAssetEditorInstance.h"

namespace Durin { class DPackage; class IObjectReplacementParticipant; }

namespace Durin
{
	struct FAssetEditorUnsavedChange
	{
		std::string Label;
		std::string ResourcePath;
	};

	class DAssetEditor;
	class FToolkitAssetReloadParticipant;
	struct FAssetEditorInitArgs;

	// Editor-instance commands enforce View policy before feature callbacks.
	class FAssetEditorToolkit : public IAssetEditorInstance, public std::enable_shared_from_this<FAssetEditorToolkit>
	{
	public:
		DURINED_API ~FAssetEditorToolkit() override;
		DURINED_API FAssetEditorToolkit();
		DURINED_API auto GetEditorInstance() const -> IAssetEditorInstance*;
		DURINED_API auto GetAssetEditorSubsystem() const -> DAssetEditorSubsystem*;
		DURINED_API auto GetToolkitHost() const -> std::shared_ptr<IToolkitHost>;
		DURINED_API auto GetToolkitMode() const -> EToolkitMode;
		DURINED_API auto GetInstanceKey() const -> std::string_view;
		DURINED_API auto GetWindowId() const -> std::string_view;
		auto GetInstanceId() const -> std::string_view override { return GetWindowId(); }
		DURINED_API auto GetEditingObjects() const -> std::vector<DObject*>;
		// nullopt uses the toolkit document list. A session-owned source can be null while opening or closing.
		virtual auto GetSessionAsset() const -> std::optional<DObject*> { return std::nullopt; }
		DURINED_API auto SupportsRestore() const -> bool;
		DURINED_API auto GetEditorName() const -> FName override;
		DURINED_API auto IsPrimaryEditor() const -> bool override;
		DURINED_API auto GetOpenMethod() const -> EAssetOpenMethod override;
		DURINED_API auto GetLastActivationTime() -> double override;
		DURINED_API auto FocusWindow(DObject* Object = nullptr) -> void override;
		auto RequestCloseWindow(EAssetEditorCloseReason Reason) -> void { CloseWindow(Reason); }
		// Returns true when the window is closed by the time this call returns.
		DURINED_API auto CloseWindow(EAssetEditorCloseReason Reason) -> bool override;
		auto IsClosed() const -> bool { return bClosed; }

		DURINED_API virtual auto PrepareForExit() -> bool;
		DURINED_API virtual auto SaveForExit() -> bool;
		DURINED_API virtual auto GetUnsavedChanges() const -> std::vector<FAssetEditorUnsavedChange>;
		DURINED_API virtual auto GetEditorDisplayName() const -> std::string;
		virtual auto GetToolkitId() const -> const FAssetEditorToolkitId& = 0;
		virtual auto RequestDeactivate() -> bool { return true; }
		virtual auto OnPackageReloaded(DPackage*, DPackage*) -> void {}
		DURINED_API virtual auto CreateReloadParticipant() -> std::shared_ptr<IObjectReplacementParticipant>;
		virtual auto OnResourceIdRemapped(std::string_view, std::string_view) -> void {}
		virtual auto GetUndoDescription() const -> std::string { return {}; }
		virtual auto GetRedoDescription() const -> std::string { return {}; }
		virtual auto ResetLayout() -> void = 0;
		DURINED_API auto GetActiveAsset() const -> DObject*;
		DURINED_API auto ActivateAsset(DObject& Asset) -> bool;
		// Returns true once the asset is closed. A request awaiting confirmation returns false.
		DURINED_API auto RequestCloseAsset(DObject& Asset) -> bool;
		DURINED_API auto GetPendingClosePrompt() const -> std::optional<FAssetEditorClosePrompt>;
		// Returns true when the response closes the asset or cancels its request.
		DURINED_API auto ResolvePendingClose(uint64 RequestId, EAssetEditorCloseResponse Response) -> bool;
		virtual auto GetClosePrimaryAction() const -> EAssetEditorCloseResponse { return EAssetEditorCloseResponse::Save; }
		DURINED_API auto IsAssetDirty(const DObject& Asset) const -> bool;
		DURINED_API auto CanSaveAsset(const DObject& Asset) const -> bool;
		DURINED_API auto SaveAsset(DObject& Asset) -> bool;
		DURINED_API auto DiscardAsset(DObject& Asset) -> bool;

		virtual auto GetLastOperationError() const -> std::string { return {}; }
		auto IsReadOnly() const -> bool { return OpenMethod == EAssetOpenMethod::View || !CanEditAssets(); }
		DURINED_API auto IsEditorOpen() const -> bool;
		DURINED_API auto IsActiveEditor() const -> bool;
		virtual auto GetNativeHandle() const -> void* { return nullptr; }
		virtual auto Tick(float /*DeltaSeconds*/) -> void {}
		virtual auto UsesNativeWindow() const -> bool { return false; }
		virtual auto GetLayoutVersion() const -> uint32 { return 1; }
		virtual auto GetLayoutName() const -> std::string_view { return GetToolkitId().GetValue(); }
		DURINED_API auto GetLayoutProfileKey() const -> std::string;
		DURINED_API auto GetPresentationRootKey(std::string_view EditorRootKey) const -> std::string;
		auto GetOwningAssetEditor() const -> DAssetEditor* { return OwningAssetEditor.Get(); }
		DURINED_API auto CanSaveCurrent() const -> bool;
		DURINED_API auto SaveCurrent() -> bool;
		auto GetHistoryCommands() const -> const FEditorHistoryCommands& { return *HistoryCommands; }
		DURINED_API auto CaptureCommandTarget() const -> FMonaUICommandList::FGuard;
		auto CanUndo() const -> bool { return IsEditorOpen() && !IsReadOnly() && OnCanUndo(); }
		auto CanRedo() const -> bool { return IsEditorOpen() && !IsReadOnly() && OnCanRedo(); }
		auto Undo() -> bool { return ExecuteEditorCommand([&] { return OnUndo(); }); }
		auto Redo() -> bool { return ExecuteEditorCommand([&] { return OnRedo(); }); }
	protected:
		auto IsClosing() const -> bool { return ActiveCloseReason.has_value() || PendingClose; }
		// CloseWindow asks permission before ToolkitManager releases ownership.
		DURINED_API virtual auto OnRequestClose(EAssetEditorCloseReason Reason) -> bool;
		// Called once before the Toolkit releases its presentation attachment.
		virtual auto OnClose() -> void {}
		virtual auto CanEditAssets() const -> bool { return true; }
		DURINED_API auto NotifyEditingObjectsChanged() -> void;
		virtual auto OnEditingObjectsChanged(std::span<DObject* const>) -> void {}
		virtual auto FocusEditorView() -> void {}
		virtual auto PostInitAssetEditor() -> void {}
		virtual auto OnOpenAsset(DObject&) -> bool { return true; }
		virtual auto OnActivateAsset(DObject&) -> void {}
		// Check close admission and settle active edits before querying confirmation policy.
		DURINED_API virtual auto OnRequestCloseAsset(DObject& Asset) -> bool;
		virtual auto NeedsCloseConfirmation(const DObject&) const -> bool { return false; }
		virtual auto ApplyBeforeClose(DObject&) -> bool { return false; }
		// An Apply prompt discards the working copy through the normal close callback.
		virtual auto PrepareToDiscardDraft(DObject&) -> bool { return false; }
		virtual auto OnCloseAsset(DObject&) -> void {}
		virtual auto OnCanSaveAsset(const DObject&) const -> bool { return false; }
		virtual auto OnSaveAsset(DObject&) -> bool { return false; }
		virtual auto OnDiscardAsset(DObject&) -> bool { return false; }
		virtual auto OnIsAssetDirty(const DObject&) const -> bool { return false; }
		virtual auto OnCanUndo() const -> bool { return false; }
		virtual auto OnCanRedo() const -> bool { return false; }
		virtual auto OnUndo() -> bool { return false; }
		virtual auto OnRedo() -> bool { return false; }
	private:
		friend class DAssetEditorSubsystem;
		friend class DAssetEditor;
		friend class FToolkitManager;
		friend class FNonWindowToolkitHost;
		auto NotifyClosed() -> std::shared_ptr<IToolkitHost>;
		auto AbortInitialization() -> void;
		auto CloseWindowInternal(EAssetEditorCloseReason Reason, bool bPublishRequest) -> bool;
		friend class FToolkitAssetReloadParticipant;
		auto InitAssetEditor(const FAssetEditorInitArgs& Args, TStrongObjectPtr<DObject> Provider, DAssetEditor* Editor = nullptr) -> bool;
		auto HasEditingObject(const DObject& Object) const -> bool;
		auto TryCloseAsset(DObject& Asset) -> bool;
		auto CloseAdmittedAsset(DObject& Asset) -> void;
		auto SupportsCloseResponse(EAssetEditorCloseResponse Response) const -> bool;
		enum class ECloseResolution : uint8 { Aborted, Closed, Retry };
		auto ResolveAssetClose(FObjectKey& Key, EAssetEditorCloseResponse Response) -> ECloseResolution;
		auto ResumePendingClose(uint64 RequestId) -> void;
		auto IsWaitingForCloseResponse(uint64 RequestId) const -> bool;
		auto HasPendingWindowClose() const -> bool;
		auto NotifyHostCloseAborted() -> void;
		auto ClearPendingClose() -> void;
		DURINED_API auto ExecuteEditorCommand(const std::function<bool()>& Command) -> bool;
		std::optional<FEditorHistoryCommands> HistoryCommands;
		TStrongObjectPtr<DAssetEditor> OwningAssetEditor;
		std::vector<TStrongObjectPtr<DObject>> EditingAssets;
		FObjectKey ActiveAsset;
		TStrongObjectPtr<DObject> DefinitionProvider;
		EAssetOpenMethod OpenMethod = EAssetOpenMethod::Edit;
		EToolkitMode ToolkitMode = EToolkitMode::Standalone;
		TWeakObjectPtr<DAssetEditorSubsystem> AssetEditors;
		std::weak_ptr<IToolkitHost> Host;
		// Set after attachment. Identity comparison only, including during host destruction.
		const IToolkitHost* HostIdentity = nullptr;
		std::string InstanceKey;
		std::string WindowId;
		double LastActivationTime = 0;
		std::optional<EAssetEditorCloseReason> ActiveCloseReason;
		enum class EClosePhase : uint8 { WaitingForResponse, Resolving, ReadyToResume };
		struct FPendingClose
		{
			FAssetEditorClosePrompt Prompt;
			std::optional<EAssetEditorCloseReason> WindowReason;
			FObjectKey Asset;
			EClosePhase Phase = EClosePhase::WaitingForResponse;
		};
		std::shared_ptr<FPendingClose> PendingClose;
		bool bPrimary = true;
		bool bInitialized = false;
		bool bClosed = false;
	};
}
