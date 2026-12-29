#include "Editor/ContentBrowserQualification.h"
#include "MonaBaseline.h"

#include "Panels/ContentBrowserPanel.h"
#include "Panels/RetainedBrowserGrid.h"
#include "Widgets/MonaWidgetRoot.h"
#include "Rendering/MonaReview.h"
#include "Application/MonaApplication.h"
#include "ApplicationCoreGlobals.h"
#include "CoreGlobals.h"
#include "Thumbnail/ThumbnailManager.h"
#include "Thumbnail/AssetThumbnailPool.h"
#include "AssetRegistry/Catalog.h"
#include <gtest/gtest.h>
#if defined(_WIN32)
#include <Windows.h>
#include <Psapi.h>
#endif

namespace Durin::ContentBrowser::Private
{
	namespace
	{
		using FClock = std::chrono::steady_clock;
		auto Micros(FClock::time_point Start, FClock::time_point End) -> double
		{
			return std::chrono::duration<double, std::micro>(End - Start).count();
		}

		auto PrivateBytes() -> std::string
		{
#if defined(_WIN32)
			PROCESS_MEMORY_COUNTERS_EX Process{};
			if (K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&Process), sizeof(Process)))
				return std::to_string(Process.PrivateUsage);
#endif
			return {};
		}

		auto FindGrid(std::shared_ptr<MWidget> Widget) -> std::shared_ptr<MBrowserGrid>
		{
			for (; Widget; Widget = Widget->GetParent())
				if (auto Grid = std::dynamic_pointer_cast<MBrowserGrid>(Widget)) return Grid;
			return {};
		}

		enum class EHost { Closed, Mona };
	}

	auto CompareBrowserHosts(std::ostream& Out, DContentBrowserDataSubsystem* Data,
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
		// Publish the fixture before the first timed refresh can change the catalog.
		{
			FContentBrowserPanel Bootstrap({.LastDirectory = (Root / "Mixed").generic_string()}, {}, {.DataSubsystem = Data});
			Bootstrap.Tick(0.f);
			Bootstrap.Execute(EBrowserCommand::Refresh);
			Data->Tick(0.f);
			Settle(Bootstrap);
		}
		if (Out.tellp() == 0)
			Out << "files,host,phase,items,selected,action_us,update_us,layout_hit_us,paint_us,total_us,settle_us,private_bytes,"
				"rows,columns,scroll,height,queued,pinned,entries,gpu_textures,catalog,tree_revision,shapes,shape_us,glyph_misses,glyph_us\n";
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
			auto Frame = [&](std::string_view Phase, auto Action, bool Wait = false, bool Hidden = false) {
				const bool Visible = !Hidden && Host != EHost::Closed;
				Mona::Review::FTextProbe Text;
				const auto Start = FClock::now();
				Action();
				const auto Updated = FClock::now();
				if (Panel.IsTickable()) Panel.Tick(0.f);
				const auto Layout = FClock::now();
				// Pick resolves pending measure and arrangement before building the paint list.
				auto Hit = View && Visible ? Surface.Pick({600, 300}) : nullptr;
				const auto Paint = FClock::now();
				if (View) Surface.Update();
				const auto End = FClock::now();
				const auto Count = Panel.GetModel().GetItems().size();
				const auto Selected = Panel.GetSelection().Selected.size();
				const auto Tree = Panel.GetModel().GetDirectoryRevision();
				const auto Stats = Pool.GetStats();
				const auto Bytes = PrivateBytes();
				std::string Rows, Columns, Scroll, Height, Barrier;
				if (Visible && View)
				{
					auto Current = FindGrid(std::move(Hit));
					Grid = Current;
					if (Current)
					{
						const auto Metrics = Current->GetScrollMetrics();
						Rows = std::to_string(Current->GetRealizedRows().size());
						Columns = std::to_string(Current->GetColumns());
						Scroll = std::to_string(Metrics.Offset);
						Height = std::to_string(Metrics.Viewport);
						EXPECT_LE(Current->GetRealizedRows().size(), size_t(std::ceil(Metrics.Viewport / Current->GetLineHeight())) + 2);
					}
				}
				if (!Visible)
				{
					if (auto Detached = Grid.lock())
					{
						EXPECT_FALSE(Detached->IsMounted());
						Rows = std::to_string(Detached->GetRealizedRows().size());
					}
					EXPECT_EQ(Stats.Referencers, Before.Referencers);
					EXPECT_EQ(Stats.PinnedEntries, Before.PinnedEntries);
				}
				if (Wait)
				{
					const auto Begin = FClock::now();
					Settle(Panel);
					Barrier = std::to_string(Micros(Begin, FClock::now()));
				}
				Out << Files << ',' << Name << ',' << Phase << ',' << Count << ',' << Selected << ','
					<< Micros(Start, Updated) << ',' << Micros(Updated, Layout) << ',';
				if (View && Visible) Out << Micros(Layout, Paint);
				Out << ',' << Micros(Paint, End) << ','
					<< Micros(Start, End) << ',' << Barrier << ',' << Bytes << ',' << Rows << ',' << Columns << ','
					<< Scroll << ',' << Height << ',' << Stats.QueuedJobs << ',' << Stats.PinnedEntries << ','
					<< Stats.RetainedEntries << ',' << Stats.LiveGpuTextures << ',' << GetAssetCatalogRevision() << ',' << Tree << ','
					<< Text.Shapes << ',' << Text.ShapeSeconds * 1e6 << ',' << Text.GlyphMisses << ',' << Text.GlyphSeconds * 1e6 << '\n';
			};
			auto Idle = [] {};
			Frame("open", Idle, true);
			Frame("published", Idle, true);
			Frame("warm", Idle, true);
			for (int I = 0; I < 10; ++I) Frame("idle", Idle);
			ASSERT_EQ(Panel.GetModel().GetItems().size(), Files + 3);
			if (Retained) ASSERT_FALSE(Grid.expired());
			if (Retained)
			{
				const auto Wide = Grid.lock()->GetColumns();
				Durin::Tests::CaptureMonaBaseline(std::format("browser-{}-{}", Name, Files), Surface, [&](int I) {
					const FVector2f Size{I % 2 ? 1100.f : 800.f, 800};
					EXPECT_TRUE(Surface.SetSurface(Size, 1));
					return Size;
				}, [&](int I) {
					auto Current = FindGrid(Surface.Pick({600, 300}));
					ASSERT_TRUE(Current);
					if (I % 2) EXPECT_EQ(Current->GetColumns(), Wide);
					else EXPECT_LT(Current->GetColumns(), Wide);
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
			size_t Columns = 0;
			if (Retained)
			{
				ASSERT_TRUE(Grid.lock());
				Columns = Grid.lock()->GetColumns();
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
					EXPECT_EQ(Current->GetColumns(), Columns);
				};
				CheckColumns();
				Frame("resumed", Idle);
				CheckColumns();
			}
			Frame("end", [&] { if (View) EXPECT_TRUE(Surface.SetContent(nullptr)); }, false, true);
			View.reset();
			EXPECT_TRUE(Grid.expired());
			EXPECT_EQ(GetAssetCatalogRevision(), Revision);
			ASSERT_TRUE(Out.flush());
		}
	}
}
