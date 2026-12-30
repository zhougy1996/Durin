#include "ProjectBrowser.h"
#include "EditorToolbar.h"
#include "MainFrameButtons.h"
#include "Misc/StringHelper.h"
#include "Widgets/MSearchBox.h"
#include "Framework/Application/SlateApplication.h"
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
		class MProjectList final : public MListView<FMonaListItemId>
		{
		public:
			std::function<void()> Activate;

			auto OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply override
			{
				if (Event.Key == EKey::Space || Event.GetAction() != EMonaAction::Accept) return MListViewBase::OnKeyDown(Geometry, Event);
				if (!Event.bRepeat) Activate();
				return FMonaReply::Handled();
			}
		};

		auto ProjectRow(const FRecentProjectInfo& Entry) -> std::shared_ptr<MWidget>
		{
			auto Row = MNew<MTableRow>({});
			auto Content = MNew<MHorizontalBox>({});
			const bool Available = Entry.Status == ERecentProjectStatus::Available;
			auto Icon = MNew<MEditorIcon>({.Icon = Available ? EEditorIcon::Folder : EEditorIcon::Warning});
			if (!Available) Icon->SetStyleRole(&FMonaStyles::Alert);
			Content->AddSlot({.Content = Icon, .Layout = {.Padding = {2, 0, 12, 0}, .Vertical = EMonaAlign::Center}});
			auto Text = MNew<MVerticalBox>({});
			auto Title = MNew<MHorizontalBox>({});
			Title->AddSlot({.Content = MNew<MEllipsisLabel>({.Text = Entry.Name, .Role = &FMonaStyles::Heading}), .Placement = FMonaBoxSize::Fill()});
			if (!Available)
				Title->AddSlot({.Content = MNew<MLabel>({.Text = Entry.Status == ERecentProjectStatus::Missing ? "Missing" : "Invalid",
					.Role = &FMonaStyles::Alert})});
			Text->AddSlot({.Content = Title});
			auto Path = MNew<MEllipsisLabel>({.Text = Entry.ProjectFile, .Role = &FMonaStyles::Caption});
			Path->SetMiddleEllipsis(true, '/');
			Text->AddSlot({.Content = Path});
			Content->AddSlot({.Content = Text, .Placement = FMonaBoxSize::Fill(), .Layout = {.Vertical = EMonaAlign::Center}});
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
		auto Header = MNew<MHorizontalBox>({});
		Header->AddSlot({.Content = MNew<MLabel>({.Text = "Recent Projects", .Role = &FMonaStyles::Heading}),
			.Layout = {.Vertical = EMonaAlign::Center}});
		View->Count = MNew<MLabel>({.Text = "", .Role = &FMonaStyles::Caption});
		Header->AddSlot({.Content = View->Count, .Layout = {.Padding = {4, 0, 16, 0}, .Vertical = EMonaAlign::Center}});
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
		Header->AddSlot({.Content = SearchBox, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {0, 0, 12, 0}}});
		Header->AddSlot({.Content = MakeActionButton(EEditorIcon::DirectoryOpen, "Browse...", [Weak] {
			Mona::FSlateApplication::Get().Defer([Weak] {
				if (auto V = Weak.lock(); V && V->IsMounted()) V->Browse();
			});
		})});
		View->AddSlot({.Content = Header, .Layout = {.Padding = {20, 18, 20, 14}}});
		if (!StartupError.empty())
			View->AddSlot({.Content = MNew<MWrappedLabel>({.Text = StartupError, .Role = &FMonaStyles::ErrorText}), .Layout = {.Padding = {20, 0, 20, 8}}});

		auto List = MNew<MProjectList>({.ItemHeight = 64.f, .OnGenerateRow =
			[Weak](FMonaListItemId Id, const std::shared_ptr<MTableViewBase>&) -> std::shared_ptr<MWidget> {
				auto V = Weak.lock();
				if (!V || !Id.Value || Id.Value > V->History.GetEntries().size()) return {};
				return ProjectRow(V->History.GetEntries()[Id.Value - 1]);
			}});
		View->List = List;
		List->SetSelectionMode(EMonaSelectionMode::Single);
		List->SetOnSelectionChanged([Weak](FMonaListItemId Item, EMonaSelectInfo) {
			if (auto V = Weak.lock()) V->Select(Item);
		});
		auto WithSelection = [Weak](auto Execute) {
			return [Weak, Execute] {
				if (auto V = Weak.lock(); V && !V->Selection.empty())
					Mona::FSlateApplication::Get().Defer([Weak, Execute, Path = V->Selection] {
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
		auto Empty = MNew<MVerticalBox>({});
		View->Empty = Empty;
		View->EmptyTitle = MNew<MLabel>({.Text = "", .Role = &FMonaStyles::Heading});
		View->EmptyHint = MNew<MLabel>({.Text = "", .Role = &FMonaStyles::Caption});
		Empty->AddSlot({.Content = View->EmptyTitle, .Layout = {.Horizontal = EMonaAlign::Center}});
		Empty->AddSlot({.Content = View->EmptyHint, .Layout = {.Horizontal = EMonaAlign::Center}});
		auto Results = MNew<MOverlay>({});
		Results->AddSlot({.Content = MNew<MTableView>({.Body = List})});
		Results->AddSlot({.Content = Empty, .Placement = 1, .Layout = {.Horizontal = EMonaAlign::Center, .Vertical = EMonaAlign::Center}});
		auto Panel = MNew<MBorder>({});
		Panel->SetContent(Results);
		View->AddSlot({.Content = Panel, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {20, 0, 20, 0}}});
		View->Message = MNew<MEllipsisLabel>({.Text = ""});
		View->AddSlot({.Content = View->Message, .Layout = {.Padding = {20, 6, 20, 6}}});
		auto Actions = MNew<MEditorStrip>({.Role = &FMonaStyles::MenuBar});
		View->Remove = MakeActionButton(EEditorIcon::Close, "Remove from Recent", WithSelection(&FProjectBrowser::RemoveRecent));
		View->Remove->SetToolTipText("Remove only the history entry. Keep the project files.");
		View->Remove->SetStyleRole(&FMonaStyles::Tool);
		Actions->AddSlot({.Content = View->Remove, .Layout = {.Padding = {10, 10, 0, 10}, .Vertical = EMonaAlign::Center}});
		Actions->AddSlot({.Content = MNew<MLabel>({.Text = ""}), .Placement = FMonaBoxSize::Fill()});
		if (View->Close)
		{
			auto Back = MakeActionButton(EEditorIcon::Back, "Back", [Weak] {
				if (auto V = Weak.lock()) V->Close();
			});
			Back->SetToolTipText("Return to the current project (Esc)");
			Actions->AddSlot({.Content = Back, .Layout = {.Padding = {0, 10, 10, 10}}});
		}
		View->Open = MakeActionButton(EEditorIcon::Forward, "Open Project", List->Activate);
		View->Open->SetStyleRole(&FMonaStyles::Primary);
		Actions->AddSlot({.Content = View->Open, .Layout = {.Padding = {0, 10, 20, 10}}});
		View->AddSlot({.Content = Actions});
		View->Load();
		return View;
	}

	auto FProjectBrowser::OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply
	{
		if (!Close || Event.GetAction() != EMonaAction::Back) return FMonaReply::Unhandled();
		Close();
		return FMonaReply::Handled();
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
		List->SetItemsSource(FMonaListItemsSource::Create(Items));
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
		auto Window = Mona::FSlateApplication::FindWidgetWindow(shared_from_this());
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
