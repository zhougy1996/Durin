#pragma once

#include "CoreMinimal.h"
#include "Rendering/MonaElementBatcher.h"
#include "Widgets/MonaWidgetRoot.h"
#include "gtest/gtest.h"

namespace Durin::Tests
{
	inline auto CompareMonaPublication(const FMonaWindowElementList& Incremental, const FMonaWindowElementList& Reference) -> void
	{
		ASSERT_EQ(Incremental.size(), Reference.size());
		for (size_t I = 0; I < Reference.size(); ++I)
		{
			SCOPED_TRACE(I);
			const auto& A = Incremental[I];
			const auto& B = Reference[I];
			EXPECT_EQ(A.Bounds, B.Bounds);
			EXPECT_EQ(A.Clip, B.Clip);
			EXPECT_EQ(A.Color, B.Color);
			EXPECT_EQ(A.Shape, B.Shape);
			ASSERT_EQ(bool(A.Text), bool(B.Text));
			if (A.Text)
			{
				EXPECT_EQ(A.Text->Size, B.Text->Size);
				ASSERT_EQ(A.Text->Glyphs.size(), B.Text->Glyphs.size());
				for (size_t J = 0; J < A.Text->Glyphs.size(); ++J)
					EXPECT_EQ(A.Text->Glyphs[J].Bounds, B.Text->Glyphs[J].Bounds);
			}
		}
	}

	// One serial test process per output file. Keep correctness checks outside timed regions.
	inline auto CaptureMonaBaseline(std::string_view Case, FMonaWidgetRoot& Root,
		auto Step, auto Check, float Scale = 1.f) -> void
	{
		const char* Path = std::getenv("DURIN_MONA_BASELINE");
		if (!Path || !*Path) return;
		std::ofstream Out(Path, std::ios::app | std::ios::ate);
		ASSERT_TRUE(Out);
		if (Out.tellp() == 0)
			Out << "case,run,sample,mode,action_us,tick_us,layout_hit_us,update_us,batch_us,total_us,cache_bytes,elements\n";
		using Clock = std::chrono::steady_clock;
		auto Us = [](auto A, auto B) { return std::chrono::duration<double, std::micro>(B - A).count(); };
		Mona::FMonaElementBatcher Batcher;
		for (int Run = 0; Run < 3; ++Run)
		{
			for (bool Full : {Run == 1, Run != 1})
			{
				for (int I = -8; I < 40; ++I)
				{
					const auto Start = Clock::now();
					const auto Size = Step(I + 8);
					const auto Tick = Clock::now();
					Root.TickWidgets();
					const auto Layout = Clock::now();
					if (Full) Root.RequestFullRebuild();
					Root.Pick({1, 1});
					const auto Update = Clock::now();
					const auto Frame = Root.Update();
					const auto Batch = Clock::now();
					const auto Packet = Full ? Mona::FMonaElementBatcher::AddElements(*Frame, Size, Size * Scale)
						: Batcher.AddCachedElements(Frame, Size, Size * Scale, &Root);
					const auto End = Clock::now();
					ASSERT_FALSE(Frame->empty());
					ASSERT_NO_FATAL_FAILURE(Check(I + 8));
					if (!Full && I == 39)
					{
						const auto Focus = Root.GetFocus();
						const auto Capture = Root.GetCapture();
						const auto Popup = Root.GetPopupLayer();
						Root.RequestFullRebuild();
						const auto Reference = Root.Update();
						EXPECT_EQ(Focus, Root.GetFocus());
						EXPECT_EQ(Capture, Root.GetCapture());
						ASSERT_NO_FATAL_FAILURE(Check(I + 8));
						ASSERT_NO_FATAL_FAILURE(CompareMonaPublication(*Frame, *Reference));
						const auto Rebuilt = Root.GetPopupLayer();
						EXPECT_EQ(Popup.Bounds, Rebuilt.Bounds);
						ASSERT_EQ(bool(Popup.Elements), bool(Rebuilt.Elements));
						if (Popup.Elements) ASSERT_NO_FATAL_FAILURE(CompareMonaPublication(*Popup.Elements, *Rebuilt.Elements));
					}
					if (I >= 0)
						Out << Case << ',' << Run << ',' << I << ',' << (Full ? "full" : "incremental") << ','
							<< Us(Start, Tick) << ',' << Us(Tick, Layout) << ',' << Us(Layout, Update) << ','
							<< Us(Update, Batch) << ',' << Us(Batch, End) << ',' << Us(Start, End) << ','
							<< Packet.CachedBytes << ',' << Frame->size() << '\n';
				}
			}
		}
		ASSERT_TRUE(Out.flush());
	}
}
