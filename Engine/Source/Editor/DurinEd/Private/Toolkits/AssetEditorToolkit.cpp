#include "Toolkits/AssetEditorToolkit.h"
#include "Framework/Application/SlateApplication.h"
#include "Threading/RunnableThread.h"
#include "CoreGlobals.h"
#include "Templates/GuardValue.h"

#include "Toolkits/AssetEditor.h"
#include "DObject/ObjectGraphReplacement.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Toolkits/ToolkitHost.h"
#include "Toolkits/ToolkitManager.h"
#include "DObject/ObjectLifecycle.h"
#include "Editor/EditorEngine.h"
#include "Misc/Time.h"
#include "Transactions/Transactor.h"

namespace Durin
{
	FAssetEditorToolkit::FAssetEditorToolkit() = default;

	auto FAssetEditorToolkit::CaptureCommandTarget() const -> FMonaUICommandList::FGuard
	{
		using Mona::FSlateApplication;
		auto* Editors = GetAssetEditorSubsystem();
		if (!Editors) return [] { return false; };
		const auto Version = Editors->GetActivationVersion();
		const auto Focus = FSlateApplication::IsInitialized() ? FSlateApplication::Get().GetFocusVersion() : 0;
		return [Weak = weak_from_this(), Version, Focus, Document = ActiveAsset] {
			auto Self = Weak.lock();
			auto* Owner = Self ? Self->GetAssetEditorSubsystem() : nullptr;
			return Owner && Owner->GetActivationVersion() == Version && Self->IsActiveEditor()
				&& Self->ActiveAsset == Document
				&& (!FSlateApplication::IsInitialized() || FSlateApplication::Get().GetFocusVersion() == Focus);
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
		std::vector<DObject*> Result;
		if (auto Source = GetSessionAsset())
		{
			if (*Source) Result.push_back(*Source);
			return Result;
		}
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
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (bClosed) return true;
		auto* Editors = GetAssetEditorSubsystem();
		if (!Editors || bClosing) return false;
		if (Reason == EAssetEditorCloseReason::EditorExit)
		{
			if (!Editors->bClosingEditors) return false;
		}
		else if (!IsEditorOpen()) return false;

		const auto Lease = shared_from_this();
		const auto KeepAlive = OwningAssetEditor;
		TGuardValue Closing(bClosing, true);
		const FScopedEditorTransactionContext Context(Editors->GetEditor());
		if (Reason != EAssetEditorCloseReason::EditorExit)
			Editors->PublishEvent({.Type = EAssetEditorEvent::CloseRequested,
				.Editor = FObjectKey(OwningAssetEditor.Get()), .Method = OpenMethod, .InstanceId = WindowId});
		if (!bClosed && OnRequestClose(Reason)) FToolkitManager::Get().CloseToolkit(*this);
		return bClosed;
	}

	auto FAssetEditorToolkit::OnRequestClose(EAssetEditorCloseReason) -> bool
	{
		return PrepareForExit();
	}

	auto FAssetEditorToolkit::PrepareForExit() -> bool
	{
		if (IsClosed()) return true;
		return RequestDeactivate();
	}

	auto FAssetEditorToolkit::SaveEditedAssets() -> bool
	{
		for (auto* Asset : GetEditingObjects())
			if (HasEditingObject(*Asset) && IsAssetDirty(*Asset) && !SaveAsset(*Asset)) return false;
		return true;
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
		if (bClosed) return nullptr;
		if (auto Source = GetSessionAsset()) return *Source;
		if (auto* Active = ActiveAsset.ResolveObjectPtr(); IsValid(Active)) return Active;
		for (const auto& Entry : EditingAssets)
			if (auto* Asset = Entry.Get(); IsValid(Asset)) return Asset;
		return nullptr;
	}

	auto FAssetEditorToolkit::HasEditingObject(const DObject& Object) const -> bool
	{
		if (bClosed || !IsValid(&Object)) return false;
		if (auto Source = GetSessionAsset()) return *Source == &Object;
		return std::ranges::any_of(EditingAssets, [&](const auto& Entry) { return Entry.Get() == &Object; });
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
		if (!Editors || bClosing || !IsEditorOpen() || !HasEditingObject(Asset)) return false;
		if (EditingAssets.size() <= 1) return CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed);

		const auto Lease = shared_from_this();
		const auto KeepAlive = OwningAssetEditor;
		const TStrongObjectPtr<DObject> Target(&Asset);
		TGuardValue Closing(bClosing, true);
		Editors->DispatchEditorCallback([&] {
			if (RequestDeactivate() && IsEditorOpen() && HasEditingObject(Asset)) CloseAdmittedAsset(Asset);
		});
		return !HasEditingObject(Asset);
	}

	auto FAssetEditorToolkit::CloseAdmittedAsset(DObject& Asset) -> void
	{
		const FObjectKey Key(&Asset);
		OnCloseAsset(Asset);
		std::erase_if(EditingAssets, [&](const auto& Owner) { return FObjectKey(Owner.Get()) == Key; });
		if (ActiveAsset == Key)
		{
			ActiveAsset = {};
			if (auto* Next = GetActiveAsset(); Next && IsEditorOpen())
			{
				ActiveAsset = FObjectKey(Next);
				OnActivateAsset(*Next);
			}
		}
		NotifyEditingObjectsChanged();
	}

	auto FAssetEditorToolkit::InitAssetEditor(const FAssetEditorInitArgs& Args,
		TStrongObjectPtr<DObject> Provider, DAssetEditor* Editor) -> bool
	{
		if (bInitialized || bClosed || !Args.OpenArgs.AssetEditors) return false;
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
		InstanceKey = Args.OpenArgs.GetNormalizedRole();
		bPrimary = Args.OpenArgs.bPrimary;
		static uint64 NextId = 1;
		require(NextId != std::numeric_limits<uint64>::max());
		WindowId = "Toolkit." + std::to_string(NextId++);
		OpenMethod = Args.OpenArgs.OpenMethod;
		DefinitionProvider = std::move(Provider);
		if (!InitialHost || !InitialHost->IsAvailable() || InitialHost->GetToolkitMode() != Args.OpenArgs.ToolkitMode) return false;
		PostInitAssetEditor();
		const bool bOwnsSessionSources = GetSessionAsset().has_value();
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
