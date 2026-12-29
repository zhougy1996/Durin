#include "AssetCompatibilityWindow.h"
#include "Widgets/MListView.h"
#include "Framework/Application/SlateApplication.h"
#include "AssetRegistry/Catalog.h"
#include "Widgets/MControls.h"
#include "Widgets/MTableView.h"
#include "AssetRegistry/Scan.h"

#include "Misc/Clipboard.h"
#include "Misc/MountPaths.h"

namespace Durin::MainFrame
{
	namespace
	{
		auto InspectionName(EAssetCompatibilityInspection Value) -> const char*
		{
			switch (Value)
			{
			case EAssetCompatibilityInspection::NotChecked: return "Not checked";
			case EAssetCompatibilityInspection::Ready: return "Ready";
			case EAssetCompatibilityInspection::Failed: return "Failed";
			}
			return "Unknown";
		}

		auto CompatibilityName(EAssetPackageCompatibility Value) -> const char*
		{
			switch (Value)
			{
			case EAssetPackageCompatibility::Compatible: return "Compatible";
			case EAssetPackageCompatibility::Incompatible: return "Incompatible";
			case EAssetPackageCompatibility::Unsupported: return "Unsupported";
			}
			return "Unknown";
		}

		auto StateName(EAssetCompatibilityAuditState Value) -> const char*
		{
			switch (Value)
			{
			case EAssetCompatibilityAuditState::Idle: return "Ready to run";
			case EAssetCompatibilityAuditState::Running: return "Running";
			case EAssetCompatibilityAuditState::Completed: return "Completed";
			case EAssetCompatibilityAuditState::Cancelled: return "Cancelled";
			case EAssetCompatibilityAuditState::Failed: return "Failed";
			}
			return "Unknown";
		}

		auto MountOwnerName(EMountOwner Value) -> const char*
		{
			switch (Value)
			{
			case EMountOwner::Engine: return "Engine";
			case EMountOwner::ActiveProject: return "Active project";
			case EMountOwner::Extension: return "Extension";
			case EMountOwner::ExternalSources: return "External sources";
			case EMountOwner::Test: return "Test";
			}
			return "Unknown";
		}

		auto CanonicalResaveStatusName(EAssetCanonicalResavePackageStatus Value) -> const char*
		{
			switch (Value)
			{
			case EAssetCanonicalResavePackageStatus::Skipped: return "Skipped";
			case EAssetCanonicalResavePackageStatus::Ready: return "Ready";
			case EAssetCanonicalResavePackageStatus::Resaved: return "Resaved";
			case EAssetCanonicalResavePackageStatus::Blocked: return "Blocked";
			case EAssetCanonicalResavePackageStatus::Failed: return "Failed";
			case EAssetCanonicalResavePackageStatus::Cancelled: return "Cancelled";
			case EAssetCanonicalResavePackageStatus::Stale: return "Stale";
			}
			return "Unknown";
		}

		auto CountCanonicalResaveStatus(
			const FAssetCanonicalResavePlan& Plan,
			EAssetCanonicalResavePackageStatus Status) -> size_t
		{
			return static_cast<size_t>(std::ranges::count(
				Plan.Packages, Status, &FAssetCanonicalResavePackagePlan::Status));
		}

		auto IsCanonicalResaveRecommended(
			const FAssetPackageCompatibilityRecord& Record) -> bool
		{
			return !Record.CanonicalizationEvidence.empty()
				|| !Record.DeprecatedRouteEvidence.empty();
		}
	}

