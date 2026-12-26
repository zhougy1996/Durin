#include "Toolkits/MonaAssetEditorToolkit.h"
#include "Application/MonaApplication.h"
#include "Editor/EditorWindowPresentation.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Toolkits/AssetEditorSession.h"
#include "Widgets/MSplitter.h"
#include "Widgets/MWindow.h"
#include "Window/GenericWindow.h"

namespace Durin
{
	auto FMonaAssetEditorToolkit::PostInitAssetEditor() -> void
	{
		FBaseAssetToolkit::PostInitAssetEditor();
		const auto Weak = std::weak_ptr(std::static_pointer_cast<FMonaAssetEditorToolkit>(shared_from_this()));
		DetailsView = CreateDetailView({
			.CustomizeLayout = [Weak](IDetailLayoutBuilder& Builder) {
				if (auto Self = Weak.lock()) Self->CustomizeDetails(Builder);
			},
			.IsReadOnly = [Weak] { auto Self = Weak.lock(); return !Self || Self->IsReadOnly(); },
			.IsCurrent = [Weak] { auto Self = Weak.lock(); return Self && Self->IsEditorOpen(); },
			.PrepareWrite = [Weak] {
				auto Self = Weak.lock();
				return Self && Self->IsEditorOpen() && Self->GetAssetEditorSubsystem()
					&& Self->GetAssetEditorSubsystem()->GetActiveAssetToolkit() == Self;
			},
			.ReportError = [Weak](std::string Error) {
				if (auto Self = Weak.lock()) Self->SetError(std::move(Error));
			},
			.Commands = &GetHistoryCommands()
		});
	}

	auto FMonaAssetEditorToolkit::OnActivateAsset(DObject& Object) -> void
	{
		if (!IsReadOnly()) FAssetEditorSession::Activate(&Object);
		if (DetailsView) DetailsView->SetObject(&Object);
	}

	auto FMonaAssetEditorToolkit::OnPackageReloaded(DPackage*, DPackage* Replacement) -> void
	{
		for (auto* Asset : GetEditingObjects())
		{
			if (Asset->GetPackage() != Replacement) continue;
			OnAssetReloaded(*Asset);
			if (Asset == GetActiveAsset()) OnActivateAsset(*Asset);
		}
	}

	auto FMonaAssetEditorToolkit::FinishActivePropertyEdit(bool bCommit) -> bool
	{
		return !DetailsView || DetailsView->FinishActiveEdit(bCommit);
	}

	auto FMonaAssetEditorToolkit::RequestDeactivate() -> bool
	{
		return FinishActivePropertyEdit(false);
	}

	auto FMonaAssetEditorToolkit::SetError(std::string Message) -> void
	{
		DURIN_ERROR("Asset editor: {}", Message);
	}

