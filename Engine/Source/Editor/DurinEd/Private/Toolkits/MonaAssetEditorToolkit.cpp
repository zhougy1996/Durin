#include "Toolkits/MonaAssetEditorToolkit.h"
#include "Application/MonaApplication.h"
#include "Editor/EditorWindowPresentation.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Toolkits/AssetEditorSession.h"
#include "Toolkits/ToolkitHost.h"
#include "Widgets/StatusBar.h"
#include "Widgets/DocumentTabWell.h"
#include "EditorToolbar.h"
#include "Widgets/MSplitter.h"
#include "Widgets/MWindow.h"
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
		auto Panel = std::make_shared<MWindow>();
		Panel->SetTitle(GetEditorDisplayName());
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
			if (auto Self = Weak.lock()) Self->RequestCloseWindow(EAssetEditorCloseReason::AssetEditorHostClosed);
		});
		Panel->ShowWindow();
		return true;
	}

	auto FMonaAssetEditorToolkit::Tick(float /*DeltaSeconds*/) -> void
	{
		if (!IsEditorOpen()) return;
		if (!Window && (!Root || !Root->IsMounted()))
		{
			if (!Mona::FMonaApplication::IsInitialized() || bOpenFailed) return;
			if (!TryOpenWorkspace([](const auto& Panel, const auto& Content) {
				return MountEditorWindow(Panel, Content, {1280, 820}, {720, 420});
			})) return;
		}
		auto* Asset = GetPresentedAsset();
		if (!Asset) return;
		const auto Width = Window ? Window->GetWindowGeometryInScreen().GetLogicalSize().x
			: Root->GetArrangedGeometry().GetLocalSize().x;
		if (Tabs->Refresh(*this, *Asset, Width) && Window) Window->SetTitle(GetEditorDisplayName());
		if (StatusBar) StatusBar->Refresh(Width);
		if (auto View = DetailsView) View->Tick();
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
		StatusBar.reset();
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
			MViewportText() : MLabel("", &FMonaStyles::OverlayText) {}
			auto IsSelfHitTestVisible() const -> bool override { return false; }
		};
		auto Panel = std::make_shared<MVerticalBox>();
		auto Toolbar = std::make_shared<MEditorStrip>(&FMonaStyles::ToolBar);
		Toolbar->AddChild(Controls, FMonaBoxSize::Fill());
		Panel->AddChild(Toolbar);
		auto Overlay = std::make_shared<MOverlay>();
		Overlay->AddChild(Viewport);
		OverlayText = std::make_shared<MViewportText>();
		Overlay->AddChild(OverlayText, 1, {.Padding = {8, 6, 8, 6}, .Horizontal = EMonaAlign::Start, .Vertical = EMonaAlign::Start});
		Panel->AddChild(Overlay, FMonaBoxSize::Fill());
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
		Root = std::make_shared<MVerticalBox>();
		Root->AddChild(Tabs = std::make_shared<MDocumentTabWell>());
		if (Panels.Toolbar)
		{
			auto Toolbar = std::make_shared<MEditorStrip>(&FMonaStyles::ToolBar);
			Toolbar->AddChild(Panels.Toolbar, FMonaBoxSize::Fill());
			Root->AddChild(Toolbar);
		}
		if (Panels.Preview)
		{
			Splitter = MSplitter::Create(EMonaOrientation::Horizontal, {
				{Panels.Preview, 0.68f, 360}, {Inspector, 0.32f, 300}});
			Root->AddChild(Splitter, FMonaBoxSize::Fill());
		}
		else Root->AddChild(Inspector, FMonaBoxSize::Fill());
		if (Panels.DocumentStatus)
		{
			auto Host = GetToolkitHost();
			StatusBar = FStatusBar::Create(Host ? Host->GetStatusBarState() : std::weak_ptr<const FStatusBarState>{},
				GetHistoryCommands().Actions, std::move(Panels.DocumentStatus));
			Root->AddChild(StatusBar->AsWidget());
		}
		return Root;
	}
}