	// The controller survives closing the tool. Only the currently mounted view can request work.
	struct FAssetCompatibilityWindow::FView : std::enable_shared_from_this<FView>
	{
		explicit FView(FAssetCompatibilityWindow& InOwner) : Owner(InOwner) {}
		FAssetCompatibilityWindow& Owner;
		FRevealAsset Reveal;
		std::function<void()> Close;
		bool Confirming = false;
		bool PreviewDirty = true;
		struct MWindowContent final : MVerticalBox
		{
			std::weak_ptr<FView> View;
			using MWidget::RequestWidgetUpdate;
			auto OnRootChanged() -> void override { if (IsMounted()) RequestWidgetUpdate(); }
			auto OnWidgetUpdate() -> void override
			{
				if (auto V = View.lock()) V->Update();
			}
		};
		std::shared_ptr<MWindowContent> Root;
		std::shared_ptr<MVerticalBox> Results, Preview, Confirmation;
		std::shared_ptr<MButton> CopyDetails, Browse;
		std::shared_ptr<MLabel> Progress, Summary, Message, Details, PlanSummary, Question;
		std::shared_ptr<MListView> List, Packages;
		bool RowsDirty = true;
		std::vector<size_t> Indices;
		size_t Recommended = 0;

		auto Button(const char* Caption, auto Execute) -> std::shared_ptr<MButton>
		{
			return MNew<MButton>({.Caption = Caption, .OnClick = [Weak = weak_from_this(), Execute] {
				Mona::FSlateApplication::Get().Defer([Weak, Execute] {
					if (auto V = Weak.lock())
					{
						Execute(*V);
						V->Root->RequestWidgetUpdate();
					}
				});
			}});
		}

		auto InvalidateRows() -> void
		{
			RowsDirty = true;
			Root->RequestWidgetUpdate();
		}

		auto CatalogChanged(const FContentChangeBatch&) -> void
		{
			if (Owner.ReconciledCatalogRevision && Owner.ReconciledCatalogRevision != GetAssetCatalogRevision()) Root->RequestWidgetUpdate();
		}