	auto FMonaAssetEditorToolkit::OpenWorkspace() -> bool
	{
		auto Panel = std::make_shared<MWindow>();
		Panel->SetTitle(GetEditorDisplayName());
		Panel->ReshapeWindow({130, 100}, {1280, 820});
		Panel->SetActivationHandler([Weak = weak_from_this()] {
			auto Self = Weak.lock();
			return Self && Self->IsEditorOpen() && Self->GetAssetEditorSubsystem()->ActivateAssetToolkit(*Self);
		});
		Panel->SetCommandSource([Weak = weak_from_this()] {
			auto Self = Weak.lock();
			return Self && Self->IsEditorOpen() ? Self->GetHistoryCommands().Actions : nullptr;
		});
		Panel->SetCloseRequestHandler([Weak = weak_from_this()] {
			if (auto Self = Weak.lock()) Self->RequestCloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed);
		});
		if (!MountEditorWindow(Panel, GetWorkspaceContent())) return false;
		Window = Panel;
		Panel->ShowWindow();
		return true;
	}

	auto FMonaAssetEditorToolkit::OnDrawToolkit(bool bActive) -> bool
	{
		if (!bActive) FinishActivePropertyEdit(false);
		if (!Mona::FMonaApplication::IsInitialized() || bOpenFailed) return false;
		if (!Window && !OpenWorkspace())
		{
			bOpenFailed = true;
			SetError("Failed to open the asset editor window.");
			return false;
		}
		if (Window && !Window->IsMinimized()) RefreshWorkspace();
		else SuspendPreview();
		// Native windows route activation through their own handler.
		return false;
	}

	auto FMonaAssetEditorToolkit::OnClose() -> void
	{
		if (DetailsView) DetailsView->Close();
		CloseWindowSurface();
		Root.reset();
		Tabs.reset();
		Splitter.reset();
		DetailsView.reset();
		FBaseAssetToolkit::OnClose();
	}

	auto FMonaAssetEditorToolkit::FocusEditorView() -> void
	{
		bOpenFailed = false;
		if (!Window) return;
		if (Window->IsMinimized()) Window->RestoreWindow();
		if (auto Native = Window->GetNativeWindow()) Native->Focus();
	}

	auto FMonaAssetEditorToolkit::GetNativeHandle() const -> void*
	{
		auto Native = Window ? Window->GetNativeWindow() : nullptr;
		return Native ? Native->GetOSNativeWindowHandle() : nullptr;
	}

	auto FMonaAssetEditorToolkit::CloseWindowSurface() -> void
	{
		if (auto Panel = std::exchange(Window, {}))
		{
			Panel->SetCommandSource({});
			Panel->SetActivationHandler({});
			Panel->SetCloseRequestHandler({});
			Panel->RequestDestroyWindow();
		}
	}

	auto FMonaAssetEditorToolkit::ResetLayout() -> void
	{
		if (!Splitter) return;
		Splitter->SetShare(0, 0.68f);
		Splitter->SetShare(1, 0.32f);
	}

	auto FMonaAssetEditorToolkit::GetWorkspaceContent() -> std::shared_ptr<MWidget>
	{
		if (Root || !IsEditorOpen()) return Root;
		auto Panels = CreatePanels();
		Root = std::make_shared<MVerticalBox>();
		Root->AddChild(Tabs = std::make_shared<MBorder>());
		if (Panels.Toolbar) Root->AddChild(Panels.Toolbar);
		Splitter = MSplitter::Create(EMonaOrientation::Horizontal, {
			{Panels.Preview, 0.68f, 360}, {DetailsView->AsWidget(), 0.32f, 300}});
		Root->AddChild(Splitter, FMonaBoxSize::Fill());
		return Root;
	}

	auto FMonaAssetEditorToolkit::RefreshWorkspace() -> void
	{
		auto* Asset = GetActiveAsset();
		if (!Asset || !Root || !Root->IsMounted()) return SuspendPreview();
		UpdateTabs(*Asset);
		UpdatePanels(*Asset);
		DetailsView->Tick();
	}

	auto FMonaAssetEditorToolkit::UpdateTabs(DObject& Active) -> void
	{
		std::vector<std::pair<FObjectKey, std::string>> Next;
		for (auto* Asset : GetEditingObjects())
			Next.emplace_back(FObjectKey(Asset), Asset->GetName() + (IsAssetDirty(*Asset) ? " *" : ""));
		if (Next == Documents && SelectedTab.ResolveObjectPtr() == &Active) return;
		Documents = std::move(Next);
		SelectedTab = FObjectKey(&Active);
		if (Window) Window->SetTitle(GetEditorDisplayName());
		auto Row = std::make_shared<MHorizontalBox>();
		for (const auto& [Key, Name] : Documents)
		{
			auto Tab = MButton::Create(Name, [Weak = weak_from_this(), Key] {
				if (auto Self = Weak.lock())
					if (auto* Object = Key.ResolveObjectPtr()) Self->ActivateAsset(*Object);
			});
			if (Key == SelectedTab) Tab->SetText("• " + Name);
			Row->AddChild(Tab, FMonaBoxSize::Fill());
			Row->AddChild(MButton::Create("×", [Weak = weak_from_this(), Key] {
				if (auto Self = Weak.lock())
					if (auto* Object = Key.ResolveObjectPtr()) Self->RequestCloseAsset(*Object);
			}));
		}
		Tabs->SetContent(Row);
	}

}
