#include "FLevelEditorToolkit.h"

#include "Actors/GameMode.h"
#include "DObject/Class.h"
#include "DObject/DObjectGlobals.h"
#include "EdMode.h"
#include "Editor/EditorEngine.h"
#include "EditorToolbar.h"
#include "Engine/LevelStreaming.h"
#include "Engine/World.h"
#include "Framework/WorkspaceDialogForm.h"
#include "Misc/StringHelper.h"
#include "Panels/SceneViewportPanel.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Widgets/MControls.h"
#include "Widgets/MSearchBox.h"
#include "Workspace/LevelEditorContext.h"
#include "WorldPartition/WorldPartition.h"

namespace Durin::LevelEditor
{
	namespace
	{
		struct FLevelChoiceDialog : FWorkspaceDialog
		{
			struct FRow
			{
				std::shared_ptr<MButton> Button;
				std::string Keywords;
			};

			std::vector<FRow> Rows;
			std::shared_ptr<MScrollBox> Scroll = std::make_shared<MScrollBox>();
			std::shared_ptr<MLabel> Count = std::make_shared<MLabel>("", &FMonaStyles::Caption);
			std::shared_ptr<MLabel> Empty = std::make_shared<MWrappedLabel>("No matches. Try another search.", &FMonaStyles::Caption);

			auto Filter(std::string_view Query) -> void
			{
				const auto Key = StringUtils::FoldAscii(Query);
				size_t Visible = 0;
				for (const auto& Row : Rows)
				{
					const bool Match = Row.Keywords.find(Key) != std::string::npos;
					Row.Button->SetCollapsed(!Match);
					if (Match) ++Visible;
				}
				Count->SetText(std::format("{} of {} shown", Visible, Rows.size()));
				Empty->SetCollapsed(Visible != 0);
				Scroll->ScrollBy(-Scroll->GetOffset());
			}

			auto Add(std::string Name, std::string Detail, bool Current, std::function<void()> Select) -> void
			{
				auto Content = std::make_shared<MHorizontalBox>();
				auto Text = std::make_shared<MVerticalBox>();
				Text->AddChild(std::make_shared<MEllipsisLabel>(Name));
				if (Detail == Name) Detail.clear();
				if (!Detail.empty())
					Text->AddChild(std::make_shared<MEllipsisLabel>(Detail, &FMonaStyles::Caption));
				Content->AddChild(Text, FMonaBoxSize::Fill(), {.Vertical = EMonaAlign::Center});
				if (Current)
				{
					Content->AddChild(std::make_shared<MEditorIcon>(EEditorIcon::Checked), {},
						{.Padding = {12, 0, 4, 0}, .Vertical = EMonaAlign::Center});
					Content->AddChild(std::make_shared<MLabel>("Current"), {}, {.Vertical = EMonaAlign::Center});
				}
				auto Button = MNew<MButton>({.OnClick = std::move(Select), .Content = Content, .Layout = {.Padding = {12, 6, 12, 6}}});
				Button->SetToolTipText(Detail.empty() ? Name : Name + "\n" + Detail);
				if (Current) Button->SetStyleRole(&FMonaStyles::Primary);
				Rows.push_back({Button, StringUtils::FoldAscii(Name + " " + Detail)});
			}

			static auto Build(const std::shared_ptr<FLevelChoiceDialog>& Dialog, std::string Hint, std::string Warning) -> void
			{
				auto Form = MWorkspaceDialogForm::Create(Dialog, 560.f, 360.f, MWorkspaceDialogForm::EKind::Search);
				const auto Weak = std::weak_ptr(Dialog);
				auto Search = MNew<MSearchBox>(MSearchBox::FArguments{}
					.SearchIcon(EditorIcon(EEditorIcon::Search)).ClearIcon(EditorIcon(EEditorIcon::Close))
					.HintText(Hint).OnTextChanged([Weak](std::string_view Query) {
						if (auto View = Weak.lock()) View->Filter(Query);
					}));
				Search->GetInput()->SetKeepDraftOnFocusLoss(true);
				Dialog->InitialFocus = Search->GetInput();
				Form->AddChild(Search, {}, {.Padding = {16, 0, 16, 10}});
				if (!Warning.empty())
				{
					auto Notice = std::make_shared<MEllipsisLabel>(Warning, &FMonaStyles::Alert);
					Notice->SetToolTipText(Warning);
					Form->AddChild(Notice, {}, {.Padding = {16, 0, 16, 6}});
				}
				auto List = std::make_shared<MVerticalBox>();
				for (const auto& Row : Dialog->Rows) List->AddChild(Row.Button, {}, {.Padding = {0, 0, 0, 4}});
				Dialog->Scroll->AddChild(List);
				Dialog->Scroll->AddChild(Dialog->Empty);
				Form->AddChild(Dialog->Scroll, FMonaBoxSize::Fill(), {.Padding = {16, 0, 16, 8}});
				Form->AddActions({}, Dialog->Count);
				Dialog->Filter({});
			}
		};
	}