		auto Build() -> void
		{
			const auto Weak = weak_from_this();
			Root = std::make_shared<MWindowContent>();
			Root->View = Weak;
			Results = std::make_shared<MVerticalBox>();
			Preview = std::make_shared<MVerticalBox>();
			Confirmation = std::make_shared<MVerticalBox>();
			for (const auto& Page : {Results, Preview, Confirmation})
				Root->AddChild(Page, FMonaBoxSize::Fill(), {.Padding = {12, 10, 12, 10}});

			auto Tools = std::make_shared<MHorizontalBox>();
			auto Check = Button("Check Project Assets", [](FView& V) { V.Owner.RunAudit(); });
			Check->SetStyleRole(&FMonaStyles::Primary);
			Tools->AddChild(Check);
			Progress = std::make_shared<MEllipsisLabel>("", &FMonaStyles::Status);
			Tools->AddChild(Progress, FMonaBoxSize::Fill(), {.Padding = {10, 0, 6, 0}, .Vertical = EMonaAlign::Center});
			auto Cancel = MNew<MButton>({.Caption = "Cancel Check", .OnClick = [Weak] {
				if (auto V = Weak.lock())
				{
					if (V->Owner.PendingMaintenancePlan) V->Owner.bCancelMaintenance = true;
					else V->Owner.Audit.Cancel();
				}
			}});
			Tools->AddChild(Cancel);
			auto Later = MNew<MButton>({.Caption = "Later", .OnClick = [Weak] {
				if (auto V = Weak.lock(); V && V->Close) V->Close();
			}});
			auto Idle = TAttribute<bool>::CreateLambda([Weak] {
				auto V = Weak.lock();
				return V && !V->Owner.PendingMaintenancePlan && V->Owner.Audit.GetState() != EAssetCompatibilityAuditState::Running;
			});
			Check->SetEnabled(Idle);
			Cancel->SetCollapsed(Idle);
			Check->SetText(TAttribute<std::string>::CreateLambda([Weak] {
				auto V = Weak.lock();
				return V && V->Owner.Audit.GetState() == EAssetCompatibilityAuditState::Idle ? "Check Project Assets" : "Check Again";
			}));
			auto Applying = TAttribute<bool>::CreateLambda([Weak] {
				auto V = Weak.lock();
				return V && V->Owner.PendingMaintenancePlan.has_value();
			});
			Cancel->SetText(Applying.Transform([](bool Active) -> std::string { return Active ? "Cancel Upgrade" : "Cancel Check"; }));
			Later->SetText(Applying.Transform([](bool Active) -> std::string { return Active ? "Cancel and Close" : "Later"; }));
			Tools->AddChild(Later, {}, {.Padding = {6, 0, 0, 0}});
			Results->AddChild(Tools);
			Summary = std::make_shared<MEllipsisLabel>("");
			Results->AddChild(Summary, {}, {.Padding = {0, 8, 0, 4}});
			Message = std::make_shared<MEllipsisLabel>("", &FMonaStyles::Alert);
			Results->AddChild(Message, {}, {.Padding = {0, 0, 0, 4}});
			auto Panes = std::make_shared<MHorizontalBox>();
			auto Left = std::make_shared<MVerticalBox>();
			auto ShowAll = MCheckBox::Create("Show unchanged assets", TAttribute<std::optional<bool>>::CreateLambda([Weak] {
				auto V = Weak.lock();
				return V && V->Owner.bShowUnchangedAssets;
			}), [Weak](bool Show) {
				if (auto V = Weak.lock())
				{
					V->Owner.bShowUnchangedAssets = Show;
					V->InvalidateRows();
				}
			});
			Left->AddChild(ShowAll);
			List = MNew<MListView>(54.f, {.OnGenerateRow = [Weak](int32 Index, std::shared_ptr<MWidget>) -> std::shared_ptr<MWidget> {
				auto V = Weak.lock();
				if (!V || size_t(Index) >= V->Indices.size()) return std::make_shared<MLabel>("");
				const auto& Records = V->Owner.Audit.GetPresentationRecords();
				const auto I = V->Indices[Index];
				if (I >= Records.size()) return std::make_shared<MLabel>("");
				const auto& R = Records[I];
				auto Row = MNew<MButton>({.Caption = "", .OnClick = [Weak, Path = R.PackagePath] {
					if (auto Current = Weak.lock())
					{
						Current->Owner.SelectedPath = Path;
						Current->ShowDetails();
					}
				}});
				auto Text = std::make_shared<MVerticalBox>();
				Text->AddChild(std::make_shared<MEllipsisLabel>(R.PackagePath.ToString()));
				Text->AddChild(std::make_shared<MEllipsisLabel>(std::format("{} · {} · {} · {} findings · {} upgrades",
					InspectionName(R.Inspection), CompatibilityName(R.Compatibility),
					R.Freshness == EAssetCompatibilityFreshness::Current ? "Current" : "Stale",
					R.Findings.size(), R.CanonicalizationEvidence.size() + R.DeprecatedRouteEvidence.size()), &FMonaStyles::Status));
				Row->SetContent(Text);
				return Row;
			}});
			Left->AddChild(MNew<MTableView>({.Body = List}), FMonaBoxSize::Fill(), {.Padding = {0, 4, 0, 0}});
			Panes->AddChild(Left, FMonaBoxSize::Fill());
			auto Right = std::make_shared<MVerticalBox>();
			Right->AddChild(std::make_shared<MLabel>("Package details", &FMonaStyles::Heading));
			auto Scroll = std::make_shared<MScrollBox>();
			Details = std::make_shared<MWrappedLabel>("");
			Scroll->AddChild(Details);
			Right->AddChild(Scroll, FMonaBoxSize::Fill(), {.Padding = {0, 4, 0, 4}});
			auto Links = std::make_shared<MHorizontalBox>();
			CopyDetails = MNew<MButton>({.Caption = "Copy diagnostics", .OnClick = [Weak] {
				if (auto V = Weak.lock())
					if (const auto* R = V->Owner.Audit.FindRecord(V->Owner.SelectedPath))
						Clipboard::Copy(FormatAssetCompatibilityAuditDiagnostics(*R));
			}});
			Browse = MNew<MButton>({.Caption = "Show in Browser", .OnClick = [Weak] {
				if (auto V = Weak.lock(); V && V->Reveal && V->Owner.Audit.FindRecord(V->Owner.SelectedPath))
					V->Reveal(V->Owner.SelectedPath);
			}});
			Links->AddChild(CopyDetails);
			Links->AddChild(Browse, {}, {.Padding = {4, 0, 0, 0}});
			Right->AddChild(Links);
			Panes->AddChild(Right, FMonaBoxSize::Fill(), {.Padding = {12, 0, 0, 0}});
			Results->AddChild(Panes, FMonaBoxSize::Fill());

			auto Footer = std::make_shared<MHorizontalBox>();
			auto Report = MNew<MButton>({.Caption = "Copy Check Report", .OnClick = [Weak] {
				if (auto V = Weak.lock()) Clipboard::Copy(FormatAssetCompatibilityAuditReport(V->Owner.Audit.GetPresentationRecords()));
			}});
			auto CopyResult = MNew<MButton>({.Caption = "Copy Upgrade Result", .OnClick = [Weak] {
				if (auto V = Weak.lock()) Clipboard::Copy(V->Owner.MaintenanceMessage);
			}});
			Report->SetEnabled(TAttribute<bool>::CreateLambda([Weak] {
				auto V = Weak.lock();
				return V && !V->Owner.Audit.GetPresentationRecords().empty();
			}));
			CopyResult->SetCollapsed(TAttribute<bool>::CreateLambda([Weak] {
				auto V = Weak.lock();
				return !V || V->Owner.MaintenanceMessage.empty();
			}));
			Footer->AddChild(Report);
			Footer->AddChild(CopyResult, {}, {.Padding = {6, 0, 0, 0}});
			Footer->AddChild(std::make_shared<MSizeBox>(), FMonaBoxSize::Fill());
			auto Plan = Button("Preview Recommended Upgrades", [](FView& V) { V.Owner.PreviewCanonicalResave(); });
			Plan->SetEnabled(TAttribute<bool>::CreateLambda([Weak] {
				auto V = Weak.lock();
				return V && V->Recommended && !V->Owner.PendingMaintenancePlan && V->Owner.CanWrite()
					&& V->Owner.Audit.GetState() == EAssetCompatibilityAuditState::Completed;
			}));
			Footer->AddChild(Plan);
			Results->AddChild(Footer, {}, {.Padding = {0, 8, 0, 0}});
			BuildPreview();
		}

