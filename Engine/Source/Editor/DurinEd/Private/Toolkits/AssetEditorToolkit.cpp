#include "Toolkits/AssetEditorToolkit.h"
#include "Application/MonaApplication.h"
#include "Threading/RunnableThread.h"
#include "CoreGlobals.h"

#include "Toolkits/AssetEditor.h"
#include "DObject/ObjectGraphReplacement.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Toolkits/ToolkitHost.h"
#include "Toolkits/ToolkitManager.h"
#include "DObject/ObjectLifecycle.h"
#include "Editor/EditorEngine.h"
#include "Misc/Time.h"
#include "MonaImGui.h"
#include "Transactions/Transactor.h"

namespace Durin
{
	FAssetEditorToolkit::FAssetEditorToolkit() = default;

	auto FAssetEditorToolkit::CaptureCommandTarget() const -> FMonaUICommandList::FGuard
	{
		using Mona::FMonaApplication;
		auto* Editors = GetAssetEditorSubsystem();
		if (!Editors) return [] { return false; };
		const auto Version = Editors->GetActivationVersion();
		const auto Focus = FMonaApplication::IsInitialized() ? FMonaApplication::Get().GetFocusVersion() : 0;
		return [Weak = weak_from_this(), Version, Focus, Document = ActiveAsset] {
			auto Self = Weak.lock();
			auto* Owner = Self ? Self->GetAssetEditorSubsystem() : nullptr;
			return Owner && Owner->GetActivationVersion() == Version && Self->IsActiveEditor()
				&& Self->ActiveAsset == Document
				&& (!FMonaApplication::IsInitialized() || FMonaApplication::Get().GetFocusVersion() == Focus);
		};
	}

	FAssetEditorToolkit::~FAssetEditorToolkit() = default;

	auto FAssetEditorToolkit::GetEditorInstance() const -> IAssetEditorInstance*
	{
		if (bClosed) return nullptr;
		if (auto* Editor = OwningAssetEditor.Get()) return Editor;
		return bInitialized ? const_cast<FAssetEditorToolkit*>(this) : nullptr;
	}
	auto FAssetEditorToolkit::GetAssetEditorSubsystem() const -> DAssetEditorSubsystem* { return AssetEditors.Get(); }
	auto FAssetEditorToolkit::GetToolkitHost() const -> std::shared_ptr<IToolkitHost> { return Host.lock(); }
	auto FAssetEditorToolkit::GetToolkitMode() const -> EToolkitMode
	{ return ToolkitMode; }
	auto FAssetEditorToolkit::GetInstanceKey() const -> std::string_view { return InstanceKey; }
	auto FAssetEditorToolkit::GetWindowId() const -> std::string_view { return WindowId; }
	auto FAssetEditorToolkit::GetEditorName() const -> FName { return FName(GetToolkitId().GetValue()); }
	auto FAssetEditorToolkit::GetEditingObjects() const -> std::vector<DObject*>
	{
		if (bClosed) return {};
		if (auto Owned = GetOwnedEditingObjects()) return std::move(*Owned);
		std::vector<DObject*> Result;
		for (const auto& Asset : EditingAssets)
			if (auto* Object = Asset.Get(); IsValid(Object)) Result.push_back(Object);
		return Result;
	}
	auto FAssetEditorToolkit::SupportsRestore() const -> bool
	{
		if (bClosed) return false;
		if (auto* Editor = OwningAssetEditor.Get()) return Editor->SupportsRestore();
		return bInitialized;
	}
	auto FAssetEditorToolkit::IsPrimaryEditor() const -> bool { return bPrimary; }
	auto FAssetEditorToolkit::GetOpenMethod() const -> EAssetOpenMethod { return OpenMethod; }
	auto FAssetEditorToolkit::GetLastActivationTime() -> double { return LastActivationTime; }
	auto FAssetEditorToolkit::NotifyClosed() -> std::shared_ptr<IToolkitHost>
	{
		if (bClosed) return {};
		bClosed = true;
		ClearPendingClose();
		for (const auto& Asset : EditingAssets)
			if (auto* Object = Asset.Get(); IsValid(Object)) OnCloseAsset(*Object);
		OnClose();
		EditingAssets.clear();
		ActiveAsset = {};
		auto ClosingHost = HostIdentity ? Host.lock() : nullptr;
		Host.reset();
		HostIdentity = nullptr;
		return ClosingHost;
	}
	auto FAssetEditorToolkit::AbortInitialization() -> void
	{
		if (const auto ClosingHost = NotifyClosed()) ClosingHost->DetachToolkit(*this);
	}
	auto FAssetEditorToolkit::NotifyEditingObjectsChanged() -> void
	{
		if (auto* Editors = GetAssetEditorSubsystem()) Editors->SynchronizeToolkitAssets(*this);
	}

