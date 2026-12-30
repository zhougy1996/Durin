#include "gtest/gtest.h"

#include "MonaTextChecks.h"
#include "Widgets/MControls.h"
#include "Widgets/MonaWidgetRoot.h"

#if defined(_WIN32) || defined(__APPLE__)
TEST(FMonaControls, MiddleEllipsisFitsWholeClustersAndDistinguishesAssetTails)
{
	using namespace Durin;
	for (float Scale : {1.f, 1.25f, 1.5f, 2.f})
	for (float FontSize : {14.f, 17.5f})
	{
		SCOPED_TRACE(Scale);
		SCOPED_TRACE(FontSize);
		const FMonaLabelStyle Style{.Text = {.FontSize = FontSize}, .Padding = 0};
		FMonaWidgetRoot Root, Reference;
		ASSERT_TRUE(Reference.SetSurface({256, 40}, Scale));
		auto Plain = MNew<MLabel>({.Text = "…", .Style = Style});
		ASSERT_TRUE(Reference.SetContent(Plain));
		const float MarkerWidth = Reference.Update()->front().GetShapedText()->Sequence->Size.x;

		// Generate legal cuts independently of the platform's caret stops.
		const std::vector<std::string> Clusters{"材", "e\u0301", "质", "_", "位", "a\u0308", "置"};
		std::string Source;
		std::vector<size_t> Cuts{0};
		for (const auto& Cluster : Clusters)
		{
			Source += Cluster;
			Cuts.push_back(Source.size());
		}
		std::vector<std::vector<uint8>> Valid;
		for (size_t Head : Cuts)
			for (size_t Tail : Cuts)
				if (Head < Tail)
				{
					Plain->SetText(Source.substr(0, Head) + "…" + Source.substr(Tail));
					Valid.push_back(Tests::TextCoverage(*Reference.Update())->Pixels);
				}
		Plain->SetText(Source);
		const auto Full = Reference.Update();
		const auto FullMask = Tests::TextCoverage(*Full);
		auto Label = MNew<MEllipsisLabel>({.Text = Source, .Style = Style});
		Label->SetMiddleEllipsis(true, '_');
		ASSERT_TRUE(Root.SetContent(Label));
		for (int Width = 1; Width <= 130; ++Width)
		{
			SCOPED_TRACE(Width);
			ASSERT_TRUE(Root.SetSurface({float(Width), 40}, Scale));
			const auto Paint = Root.Update();
			if (Width < MarkerWidth)
			{
				EXPECT_TRUE(Paint->empty());
				continue;
			}
			ASSERT_FALSE(Paint->empty());
			for (const auto& Box : *Paint) EXPECT_LE(Box.Bounds.Max.x, Width);
			const auto Mask = Tests::TextCoverage(*Paint);
			if (Width >= Full->front().GetShapedText()->Sequence->Size.x)
				EXPECT_EQ(Mask->Pixels, FullMask->Pixels);
			else
				EXPECT_NE(std::ranges::find(Valid, Mask->Pixels), Valid.end());
		}

		ASSERT_TRUE(Root.SetSurface({88, 40}, Scale));
		std::vector<std::vector<uint8>> Seen;
		for (const char* Tail : {"Color", "Metalness", "NormalDX", "Roughness"})
		{
			Label->SetText(std::string("Metal053C_1K-JPG_") + Tail);
			const auto Paint = Root.Update();
			ASSERT_FALSE(Paint->empty());
			for (const auto& Box : *Paint) EXPECT_LE(Box.Bounds.Max.x, 88);
			const auto Mask = Tests::TextCoverage(*Paint);
			EXPECT_EQ(std::ranges::find(Seen, Mask->Pixels), Seen.end()) << Tail;
			Seen.push_back(Mask->Pixels);
		}
	}
}

#endif