		auto BuildPreview() -> void
		{
			const auto Weak = weak_from_this();
			PlanSummary = std::make_shared<MEllipsisLabel>("", &FMonaStyles::Heading);
			Preview->AddChild(PlanSummary);
			auto Warning = std::make_shared<MEllipsisLabel>("", &FMonaStyles::Alert);
			Preview->AddChild(Warning);
			Packages = MNew<MListView>(52.f, {.OnGenerateRow = [Weak](int32 Index, std::shared_ptr<MWidget>) -> std::shared_ptr<MWidget> {
				auto V = Weak.lock();
				if (!V || !V->Owner.PreviewMaintenancePlan || size_t(Index) >= V->Owner.PreviewMaintenancePlan->Packages.size())
					return std::make_shared<MLabel>("");
				const auto& P = V->Owner.PreviewMaintenancePlan->Packages[Index];
				auto Row = std::make_shared<MVerticalBox>();
				Row->AddChild(std::make_shared<MEllipsisLabel>(std::format("{}  ·  {}", CanonicalResaveStatusName(P.Status), P.PackagePath.ToString())));
				Row->AddChild(std::make_shared<MEllipsisLabel>(P.Diagnostics.empty()
					? std::format("{} identity updates", P.Evidence.size() + P.DeprecatedRouteEvidence.size())
					: P.Diagnostics.front(), &FMonaStyles::Status));
				return Row;
			}});
			Preview->AddChild(MNew<MTableView>({.Body = Packages}), FMonaBoxSize::Fill(), {.Padding = {0, 8, 0, 8}});
			auto Actions = std::make_shared<MHorizontalBox>();
			Actions->AddChild(Button("Discard Plan", [](FView& V) { V.Owner.DiscardPreview(); }));
			Actions->AddChild(MNew<MButton>({.Caption = "Copy Plan Report", .OnClick = [Weak] {
				if (auto V = Weak.lock(); V && V->Owner.PreviewMaintenancePlan)
					Clipboard::Copy(SerializeAssetCanonicalResavePlanReport(*V->Owner.PreviewMaintenancePlan));
			}}), {}, {.Padding = {6, 0, 6, 0}});
			auto Replan = Button("Re-plan", [](FView& V) { V.Owner.PreviewCanonicalResave(); });
			Actions->AddChild(Replan);
			Actions->AddChild(std::make_shared<MSizeBox>(), FMonaBoxSize::Fill());
			auto Review = Button("Apply...", [](FView& V) { V.Confirming = V.Owner.CanApply(); });
			Actions->AddChild(Review);
			Preview->AddChild(Actions);

			Question = std::make_shared<MWrappedLabel>("", &FMonaStyles::Heading);
			Confirmation->AddChild(Question);
			Confirmation->AddChild(std::make_shared<MWrappedLabel>(
				"This rewrites authored package files. Check out the listed files first and review their diffs afterwards. "
				"Cancelling stops before the next package. Completed changes remain on disk."), {}, {.Padding = {0, 10, 0, 16}});
			auto Choice = std::make_shared<MHorizontalBox>();
			Choice->AddChild(Button("Cancel", [](FView& V) { V.Confirming = false; }));
			auto Apply = Button("Apply", [](FView& V) {
				if (std::exchange(V.Confirming, false)) V.Owner.BeginCanonicalResave();
			});
			Choice->AddChild(Apply, {}, {.Padding = {8, 0, 0, 0}});
			Confirmation->AddChild(Choice);
			auto Allowed = TAttribute<bool>::CreateLambda([Weak] {
				auto V = Weak.lock();
				return V && V->Owner.CanApply();
			});
			Review->SetEnabled(Allowed);
			Apply->SetEnabled(Allowed);
			Replan->SetEnabled(TAttribute<bool>::CreateLambda([Weak] {
				auto V = Weak.lock();
				return V && V->Owner.CanWrite();
			}));
			Warning->SetText(TAttribute<std::string>::CreateLambda([Weak]() -> std::string {
				auto V = Weak.lock();
				if (!V || !V->Owner.PreviewMaintenancePlan) return {};
				const auto& Window = V->Owner;
				if (!Window.CanWrite()) return "Editing is unavailable. Stop Play before applying.";
				if (Window.PreviewMaintenancePlan->RegistryRevision != GetAssetCatalogRevision())
					return "Asset catalog changed. Re-plan before applying.";
				if (Window.BlockedCount) return "Resolve all blockers and re-plan before applying.";
				return Window.CanApply() ? "Review the packages below before rewriting files." : "No packages ready to apply.";
			}));
		}

