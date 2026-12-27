#include "ProjectBrowser.h"

#include "Misc/Paths.h"
#include "Project/Project.h"
#include "ProjectDescriptor.h"
#include "Widgets/MControls.h"
#include "Widgets/MTableView.h"

namespace Durin::MainFrame
{
	namespace
	{
		class MProjectList final : public MListView
		{
		public:
			using MListView::MListView;
			std::function<void()> Activate;

			auto OnInput(const FMonaInput& Event) -> FMonaReply override
			{
				if (Event.Key == EKey::Space || Event.GetAction() != EMonaAction::Accept) return MListView::OnInput(Event);
				if (!Event.bRepeat) Activate();
				return {true};
			}
		};

		auto ProjectRow(const FRecentProjectInfo& Entry) -> std::shared_ptr<MWidget>
		{
			auto Row = std::make_shared<MTableRow>();
			auto Text = std::make_shared<MVerticalBox>();
			auto Title = std::make_shared<MHorizontalBox>();
			Title->AddChild(std::make_shared<MEllipsisLabel>(Entry.Name), FMonaBoxSize::Fill());
			if (Entry.Status != ERecentProjectStatus::Available)
				Title->AddChild(std::make_shared<MLabel>(Entry.Status == ERecentProjectStatus::Missing ? "Missing" : "Invalid",
					&FMonaStyles::Alert));
			Text->AddChild(Title);
			Text->AddChild(std::make_shared<MEllipsisLabel>(Entry.ProjectFile, &FMonaStyles::Status));
			Row->SetToolTipText(Entry.Error.empty() ? Entry.ProjectFile : Entry.ProjectFile + "\n" + Entry.Error);
			Row->SetContent(Text, {.Padding = {10, 4, 10, 4}, .Vertical = EMonaAlign::Center});
			return Row;
		}
	}

	auto FProjectBrowser::RecordCurrentProject() -> void
	{
		const auto* Project = GetCurrentProject();
		if (!Project || !Project->bRecordInteractiveHistory) return;
		auto History = MakeDefaultProjectHistory();
		if (auto Loaded = History.Load(); !Loaded) DURIN_WARN("{}", Loaded.error().ToString());
		else if (auto Saved = History.Record(Project->Name, Project->ProjectFile); !Saved)
			DURIN_WARN("{}", Saved.error().ToString());
	}

	auto FProjectBrowser::Create(bool CanReturn, std::string StartupError, FProjectHistory History)
		-> std::shared_ptr<FProjectBrowser>
	{
		auto View = std::make_shared<FProjectBrowser>(std::move(History));
		View->AllowClose = CanReturn;
		const std::weak_ptr<FProjectBrowser> Weak = View;
		auto Header = std::make_shared<MHorizontalBox>();
		Header->AddChild(std::make_shared<MLabel>("Recent Projects", &FMonaStyles::Heading), FMonaBoxSize::Fill(),
			{.Vertical = EMonaAlign::Center});
		Header->AddChild(MButton::Create("Open Other Project...", [Weak] {
			if (auto V = Weak.lock()) V->Queue(EAction::Browse);
		}));
		View->AddChild(Header, {}, {.Padding = {16, 16, 16, 8}});
		if (!StartupError.empty())
			View->AddChild(std::make_shared<MWrappedLabel>(StartupError, &FMonaStyles::ErrorText), {}, {.Padding = {16, 0, 16, 8}});

		auto List = std::make_shared<MProjectList>(56.f, FMonaListItemsSource::Create({}),
			[Weak](FMonaListItemId Id, std::shared_ptr<MWidget>) -> std::shared_ptr<MWidget> {
				auto V = Weak.lock();
				if (!V || !Id.Value || Id.Value > V->History.GetEntries().size()) return {};
				return ProjectRow(V->History.GetEntries()[Id.Value - 1]);
			});
		View->List = List;
		List->SetSelectionMode(EMonaSelectionMode::Single);
		List->SetOnSelectionChanged([Weak](const FMonaListSelectionModel& Selection, EMonaSelectInfo) {
			if (auto V = Weak.lock()) V->Select(Selection.GetSelectorItem().value_or(FMonaListItemId{}));
		});
		List->Activate = [Weak] {
			if (auto V = Weak.lock(); V && V->Open->IsEnabled()) V->Queue(EAction::Open);
		};
		List->SetOnMouseButtonDoubleClick([Weak](FMonaListItemId Item) {
			if (auto V = Weak.lock())
			{
				V->Select(Item);
				if (V->Open->IsEnabled()) V->Queue(EAction::Open);
			}
		});
		View->Empty = std::make_shared<MLabel>("No recent projects. Open a .dproject file to get started.");
		View->AddChild(View->Empty, {}, {.Padding = {16, 12, 16, 0}});
		View->AddChild(MTableView::Create(List), FMonaBoxSize::Fill(), {.Padding = {16, 0, 16, 0}});
		View->Message = std::make_shared<MEllipsisLabel>("");
		View->AddChild(View->Message, {}, {.Padding = {16, 6, 16, 6}});
		auto Actions = std::make_shared<MHorizontalBox>();
		View->Remove = MButton::Create("Remove from Recent", [Weak] {
			if (auto V = Weak.lock()) V->Queue(EAction::Remove);
		});
		View->Remove->SetToolTipText("Remove only the history entry. Keep the project files.");
		Actions->AddChild(View->Remove);
		Actions->AddChild(std::make_shared<MLabel>(""), FMonaBoxSize::Fill());
		if (CanReturn)
			Actions->AddChild(MButton::Create("Back to Current Project", [Weak] {
				if (auto V = Weak.lock()) V->Closing = true;
			}), {}, {.Padding = {0, 0, 8, 0}});
		View->Open = MButton::Create("Open", List->Activate);
		View->Open->SetStyleRole(&FMonaStyles::Primary);
		Actions->AddChild(View->Open);
		View->AddChild(Actions, {}, {.Padding = {16, 0, 16, 16}});
		View->Load();
		return View;
	}