	auto FLevelEditorToolkit::ShowChoices(EChoice Choice) -> void
	{
		if (!RequestDeactivate() || HasPendingOperation()) return;
		auto* World = Context->EditorHost->GetEditorWorld();
		if (!World) return;
		auto Dialog = std::make_shared<FLevelChoiceDialog>();
		ChoiceDialog = Dialog;
		std::string Hint, Warning;
		auto Add = [&](std::string Label, std::string Detail, bool Current, std::function<void()> Select) {
			Dialog->Add(std::move(Label), std::move(Detail), Current, [this, Weak = weak_from_this(), Source = std::weak_ptr(ChoiceDialog),
				Target = TWeakObjectPtr<DWorld>(World), Select = std::move(Select)] {
				auto Owner = Weak.lock();
				if (!Owner || !ChoiceDialog || ChoiceDialog->bCancelled || Source.lock() != ChoiceDialog) return;
				ChoiceDialog.reset();
				if (Target.Get() && Target.Get() == Context->EditorHost->GetEditorWorld()
					&& CanEditCurrentLevel() && !HasPendingOperation()) Select();
			});
		};
		if (Choice == EChoice::EditMode)
		{
			Dialog->Title = "Viewport Editing Mode";
			Hint = "Search editing modes";
			const auto Active = SceneViewportPanel->GetEditModeManager().GetActiveModeId();
			for (const auto* Mode : GetAssetEditorSubsystem()->GetAvailableModes(*this))
			{
				const auto& Info = Mode->GetModeInfo();
				Add(Info.DisplayName, Info.Id, Active == Info.Id, [this, Id = Info.Id] {
					if (!ActivateViewportEditMode(Id)) SetError("The editing mode is no longer available.");
				});
			}
		}
		else if (Choice == EChoice::GameMode)
		{
			Dialog->Title = "Root Map Game Mode";
			Hint = "Search game modes by name or class";
			auto Mode = [&](std::string Label, std::string Detail, DClass* Class, bool Current) {
				Add(std::move(Label), std::move(Detail), Current, [this, Class] {
					if (!SetRootGameMode(Class)) SetError("Could not change the root map's Game Mode.");
				});
			};
			bool Found = World->DefaultGameMode.IsNone();
			Mode("Inherit Project Default", "Use the game mode from Project Settings", nullptr, Found);
			for (auto* Class : GetDerivedClasses(AGameMode::StaticClass(), true))
			{
				if (!CanConstructObjectOfClass(Class, AGameMode::StaticClass())) continue;
				const auto Name = Class->GetQualifiedName();
				Found |= Name == World->DefaultGameMode;
				const auto& DisplayName = Class->GetDisplayName();
				Mode(DisplayName.empty() ? Name.ToString() : DisplayName, Name.ToString(), Class, Name == World->DefaultGameMode);
			}
			if (!Found) Warning = "Current game mode unavailable: " + World->DefaultGameMode.ToString();
		}
		else
		{
			Dialog->Title = "Edit Level";
			Hint = "Search levels by name or asset path";
			auto Level = [&](std::string Label, DLevelStreaming* Entry, bool Current) {
				const auto Detail = Entry ? Entry->GetWorldAsset().ToSoftObjectPath().ToString() : "Root map";
				Add(std::move(Label), Detail, Current, [this, Target = TWeakObjectPtr<DLevelStreaming>(Entry), Persistent = !Entry] {
					if (!Persistent && !Target.Get())
					{
						SetError("This level is no longer available.");
						return;
					}
					std::string Error;
					if (Context->EditorHost->MakeLevelCurrent(Target.Get(), Error)) ActivateCurrentLevel();
					else SetError(std::move(Error));
				});
			};
			Level("Persistent Level", nullptr, World->GetCurrentLevel() == World->GetPersistentLevel());
			for (const auto& Entry : World->GetStreamingLevels())
				if (Entry && !Cast<DWorldPartitionCell>(Entry.Get()))
					Level(Entry->GetName(), Entry.Get(), Entry->GetLoadedLevel() == World->GetCurrentLevel());
		}
		FLevelChoiceDialog::Build(Dialog, std::move(Hint), std::move(Warning));
	}
}