		auto ShowDetails() -> void
		{
			const auto* R = Owner.SelectedPath.IsValid() ? Owner.Audit.FindRecord(Owner.SelectedPath) : nullptr;
			CopyDetails->SetEnabled(R != nullptr);
			Browse->SetEnabled(R && Reveal);
			if (!R)
			{
				Details->SetText("Select a package to inspect its findings.");
				return;
			}
			auto Text = FormatAssetCompatibilityAuditDiagnostics(*R);
			if (auto Mount = FMountPaths::FindMountForVirtualPath(R->PackagePath.GetView()))
				Text += std::format("\n{} mount · {}", MountOwnerName(Mount->Mount->Owner),
					Mount->Mount->bContentWritable ? "writable" : "read-only");
			for (const auto& Finding : R->Findings)
			{
				if (!Finding.ObjectPath.empty()) Text += "\nObject: " + Finding.ObjectPath;
				if (!Finding.FieldName.empty()) Text += "\nField: " + Finding.DeclaringType + "::" + Finding.FieldName;
			}
			for (const auto& Evidence : R->DeprecatedRouteEvidence)
				if (!Evidence.ObjectPath.empty()) Text += "\nObject: " + Evidence.ObjectPath;
			Details->SetText(std::move(Text));
		}

		auto RefreshRows() -> void
		{
			const auto& Records = Owner.Audit.GetPresentationRecords();
			RowsDirty = false;
			const auto Counts = CountAssetCompatibilityAuditRecords(Records);
			Recommended = 0;
			Indices.clear();
			for (size_t I = 0; I < Records.size(); ++I)
			{
				const auto& R = Records[I];
				const bool Upgrade = IsCanonicalResaveRecommended(R);
				if (Upgrade) ++Recommended;
				if (Owner.bShowUnchangedAssets || Upgrade || !R.Findings.empty()
					|| R.Inspection != EAssetCompatibilityInspection::Ready
					|| R.Compatibility != EAssetPackageCompatibility::Compatible
					|| R.Freshness != EAssetCompatibilityFreshness::Current) Indices.push_back(I);
			}
			List->RefreshItems(static_cast<int32>(Indices.size()));
			Summary->SetText(std::format("Recommended {}   Incompatible {}   Unsupported {}   Failed {}   Stale {}",
				Recommended, Counts.Incompatible, Counts.Unsupported, Counts.Failed, Counts.Stale));
			ShowDetails();
		}

