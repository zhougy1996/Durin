#include "ProjectBrowser.h"
#include "EditorToolbar.h"
#include "Misc/StringHelper.h"
#include "Widgets/MSearchBox.h"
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

		auto ProjectButton(EEditorIcon Icon, const char* Caption, std::function<void()> OnClick) -> std::shared_ptr<MButton>
		{
			auto Content = std::make_shared<MHorizontalBox>();
			Content->AddChild(std::make_shared<MEditorIcon>(Icon), {},
				{.Padding = {0, 0, 6, 0}, .Vertical = EMonaAlign::Center});
			Content->AddChild(std::make_shared<MLabel>(Caption), {}, {.Vertical = EMonaAlign::Center});
			auto Button = MNew<MButton>({.OnClick = std::move(OnClick), .Content = Content,
				.Layout = {.Padding = {12, 5, 12, 5}, .Horizontal = EMonaAlign::Center, .Vertical = EMonaAlign::Center}});
			Button->SetName(Caption);
			return Button;
		}

		auto ProjectRow(const FRecentProjectInfo& Entry) -> std::shared_ptr<MWidget>
		{
			auto Row = std::make_shared<MTableRow>();
			auto Content = std::make_shared<MHorizontalBox>();
			const bool Available = Entry.Status == ERecentProjectStatus::Available;
			auto Icon = std::make_shared<MEditorIcon>(Available ? EEditorIcon::Folder : EEditorIcon::Warning);
			if (!Available) Icon->SetStyleRole(&FMonaStyles::Alert);
			Content->AddChild(Icon, {}, {.Padding = {2, 0, 12, 0}, .Vertical = EMonaAlign::Center});
			auto Text = std::make_shared<MVerticalBox>();
			auto Title = std::make_shared<MHorizontalBox>();
			Title->AddChild(std::make_shared<MEllipsisLabel>(Entry.Name, &FMonaStyles::Heading), FMonaBoxSize::Fill());
			if (!Available)
				Title->AddChild(std::make_shared<MLabel>(Entry.Status == ERecentProjectStatus::Missing ? "Missing" : "Invalid",
					&FMonaStyles::Alert));
			Text->AddChild(Title);
			auto Path = std::make_shared<MEllipsisLabel>(Entry.ProjectFile, &FMonaStyles::Caption);
			Path->SetMiddleEllipsis(true, '/');
			Text->AddChild(Path);
			Content->AddChild(Text, FMonaBoxSize::Fill(), {.Vertical = EMonaAlign::Center});
			Row->SetToolTipText(Entry.Error.empty() ? Entry.ProjectFile : Entry.ProjectFile + "\n" + Entry.Error);
			Row->SetContent(Content, {.Padding = {12, 4, 12, 4}});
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
		Header->AddChild(std::make_shared<MLabel>("Recent Projects", &FMonaStyles::Heading), {},
			{.Vertical = EMonaAlign::Center});
		View->Count = std::make_shared<MLabel>("", &FMonaStyles::Caption);
		Header->AddChild(View->Count, {}, {.Padding = {4, 0, 16, 0}, .Vertical = EMonaAlign::Center});
		auto SearchBox = MNew<MSearchBox>(MSearchBox::FArguments{}
			.SearchIcon(EditorIcon(EEditorIcon::Search))
			.ClearIcon(EditorIcon(EEditorIcon::Close))
			.HintText("Search by name or path")
			.OnTextChanged([Weak](std::string_view) {
				if (auto V = Weak.lock()) V->Filter(V->Selection);
			})
			.OnEditFinished([Weak] {
				if (auto V = Weak.lock()) V->FocusList();
			}));
		View->Search = SearchBox->GetInput();
		View->Search->SetName("Search recent projects");
		View->Search->SetKeepDraftOnFocusLoss(true);
		Header->AddChild(SearchBox, FMonaBoxSize::Fill(), {.Padding = {0, 0, 12, 0}});
		Header->AddChild(ProjectButton(EEditorIcon::DirectoryOpen, "Browse...", [Weak] {
			Mona::FMonaApplication::Get().Defer([Weak] {
				if (auto V = Weak.lock(); V && V->IsMounted()) V->Browse();
			});
		}));
		View->AddChild(Header, {}, {.Padding = {20, 18, 20, 14}});
		if (!StartupError.empty())
			View->AddChild(std::make_shared<MWrappedLabel>(StartupError, &FMonaStyles::ErrorText), {}, {.Padding = {20, 0, 20, 8}});

		auto List = MNew<MProjectList>(64.f, {.OnGenerateRow =
			[Weak](FMonaListItemId Id, std::shared_ptr<MWidget>) -> std::shared_ptr<MWidget> {
				auto V = Weak.lock();
				if (!V || !Id.Value || Id.Value > V->History.GetEntries().size()) return {};
				return ProjectRow(V->History.GetEntries()[Id.Value - 1]);
			}});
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
		auto Empty = std::make_shared<MVerticalBox>();
		View->Empty = Empty;
		View->EmptyTitle = std::make_shared<MLabel>("", &FMonaStyles::Heading);
		View->EmptyHint = std::make_shared<MLabel>("", &FMonaStyles::Caption);
		Empty->AddChild(View->EmptyTitle, {}, {.Horizontal = EMonaAlign::Center});
		Empty->AddChild(View->EmptyHint, {}, {.Horizontal = EMonaAlign::Center});
		auto Results = std::make_shared<MOverlay>();
		Results->AddChild(MNew<MTableView>({.Body = List}));
		Results->AddChild(Empty, 1, {.Horizontal = EMonaAlign::Center, .Vertical = EMonaAlign::Center});
		auto Panel = std::make_shared<MBorder>();
		Panel->SetContent(Results);
		View->AddChild(Panel, FMonaBoxSize::Fill(), {.Padding = {20, 0, 20, 0}});
		View->Message = std::make_shared<MEllipsisLabel>("");
		View->AddChild(View->Message, {}, {.Padding = {20, 6, 20, 6}});
		auto Actions = std::make_shared<MEditorStrip>(&FMonaStyles::MenuBar);
		View->Remove = ProjectButton(EEditorIcon::Close, "Remove from Recent", WithSelection(&FProjectBrowser::RemoveRecent));
		View->Remove->SetToolTipText("Remove only the history entry. Keep the project files.");
		View->Remove->SetStyleRole(&FMonaStyles::Tool);
		Actions->AddChild(View->Remove, {}, {.Padding = {10, 10, 0, 10}, .Vertical = EMonaAlign::Center});
		Actions->AddChild(std::make_shared<MLabel>(""), FMonaBoxSize::Fill());
		if (View->Close)
		{
			auto Back = ProjectButton(EEditorIcon::Back, "Back", [Weak] {
				if (auto V = Weak.lock()) V->Close();
			});
			Back->SetToolTipText("Return to the current project (Esc)");
			Actions->AddChild(Back, {}, {.Padding = {0, 10, 10, 10}});
		}
		View->Open = ProjectButton(EEditorIcon::Forward, "Open Project", List->Activate);
		View->Open->SetStyleRole(&FMonaStyles::Primary);
		Actions->AddChild(View->Open, {}, {.Padding = {0, 10, 20, 10}});
		View->AddChild(Actions);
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
		Message->SetStyleRole(&FMonaStyles::ErrorText);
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
		if (Entry && !Entry->Error.empty()) return SetError(Entry->Error);
		Message->SetStyleRole(&FMonaStyles::Caption);
		Message->SetToolTipText("");
		Message->SetText(Entry ? "Double-click a project or press Enter in the list to open it." : "");
	}

	auto FProjectBrowser::Load(std::string Selected) -> void
	{
		auto Loaded = History.Load();
		Filter(Selected);
		if (!Loaded) SetError(Loaded.error().ToString());
	}

	auto FProjectBrowser::Filter(std::string_view Selected) -> void
	{
		const auto Query = Search->GetCurrentText();
		const auto& Entries = History.GetEntries();
		std::vector<FMonaListItemId> Items;
		FMonaListItemId Target;
		for (size_t Index = 0; Index < Entries.size(); ++Index)
		{
			const auto& Entry = Entries[Index];
			if (!StringUtils::ContainsInsensitive(Entry.Name, Query) &&
				!StringUtils::ContainsInsensitive(Entry.ProjectFile, Query)) continue;
			Items.push_back({Index + 1});
			if (Entry.ProjectFile == Selected) Target = Items.back();
		}
		Count->SetText(std::format("({})", Items.size()));
		Empty->SetCollapsed(!Items.empty());
		EmptyTitle->SetText(Entries.empty() ? "No recent projects" : "No matching projects");
		EmptyHint->SetText(Entries.empty() ? "Choose Browse to open a .dproject file." : "Try another name or path, or clear the search.");
		List->ClearSelection();
		List->RefreshItems(FMonaListItemsSource::Create(Items));
		List->RebuildList();
		if (!Target.Value && !Items.empty()) Target = Items.front();
		if (Target.Value)
		{
			List->SetSelection(Target);
			List->RequestScrollIntoView(Target);
		}
		else Select({});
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
