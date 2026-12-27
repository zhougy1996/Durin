#include "AssetCompatibilityWindow.h"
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
		enum class EAction { None, Check, Preview, Discard, Confirm, Apply, Back };
		EAction Action = EAction::None;
		bool Confirming = false;
		bool PreviewDirty = true;
		std::shared_ptr<MVerticalBox> Root, Results, Preview, Confirmation;
		std::shared_ptr<MButton> Check, Later, Cancel, Plan, Report, CopyResult, CopyDetails, Browse, Review, Replan, Apply;
		std::shared_ptr<MLabel> Progress, Summary, Message, Details, PlanSummary, Warning, Question;
		std::shared_ptr<MListView> List, Packages;
		std::shared_ptr<MCheckBox> ShowAll;
		std::optional<uint64> Revision;
		std::vector<size_t> Indices;
		size_t Recommended = 0;

		auto Button(const char* Caption, EAction Request) -> std::shared_ptr<MButton>
		{
			return MButton::Create(Caption, [Weak = weak_from_this(), Request] {
				if (auto V = Weak.lock()) V->Action = Request;
			});
		}

		auto Build() -> void
		{
			const auto Weak = weak_from_this();
			Root = std::make_shared<MVerticalBox>();
			Results = std::make_shared<MVerticalBox>();
			Preview = std::make_shared<MVerticalBox>();
			Confirmation = std::make_shared<MVerticalBox>();
			for (const auto& Page : {Results, Preview, Confirmation})
				Root->AddChild(Page, FMonaBoxSize::Fill(), {.Padding = {12, 10, 12, 10}});

			auto Tools = std::make_shared<MHorizontalBox>();
			Check = Button("Check Project Assets", EAction::Check);
			Check->SetStyleRole(&FMonaStyles::Primary);
			Tools->AddChild(Check);
			Progress = std::make_shared<MEllipsisLabel>("", &FMonaStyles::Status);
			Tools->AddChild(Progress, FMonaBoxSize::Fill(), {.Padding = {10, 0, 6, 0}, .Vertical = EMonaAlign::Center});
			Cancel = MButton::Create("Cancel Check", [Weak] {
				if (auto V = Weak.lock())
				{
					if (V->Owner.PendingMaintenancePlan) V->Owner.bCancelMaintenance = true;
					else V->Owner.Audit.Cancel();
				}
			});
			Tools->AddChild(Cancel);
			Later = MButton::Create("Later", [Weak] {
				if (auto V = Weak.lock(); V && V->Close) V->Close();
			});
			Tools->AddChild(Later, {}, {.Padding = {6, 0, 0, 0}});
			Results->AddChild(Tools);
			Summary = std::make_shared<MEllipsisLabel>("");
			Results->AddChild(Summary, {}, {.Padding = {0, 8, 0, 4}});
			Message = std::make_shared<MEllipsisLabel>("", &FMonaStyles::Alert);
			Results->AddChild(Message, {}, {.Padding = {0, 0, 0, 4}});
			auto Panes = std::make_shared<MHorizontalBox>();
			auto Left = std::make_shared<MVerticalBox>();
			ShowAll = MCheckBox::Create("Show unchanged assets", Owner.bShowUnchangedAssets, [Weak](bool Show) {
				if (auto V = Weak.lock())
				{
					V->Owner.bShowUnchangedAssets = Show;
					V->Revision.reset();
				}
			});
			Left->AddChild(ShowAll);
			List = std::make_shared<MListView>(54.f, [Weak](int32 Index, std::shared_ptr<MWidget>) -> std::shared_ptr<MWidget> {
				auto V = Weak.lock();
				if (!V || size_t(Index) >= V->Indices.size()) return std::make_shared<MLabel>("");
				const auto& Records = V->Owner.Audit.GetPresentationRecords();
				const auto I = V->Indices[Index];
				if (I >= Records.size()) return std::make_shared<MLabel>("");
				const auto& R = Records[I];
				auto Row = MButton::Create("", [Weak, Path = R.PackagePath] {
					if (auto Current = Weak.lock())
					{
						Current->Owner.SelectedPath = Path;
						Current->ShowDetails();
					}
				});
				auto Text = std::make_shared<MVerticalBox>();
				Text->AddChild(std::make_shared<MEllipsisLabel>(R.PackagePath.ToString()));
				Text->AddChild(std::make_shared<MEllipsisLabel>(std::format("{} · {} · {} · {} findings · {} upgrades",
					InspectionName(R.Inspection), CompatibilityName(R.Compatibility),
					R.Freshness == EAssetCompatibilityFreshness::Current ? "Current" : "Stale",
					R.Findings.size(), R.CanonicalizationEvidence.size() + R.DeprecatedRouteEvidence.size()), &FMonaStyles::Status));
				Row->SetContent(Text);
				return Row;
			});
			Left->AddChild(MTableView::Create(List), FMonaBoxSize::Fill(), {.Padding = {0, 4, 0, 0}});
			Panes->AddChild(Left, FMonaBoxSize::Fill());
			auto Right = std::make_shared<MVerticalBox>();
			Right->AddChild(std::make_shared<MLabel>("Package details", &FMonaStyles::Heading));
			auto Scroll = std::make_shared<MScrollBox>();
			Details = std::make_shared<MWrappedLabel>("");
			Scroll->AddChild(Details);
			Right->AddChild(Scroll, FMonaBoxSize::Fill(), {.Padding = {0, 4, 0, 4}});
			auto Links = std::make_shared<MHorizontalBox>();
			CopyDetails = MButton::Create("Copy diagnostics", [Weak] {
				if (auto V = Weak.lock())
					if (const auto* R = V->Owner.Audit.FindRecord(V->Owner.SelectedPath))
						Clipboard::Copy(FormatAssetCompatibilityAuditDiagnostics(*R));
			});
			Browse = MButton::Create("Show in Browser", [Weak] {
				if (auto V = Weak.lock(); V && V->Reveal && V->Owner.Audit.FindRecord(V->Owner.SelectedPath))
					V->Reveal(V->Owner.SelectedPath);
			});
			Links->AddChild(CopyDetails);
			Links->AddChild(Browse, {}, {.Padding = {4, 0, 0, 0}});
			Right->AddChild(Links);
			Panes->AddChild(Right, FMonaBoxSize::Fill(), {.Padding = {12, 0, 0, 0}});
			Results->AddChild(Panes, FMonaBoxSize::Fill());

			auto Footer = std::make_shared<MHorizontalBox>();
			Report = MButton::Create("Copy Check Report", [Weak] {
				if (auto V = Weak.lock()) Clipboard::Copy(FormatAssetCompatibilityAuditReport(V->Owner.Audit.GetPresentationRecords()));
			});
			CopyResult = MButton::Create("Copy Upgrade Result", [Weak] {
				if (auto V = Weak.lock()) Clipboard::Copy(V->Owner.MaintenanceMessage);
			});
			Footer->AddChild(Report);
			Footer->AddChild(CopyResult, {}, {.Padding = {6, 0, 0, 0}});
			Footer->AddChild(std::make_shared<MSizeBox>(), FMonaBoxSize::Fill());
			Plan = Button("Preview Recommended Upgrades", EAction::Preview);
			Footer->AddChild(Plan);
			Results->AddChild(Footer, {}, {.Padding = {0, 8, 0, 0}});
			BuildPreview();
		}

		auto BuildPreview() -> void
		{
			const auto Weak = weak_from_this();
			PlanSummary = std::make_shared<MEllipsisLabel>("", &FMonaStyles::Heading);
			Preview->AddChild(PlanSummary);
			Warning = std::make_shared<MEllipsisLabel>("", &FMonaStyles::Alert);
			Preview->AddChild(Warning);
			Packages = std::make_shared<MListView>(52.f, [Weak](int32 Index, std::shared_ptr<MWidget>) -> std::shared_ptr<MWidget> {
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
			});
			Preview->AddChild(MTableView::Create(Packages), FMonaBoxSize::Fill(), {.Padding = {0, 8, 0, 8}});
			auto Actions = std::make_shared<MHorizontalBox>();
			Actions->AddChild(Button("Discard Plan", EAction::Discard));
			Actions->AddChild(MButton::Create("Copy Plan Report", [Weak] {
				if (auto V = Weak.lock(); V && V->Owner.PreviewMaintenancePlan)
					Clipboard::Copy(SerializeAssetCanonicalResavePlanReport(*V->Owner.PreviewMaintenancePlan));
			}), {}, {.Padding = {6, 0, 6, 0}});
			Replan = Button("Re-plan", EAction::Preview);
			Actions->AddChild(Replan);
			Actions->AddChild(std::make_shared<MSizeBox>(), FMonaBoxSize::Fill());
			Review = Button("Apply...", EAction::Confirm);
			Actions->AddChild(Review);
			Preview->AddChild(Actions);

			Question = std::make_shared<MWrappedLabel>("", &FMonaStyles::Heading);
			Confirmation->AddChild(Question);
			Confirmation->AddChild(std::make_shared<MWrappedLabel>(
				"This rewrites authored package files. Check out the listed files first and review their diffs afterwards. "
				"Cancelling stops before the next package. Completed changes remain on disk."), {}, {.Padding = {0, 10, 0, 16}});
			auto Choice = std::make_shared<MHorizontalBox>();
			Choice->AddChild(Button("Cancel", EAction::Back));
			Apply = Button("Apply", EAction::Apply);
			Choice->AddChild(Apply, {}, {.Padding = {8, 0, 0, 0}});
			Confirmation->AddChild(Choice);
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
			Revision = Owner.Audit.GetPresentationRevision();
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
			ShowAll->SetChecked(Owner.bShowUnchangedAssets);
			List->RefreshItems(static_cast<int32>(Indices.size()));
			Summary->SetText(std::format("Recommended {}   Incompatible {}   Unsupported {}   Failed {}   Stale {}",
				Recommended, Counts.Incompatible, Counts.Unsupported, Counts.Failed, Counts.Stale));
			ShowDetails();
		}

		auto Dispatch() -> void
		{
			switch (std::exchange(Action, EAction::None))
			{
			case EAction::None: break;
			case EAction::Check: Owner.RunAudit(); break;
			case EAction::Preview:
				Owner.PreviewCanonicalResave();
				break;
			case EAction::Discard: Owner.DiscardPreview(); break;
			case EAction::Confirm: Confirming = Owner.CanApply(); break;
			case EAction::Back: Confirming = false; break;
			case EAction::Apply:
				if (Confirming) Owner.BeginCanonicalResave();
				Confirming = false;
				break;
			}
		}

		auto Refresh() -> void
		{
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
			const bool Allowed = Owner.CanApply();
			if (!Allowed) Confirming = false;
			Results->SetCollapsed(PlanData.has_value());
			Preview->SetCollapsed(!PlanData || Confirming);
			Confirmation->SetCollapsed(!Confirming);
			if (PlanData)
			{
				Warning->SetText(!Owner.bAllowAssetWrites ? "Editing is unavailable. Stop Play before applying."
					: PlanData->RegistryRevision != GetAssetCatalogRevision() ? "Asset catalog changed. Re-plan before applying."
					: Owner.BlockedCount ? "Resolve all blockers and re-plan before applying."
					: !Allowed ? "No packages ready to apply." : "Review the packages below before rewriting files.");
				Replan->SetEnabled(Owner.bAllowAssetWrites);
				Review->SetEnabled(Allowed);
				Apply->SetEnabled(Allowed && Confirming);
				return;
			}

			const auto& Audit = Owner.Audit;
			if (Revision != Audit.GetPresentationRevision()) RefreshRows();
			const auto State = Audit.GetState();
			const bool Checking = State == EAssetCompatibilityAuditState::Running;
			const bool Applying = Owner.PendingMaintenancePlan.has_value();
			Check->SetText(State == EAssetCompatibilityAuditState::Idle ? "Check Project Assets" : "Check Again");
			Check->SetEnabled(!Checking && !Applying);
			Cancel->SetCollapsed(!Checking && !Applying);
			Cancel->SetText(Applying ? "Cancel Upgrade" : "Cancel Check");
			Later->SetText(Applying ? "Cancel and Close" : "Later");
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
			Report->SetEnabled(!Audit.GetPresentationRecords().empty());
			Plan->SetEnabled(Completed && !Applying && Recommended && Owner.bAllowAssetWrites);
			CopyResult->SetCollapsed(Owner.MaintenanceMessage.empty());
			std::string Info = Owner.WindowMessage;
			if (Info.empty() && !Owner.MaintenanceMessage.empty()) Info = Owner.MaintenanceMessage.substr(0, Owner.MaintenanceMessage.find('\n'));
			if (Info.empty() && State == EAssetCompatibilityAuditState::Failed) Info = Audit.GetFailure();
			if (Info.empty() && State == EAssetCompatibilityAuditState::Cancelled) Info = "Check cancelled. Completed results are retained.";
			if (Info.empty() && Completed && !Owner.bAllowAssetWrites) Info = "Upgrades require permission to edit assets.";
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
			View->Refresh();
		}
		return View->Root;
	}

	auto FAssetCompatibilityWindow::ProjectChanged() -> void
	{
		Audit.ProjectChanged();
		ReconciledCatalogRevision.reset();
		SelectedPath = {};
		DiscardPreview();
		PendingMaintenancePlan.reset();
		MaintenanceCompleted = 0;
		MaintenanceMessage.clear();
		WindowMessage.clear();
		bCancelMaintenance = false;
		if (View)
		{
			View->Action = FView::EAction::None;
			View->Revision.reset();
		}
	}

	auto FAssetCompatibilityWindow::Tick(std::string_view ProjectFile, bool bInAllowAssetWrites) -> void
	{
		if (ActiveProjectFile != ProjectFile)
		{
			ProjectChanged();
			ActiveProjectFile = ProjectFile;
		}
		bAllowAssetWrites = bInAllowAssetWrites;
		if (Audit.GetState() != EAssetCompatibilityAuditState::Idle || PendingMaintenancePlan)
		{
			Audit.Tick();
			if (ReconciledCatalogRevision != GetAssetCatalogRevision())
			{
				const auto Snapshot = CaptureAssetCatalogSnapshot();
				Audit.ReconcileAssetCatalog(Snapshot.Assets);
				ReconciledCatalogRevision = Snapshot.Revision;
			}
			if (PendingMaintenancePlan && !bAllowAssetWrites) bCancelMaintenance = true;
			TickCanonicalResave();
		}
		if (View)
		{
			View->Dispatch();
			View->Refresh();
		}
	}

	auto FAssetCompatibilityWindow::DiscardPreview() -> void
	{
		PreviewMaintenancePlan.reset();
		PreviewMaintenanceSelection.reset();
	}

	auto FAssetCompatibilityWindow::Defer() -> void
	{
		View.reset();
		Audit.Cancel();
		if (PendingMaintenancePlan) bCancelMaintenance = true;
		DiscardPreview();
	}

	auto FAssetCompatibilityWindow::RefreshCatalog() -> bool
	{
		const FAssetCatalogRefreshResult Result = RefreshAssetRegistry();
		if (!Result)
		{
			WindowMessage = Result.Errors.empty()
				? "Asset catalog refresh did not publish a complete result."
				: FormatAssetRegistryError(Result.Errors.front());
			return false;
		}
		const FAssetCatalogSnapshot Snapshot = CaptureAssetCatalogSnapshot();
		Audit.ReconcileAssetCatalog(Snapshot.Assets);
		ReconciledCatalogRevision = Snapshot.Revision;
		WindowMessage.clear();
		return true;
	}

	auto FAssetCompatibilityWindow::RunAudit() -> void
	{
		if (PendingMaintenancePlan || PreviewMaintenancePlan ||
			Audit.GetState() == EAssetCompatibilityAuditState::Running || !RefreshCatalog()) return;
		MaintenanceMessage.clear();
		SelectedPath = {};
		(void)Audit.RunCurrentProjectAudit();
	}

	auto FAssetCompatibilityWindow::PreviewCanonicalResave() -> void
	{
		if (!bAllowAssetWrites || PendingMaintenancePlan || Audit.GetState() != EAssetCompatibilityAuditState::Completed) return;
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
		return bAllowAssetWrites && PreviewMaintenancePlan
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