		auto Update() -> void
		{
			Owner.ReconcileCatalog();
			const auto& PlanData = Owner.PreviewMaintenancePlan;
			if (PlanData && PreviewDirty)
			{
				Packages->RefreshItems(static_cast<int32>(PlanData->Packages.size()));
				Packages->SetScrollOffset(0);
				PlanSummary->SetText(std::format("Upgrade preview   Ready {}   Blocked {}   Skipped {}",
					Owner.ReadyCount, Owner.BlockedCount, CountCanonicalResaveStatus(*PlanData, EAssetCanonicalResavePackageStatus::Skipped)));
				Question->SetText(std::format("Confirm upgrade of {} {}?", Owner.ReadyCount, Owner.ReadyCount == 1 ? "package" : "packages"));
				PreviewDirty = false;
			}
			if (!Owner.CanApply()) Confirming = false;
			Results->SetCollapsed(PlanData.has_value());
			Preview->SetCollapsed(!PlanData || Confirming);
			Confirmation->SetCollapsed(!Confirming);
			if (PlanData) return;

			const auto& Audit = Owner.Audit;
			if (RowsDirty) RefreshRows();
			const auto State = Audit.GetState();
			const bool Checking = State == EAssetCompatibilityAuditState::Running;
			const bool Applying = Owner.PendingMaintenancePlan.has_value();
			if (Checking)
			{
				const auto P = Audit.GetProgress();
				Progress->SetText(std::format("Checking {} / {} packages", P.Completed, P.Total));
			}
			else if (Applying)
			{
				Progress->SetText(std::format("Upgraded {} / {} packages", Owner.MaintenanceCompleted, Owner.ReadyCount));
			}
			else Progress->SetText(StateName(State));

			const bool Completed = State == EAssetCompatibilityAuditState::Completed;
			std::string Info = Owner.WindowMessage;
			if (Info.empty() && !Owner.MaintenanceMessage.empty()) Info = Owner.MaintenanceMessage.substr(0, Owner.MaintenanceMessage.find('\n'));
			if (Info.empty() && State == EAssetCompatibilityAuditState::Failed) Info = Audit.GetFailure();
			if (Info.empty() && State == EAssetCompatibilityAuditState::Cancelled) Info = "Check cancelled. Completed results are retained.";
			Message->SetText(Info);
			Message->SetCollapsed(Info.empty());
			if (State == EAssetCompatibilityAuditState::Idle)
				Summary->SetText("Run a read-only check, then preview recommended rewrites before applying.");
			else if (Completed && Indices.empty())
				Summary->SetText(Audit.GetPresentationRecords().empty() ? "No registered packages to check."
					: "No upgrade recommendations or compatibility issues found.");
		}
	};