	auto FAssetEditorToolkit::FocusWindow(DObject* Object) -> void
	{
		auto* AssetEditorSubsystem = GetAssetEditorSubsystem();
		if (!AssetEditorSubsystem || !IsEditorOpen()) return;
		const auto Lease = shared_from_this();
		const TStrongObjectPtr<DObject> KeepAlive(OwningAssetEditor.Get());
		AssetEditorSubsystem->DispatchEditorCallback([&] {
			if (Object && !HasEditingObject(*Object)) return;
			if (!AssetEditorSubsystem->ActivateAssetToolkit(*this)) return;
			auto* Focused = Object ? Object : GetActiveAsset();
			if (Focused && !ActivateAsset(*Focused)) return;
			FocusEditorView();
			if (Focused) Tabs.RequestFocus(*Focused);
			LastActivationTime = FTime::Seconds();
			if (const auto CurrentHost = Host.lock(); CurrentHost && !UsesNativeWindow()) CurrentHost->FocusToolkit(*this);
			FAssetOpenTarget Target;
			if (Focused && IsValid(Focused))
			{
				FSoftObjectPath::TryCreate(Focused->GetObjectPath(), Target.AssetPath);
				Target.AssetClassName = Focused->GetClass()->GetQualifiedName().ToString();
			}
			AssetEditorSubsystem->PublishEvent({.Type = EAssetEditorEvent::Focused, .Target = std::move(Target),
				.Editor = FObjectKey(OwningAssetEditor.Get()), .Method = OpenMethod, .InstanceId = std::string(GetInstanceId())});
		});
	}
	auto FAssetEditorToolkit::CloseWindow(EAssetEditorCloseReason Reason) -> bool
	{
		return CloseWindowInternal(Reason, true);
	}

