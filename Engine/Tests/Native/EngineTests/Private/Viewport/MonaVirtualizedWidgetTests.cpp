#include "Application/MonaApplication.h"
#include "ApplicationCoreGlobals.h"
#include "CoreGlobals.h"
#include "Widgets/MControls.h"
#include "Widgets/MTableView.h"
#include "Widgets/MTreeExpander.h"
#include "Widgets/MTreeView.h"
#include "Widgets/MonaWidgetRoot.h"

#include <gtest/gtest.h>

namespace
{
	using namespace Durin;

	struct FRowCounts
	{
		int Created = 0;
		int Reused = 0;
		int Released = 0;
	};

	class MLifecycleRow final : public MTableRow
	{
	public:
		explicit MLifecycleRow(FRowCounts& InCounts) : Counts(InCounts) { ++Counts.Created; }

		auto Build(bool Tree) -> void
		{
			auto Box = std::make_shared<MHorizontalBox>();
			if (Tree) Box->AddChild(std::make_shared<MTreeExpander>());
			Box->AddChild(std::make_shared<MLabel>("+"));
			Box->AddChild(Name, FMonaBoxSize::Fill());
			Box->AddChild(std::make_shared<MLabel>("Item"));
			SetContent(Box);
		}

		auto Bind(FMonaListItemId Item) -> void { Name->SetText(std::format("Row {:04}", Item.Value)); }
		auto ResetRow() -> void override { ++Counts.Released; }

	private:
		FRowCounts& Counts;
		std::shared_ptr<MLabel> Name = std::make_shared<MLabel>("");
	};