	auto FAssetCompatibilityWindow::Open(FRevealAsset RevealAsset, std::function<void()> Close) -> std::shared_ptr<MWidget>
	{
		if (!View)
		{
			View = std::make_shared<FView>(*this);
			View->Reveal = std::move(RevealAsset);
			View->Close = std::move(Close);
			View->Build();
			Audit.OnPresentationChanged.AddSP(View, &FView::InvalidateRows);
			OnAssetQueryChanged().AddSP(View, &FView::CatalogChanged);
		}
		return View->Root;
	}

	auto FAssetCompatibilityWindow::IsTickable() const -> bool
	{
		return PendingMaintenancePlan || Audit.GetState() == EAssetCompatibilityAuditState::Running;
	}

	auto FAssetCompatibilityWindow::Tick(float) noexcept -> void
	{
		if (PendingMaintenancePlan)
		{
			if (!CanWrite()) bCancelMaintenance = true;
			TickCanonicalResave();
			if (View) View->Root->RequestWidgetUpdate();
		}
		else Audit.DrainMailbox();
	}

	auto FAssetCompatibilityWindow::ReconcileCatalog() -> void
	{
		if (Audit.GetState() == EAssetCompatibilityAuditState::Idle
			|| ReconciledCatalogRevision == GetAssetCatalogRevision()) return;
		const auto Snapshot = CaptureAssetCatalogSnapshot();
		Audit.ReconcileAssetCatalog(Snapshot.Assets);
		ReconciledCatalogRevision = Snapshot.Revision;
	}

	auto FAssetCompatibilityWindow::DiscardPreview() -> void
	{
		PreviewMaintenancePlan.reset();
		PreviewMaintenanceSelection.reset();
	}

	auto FAssetCompatibilityWindow::Close() -> void
	{
		View.reset();
		Audit.Cancel();
		if (PendingMaintenancePlan) bCancelMaintenance = true;
		DiscardPreview();
	}

	auto FAssetCompatibilityWindow::RunAudit() -> void
	{
		if (PendingMaintenancePlan || PreviewMaintenancePlan || Audit.GetState() == EAssetCompatibilityAuditState::Running) return;
		const auto Result = RefreshAssetRegistry();
		if (!Result)
		{
			WindowMessage = Result.Errors.empty()
				? "Asset catalog refresh did not publish a complete result."
				: FormatAssetRegistryError(Result.Errors.front());
			return;
		}
		WindowMessage.clear();
		MaintenanceMessage.clear();
		SelectedPath = {};
		const auto Snapshot = CaptureAssetCatalogSnapshot();
		ReconciledCatalogRevision = Snapshot.Revision;
		(void)Audit.RunAudit(Snapshot.Assets, FReflectionCompatibilityCatalog::Capture());
	}

	auto FAssetCompatibilityWindow::PreviewCanonicalResave() -> void
	{
		if (!CanWrite() || PendingMaintenancePlan || Audit.GetState() != EAssetCompatibilityAuditState::Completed) return;
		if (!PreviewMaintenanceSelection)
		{
			FAssetCanonicalResaveSelection Selection;
			for (const auto& Record : Audit.GetPresentationRecords())
				if (IsCanonicalResaveRecommended(Record)) Selection.Packages.push_back(Record.PackagePath);
			if (Selection.Packages.empty()) return;
			PreviewMaintenanceSelection = std::move(Selection);
		}
		SetPreview(PlanAssetCanonicalResaves(Audit.GetPresentationRecords(), *PreviewMaintenanceSelection));
	}

