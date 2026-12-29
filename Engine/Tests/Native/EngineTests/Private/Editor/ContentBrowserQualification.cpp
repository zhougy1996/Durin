#include "Editor/ContentBrowserQualification.h"
#include "MonaPublicationChecks.h"

#include "Panels/ContentBrowserPanel.h"
#include "Panels/RetainedBrowserGrid.h"
#include "Widgets/MonaWidgetRoot.h"
#include "Application/MonaApplication.h"
#include "Application/TextInputMethod.h"
#include "ApplicationCoreGlobals.h"
#include "CoreGlobals.h"
#include "Thumbnail/ThumbnailManager.h"
#include "Thumbnail/AssetThumbnailPool.h"
#include "AssetRegistry/Catalog.h"
#include <gtest/gtest.h>

namespace Durin::ContentBrowser::Private
{
	namespace
	{
		auto FindGrid(std::shared_ptr<MWidget> Widget) -> std::shared_ptr<MBrowserGrid>
		{
			for (; Widget; Widget = Widget->GetParent())
				if (auto Grid = std::dynamic_pointer_cast<MBrowserGrid>(Widget)) return Grid;
			return {};
		}

		enum class EHost { Closed, Mona };
	}

	auto CheckBrowserHosts(DContentBrowserDataSubsystem* Data,
		const std::filesystem::path& Root, int Files, void (*Settle)(FContentBrowserPanel&)) -> void
	{
		// Standalone roots otherwise recreate the platform font backend for every shaped label.
		ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
		struct FRestoreApplication
		{
			std::shared_ptr<FGenericApplication> Previous = GApp;
			bool Exit = GIsRequestingExit;
			~FRestoreApplication() { Mona::FMonaApplication::Shutdown(); GApp = std::move(Previous); GIsRequestingExit = Exit; }
		} Restore;
		Mona::FMonaApplication::Create();
		// Publish the fixture before the first refresh can change the catalog.
		{
			FContentBrowserPanel Bootstrap({.LastDirectory = (Root / "Mixed").generic_string()}, {}, {.DataSubsystem = Data});
			Bootstrap.Tick(0.f);
			Bootstrap.Execute(EBrowserCommand::Refresh);
			Data->Tick(0.f);
			Settle(Bootstrap);
		}
		auto& Pool = GetDefaultThumbnailManager().GetSharedPool();
		const auto Revision = GetAssetCatalogRevision();
		const auto Before = Pool.GetStats();
		// The second Mona pass creates a new controller, root and view with the
		// application font service still alive. Reopen below reuses the same view.
		struct FCase { EHost Host; const char* Name; };
		constexpr FCase Cases[] = {
			{EHost::Closed, "Closed"},
			{EHost::Mona, "Mona"}, {EHost::Mona, "MonaWarm"}
		};
		for (const auto& [Host, Name] : Cases)
		{
			const bool Retained = Host == EHost::Mona;
			SCOPED_TRACE(Name);
			FContentBrowserPanel Panel({.LastDirectory = (Root / "Mixed").generic_string()}, {}, {.DataSubsystem = Data});
			auto View = Retained ? Panel.CreateRetainedBrowser() : nullptr;
			FMonaWidgetRoot Surface;
			ASSERT_TRUE(Surface.SetSurface({1100, 800}, 1.f));
			if (Retained) ASSERT_TRUE(View && Surface.SetContent(View->Content()));
			std::weak_ptr<MBrowserGrid> Grid;
			auto RealizedLines = [](const MBrowserGrid& View) {
				const size_t Columns = View.GetNumItemsPerLine();
				return (View.GetRealizedRows().size() + Columns - 1) / Columns;
			};
			auto Frame = [&](std::string_view Phase, auto Action, bool Wait = false, bool Hidden = false) {
				const bool Visible = !Hidden && Host != EHost::Closed;
				SCOPED_TRACE(std::string(Phase));
				Action();
				if (Panel.IsTickable()) Panel.Tick(0.f);
				// Pick resolves pending measure and arrangement before building the paint list.
				auto Hit = View && Visible ? Surface.Pick({600, 300}) : nullptr;
				if (View) Surface.Update();
				const auto Stats = Pool.GetStats();
				if (Visible && View)
				{
					auto Current = FindGrid(std::move(Hit));
					Grid = Current;
					if (Current)
					{
						const auto Metrics = Current->GetScrollMetrics();
						EXPECT_LE(RealizedLines(*Current), size_t(std::ceil(Metrics.Viewport / Current->GetLineHeight())) + 2);
					}
				}
				if (!Visible)
				{
					if (auto Detached = Grid.lock())
					{
						EXPECT_FALSE(Detached->IsMounted());
					}
					EXPECT_EQ(Stats.Referencers, Before.Referencers);
					EXPECT_EQ(Stats.PinnedEntries, Before.PinnedEntries);
				}
				if (Wait) Settle(Panel);
			};
			auto Idle = [] {};
			Frame("open", Idle, true);
			Frame("published", Idle, true);
			Frame("warm", Idle, true);
			ASSERT_EQ(Panel.GetModel().GetItems().size(), Files + 3);
			if (Retained) ASSERT_FALSE(Grid.expired());
			if (Retained)
			{
				const auto Wide = Grid.lock()->GetNumItemsPerLine();
				Durin::Tests::CheckMonaUpdates(Surface, [&](int I) {
					const FVector2f Size{I % 2 ? 1100.f : 800.f, 800};
					EXPECT_TRUE(Surface.SetSurface(Size, 1));
					return Size;
				}, [&](int I) {
					auto Current = FindGrid(Surface.Pick({600, 300}));
					ASSERT_TRUE(Current);
					if (I % 2) EXPECT_EQ(Current->GetNumItemsPerLine(), Wide);
					else EXPECT_LT(Current->GetNumItemsPerLine(), Wide);
					EXPECT_EQ(Panel.GetModel().GetItems().size(), Files + 3);
				});
			}
			for (int I = 1; I <= 30; ++I)
				Frame("scroll", [&] {
					if (auto Current = Grid.lock())
						Current->SetScrollOffset(std::min(Current->GetScrollMetrics().MaxOffset() / 30, Current->GetLineHeight()) * I);
				});
			if (Retained) { ASSERT_TRUE(Grid.lock()); EXPECT_GT(Grid.lock()->GetOffset(), 0); }
			Frame("range", [&] { Panel.SelectItem(1, false, false); Panel.SelectItem(16, true, false); });
			EXPECT_EQ(Panel.GetSelection().Selected.size(), 16u);
			if (Retained)
			{
				View->FocusSearch();
				Surface.Update();
				auto Input = std::dynamic_pointer_cast<ITextInputMethodContext>(Surface.GetFocus());
				ASSERT_TRUE(Input);
				Input->SetMarkedText("zhong", {5});
				Input->SetMarkedText("中文", {2});
				Surface.Update();
				EXPECT_TRUE(Panel.GetModel().GetSearch().empty());
				Input->CancelComposition();
				EXPECT_TRUE(Panel.GetModel().GetSearch().empty());
				Input->CommitText("中文");
				EXPECT_EQ(Panel.GetModel().GetSearch(), "中文");
				ASSERT_TRUE(Surface.Dispatch({EMonaInput::KeyDown, {}, EKey::Z, 0, EKeyModFlags::Control}));
				EXPECT_TRUE(Panel.GetModel().GetSearch().empty());
			}
			Frame("search", [&] { Panel.SetSearch("Sample1"); }, true);
			Frame("results", Idle);
			EXPECT_EQ(Panel.GetModel().GetItems().size(), Files == 64 ? 11u : 1111u);
			Frame("clear", [&] { Panel.SetSearch(""); }, true);
			Frame("restored", Idle);
			Frame("refresh", [&] { Panel.Execute(EBrowserCommand::Refresh); });
			Frame("navigate", [&] { EXPECT_TRUE(Panel.NavigateToPhysical((Root / "ReadOnly").generic_string())); }, true);
			Frame("destination", Idle);
			ASSERT_EQ(Panel.GetModel().GetItems().size(), 1u);
			Frame("return", [&] { Panel.NavigateHistory(-1); }, true);
			ASSERT_EQ(Panel.GetModel().GetItems().size(), Files + 3);
			Frame("returned", Idle);
			int32 Columns = 0;
			if (Retained)
			{
				ASSERT_TRUE(Grid.lock());
				Columns = Grid.lock()->GetNumItemsPerLine();
			}
			for (int I = 0; I < 5; ++I)
			{
				Frame("close", [&] { if (View) EXPECT_TRUE(Surface.SetContent(nullptr)); }, false, true);
				Frame("hidden", Idle, false, true);
				Frame("reopen", [&] { if (View) EXPECT_TRUE(Surface.SetContent(View->Content())); });
				auto CheckColumns = [&] {
					if (!Retained) return;
					auto Current = Grid.lock();
					ASSERT_TRUE(Current);
					EXPECT_EQ(Current->GetNumItemsPerLine(), Columns);
				};
				CheckColumns();
				Frame("resumed", Idle);
				CheckColumns();
			}
			Frame("end", [&] { if (View) EXPECT_TRUE(Surface.SetContent(nullptr)); }, false, true);
			View.reset();
			EXPECT_TRUE(Grid.expired());
			EXPECT_EQ(GetAssetCatalogRevision(), Revision);
		}
	}
}