	TEST(MonaVirtualizedWidgetTests, MeasuredRowsKeepHeightsByIdentityAndRespectExactEdges)
	{
		const FMonaListItemId Items[] = {{1}, {2}, {3}, {4}};
		auto List = std::make_shared<MListView>(20.f, FMonaListItemsSource::Create(Items),
			[](FMonaListItemId Id, std::shared_ptr<MWidget>) {
				auto Box = std::make_shared<MSizeBox>();
				Box->SetContent(std::make_shared<MLeafWidget>());
				Box->SetConstraints({}, {.Override = Id.Value == 2 ? 60.f : 10.f});
				return Box;
			});
		List->EnableMeasuredRows();
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({300, 80}, 1) && Root.SetContent(List));
		Root.Update();
		EXPECT_FLOAT_EQ(List->GetContentHeight(), 120.f);
		EXPECT_EQ(List->GetRealizedRows().size(), 2u);
		EXPECT_EQ(List->GetLineAtOffset(79), 1);
		EXPECT_EQ(List->GetLineAtOffset(80), 2);
		const FMonaListItemId Reordered[] = {{2}, {4}, {1}};
		ASSERT_TRUE(List->RefreshItems(FMonaListItemsSource::Create(Reordered)));
		EXPECT_FLOAT_EQ(List->GetLineOffset(1), 60.f);
		ASSERT_TRUE(List->RequestScrollIntoView({1}));
		Root.Update();
		EXPECT_FLOAT_EQ(List->GetOffset(), 20.f);
		EXPECT_TRUE(List->GetVisibleRow(FMonaListItemId{1}));
	}

	TEST(MonaVirtualizedWidgetTests, RestoresViewportAcrossRefreshes)
	{
		const char* Path = std::getenv("DURIN_MONA_LIFECYCLE");
		std::ofstream Out;
		if (Path)
		{
			Out.open(Path, std::ios::out | std::ios::noreplace);
			ASSERT_TRUE(Out);
			Out << "view,run,action,sample,total_us,created,reused,released,mounted\n";
		}
		ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
		struct FRestoreApplication
		{
			std::shared_ptr<FGenericApplication> Previous = GApp;
			bool Exit = GIsRequestingExit;
			~FRestoreApplication()
			{
				Mona::FMonaApplication::Shutdown();
				GApp = std::move(Previous);
				GIsRequestingExit = Exit;
			}
		} Restore;
		Mona::FMonaApplication::Create();

		std::vector<FMonaListItemId> Items;
		std::vector<FMonaTreeItemsSource::FItem> Nodes;
		for (uint64 Id = 1; Id <= 1000; ++Id)
		{
			Items.push_back({Id});
			Nodes.push_back({{Id}, {Id == 1 ? 0 : 1 + (Id - 2) / 4}});
		}
		const auto All = FMonaListItemsSource::Create(Items);
		const auto One = FMonaListItemsSource::Create(std::span(Items).first(1));
		const auto Forest = FMonaTreeItemsSource::Create(Nodes);
		const auto Single = FMonaTreeItemsSource::Create(std::span(Nodes).first(1));
		const std::vector<FMonaListItemId> Branches(Items.begin(), Items.begin() + 250);
		for (int Run = 1; Run <= (Path ? 3 : 1); ++Run)
		for (bool IsTree : {Run == 2, Run != 2})
		{
			const auto* View = IsTree ? "tree" : "list";
			SCOPED_TRACE(View);
			FRowCounts Counts;
			auto Generate = [&](FMonaListItemId Id, std::shared_ptr<MWidget> Recycled) {
				auto Row = std::static_pointer_cast<MLifecycleRow>(Recycled);
				if (Row) ++Counts.Reused;
				else
				{
					Row = std::make_shared<MLifecycleRow>(Counts);
					Row->Build(IsTree);
				}
				Row->Bind(Id);
				return Row;
			};
			auto Tree = IsTree ? std::make_shared<MTreeView>(28.f, Forest, Generate) : nullptr;
			std::shared_ptr<MListView> List = Tree ? Tree : std::make_shared<MListView>(28.f, All, Generate);
			ASSERT_TRUE(List->SetSelectionMode(EMonaSelectionMode::Single));
			FMonaWidgetRoot Root;
			ASSERT_TRUE(Root.SetSurface({480, 560}, 1));
			ASSERT_TRUE(Root.SetContent(MTableView::Create(List)));
			if (Tree) ASSERT_TRUE(Tree->RequestTreeRefresh(Forest, Branches));
			Root.Update();
			ASSERT_EQ(List->GetRealizedRows().size(), 20u);

			for (int Sample = Path ? -8 : 0; Sample < (Path ? 40 : 2); ++Sample)
			{
				auto Step = [&](const char* Action, size_t Expected, auto Apply) {
					Counts = {};
					const auto Start = std::chrono::steady_clock::now();
					const bool Accepted = Apply();
					Root.Update();
					const auto Elapsed = std::chrono::steady_clock::now() - Start;
					EXPECT_TRUE(Accepted) << Action;
					const auto Mounted = List->GetRealizedRows().size();
					EXPECT_EQ(Mounted, Expected) << Action;
					if (Path && Sample >= 0)
						Out << View << ',' << Run << ',' << Action << ',' << Sample << ','
							<< std::chrono::duration<double, std::micro>(Elapsed).count() << ','
							<< Counts.Created << ',' << Counts.Reused << ',' << Counts.Released << ',' << Mounted << '\n';
				};
				const auto* Snapshot = Root.GetSnapshot().get();
				Step("idle", 20, [] { return true; });
				EXPECT_EQ(Snapshot, Root.GetSnapshot().get());
				Step("paint", 20, [&] { return List->SetSelection({1}); });
				Step("scroll", 20, [&] { return List->SetScrollOffset(5 * 28.f); });
				Step("back", 20, [&] { return List->SetScrollOffset(0); });
				Step("narrow", 1, [&] { return Tree ? Tree->RequestTreeRefresh(Single) : List->RefreshItems(One); });
				Step("restore", 20, [&] { return Tree ? Tree->RequestTreeRefresh(Forest, Branches) : List->RefreshItems(All); });
				if (Tree)
				{
					Step("collapse", 1, [&] { return Tree->RequestTreeRefresh(Forest, std::vector<FMonaListItemId>{}); });
					Step("expand", 20, [&] { return Tree->RequestTreeRefresh(Forest, Branches); });
				}
				EXPECT_EQ(List->GetItemsSource()->GetItems().size(), Items.size());
				EXPECT_TRUE(List->GetSelection().IsSelected({1}));
				List->ClearSelection();
				Root.Update();
			}
		}
		if (Path) EXPECT_TRUE(Out.flush());
	}
}
