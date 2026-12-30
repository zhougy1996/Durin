#include "Toolkits/MonaAssetEditorToolkit.h"
#include "Framework/Application/SlateApplication.h"
#include "Editor/EditorWindowPresentation.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Toolkits/AssetEditorSession.h"
#include "Toolkits/ToolkitHost.h"
#include "Widgets/StatusBar.h"
#include "Widgets/DocumentTabWell.h"
#include "EditorToolbar.h"
#include "Widgets/MSplitter.h"
#include "Widgets/MWindow.h"
#include "Widgets/MonaAttribute.h"
#include "Window/GenericWindow.h"

namespace Durin
{
	auto FMonaAssetEditorToolkit::CreateInspector() -> void
	{
		const auto Weak = std::weak_ptr(std::static_pointer_cast<FMonaAssetEditorToolkit>(shared_from_this()));
		DetailsView = CreateDetailView({
			.CustomizeLayout = [Weak](IDetailLayoutBuilder& Builder) {
				if (auto Self = Weak.lock()) Self->CustomizeDetails(Builder);
			},
			.IsReadOnly = [Weak] { auto Self = Weak.lock(); return !Self || Self->IsReadOnly(); },
			.IsCurrent = [Weak] { auto Self = Weak.lock(); return Self && Self->IsEditorOpen(); },
			.PrepareWrite = [Weak] {
				auto Self = Weak.lock();
				return Self && Self->IsActiveEditor();
			},
			.ReportError = [Weak](std::string Error) {
				if (auto Self = Weak.lock()) Self->SetError(std::move(Error));
			},
			.Commands = &GetHistoryCommands()
		});
		DetailsView->SetObject(GetActiveAsset());
	}

	auto FMonaAssetEditorToolkit::OnEditingObjectsChanged(std::span<DObject* const> Objects) -> void
	{
		if (Tabs) Tabs->SetDocuments(Objects);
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

	auto FMonaAssetEditorToolkit::TryOpenWorkspace(const FMountWindow& Mount) -> bool
	{
		if (Window || bOpenFailed || !IsEditorOpen() || IsClosing()) return false;
		auto Panel = MNew<MWindow>({});
		Panel->SetTitle(TAttribute<std::string>::CreateLambda([Weak = weak_from_this()] {
			auto Owner = Weak.lock();
			return Owner ? Owner->GetEditorDisplayName() : std::string{};
		}));
		if (!Mount(Panel, GetWorkspaceContent()))
		{
			bOpenFailed = true;
			SetError("Failed to open the asset editor window.");
			return false;
		}
		// Native creation can dispatch editor callbacks before the window is shown.
		if (!IsEditorOpen() || IsClosing() || Window)
		{
			Panel->SetContent(nullptr);
			if (Panel->GetNativeWindow()) Panel->RequestDestroyWindow();
			return false;
		}
		Window = Panel;
		Panel->SetActivationHandler([Weak = weak_from_this()] {
			auto Self = Weak.lock();
			return Self && Self->IsEditorOpen() && Self->GetAssetEditorSubsystem()->ActivateAssetToolkit(*Self);
		});
		Panel->SetCommandSource([Weak = weak_from_this()] {
			auto Self = Weak.lock();
			return Self && Self->IsActiveEditor() ? Self->GetHistoryCommands().Actions : nullptr;
		});
		Panel->SetCloseRequestHandler([Weak = weak_from_this()] {
			Mona::FSlateApplication::Get().Defer([Weak] {
				if (auto Self = Weak.lock()) Self->CloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed);
			});
		});
		Panel->ShowWindow();
		return true;
	}

	auto FMonaAssetEditorToolkit::Tick(float /*DeltaSeconds*/) -> void
	{
		if (!IsEditorOpen()) return;
		if (!Window && (!Root || !Root->IsMounted()))
		{
			if (!Mona::FSlateApplication::IsInitialized() || bOpenFailed) return;
			if (!TryOpenWorkspace([](const auto& Panel, const auto& Content) {
				return MountEditorWindow(Panel, Content, {1280, 820}, {720, 420});
			})) return;
		}
	}