	auto FProjectBrowser::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		if (!AllowClose || Event.GetAction() != EMonaAction::Back) return {};
		Closing = true;
		return {true};
	}

	auto FProjectBrowser::SetError(std::string Text) -> void
	{
		Message->SetToolTipText(Text);
		Message->SetText(std::move(Text));
	}

	auto FProjectBrowser::Select(FMonaListItemId Item) -> void
	{
		const auto& Entries = History.GetEntries();
		const auto* Entry = Item.Value && Item.Value <= Entries.size() ? &Entries[Item.Value - 1] : nullptr;
		Selection = Entry ? Entry->ProjectFile : "";
		Remove->SetEnabled(Entry != nullptr);
		Open->SetEnabled(Entry && Entry->Status == ERecentProjectStatus::Available);
		SetError(Entry && !Entry->Error.empty() ? Entry->Error : "Double-click a project or press Enter to open it.");
	}

	auto FProjectBrowser::Load(std::string Selected) -> void
	{
		auto Loaded = History.Load();
		const auto& Entries = History.GetEntries();
		std::vector<FMonaListItemId> Items;
		FMonaListItemId Target;
		for (const auto& Entry : Entries)
		{
			Items.push_back({Items.size() + 1});
			if (Entry.ProjectFile == Selected) Target = Items.back();
		}
		Empty->SetCollapsed(!Entries.empty());
		List->ClearSelection();
		List->RefreshItems(FMonaListItemsSource::Create(Items));
		List->RebuildList();
		if (!Target.Value && !Items.empty()) Target = Items.front();
		if (Target.Value) List->SetSelection(Target);
		Select(Target);
		if (!Loaded) SetError(Loaded.error().ToString());
	}

	auto FProjectBrowser::Queue(EAction Action) -> void
	{
		Pending = Action;
		PendingPath = Selection;
	}

	auto FProjectBrowser::Tick(void* Parent, const std::function<decltype(OpenFileDialog)>& Picker) -> std::optional<std::string>
	{
		if (Closing || Pending == EAction::None) return {};
		const auto Action = std::exchange(Pending, EAction::None);
		auto Path = std::exchange(PendingPath, {});
		if (Action == EAction::Remove)
		{
			// Another editor may have updated the shared history since this window opened.
			auto Current = History;
			if (auto Loaded = Current.Load(); !Loaded)
			{
				SetError(Loaded.error().ToString());
				return {};
			}
			const auto Removed = Current.Remove(Path);
			Load();
			if (!Removed) SetError(Removed.error().ToString());
			return {};
		}
		if (Action == EAction::Browse)
		{
			FFileDialogRequest Request;
			Request.ParentWindowHandle = Parent;
			Request.Title = "Open a Durin Project";
			Request.Filters = {{"Durin Project", "*.dproject"}};
			Request.InitialDirectory = FPaths::RootDir();
			const auto Result = Picker(Request);
			if (Result.Status == EFileDialogStatus::Error) SetError(Result.ErrorMessage);
			if (Result.Status != EFileDialogStatus::Selected) return {};
			Path = Result.FilePath;
		}
		if (Path.empty()) return {};
		std::string Error;
		if (FProjectDescriptor{}.Load(Path, Error)) return NormalizeProjectFile(Path);
		Load(Path);
		SetError(std::move(Error));
		return {};
	}
}