	auto FAssetEditorToolkit::CloseWindowInternal(EAssetEditorCloseReason Reason, bool bPublishRequest) -> bool
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (bClosed) return true;
		auto* AssetEditorSubsystem = GetAssetEditorSubsystem();
		struct FCloseScope
		{
			std::optional<EAssetEditorCloseReason>& Active;
			FCloseScope(std::optional<EAssetEditorCloseReason>& InActive, EAssetEditorCloseReason Reason) : Active(InActive) { Active = Reason; }
			~FCloseScope() { Active.reset(); }
		};
		if (Reason == EAssetEditorCloseReason::EditorExit)
		{
			if (!AssetEditorSubsystem || !AssetEditorSubsystem->bClosingEditors || ActiveCloseReason) return false;
			const auto Lease = shared_from_this();
			const FCloseScope CloseScope(ActiveCloseReason, Reason);
			const FScopedEditorTransactionContext Context(AssetEditorSubsystem->GetEditor());
			if (!OnRequestClose(Reason)) return false;
			FToolkitManager::Get().CloseToolkit(*this);
			return bClosed;
		}
		if (!AssetEditorSubsystem || !IsEditorOpen() || IsClosing()) return false;
		const auto Lease = shared_from_this();
		const TStrongObjectPtr<DObject> KeepAlive(OwningAssetEditor.Get());
		bool Closed = false;
		AssetEditorSubsystem->DispatchEditorCallback([&] {
			const FCloseScope CloseScope(ActiveCloseReason, Reason);
			if (bPublishRequest)
				AssetEditorSubsystem->PublishEvent({.Type = EAssetEditorEvent::CloseRequested,
					.Editor = FObjectKey(OwningAssetEditor.Get()), .Method = OpenMethod, .InstanceId = WindowId});
			if (bClosed) { Closed = true; return; }
			if (!OnRequestClose(Reason)) return;
			if (!bClosed) FToolkitManager::Get().CloseToolkit(*this);
			Closed = bClosed;
		});
		return Closed;
	}

	auto FAssetEditorToolkit::OnRequestClose(EAssetEditorCloseReason Reason) -> bool
	{
		if (Reason == EAssetEditorCloseReason::EditorExit) return PrepareForExit();
		const auto Assets = GetEditingObjects();
		for (auto* Asset : Assets)
			if (HasEditingObject(*Asset) && (PendingClose || !TryCloseAsset(*Asset)))
				return false;
		return true;
	}

	auto FAssetEditorToolkit::PrepareForExit() -> bool
	{
		if (IsClosed()) return true;
		return !PendingClose && RequestDeactivate();
	}

	auto FAssetEditorToolkit::SaveForExit() -> bool
	{
		if (!PrepareForExit()) return false;
		for (auto* Asset : GetEditingObjects())
			if (HasEditingObject(*Asset) && IsAssetDirty(*Asset) && !SaveAsset(*Asset)) return false;
		return PrepareForExit() && GetUnsavedChanges().empty();
	}

	auto FAssetEditorToolkit::GetUnsavedChanges() const -> std::vector<FAssetEditorUnsavedChange>
	{
		std::vector<FAssetEditorUnsavedChange> Changes;
		for (auto* Asset : GetEditingObjects())
			if (IsAssetDirty(*Asset)) Changes.push_back({Asset->GetName(), Asset->GetObjectPath()});
		return Changes;
	}

	auto FAssetEditorToolkit::GetEditorDisplayName() const -> std::string
	{
		const auto* Asset = GetActiveAsset();
		return Asset ? Asset->GetName() : GetEditorName().ToString();
	}

	auto FAssetEditorToolkit::GetActiveAsset() const -> DObject*
	{
		const auto Assets = GetEditingObjects();
		if (Assets.empty()) return nullptr;
		auto* Active = ActiveAsset.ResolveObjectPtr();
		return std::ranges::contains(Assets, Active) ? Active : Assets.front();
	}

	auto FAssetEditorToolkit::HasEditingObject(const DObject& Object) const -> bool
	{
		return std::ranges::contains(GetEditingObjects(), &Object);
	}

	auto FAssetEditorToolkit::ActivateAsset(DObject& Asset) -> bool
	{
		if (!IsEditorOpen() || !HasEditingObject(Asset)) return false;
		const FObjectKey Target(&Asset);
		if (ActiveAsset != Target && !RequestDeactivate()) return false;
		if (!IsEditorOpen() || !HasEditingObject(Asset)) return false;
		ActiveAsset = Target;
		OnActivateAsset(Asset);
		return IsEditorOpen();
	}

	auto FAssetEditorToolkit::IsAssetDirty(const DObject& Asset) const -> bool
	{
		return IsEditorOpen() && !IsReadOnly() && HasEditingObject(Asset) && OnIsAssetDirty(Asset);
	}

	auto FAssetEditorToolkit::CanSaveAsset(const DObject& Asset) const -> bool
	{
		return IsEditorOpen() && !IsReadOnly() && HasEditingObject(Asset) && OnCanSaveAsset(Asset);
	}

	auto FAssetEditorToolkit::SaveAsset(DObject& Asset) -> bool
	{
		return ExecuteEditorCommand([&] { return HasEditingObject(Asset) && OnSaveAsset(Asset); });
	}

	auto FAssetEditorToolkit::DiscardAsset(DObject& Asset) -> bool
	{
		return ExecuteEditorCommand([&] { return HasEditingObject(Asset) && OnDiscardAsset(Asset); });
	}

	auto FAssetEditorToolkit::CanSaveCurrent() const -> bool
	{
		if (!IsEditorOpen() || IsReadOnly()) return false;
		const auto* Asset = GetActiveAsset();
		return Asset && CanSaveAsset(*Asset);
	}

	auto FAssetEditorToolkit::SaveCurrent() -> bool
	{
		if (!IsEditorOpen() || IsReadOnly()) return false;
		auto* Asset = GetActiveAsset();
		return Asset && SaveAsset(*Asset);
	}

	auto FAssetEditorToolkit::RequestCloseAsset(DObject& Asset) -> bool
	{
		auto* Editors = GetAssetEditorSubsystem();
		if (!Editors || !IsEditorOpen() || PendingClose || !HasEditingObject(Asset)) return false;
		const auto Lease = shared_from_this();
		bool bClosedAsset = false;
		Editors->DispatchEditorCallback([&] {
			bClosedAsset = TryCloseAsset(Asset);
			if (bClosedAsset && GetEditingObjects().empty() && !IsClosed())
				CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed);
		});
		return bClosedAsset;
	}

	auto FAssetEditorToolkit::OnRequestCloseAsset(DObject&) -> bool
	{
		// Package edits survive the tab. Editors with private working copies handle those separately.
		return RequestDeactivate();
	}

	auto FAssetEditorToolkit::TryCloseAsset(DObject& Asset) -> bool
	{
		if (!OnRequestCloseAsset(Asset)) return false;
		if (IsClosed()) return true;
		if (!HasEditingObject(Asset)) return false;
		if (NeedsCloseConfirmation(Asset))
		{
			if (!PendingClose)
			{
				PendingClose = std::make_shared<FPendingClose>(FPendingClose{
					.Prompt = {.RequestId = GetAssetEditorSubsystem()->QueueClose(*this), .WindowId = WindowId, .Label = Asset.GetName()},
					.WindowReason = ActiveCloseReason ? ActiveCloseReason : GetEditingObjects().size() == 1
						? std::optional(EAssetEditorCloseReason::AssetEditorHostClosed) : std::nullopt,
					.Asset = FObjectKey(&Asset)});
			}
			return false;
		}
		CloseAdmittedAsset(Asset);
		return true;
	}

	auto FAssetEditorToolkit::CloseAdmittedAsset(DObject& Asset) -> void
	{
		const FObjectKey Key(&Asset);
		OnCloseAsset(Asset);
		std::erase_if(EditingAssets, [&](const auto& Owner) { return FObjectKey(Owner.Get()) == Key; });
		if (ActiveAsset == Key)
		{
			ActiveAsset = {};
			if (auto* Next = GetActiveAsset(); Next && IsEditorOpen()) ActivateAsset(*Next);
		}
		NotifyEditingObjectsChanged();
	}

	auto FAssetEditorToolkit::SupportsCloseResponse(EAssetEditorCloseResponse Response) const -> bool
	{
		return Response == EAssetEditorCloseResponse::Cancel || (!IsReadOnly()
			&& (Response == EAssetEditorCloseResponse::Discard || Response == GetClosePrimaryAction()));
	}

	auto FAssetEditorToolkit::ClearPendingClose() -> void
	{
		const auto Request = std::exchange(PendingClose, {});
		if (!Request) return;
		if (auto* Editors = GetAssetEditorSubsystem()) Editors->RemoveQueuedClose(Request->Prompt.RequestId);
	}

	auto FAssetEditorToolkit::GetPendingClosePrompt() const -> std::optional<FAssetEditorClosePrompt>
	{
		if (!PendingClose || PendingClose->Phase != EClosePhase::WaitingForResponse) return std::nullopt;
		return PendingClose->Prompt;
	}

	auto FAssetEditorToolkit::ResolvePendingClose(uint64 RequestId, EAssetEditorCloseResponse Response) -> bool
	{
		const auto Lease = weak_from_this().lock();
		const auto Request = PendingClose;
		auto* Editors = GetAssetEditorSubsystem();
		if (!Lease || !Editors || !Editors->CanCall() || !IsWaitingForCloseResponse(RequestId)
			|| !SupportsCloseResponse(Response)) return false;
		if (Response == EAssetEditorCloseResponse::Cancel)
		{
			ClearPendingClose();
			if (Request->WindowReason) NotifyHostCloseAborted();
			return true;
		}

		ECloseResolution Result = ECloseResolution::Aborted;
		Request->Phase = EClosePhase::Resolving;
		Editors->DispatchEditorCallback([&] { Result = ResolveAssetClose(Request->Asset, Response); });
		const bool bClosedAsset = Result == ECloseResolution::Closed;
		if (PendingClose != Request) return bClosedAsset;
		if (bClosedAsset && Request->WindowReason && IsEditorOpen())
			Request->Phase = EClosePhase::ReadyToResume;
		else if (Result == ECloseResolution::Retry && IsEditorOpen())
		{
			Request->Prompt.Error = GetLastOperationError();
			Request->Phase = EClosePhase::WaitingForResponse;
		}
		else
		{
			ClearPendingClose();
			if (Result == ECloseResolution::Aborted && Request->WindowReason) NotifyHostCloseAborted();
		}
		return bClosedAsset;
	}

	auto FAssetEditorToolkit::IsWaitingForCloseResponse(uint64 RequestId) const -> bool
	{
		return PendingClose && PendingClose->Prompt.RequestId == RequestId
			&& PendingClose->Phase == EClosePhase::WaitingForResponse && IsEditorOpen();
	}

	auto FAssetEditorToolkit::HasPendingWindowClose() const -> bool
	{
		return PendingClose && PendingClose->WindowReason.has_value();
	}

	auto FAssetEditorToolkit::NotifyHostCloseAborted() -> void
	{
		if (const auto ClosingHost = GetToolkitHost()) ClosingHost->OnToolkitCloseAborted(*this);
	}

	auto FAssetEditorToolkit::ResumePendingClose(uint64 RequestId) -> void
	{
		if (!PendingClose || PendingClose->Prompt.RequestId != RequestId
			|| PendingClose->Phase != EClosePhase::ReadyToResume) return;
		const auto Reason = *PendingClose->WindowReason;
		ClearPendingClose();
		if (!CloseWindowInternal(Reason, false) && !HasPendingWindowClose()) NotifyHostCloseAborted();
	}

	auto FAssetEditorToolkit::DrawClosePrompt(const FAssetEditorClosePrompt& Prompt) -> std::optional<EAssetEditorCloseResponse>
	{
		ImGui::TextWrapped("Save changes to \"%s\" before closing?", Prompt.Label.c_str());
		if (!Prompt.Error.empty()) ImGui::TextWrapped("%s", Prompt.Error.c_str());
		ImGui::Spacing();
		const bool bSave = ImGui::Button("Save", ImVec2(100, 0));
		ImGui::SameLine();
		const bool bDiscard = ImGui::Button("Discard", ImVec2(100, 0));
		if (bSave) return EAssetEditorCloseResponse::Save;
		if (bDiscard) return EAssetEditorCloseResponse::Discard;
		return std::nullopt;
	}

	auto FAssetEditorToolkit::DrawCloseConfirmation(std::shared_ptr<FAssetEditorToolkit> Toolkit,
		const std::function<void()>& OnCancelled) -> void
	{
		constexpr auto Id = "Confirm Close Asset Editor###Durin.Editor.AssetCloseConfirmation";
		const auto Request = Toolkit && Toolkit->PendingClose
			&& Toolkit->PendingClose->Phase == EClosePhase::WaitingForResponse ? Toolkit->PendingClose : nullptr;
		if (Request) ImGui::OpenPopup(Id);
		else if (!ImGui::IsPopupOpen(Id)) return;
		if (!ImGui::BeginPopupModal(Id, nullptr,
			ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoSavedSettings))
			return;

		std::optional<EAssetEditorCloseResponse> Response;
		if (Request)
		{
			Response = Toolkit->DrawClosePrompt(Request->Prompt);
			ImGui::SameLine();
			if (ImGui::Button("Cancel", ImVec2(100, 0))) Response = EAssetEditorCloseResponse::Cancel;
		}
		const bool bResolved = Response && Toolkit->ResolvePendingClose(Request->Prompt.RequestId, *Response);
		if (!Request || (Response && (bResolved || !Toolkit->IsWaitingForCloseResponse(Request->Prompt.RequestId))))
			ImGui::CloseCurrentPopup();
		ImGui::EndPopup();
		if (bResolved && Response == EAssetEditorCloseResponse::Cancel) OnCancelled();
	}

	auto FAssetEditorToolkit::ResolveAssetClose(FObjectKey& Key, EAssetEditorCloseResponse Response) -> ECloseResolution
	{
		auto* Existing = Key.ResolveObjectPtr();
		if (!Existing || !HasEditingObject(*Existing)) return ECloseResolution::Aborted;
		const std::string Resource = Existing->GetObjectPath();
		const bool bDiscardDraft = Response == EAssetEditorCloseResponse::Discard
			&& GetClosePrimaryAction() == EAssetEditorCloseResponse::Apply;
		bool bResolved = false;
		switch (Response)
		{
		case EAssetEditorCloseResponse::Save: bResolved = SaveAsset(*Existing); break;
		case EAssetEditorCloseResponse::Discard:
			bResolved = bDiscardDraft ? ExecuteEditorCommand([&] { return PrepareToDiscardDraft(*Existing); })
				: DiscardAsset(*Existing);
			break;
		case EAssetEditorCloseResponse::Apply:
			bResolved = ExecuteEditorCommand([&] { return ApplyBeforeClose(*Existing); });
			break;
		default: return ECloseResolution::Aborted;
		}
		if (IsClosed()) return ECloseResolution::Closed;
		if (!IsEditorOpen()) return ECloseResolution::Aborted;
		if (!bResolved) return ECloseResolution::Retry;
		Existing = Key.ResolveObjectPtr();
		if (Response == EAssetEditorCloseResponse::Discard && !bDiscardDraft)
			for (auto* Asset : GetEditingObjects())
				if (Asset->GetObjectPath() == Resource) { Existing = Asset; break; }
		if (!IsValid(Existing) || !HasEditingObject(*Existing)) return ECloseResolution::Aborted;
		Key = FObjectKey(Existing);
		if (bDiscardDraft)
		{
			CloseAdmittedAsset(*Existing);
			return ECloseResolution::Closed;
		}
		return TryCloseAsset(*Existing) ? ECloseResolution::Closed : ECloseResolution::Retry;
	}

	auto FAssetEditorToolkit::DrawAssetTabs(std::string_view RootKey,
		const std::function<void(DObject&)>& DrawAsset,
		const std::function<void(DObject&, bool)>& UpdateVisibility) -> bool
	{
		return Tabs.DrawAssets(*this, GetPresentationRootKey(RootKey), DrawAsset, UpdateVisibility);
	}

	auto FAssetEditorToolkit::InitAssetEditor(const FAssetEditorInitArgs& Args,
		TStrongObjectPtr<DObject> Provider, DAssetEditor* Editor) -> bool
	{
		if (bInitialized || bClosed || !Args.OpenArgs.AssetEditors) return false;
		checkf(Args.OpenArgs.OpenLocation == EAssetEditorOpenLocation::MainWindow
			|| Args.OpenArgs.OpenLocation == EAssetEditorOpenLocation::NewWindow, "Unknown asset editor opening location");
		bInitialized = true;
		OwningAssetEditor.Reset(Editor);
		AssetEditors = Args.OpenArgs.AssetEditors;
		HistoryCommands.emplace(
			FMonaUIAction{[this] { Undo(); }, [this] { return CanUndo(); }},
			FMonaUIAction{[this] { Redo(); }, [this] { return CanRedo(); }},
			FMonaUIAction{[this] { SaveCurrent(); }, [this] { return CanSaveCurrent(); }},
			AssetEditors.Get()->GetApplicationCommands(), [Weak = weak_from_this()]() -> FMonaUICommandList::FGuard {
				if (auto Toolkit = Weak.lock()) return Toolkit->CaptureCommandTarget();
				return [] { return false; };
			});
		const auto InitialHost = AssetEditors.Get()->CreateToolkitHost(Args.OpenArgs);
		Host = InitialHost;
		ToolkitMode = Args.OpenArgs.ToolkitMode;
		OpenLocation = Args.OpenArgs.OpenLocation;
		InstanceKey = Args.OpenArgs.GetNormalizedRole();
		bPrimary = Args.OpenArgs.bPrimary;
		static uint64 NextId = 1;
		require(NextId != std::numeric_limits<uint64>::max());
		WindowId = "Toolkit." + std::to_string(NextId++);
		OpenMethod = Args.OpenArgs.OpenMethod;
		DefinitionProvider = std::move(Provider);
		if (!InitialHost || !InitialHost->IsAvailable() || InitialHost->GetToolkitMode() != Args.OpenArgs.ToolkitMode) return false;
		PostInitAssetEditor();
		const bool bOwnsSessionSources = GetOwnedEditingObjects().has_value();
		std::unordered_set<DObject*> Seen;
		for (auto* Asset : Args.Assets)
		{
			if (!Seen.insert(Asset).second) continue;
			if (!IsValid(Asset) || !OnOpenAsset(*Asset) || IsClosed()) return false;
			if (!bOwnsSessionSources) EditingAssets.emplace_back(Asset);
		}
		if (auto* First = GetActiveAsset())
		{
			ActiveAsset = FObjectKey(First);
			OnActivateAsset(*First);
		}
		if (!InitialHost->AttachToolkit(shared_from_this())) return false;
		HostIdentity = InitialHost.get();
		return true;
	}

	auto FAssetEditorToolkit::DrawToolkit(bool bActive) -> bool
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (!IsEditorOpen() || UsesNativeWindow()) return false;
		const auto Lease = weak_from_this().lock();
		if (!Lease || !GetAssetEditorSubsystem()) return false;
		const auto KeepAlive = OwningAssetEditor;
		bool Activated = false;
		GetAssetEditorSubsystem()->DispatchEditorCallback([&] { if (IsEditorOpen()) Activated = OnDrawToolkit(bActive); });
		return Activated && IsEditorOpen();
	}
	auto FAssetEditorToolkit::ExecuteEditorCommand(const std::function<bool()>& Command) -> bool
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (!IsEditorOpen() || IsReadOnly()) return false;
		const auto Lease = weak_from_this().lock();
		if (!Lease || !GetAssetEditorSubsystem()) return false;
		const auto KeepAlive = OwningAssetEditor;
		bool Result = false;
		if (auto* AssetEditorSubsystem = GetAssetEditorSubsystem())
			AssetEditorSubsystem->DispatchEditorCallback([&] { if (IsEditorOpen()) Result = Command(); });
		return Result;
	}
	auto FAssetEditorToolkit::IsEditorOpen() const -> bool
	{
		const auto* AssetEditorSubsystem = AssetEditors.Get();
		return bInitialized && !bClosed && AssetEditorSubsystem && AssetEditorSubsystem->OwnsToolkit(*this);
	}

	auto FAssetEditorToolkit::IsActiveEditor() const -> bool
	{
		return IsEditorOpen() && GetAssetEditorSubsystem()->GetActiveAssetToolkit().get() == this;
	}

	auto FAssetEditorToolkit::GetLayoutProfileKey() const -> std::string
	{ return std::string(GetLayoutName()) + ".Layout.v" + std::to_string(GetLayoutVersion()) + (OpenMethod == EAssetOpenMethod::View ? ".View" : ""); }
	auto FAssetEditorToolkit::GetPresentationRootKey(std::string_view EditorRootKey) const -> std::string
	{
		return std::string(EditorRootKey) + (GetWindowId().empty() ? std::string{} : ".Window." + std::string(GetWindowId()));
	}
}