	auto FAssetCompatibilityWindow::SetPreview(FAssetCanonicalResavePlan Plan) -> void
	{
		ReadyCount = CountCanonicalResaveStatus(Plan, EAssetCanonicalResavePackageStatus::Ready);
		BlockedCount = CountCanonicalResaveStatus(Plan, EAssetCanonicalResavePackageStatus::Blocked);
		PreviewMaintenancePlan = std::move(Plan);
		if (View) View->PreviewDirty = true;
		MaintenanceMessage.clear();
	}

	auto FAssetCompatibilityWindow::CanApply() const -> bool
	{
		return CanWrite() && PreviewMaintenancePlan
			&& PreviewMaintenancePlan->Status == EAssetCanonicalResavePlanStatus::Completed
			&& PreviewMaintenancePlan->RegistryRevision == GetAssetCatalogRevision()
			&& BlockedCount == 0 && ReadyCount != 0;
	}

	auto FAssetCompatibilityWindow::BeginCanonicalResave() -> void
	{
		if (!CanApply()) return;
		PendingMaintenancePlan = std::move(PreviewMaintenancePlan);
		DiscardPreview();
		MaintenanceCompleted = 0;
		bCancelMaintenance = false;
		MaintenanceMessage.clear();
	}

	auto FAssetCompatibilityWindow::TickCanonicalResave() -> void
	{
		if (!PendingMaintenancePlan) return;
		if (bCancelMaintenance)
		{
			MaintenanceMessage = std::format(
				"Canonical resave cancelled after {} completed package(s).", MaintenanceCompleted);
			PendingMaintenancePlan.reset();
			bCancelMaintenance = false;
			if (MaintenanceCompleted != 0)
			{
				SelectedPath = {};
			}
			return;
		}
		auto Ready = std::ranges::find(
			PendingMaintenancePlan->Packages,
			EAssetCanonicalResavePackageStatus::Ready,
			&FAssetCanonicalResavePackagePlan::Status);
		if (Ready == PendingMaintenancePlan->Packages.end())
		{
			MaintenanceMessage = std::format(
				"Canonical resave completed: {} package(s) resaved.", MaintenanceCompleted);
			PendingMaintenancePlan.reset();
			bCancelMaintenance = false;
			SelectedPath = {};
			return;
		}
		FAssetCanonicalResavePlan Unit;
		if (PendingMaintenancePlan->RegistryRevision != GetAssetCatalogRevision())
		{
			MaintenanceMessage = "Asset catalog changed during upgrade. Check again before applying more packages.";
			PendingMaintenancePlan.reset();
			return;
		}
		Unit.RegistryRevision = PendingMaintenancePlan->RegistryRevision;
		Unit.Packages.push_back(*Ready);
		const FReflectionCompatibilityCatalog Catalog =
			FReflectionCompatibilityCatalog::Capture();
		const auto Applied = ApplyAssetCanonicalResaves(std::move(Unit), Catalog);
		*Ready = Applied.Plan.Packages.front();
		if (Applied.Status != EAssetCanonicalResaveApplyStatus::Succeeded)
		{
			MaintenanceMessage = std::format(
				"Canonical resave stopped after {} completed package(s).\n{}",
				MaintenanceCompleted, SerializeAssetCanonicalResaveApplyReport(Applied));
			PendingMaintenancePlan.reset();
			bCancelMaintenance = false;
			SelectedPath = {};
			return;
		}
		PendingMaintenancePlan->RegistryRevision = GetAssetCatalogRevision();
		++MaintenanceCompleted;
	}
}
