#include "ProjectBrowser.h"
#include "Widgets/MListView.h"
#include "Application/MonaApplication.h"
#include "Dialogs/FileDialog.h"
#include "Widgets/MWindow.h"
#include "Window/GenericWindow.h"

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

	auto FProjectBrowser::Create(std::function<void(std::string)> OnOpen, std::string StartupError,
		std::function<void()> OnClose)
		-> std::shared_ptr<FProjectBrowser>
	{
		auto View = std::make_shared<FProjectBrowser>();
		View->OpenProject = std::move(OnOpen);
		View->Close = std::move(OnClose);
		const std::weak_ptr<FProjectBrowser> Weak = View;
		auto Header = std::make_shared<MHorizontalBox>();
		Header->AddChild(std::make_shared<MLabel>("Recent Projects", &FMonaStyles::Heading), FMonaBoxSize::Fill(),
			{.Vertical = EMonaAlign::Center});
		Header->AddChild(MNew<MButton>({.Caption = "Open Other Project...", .OnClick = [Weak] {
			Mona::FMonaApplication::Get().Defer([Weak] {
				if (auto V = Weak.lock(); V && V->IsMounted()) V->Browse();
			});
		}}));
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
		auto WithSelection = [Weak](auto Execute) {
			return [Weak, Execute] {
				if (auto V = Weak.lock(); V && !V->Selection.empty())
					Mona::FMonaApplication::Get().Defer([Weak, Execute, Path = V->Selection] {
						if (auto Owner = Weak.lock(); Owner && Owner->IsMounted()) std::invoke(Execute, *Owner, Path);
					});
			};
		};
		List->Activate = [Weak, Activate = WithSelection(&FProjectBrowser::OpenPath)] {
			if (auto V = Weak.lock(); V && V->Open->IsEnabled()) Activate();
		};
		List->SetOnMouseButtonDoubleClick([Weak, Activate = List->Activate](FMonaListItemId Item) {
			if (auto V = Weak.lock())
			{
				V->Select(Item);
				Activate();
			}
		});
		View->Empty = std::make_shared<MLabel>("No recent projects. Open a .dproject file to get started.");
		View->AddChild(View->Empty, {}, {.Padding = {16, 12, 16, 0}});
		View->AddChild(MTableView::Create(List), FMonaBoxSize::Fill(), {.Padding = {16, 0, 16, 0}});
		View->Message = std::make_shared<MEllipsisLabel>("");
		View->AddChild(View->Message, {}, {.Padding = {16, 6, 16, 6}});
		auto Actions = std::make_shared<MHorizontalBox>();
		View->Remove = MNew<MButton>({.Caption = "Remove from Recent", .OnClick = WithSelection(&FProjectBrowser::RemoveRecent)});
		View->Remove->SetToolTipText("Remove only the history entry. Keep the project files.");
		Actions->AddChild(View->Remove);
		Actions->AddChild(std::make_shared<MLabel>(""), FMonaBoxSize::Fill());
		if (View->Close)
			Actions->AddChild(MNew<MButton>({.Caption = "Back to Current Project", .OnClick = [Weak] {
				if (auto V = Weak.lock()) V->Close();
			}}), {}, {.Padding = {0, 0, 8, 0}});
		View->Open = MNew<MButton>({.Caption = "Open", .OnClick = List->Activate});
		View->Open->SetStyleRole(&FMonaStyles::Primary);
		Actions->AddChild(View->Open);
		View->AddChild(Actions, {}, {.Padding = {16, 0, 16, 16}});
		View->Load();
		return View;
	}

	auto FProjectBrowser::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		if (!Close || Event.GetAction() != EMonaAction::Back) return {};
		Close();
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

	auto FProjectBrowser::RemoveRecent(const std::string& Path) -> void
	{
		// Another editor may have updated the shared history since this window opened.
		auto Current = History;
		if (auto Loaded = Current.Load(); !Loaded) return SetError(Loaded.error().ToString());
		const auto Removed = Current.Remove(Path);
		Load();
		if (!Removed) SetError(Removed.error().ToString());
	}

	auto FProjectBrowser::Browse() -> void
	{
		auto Window = Mona::FMonaApplication::FindWidgetWindow(shared_from_this());
		if (!Window || !Window->GetNativeWindow()) return;
		FFileDialogRequest Request;
		Request.ParentWindowHandle = Window->GetNativeWindow()->GetOSNativeWindowHandle();
		Request.Title = "Open a Durin Project";
		Request.Filters = {{"Durin Project", "*.dproject"}};
		Request.InitialDirectory = FPaths::RootDir();
		const auto Result = OpenFileDialog(Request);
		if (!IsMounted()) return;
		if (Result.Status == EFileDialogStatus::Error) SetError(Result.ErrorMessage);
		if (Result.Status == EFileDialogStatus::Selected) OpenPath(Result.FilePath);
	}

	auto FProjectBrowser::OpenPath(std::string Path) -> void
	{
		if (Path.empty()) return;
		std::string Error;
		if (FProjectDescriptor{}.Load(Path, Error)) return OpenProject(NormalizeProjectFile(Path));
		Load(Path);
		SetError(std::move(Error));
	}
}