	auto FMonaAssetEditorToolkit::GetPresentedAsset() const -> DObject*
	{
		if (!IsEditorOpen() || !Root || !Root->IsMounted() || Root->IsEffectivelyCollapsed()
			|| (Window && Window->IsMinimized())) return nullptr;
		return GetActiveAsset();
	}

	auto FMonaAssetEditorToolkit::OnClose() -> void
	{
		if (DetailsView) DetailsView->Close();
		CloseWindowSurface();
		Root.reset();
		Tabs.reset();
		Splitter.reset();
		DetailsView.reset();
	}

	auto FMonaAssetEditorToolkit::FocusEditorView() -> void
	{
		bOpenFailed = false;
		if (!Window) return;
		if (auto Native = Window->GetNativeWindow())
		{
			if (Window->IsMinimized()) Window->RestoreWindow();
			Native->Focus();
		}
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
			if (Panel->GetNativeWindow()) Panel->RequestDestroyWindow();
		}
	}

	auto FMonaAssetEditorToolkit::ResetLayout() -> void
	{
		if (!Splitter) return;
		Splitter->SetShare(0, 0.68f);
		Splitter->SetShare(1, 0.32f);
	}

	auto FMonaAssetEditorToolkit::MakeViewportPanel(std::shared_ptr<MWidget> Controls, std::shared_ptr<MWidget> Viewport,
		std::shared_ptr<MLabel>& OverlayText) -> std::shared_ptr<MWidget>
	{
		class MViewportText final : public MLabel
		{
		public:

			auto IsSelfHitTestVisible() const -> bool override { return false; }
		};
		auto Panel = MNew<MVerticalBox>({});
		auto Toolbar = MNew<MEditorStrip>({.Role = &FMonaStyles::ToolBar});
		Toolbar->AddSlot({.Content = Controls, .Placement = FMonaBoxSize::Fill()});
		Panel->AddSlot({.Content = Toolbar});
		auto Overlay = MNew<MOverlay>({});
		Overlay->AddSlot({.Content = Viewport});
		OverlayText = MNew<MViewportText>({.Role = &FMonaStyles::OverlayText});
		Overlay->AddSlot({.Content = OverlayText, .Placement = 1, .Layout = {.Padding = {8, 6, 8, 6}, .Horizontal = EMonaAlign::Start, .Vertical = EMonaAlign::Start}});
		Panel->AddSlot({.Content = Overlay, .Placement = FMonaBoxSize::Fill()});
		return Panel;
	}

	auto FMonaAssetEditorToolkit::GetWorkspaceContent() -> std::shared_ptr<MWidget>
	{
		if (Root || !IsEditorOpen()) return Root;
		auto Panels = CreatePanels();
		auto Inspector = Panels.Inspector;
		if (!Inspector)
		{
			CreateInspector();
			Inspector = DetailsView->AsWidget();
		}
		Root = MNew<MVerticalBox>({});
		Root->AddSlot({.Content = Tabs = MNew<MDocumentTabWell>({.Owner = *this})});
		if (Panels.Toolbar)
		{
			auto Toolbar = MNew<MEditorStrip>({.Role = &FMonaStyles::ToolBar});
			Toolbar->AddSlot({.Content = Panels.Toolbar, .Placement = FMonaBoxSize::Fill()});
			Root->AddSlot({.Content = Toolbar});
		}
		if (Panels.Preview)
		{
			Splitter = MNew<MSplitter>({.Orientation = EMonaOrientation::Horizontal, .Panes = {
				{Panels.Preview, 0.68f, 360}, {Inspector, 0.32f, 300}}});
			Root->AddSlot({.Content = Splitter, .Placement = FMonaBoxSize::Fill()});
		}
		else Root->AddSlot({.Content = Inspector, .Placement = FMonaBoxSize::Fill()});
		if (Panels.DocumentStatus)
		{
			auto Host = GetToolkitHost();
			auto Source = Host ? Host->GetStatusBarSource() : std::weak_ptr<const FStatusBarSource>{};
			Root->AddSlot({.Content = MNew<MStatusBar>({Source, GetHistoryCommands().Actions, std::move(Panels.DocumentStatus)})});
		}
		return Root;
	}
}
