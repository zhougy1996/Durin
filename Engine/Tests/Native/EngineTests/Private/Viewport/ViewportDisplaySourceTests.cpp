#include "Application/MonaHeadlessApplication.h"
#include "gtest/gtest.h"
#include "Widgets/MListView.h"

#include "Application/MonaApplication.h"
#include "Rendering/MonaNullRenderer.h"
#include "MonaTestRenderer.h"
#include "MonaBaseline.h"
#include "Widgets/MResponsiveToolbar.h"
#include "Application/MonaPopupWindows.h"
#include "ApplicationCoreGlobals.h"
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "Misc/StringConvert.h"
#include "MonaSettings.h"
#include "Rendering/MonaRHIRenderer.h"
#include "MonaViewportTestAccess.h"
#include "Rendering/MonaElementBatcher.h"
#include "Rendering/MonaResourceBindings.h"
#include "Rendering/MonaArtworkAtlas.h"
#include "Rendering/MonaReview.h"
#include "DynamicRHI.h"
#include "Rendering/ViewportDisplaySource.h"
#include "Application/MonaInputBindingManager.h"
#include "Application/MonaUICommandList.h"
#include "Widgets/MControls.h"
#include "Widgets/MSearchBox.h"
#include "Widgets/MMultiBoxWidget.h"
#include "Widgets/MToolTip.h"
#include "Widgets/MHeaderRow.h"
#include "Widgets/MSplitter.h"
#include "Widgets/MTableView.h"
#include "Widgets/MTreeExpander.h"
#include "Widgets/MTreeRow.h"
#include "Widgets/MTreeSelection.h"
#include "Widgets/MViewport.h"
#include "Widgets/MWindow.h"
#include "Widgets/MonaWidgetRoot.h"

#if defined(_WIN32) || defined(__APPLE__)
TEST(FMonaControls, TransformedClipAndMixedDpiPickingShareTheSameCorners)
{
	using namespace Durin;
	struct MLayer final : MPanel
	{
		auto OnArrangeChildren(FMonaRect, const FArrangeChild& Arrange) const -> void override
		{
			for (auto& Child : GetChildren()) Arrange(*Child, {{30, 30}, {70, 70}});
		}
	};
	struct MClipped final : MBox
	{
		using MBox::MBox;
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::ClipToBounds; }
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect, FMonaRect Clip) const -> void override
		{
			Out.push_back({{{0, 0}, {100, 100}}, Clip, 2});
		}
	};
	FMonaWidgetRoot Root;
	auto Layer = std::make_shared<MLayer>();
	auto Back = std::make_shared<MBox>(FVector2f{40, 40}, 1);
	auto Front = std::make_shared<MClipped>(FVector2f{40, 40}, 2);
	ASSERT_TRUE(Layer->AddChild(Back));
	ASSERT_TRUE(Layer->AddChild(Front));
	ASSERT_TRUE(Root.SetContent(Layer));
	Front->SetRenderTransform({{1, 1}, {-1, 1}});
	for (float Scale : {1.25f, 1.5f, 2.f})
	{
		ASSERT_TRUE(Root.SetSurface({100, 100}, Scale));
		EXPECT_EQ(Root.Pick(FVector2f{50, 50} * Scale), Front);
		EXPECT_EQ(Root.Pick(FVector2f{25, 50} * Scale), Front);
		EXPECT_NE(Root.Pick(FVector2f{15, 15} * Scale), Front);
		const auto Geometry = Front->GetArrangedGeometry();
		EXPECT_EQ(Geometry.SurfaceToLocal({25, 50}), FVector2f(7.5f, 32.5f));
		EXPECT_EQ(Geometry.LocalToSurface({0, 0}), FVector2f(50, 10));
		auto Frame = Mona::FMonaElementBatcher::AddElements(*Root.Update(), {100, 100}, FVector2f{100, 100} * Scale);
		const auto& Quads = Frame.BatchData.GetQuads();
		ASSERT_EQ(Quads.size(), 2u);
		const auto& Q = Quads.back();
		for (auto P : {Q.Position.Min, Q.Sides.Min, Q.Position.Max, Q.Sides.Max})
			EXPECT_NEAR(std::abs(P.x) + std::abs(P.y), .8f, .00001f);
	}
	Front->SetRenderTransform({{1, 0}, {0, 0}});
	EXPECT_EQ(Root.Pick({100, 100}), Back);
	EXPECT_EQ(Root.Update()->size(), 1u);
}

TEST(FMonaControls, ScaledScrollRepairsRowsAndRetiresRemovedChildren)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	auto Host = std::make_shared<MSizeBox>();
	auto Scroll = std::make_shared<MScrollBox>();
	std::vector<std::shared_ptr<MBox>> Rows;
	for (uint32 I = 0; I < 8; ++I)
	{
		Rows.push_back(std::make_shared<MBox>(FVector2f{80, 20}, I + 1));
		ASSERT_TRUE(Scroll->AddChild(Rows.back()));
	}
	Scroll->SetLayoutScale(2);
	Host->SetContent(Scroll);
	Root.SetSurface({160, 80}, 1.5f);
	Root.SetContent(Host);
	ASSERT_EQ(Root.Update()->size(), 2u);
	Scroll->ScrollBy(20);
	EXPECT_EQ(Root.Pick({15, 15}), Rows[1]);
	Scroll->ScrollBy(20);
	ASSERT_TRUE(Scroll->RemoveChild(Rows[2]));
	EXPECT_EQ(Root.Pick({15, 15}), Rows[3]);
	auto Paint = Root.Update();
	Root.RequestFullRebuild();
	ASSERT_EQ(Root.Update()->size(), Paint->size());
	EXPECT_EQ(Root.Pick({15, 15}), Rows[3]);
}

TEST(FMonaControls, ClosingAModalCannotRefocusARemountedControl)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	auto Target = MNew<MButton>({.Caption = "Owner"});
	auto Other = MNew<MButton>({.Caption = "Replacement"});
	ASSERT_TRUE(Root.SetSurface({160, 40}, 1.f));
	ASSERT_TRUE(Root.SetContent(Target));
	ASSERT_TRUE(Root.SetFocus(Target));
	FMonaFocusReturn Return(Target);
	ASSERT_TRUE(Root.SetContent(Other));
	ASSERT_TRUE(Root.SetContent(Target));
	EXPECT_FALSE(Return.Restore());
	EXPECT_FALSE(Root.GetFocus());
}

TEST(FMonaControls, ApplicationRoutesMenusAndHintsAcrossHosts)
{
	using namespace Durin;
	FMonaHeadlessApplication App;
	FMonaWidgetRoot Other(App);
	auto Button = MNew<MButton>({.Caption = "Other"});
	Button->SetToolTipText("Other hint");
	ASSERT_TRUE(Other.SetSurface({160, 40}, 1.f));
	ASSERT_TRUE(Other.SetContent(Button));
	Other.Update();
	Other.Dispatch({EMonaInput::Move, {10, 10}});
	Other.Update();
	ASSERT_TRUE(Other.GetToolTipTarget());
	{
		FMonaWidgetRoot Root(App);
		auto Combo = MNew<MComboBox>(MComboBox::FArguments{}.Caption("Mode").Options({"One", "Two"}));
		Combo->SetToolTipText("Mode hint");
		ASSERT_TRUE(Root.SetSurface({160, 40}, 1.25f));
		Root.SetPopupWorkArea(FMonaRect{{0, 0}, {400, 400}});
		ASSERT_TRUE(Root.SetContent(Combo));
		Root.Update();
		Root.Dispatch({EMonaInput::Move, {10, 10}});
		Root.Update();
		EXPECT_TRUE(Root.GetToolTipTarget());
		EXPECT_FALSE(Other.GetToolTipTarget());
		ASSERT_TRUE(Root.SetFocus(Combo));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
		Root.Update();
		const auto Old = Root.GetPopupLayer().MenuId;
		ASSERT_NE(Old, 0u);
		EXPECT_FALSE(Root.GetToolTipTarget());
		Other.Update();
		EXPECT_EQ(Other.GetMenuCount(), 0u);
		Other.Dispatch({EMonaInput::Down, {10, 10}});
		Other.Dispatch({EMonaInput::Up, {10, 10}});
		EXPECT_EQ(Root.GetMenuCount(), 0u);
		ASSERT_TRUE(Root.SetFocus(Combo));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
		Root.Update();
		EXPECT_FALSE(App.GetMenuStack().Dismiss(Old));
		EXPECT_EQ(Root.GetMenuCount(), 1u);
	}
	EXPECT_FALSE(App.GetMenuStack().GetOwner());
	EXPECT_FALSE(App.FocusRoot());
}

TEST(FMonaControls, FractionalDpiAnchorsMenusAndCaretToTransformedControls)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({160, 40}, 1.25f));
	Root.SetPopupWorkArea(FMonaRect{{0, 0}, {400, 400}});
	auto Combo = MNew<MComboBox>(MComboBox::FArguments{}.Caption("Mode").Options({"One", "Two"}));
	Combo->SetRenderTransform({{.5f, 0}, {0, .5f}});
	ASSERT_TRUE(Root.SetContent(Combo));
	ASSERT_TRUE(Root.SetFocus(Combo));
	Root.Update();
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
	Root.Update();
	ASSERT_TRUE(Root.GetPopupLayer().Elements);
	EXPECT_EQ(Root.GetPopupLayer().Bounds.Min, FVector2f(40, 30));

	auto Edit = std::make_shared<MEditableText>("abc", MEditableText::FCommit{});
	FMonaStyles Styles;
	Styles.Editable.Caret.Tint = 0xff334455;
	Root.SetStyleSet(FMonaStyleSet::Create(Styles));
	ASSERT_TRUE(Root.SetContent(Edit));
	ASSERT_TRUE(Root.SetFocus(Edit));
	Edit->SetRenderTransform({{.5f, 0}, {0, .5f}});
	auto Paint = Root.Update();
	const auto Caret = std::ranges::find(*Paint, Styles.Editable.Caret.Tint, &FMonaDrawElement::Color);
	ASSERT_NE(Caret, Paint->end());
	auto Rect = Caret->Transform.BoundsOf(Caret->Bounds);
	EXPECT_EQ(Rect.Min, FVector2f(40, 10) + Caret->Bounds.Min * .5f);
	EXPECT_FLOAT_EQ(Rect.Max.x - Rect.Min.x, .5f);
}

TEST(FMonaControls, WrappedDiagnosticsKeepOriginalTextAndReflowAtClusterBoundaries)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	const std::string Full = "Import error\n目录目录目录目录目录目录目录目录目录目录.dasset";
	auto Label = std::make_shared<MWrappedLabel>(Full);
	ASSERT_TRUE(Root.SetSurface({480, 320}, 1));
	ASSERT_TRUE(Root.SetContent(Label));
	Root.Update();
	const float Height = Label->GetCachedDesiredSize().y;
	ASSERT_TRUE(Root.SetSurface({90, 320}, 1));
	Root.Update();
	EXPECT_GT(Label->GetCachedDesiredSize().y, Height);
	EXPECT_EQ(Label->GetText(), Full);
	ASSERT_TRUE(Root.SetSurface({480, 320}, 1));
	Root.Update();
	EXPECT_EQ(Label->GetCachedDesiredSize().y, Height);
}
#endif

#if defined(_WIN32)
#include <Windows.h>
#include <objbase.h>

TEST(FMonaApplicationLifetimeTests, FontResourcesFollowApplicationAndMasksRemainIndependent)
{
	using namespace Durin;
	ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
	auto Measure = []() -> std::shared_ptr<const FMonaTextMask> {
		FMonaWidgetRoot Root;
		Root.SetSurface({500, 100}, 1);
		Root.SetContent(std::make_shared<MLabel>("Display 显示", FMonaLabelStyle{.Text = {.bUseGlyphAtlas = false}}));
		auto List = Root.Update();
		return List && List->size() == 1 ? List->front().Text->Mask : nullptr;
	};
	APTTYPE BeforeType{};
	APTTYPEQUALIFIER Qualifier{};
	const auto Before = CoGetApartmentType(&BeforeType, &Qualifier);
	const auto Reference = Measure();
	ASSERT_TRUE(Reference);
	for (int Pass = 0; Pass < 2; ++Pass)
	{
		Mona::FMonaApplication::Create();
		APTTYPE Active{};
		EXPECT_EQ(CoGetApartmentType(&Active, &Qualifier), S_OK);
		if (Before == CO_E_NOTINITIALIZED)
			EXPECT_TRUE(Active == APTTYPE_STA || Active == APTTYPE_MAINSTA);
		else EXPECT_EQ(Active, BeforeType);

		auto First = Measure();
		auto Second = Measure();
		Mona::FMonaApplication::Shutdown();
		APTTYPE After{};
		EXPECT_EQ(CoGetApartmentType(&After, &Qualifier), Before);
		if (SUCCEEDED(Before)) EXPECT_EQ(After, BeforeType);
		ASSERT_TRUE(First && Second);
		EXPECT_NE(First, Second);
		EXPECT_EQ(First->Width, Reference->Width);
		EXPECT_EQ(First->Height, Reference->Height);
		EXPECT_EQ(First->Pixels, Reference->Pixels);
		EXPECT_EQ(Second->Pixels, Reference->Pixels);
	}
}

TEST(FMonaApplicationLifetimeTests, FeatureMayReleaseWindowAfterApplicationShutdown)
{
	using namespace Durin;
	ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
	Mona::FMonaApplication::Create();
	auto Window = std::make_shared<MWindow>();
	Mona::FMonaApplication::Shutdown();
	Window->RequestDestroyWindow();
	EXPECT_FALSE(Mona::FMonaApplication::IsInitialized());
}

TEST(FMonaApplicationLifetimeTests, ChangingLabelsMatchStandaloneMasksAfterTargetReuse)
{
	using namespace Durin;
	ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
	auto Render = [] {
		FMonaWidgetRoot Root;
		Root.SetSurface({1024, 256}, 1);
		auto Label = std::make_shared<MLabel>("X     8.888", FMonaLabelStyle{.Text = {.bUseGlyphAtlas = false}});
		Root.SetContent(Label);
		std::vector<std::shared_ptr<const FMonaTextMask>> Masks;
		for (const auto& Text : {std::string("X     8.888"), std::string("X     1.111"),
			std::string("位置 Y"), std::string(48, 'W'), std::string("X     0.000")})
		{
			Label->SetText(Text);
			auto List = Root.Update();
			if (List && List->size() == 1 && List->front().Text) Masks.push_back(List->front().Text->Mask);
		}
		return Masks;
	};
	const auto Reference = Render();
	ASSERT_EQ(Reference.size(), 5u);
	ASSERT_GT(Reference[3]->Width, 256u);
	Mona::FMonaApplication::Create();
	const auto Actual = Render();
	Mona::FMonaApplication::Shutdown();
	ASSERT_EQ(Actual.size(), Reference.size());
	for (size_t I = 0; I < Actual.size(); ++I)
	{
		EXPECT_EQ(Actual[I]->Width, Reference[I]->Width);
		EXPECT_EQ(Actual[I]->Height, Reference[I]->Height);
		EXPECT_EQ(Actual[I]->Pixels, Reference[I]->Pixels) << I;
	}
}

namespace
{
	// Translucent text always composes coverage before applying the tint.
	auto LineMask(Durin::FMonaWindowElementList Paint) -> std::shared_ptr<const Durin::FMonaTextMask>
	{
		Paint.back().Color = 0x80ffffff;
		const auto Packet = Durin::Mona::FMonaElementBatcher::AddElements(Paint, {800, 120}, {1000, 150});
		return Packet.ResourceFor(Packet.BatchData.Batches.back().Mask).Text;
	}

	auto CheckAtlasCoverage(const Durin::FMonaWindowElementList& Paint, const Durin::FMonaTextMask& Expected) -> void
	{
		ASSERT_FALSE(Paint.back().Text->Glyphs.empty());
		auto Actual = LineMask(Paint);
		EXPECT_EQ(Actual->Width, Expected.Width);
		EXPECT_EQ(Actual->Height, Expected.Height);
		EXPECT_EQ(Actual->Pixels, Expected.Pixels);
	}
}

TEST(FMonaControls, RecycledRowsRefreshGlyphsAndValues)
{
	using namespace Durin;
	ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
	auto Caption = [](int32 Index) { return std::format("Camera {} X     ", Index); };
	auto MakeFormat = [&](int32 Index) { return FMonaNumber{.Precision = 3, .Caption = Caption(Index)}; };
	double Value = 0;
	FMonaWidgetRoot Root;
	Root.SetSurface({380, 38}, 1);
	auto List = std::make_shared<MListView>(38.f, [&](int32 Index, std::shared_ptr<MWidget> Widget) {
		auto Row = std::static_pointer_cast<MNumericDrag>(Widget);
		if (!Row) return MNumericDrag::Create(Value, MakeFormat(Index), MNumericDrag::FNumericEdit{});
		EXPECT_TRUE(Row->RebindNumber(Value, MakeFormat(Index), {}));
		return Row;
	});
	List->RefreshItems(10000);
	Root.SetContent(List);
	auto Show = [&](int32 Index) {
		List->ScrollBy(Index * 38.f - List->GetOffset());
		const auto Paint = Root.Update();
		return std::pair{LineMask({Paint->at(1)}), LineMask({Paint->at(2)})};
	};
	auto Reference = Show(0);
	Mona::FMonaApplication::Create();
	auto Other = Show(1);
	auto First = Show(0);
	EXPECT_NE(First.first->Pixels, Other.first->Pixels);
	EXPECT_EQ(Show(1).first->Pixels, Other.first->Pixels);
	Value = -2.125;
	Show(1);
	auto Changed = Show(0);
	EXPECT_NE(Changed.second->Pixels, First.second->Pixels);
	Mona::FMonaApplication::Shutdown();
	Show(1);
	auto Expected = Show(0);
	EXPECT_EQ(First.first->Pixels, Reference.first->Pixels);
	EXPECT_EQ(First.second->Pixels, Reference.second->Pixels);
	EXPECT_EQ(Changed.second->Pixels, Expected.second->Pixels);
}

TEST(FMonaControls, ScrollingReleasesSupersededPagesAndPreservesInFlightGlyphs)
{
	using namespace Durin;
	ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
	Mona::FMonaApplication::Create();
	std::weak_ptr<const FMonaTextMask> LastPage;
	std::vector<std::weak_ptr<const FMonaTextMask>> Retired;
	{
		const FVector2f Size{640, 52};
		FMonaWidgetRoot Root, Plain;
		Plain.SetSurface(Size, 1);
		FMonaLabelStyle Style{.Padding = 2};
		auto Caption = [](int Index) -> std::string {
			// Force a whole-line fallback regardless of how many CJK glyphs are installed.
			if (Index == 512) return "العربية X=";
			return "位置 " + StringUtils::WideToUtf8(std::wstring(1, wchar_t(0x4e00 + Index))) + " X=";
		};
		auto List = std::make_shared<MListView>(Size.y, [&](int Index, std::shared_ptr<MWidget> Old) {
			auto Row = std::static_pointer_cast<MNumericDrag>(Old);
			FMonaNumber Format{.Precision = 3, .Caption = Caption(Index), .Units = " m"};
			if (!Row) return MNumericDrag::Create(Index * 0.125, Format, MNumericDrag::FNumericEdit{}, FMonaNumericStyle{.Field = {.Label = Style}});
			EXPECT_TRUE(Row->RebindNumber(Index * 0.125, Format, {}));
			return Row;
		});
		List->RefreshItems(1024);
		Root.SetSurface(Size, 1);
		Root.SetContent(List);
		auto First = Root.Update();
		auto Packet = Mona::FMonaElementBatcher::AddElements(*First, Size, Size);
		std::weak_ptr<const FMonaTextMask> Pinned = First->at(1).Text->Mask;
		EXPECT_FALSE(First->at(1).Text->Glyphs.empty());
		const auto Glyphs = First->at(1).Text->Glyphs;
		const auto Saved = First->at(1).Text->Mask->Pixels;
		First.reset();

		auto Label = std::make_shared<MLabel>("", FMonaLabelStyle{.Text = {.bUseGlyphAtlas = false}, .Padding = 2});
		Plain.SetContent(Label);
		for (int Step = 1; Step <= 1024; ++Step)
		{
			const int Index = Step % 1024;
			const float Scale = Step % 2 ? 1.5f : 2.f;
			Root.SetSurface(Size, Scale);
			Plain.SetSurface(Size, Scale);
			List->ScrollBy(Index * Size.y - List->GetOffset());
			auto Paint = Root.Update();
			const auto& Layout = Paint->at(1).Text;
			EXPECT_EQ(Layout->Glyphs.empty(), Index == 512) << Index;
			if (Index == 512)
				EXPECT_FALSE(LastPage.expired()); // RTL fallback leaves the current page active.
			else
			{
				if (auto Previous = LastPage.lock(); Previous && Previous != Layout->Mask)
					Retired.push_back(Previous);
				LastPage = Layout->Mask;
			}
			// A stable sibling can still use the old page across a caption rollover.
			std::erase_if(Retired, [](const auto& Page) { return Page.expired(); });
			for (const auto& Page : Retired)
			{
				const auto Mask = Page.lock();
				EXPECT_TRUE(Mask == Pinned.lock() || std::ranges::any_of(*Paint, [&](const auto& Element) {
					return Element.Text && Element.Text->Mask == Mask;
				})) << Index;
			}
			Label->SetText(Caption(Index));
			auto Expected = Plain.Update()->front().Text->Mask;
			auto Actual = LineMask({Paint->at(1)});
			EXPECT_EQ(Actual->Pixels, Expected->Pixels) << Index;
		}
		const auto& Page = *Packet.ResourceFor(Packet.BatchData.Batches.front().Mask).Text;
		for (const auto& Glyph : Glyphs)
		{
			const uint32 U = uint32(Glyph.UV.Min.x * Page.Width), V = uint32(Glyph.UV.Min.y * Page.Height);
			const auto Size = Glyph.Bounds.Max - Glyph.Bounds.Min;
			for (uint32 Y = 0; Y < Size.y; ++Y)
			{
				const auto Offset = (V + Y) * Page.Width + U;
				EXPECT_TRUE(std::equal(Saved.begin() + Offset, Saved.begin() + Offset + uint32(Size.x), Page.Pixels.begin() + Offset));
			}
		}
		Packet = {};
		EXPECT_TRUE(Pinned.expired());
	}
	Mona::FMonaApplication::Shutdown();
	EXPECT_TRUE(LastPage.expired());
	for (const auto& Page : Retired) EXPECT_TRUE(Page.expired());
}

TEST(FMonaControls, ToolTipDelayClampingAndCachingDoNotAffectFocusOrInput)
{
	using namespace Durin;
	FMonaToolTipPresenter Tips;
	FMonaWidgetRoot Root;
	int Clicks = 0;
	auto Button = MNew<MButton>({.Caption = "Save", .OnClick = [&] { ++Clicks; }});
	Button->SetToolTipText("Save document", "Ctrl+S");
	ASSERT_TRUE(Root.SetContent(Button));
	for (float Scale : {1.f, 1.25f, 1.5f, 2.f})
	{
		Root.SetSurface({210, 120}, Scale);
		Root.Update();
		ASSERT_TRUE(Root.SetFocus(Button));
		const auto Point = FVector2f{205, 115} * Scale;
		Root.Dispatch({EMonaInput::Move, Point});
		auto Base = Root.Update();
		EXPECT_EQ(Tips.Update(Root, 0), Base);
		Root.Update(0, .14);
		EXPECT_EQ(Tips.Update(Root, .14), Base);
		Root.Dispatch({EMonaInput::Move, Point - FVector2f{3, 0}});
		Root.Update(0, .16);
		EXPECT_EQ(Tips.Update(Root, .16), Base);
		Root.Update(0, .22);
		auto Overlay = Tips.Update(Root, .22);
		ASSERT_NE(Overlay, Base);
		EXPECT_GT(Overlay->size(), Base->size());
		for (size_t I = Base->size(); I < Overlay->size(); ++I)
		{
			const auto& Clip = Overlay->at(I).Clip;
			EXPECT_GE(Clip.Min.x, 0);
			EXPECT_GE(Clip.Min.y, 0);
			EXPECT_LE(Clip.Max.x, 210);
			EXPECT_LE(Clip.Max.y, 120);
		}
		EXPECT_EQ(Root.Update(), Base);
		EXPECT_EQ(Tips.Update(Root, 1), Overlay);
		EXPECT_EQ(Root.GetFocus(), Button);
		Root.Dispatch({EMonaInput::Move, FVector2f{4, 4} * Scale});
		EXPECT_EQ(Root.Update(), Base);
		auto Moved = Tips.Update(Root, 1.01);
		EXPECT_NE(Moved, Overlay);
		EXPECT_NE(Moved, Base);
		EXPECT_TRUE(Root.Dispatch({EMonaInput::Down, Point}));
		EXPECT_EQ(Tips.Update(Root, 2), Base);
		EXPECT_TRUE(Root.Dispatch({EMonaInput::Up, Point}));
	}
	EXPECT_EQ(Clicks, 4);
}

TEST(FMonaControls, ToolTipContentIsLazyAndRecycledRowsCannotKeepItOpen)
{
	using namespace Durin;
	FMonaToolTipPresenter Tips;
	FMonaWidgetRoot Root;
	Root.SetSurface({110, 80}, 1);
	auto Label = std::make_shared<MEllipsisLabel>("Long filename for the current browser item");
	ASSERT_TRUE(Root.SetContent(Label));
	Root.Update();
	ASSERT_TRUE(Label->GetToolTip());
	EXPECT_EQ(Label->GetToolTip()->Text, Label->GetText());
	int Created = 0;
	std::weak_ptr<MWidget> Live;
	Label->SetToolTip(std::make_shared<FMonaToolTip>(FMonaToolTip{.MakeContent = [&] {
		++Created;
		auto Content = std::make_shared<MBox>(FVector2f{80, 28}, 0xff223344);
		Live = Content;
		return Content;
	}}));
	Root.Dispatch({EMonaInput::Move, {15, 15}});
	Root.Update();
	Tips.Update(Root, 0);
	EXPECT_EQ(Created, 0);
	Root.Update(0, .2);
	auto Visible = Tips.Update(Root, .2);
	EXPECT_EQ(Created, 1);
	EXPECT_FALSE(Live.expired());
	Root.Update(0, .3);
	EXPECT_EQ(Tips.Update(Root, .3), Visible);
	FMonaWidgetRoot Other;
	Other.SetSurface({150, 100}, 1);
	auto OtherLabel = std::make_shared<MLabel>("Other window");
	OtherLabel->SetToolTipText("Other tip");
	ASSERT_TRUE(Other.SetContent(OtherLabel));
	Other.Dispatch({EMonaInput::Move, {15, 15}});
	const auto OtherBase = Other.Update();
	Other.Update(0, .31);
	EXPECT_EQ(Tips.Update(Other, .31), OtherBase);
	EXPECT_TRUE(Live.expired());
	Other.Update(0, .5);
	EXPECT_NE(Tips.Update(Other, .5), OtherBase);
	Root.Update(0, .55);
	EXPECT_EQ(Tips.Update(Root, .55), Root.GetSnapshot());
	Root.Update(0, .75);
	EXPECT_NE(Tips.Update(Root, .75), Root.GetSnapshot());
	EXPECT_EQ(Created, 2);
	ASSERT_TRUE(Root.SetContent(nullptr));
	ASSERT_TRUE(Root.SetContent(Label));
	Root.Dispatch({EMonaInput::Move, {15, 15}});
	auto Base = Root.Update();
	Root.Update(0, .8);
	EXPECT_EQ(Tips.Update(Root, .8), Base);
	EXPECT_TRUE(Live.expired());
	EXPECT_EQ(Created, 2);
	Label->SetToolTip({});
	Label->SetText("A");
	Root.Update();
	EXPECT_FALSE(Label->GetToolTip());
}

TEST(FMonaControls, EllipsisUsesAllocatedWidthAndReplacesEqualWidthText)
{
	using namespace Durin;
	for (float Scale : {1.f, 1.25f, 1.5f, 2.f})
	{
		SCOPED_TRACE(Scale);
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({48, 32}, Scale));
		const FMonaLabelStyle Style{.Text = {.FontSize = 14}, .Padding = 0};
		auto Label = std::make_shared<MEllipsisLabel>("位置位置位置位置", Style);
		ASSERT_TRUE(Root.SetContent(Label));
		const auto First = Root.Update();
		ASSERT_EQ(First->size(), 1u);
		EXPECT_LE(First->front().Bounds.Max.x, 48);
		const auto Full = Label->GetCachedDesiredSize();
		EXPECT_GT(Full.x, 48);
		Label->SetText("置位置位置位置位");
		const auto Next = Root.Update();
		ASSERT_EQ(Next->size(), 1u);
		EXPECT_EQ(Label->GetCachedDesiredSize(), Full);
		EXPECT_NE(LineMask(*First)->Pixels, LineMask(*Next)->Pixels);
		EXPECT_EQ(Label->GetText(), "置位置位置位置位");
		FMonaWidgetRoot Reference;
		ASSERT_TRUE(Reference.SetSurface({256, 32}, Scale));
		ASSERT_TRUE(Reference.SetContent(std::make_shared<MLabel>("置位…", Style)));
		EXPECT_EQ(LineMask(*Reference.Update())->Pixels, LineMask(*Next)->Pixels);
		Label->SetMiddleEllipsis(true);
		ASSERT_TRUE(Reference.SetContent(std::make_shared<MLabel>("置…位", Style)));
		// At 48 units a narrower ellipsis can leave room for two trailing clusters.
		const auto Middle = Reference.Update();
		ASSERT_TRUE(Root.SetSurface({Middle->front().Text->Size.x, 32}, Scale));
		EXPECT_EQ(LineMask(*Middle)->Pixels, LineMask(*Root.Update())->Pixels);
		EXPECT_EQ(Label->GetCachedDesiredSize(), Full);
		ASSERT_TRUE(Root.SetSurface({256, 32}, Scale));
		EXPECT_EQ(Root.Update()->front().Text->Size, Full);
		ASSERT_TRUE(Root.SetSurface({2, 32}, Scale));
		EXPECT_TRUE(Root.Update()->empty());
	}
}

TEST(FMonaControls, ExplicitLineMetricsAndUnicodeEditsFollowDisplayScale)
{
	using namespace Durin;
	for (float Scale : {1.f, 1.25f, 1.5f, 2.f})
	{
		SCOPED_TRACE(Scale);
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({42, 24}, Scale));
		FMonaLabelStyle Style{.Text = {.FontSize = 14, .Weight = 600, .LineHeight = 20, .Baseline = 15}, .Padding = 0};
		auto Label = std::make_shared<MLabel>("位置 X=88.25", Style);
		ASSERT_TRUE(Root.SetContent(Label));
		const auto Original = Root.Update();
		ASSERT_EQ(Original->size(), 1u);
		const auto& Line = Original->front();
		ASSERT_TRUE(Line.Text);
		EXPECT_EQ(Line.Text->Size.y, 20.f);
		EXPECT_GT(Line.Bounds.Max.x, Line.Clip.Max.x);
		EXPECT_EQ(Line.Clip.Max.x, 42);
		Style.Text.Family = "Missing Mona test family";
		Label->SetStyle(Style);
		EXPECT_EQ(LineMask(*Root.Update())->Pixels, LineMask(*Original)->Pixels);
		Style.Text.Weight = 400;
		Label->SetStyle(Style);
		EXPECT_NE(LineMask(*Root.Update())->Pixels, LineMask(*Original)->Pixels);
		Style.Text.LineHeight = 22;
		Label->SetStyle(Style);
		EXPECT_EQ(Root.Update()->front().Text->Size.y, 22);

		auto Edit = std::make_shared<MEditableText>("中A文", MEditableText::FCommit{}, FMonaEditableStyle{.Label = Style});
		ASSERT_TRUE(Root.SetContent(Edit));
		ASSERT_TRUE(Root.SetFocus(Edit));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Home}));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Right}));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Right, 0, EKeyModFlags::Shift}));
		const auto Selected = Root.Update();
		EXPECT_TRUE(std::ranges::any_of(*Selected, [](const FMonaDrawElement& Box) {
			return Box.Color == FMonaEditableStyle{}.Selection.Tint && Box.Bounds.Max.x > Box.Bounds.Min.x;
		}));
		ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = 'B'}));
		EXPECT_EQ(Edit->GetDraft(), "中B文");
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Backspace}));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Backspace}));
		EXPECT_EQ(Edit->GetDraft(), "文");
	}
}

TEST(FMonaControls, FullAtlasRetriesTheEntireLayoutOnOneNewPage)
{
	using namespace Durin;
	ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
	Mona::FMonaApplication::Create();
	FMonaWidgetRoot A, B, Reference;
	const FVector2f Size{800, 80};
	auto Check = [&](float Scale) {
		SCOPED_TRACE(Scale);
		A.SetSurface(Size, Scale);
		B.SetSurface(Size, Scale);
		Reference.SetSurface(Size, Scale);
		A.SetContent(std::make_shared<MLabel>("位置 8.125 m"));
		const auto Saved = LineMask(*A.Update());
		std::weak_ptr<const FMonaTextMask> First = A.GetSnapshot()->front().Text->Mask;

		// Vary the physical size so even a Latin-only installation fills the page.
		const std::string Text = "MW0123456789.625";
		auto Label = std::make_shared<MLabel>(Text);
		B.SetContent(Label);
		for (int SizeIndex = 0; SizeIndex < 192; ++SizeIndex)
		{
			FMonaLabelStyle Style{.Text = {.FontSize = 16.f + SizeIndex * 0.125f}};
			Label->SetStyle(Style);
			auto Paint = B.Update();
			if (Paint->front().Text->Mask == First.lock()) continue;
			Style.Text.bUseGlyphAtlas = false;
			Reference.SetContent(std::make_shared<MLabel>(Text, Style));
			CheckAtlasCoverage(*Paint, *Reference.Update()->front().Text->Mask);
			break;
		}
		EXPECT_NE(B.GetSnapshot()->front().Text->Mask, First.lock());
		CheckAtlasCoverage(*A.GetSnapshot(), *Saved);
		A.SetContent(nullptr);
		A.Update();
		B.SetContent(nullptr);
		B.Update();
		EXPECT_TRUE(First.expired());
	};
	for (float Scale : {1.f, 1.25f, 1.5f, 2.f}) Check(Scale);
	Mona::FMonaApplication::Shutdown();
}

TEST(FMonaControls, LargeGlyphRolloverPreservesRegularPageAcrossDisplays)
{
	using namespace Durin;
	ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
	Mona::FMonaApplication::Create();
	std::weak_ptr<const FMonaTextMask> Regular, Large;
	{
		const FVector2f Size{800, 100};
		FMonaWidgetRoot Body, Title;
		Body.SetSurface(Size, 2.f);
		Body.SetContent(std::make_shared<MLabel>("位置 8.125 m"));
		Regular = Body.Update()->front().Text->Mask;
		auto Label = std::make_shared<MLabel>("MW0123456789", FMonaLabelStyle{.Text = {.FontSize = 48}});
		Title.SetContent(Label);
		Title.SetSurface(Size, 1.5f);
		EXPECT_EQ(Title.Update()->front().Text->Mask, Regular.lock());
		Title.SetSurface(Size, 2.f);
		auto First = Title.Update();
		EXPECT_FALSE(First->front().Text->Glyphs.empty());
		EXPECT_NE(First->front().Text->Mask, Regular.lock());
		const auto Saved = LineMask(*First);
		for (int I = 1; I <= 12; ++I)
		{
			Label->SetStyle({.Text = {.FontSize = 48.f - 0.5f * I}});
			auto Paint = Title.Update();
			EXPECT_FALSE(Paint->front().Text->Glyphs.empty());
			Large = Paint->front().Text->Mask;
		}
		EXPECT_NE(Large.lock(), First->front().Text->Mask);
		CheckAtlasCoverage(*First, *Saved);
		std::weak_ptr<const FMonaTextMask> Old = First->front().Text->Mask;
		First.reset();
		EXPECT_TRUE(Old.expired());
		Label->SetStyle({.Text = {.FontSize = 48}});
		Title.SetSurface(Size, 1.5f);
		EXPECT_EQ(Title.Update()->front().Text->Mask, Regular.lock());
	}
	EXPECT_FALSE(Regular.expired());
	EXPECT_FALSE(Large.expired());
	Mona::FMonaApplication::Shutdown();
	EXPECT_TRUE(Regular.expired());
	EXPECT_TRUE(Large.expired());
}

TEST(FMonaControls, MixedDpiWindowsReleasePagesIndependently)
{
	using namespace Durin;
	ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
	Mona::FMonaApplication::Create();
	const FVector2f Size{400, 120};
	auto Open = [&](FMonaWidgetRoot& Root, float FontSize, float Scale) {
		auto Window = std::make_shared<MWindow>();
		auto Form = std::make_shared<MScrollBox>();
		for (float Font : {FontSize, FontSize * 1.25f})
			Form->AddChild(std::make_shared<MLabel>("位置 X=12.375 m", FMonaLabelStyle{.Text = {.FontSize = Font}}));
		Window->SetContent(Form);
		Root.SetContent(Window);
		Root.SetSurface(Size, Scale);
		return Root.Update();
	};
	FMonaWidgetRoot A, B;
	auto First = Open(A, 16, 1.5f);
	auto Second = Open(B, 12, 2.f);
	// Both windows use 24 and 30 pixel fonts. The second can read the current page.
	std::weak_ptr<const FMonaTextMask> Shared = First->back().Text->Mask;
	EXPECT_EQ(First->front().Text->Mask, Shared.lock());
	EXPECT_EQ(Second->front().Text->Mask, Shared.lock());
	EXPECT_EQ(Second->back().Text->Mask, Shared.lock());
	const auto Saved = LineMask(*Second);
	auto Packet = Mona::FMonaElementBatcher::AddElements(*First, Size, Size * 1.5f);
	ASSERT_FALSE(Packet.BatchData.Batches.empty());
	EXPECT_EQ(Packet.ResourceFor(Packet.BatchData.Batches.front().Mask).Text, Shared.lock());
	First.reset();
	A.SetSurface(Size, 2.f);
	auto Moved = A.Update();
	EXPECT_EQ(Moved->front().Text->Mask, Shared.lock());
	EXPECT_EQ(B.Update(), Second);
	CheckAtlasCoverage(*Second, *Saved);
	EXPECT_EQ(Moved->back().Text->Mask, Shared.lock());
	Moved.reset();
	B.SetSurface(Size, 1.5f);
	EXPECT_EQ(B.Update()->back().Text->Mask, Shared.lock());
	CheckAtlasCoverage(*Second, *Saved);
	Second.reset();

	A.SetContent(nullptr);
	A.Update();
	EXPECT_FALSE(Shared.expired());
	B.SetContent(nullptr);
	B.Update();
	Mona::FMonaApplication::Shutdown();
	EXPECT_FALSE(Shared.expired());
	Packet = {};
	EXPECT_TRUE(Shared.expired());
}

TEST(FMonaControls, AtlasHonorsFontAndApplicationLifetime)
{
	using namespace Durin;
	ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
	auto Measure = [](FMonaLabelStyle Style) {
		FMonaWidgetRoot Root;
		Root.SetSurface({380, 80}, 1);
		Root.SetContent(MNumericDrag::Create(1.25,
			FMonaNumber{.Precision = 3, .Caption = "Exposure", .Units = "EV"},
			MNumericDrag::FNumericEdit{}, FMonaNumericStyle{.Field = {.Label = Style}}));
		return Root.Update()->back().Text->Mask;
	};
	Mona::FMonaApplication::Create();
	auto First = Measure({});
	EXPECT_EQ(First, Measure({.Text = {.Foreground = 0xff123456}, .Padding = 2}));
	const auto Original = First->Pixels;
	auto Revision = First->Revision;
	EXPECT_EQ(First, Measure({.Text = {.FontSize = 18}}));
	EXPECT_GT(First->Revision, Revision);
	Revision = First->Revision;
	EXPECT_EQ(First, Measure({.Text = {.Family = "Arial"}}));
	EXPECT_GT(First->Revision, Revision);
	Mona::FMonaApplication::Shutdown();
	Mona::FMonaApplication::Create();
	auto Next = Measure({});
	std::weak_ptr<const FMonaTextMask> Active = Next;
	EXPECT_NE(First, Next);
	EXPECT_EQ(Original, Next->Pixels);
	Next.reset();
	EXPECT_FALSE(Active.expired());
	Mona::FMonaApplication::Shutdown();
	EXPECT_TRUE(Active.expired());
}

TEST(FMonaControls, AtlasGlyphsMatchDirectWriteAcrossScales)
{
	using namespace Durin;
	ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
	Mona::FMonaApplication::Create();
	auto Check = [](const std::string& Text, float Size) {
		SCOPED_TRACE(Text);
		FMonaWidgetRoot Root, Plain;
		FMonaLabelStyle Style{.Text = {.FontSize = Size}, .Padding = 0};
		auto Label = std::make_shared<MLabel>(Text, Style);
		Root.SetContent(Label);
		Style.Text.bUseGlyphAtlas = false;
		Plain.SetContent(std::make_shared<MLabel>(Text, Style));
		Plain.SetSurface({800, 120}, 1);
		auto Initial = Plain.Update();
		const auto Desired = Initial->front().Text->Size;
		for (float Scale : {1.f, 1.25f, 1.5f, 1.75f, 2.f, 1.f})
		{
			SCOPED_TRACE(Scale);
			Root.SetSurface({800, 120}, Scale);
			Plain.SetSurface({800, 120}, Scale);
			auto Paint = Root.Update();
			ASSERT_EQ(Paint->size(), 1u);
			EXPECT_EQ(Label->GetCachedDesiredSize(), Desired);
			EXPECT_EQ(Paint->front().Text->Scale, Scale);
			CheckAtlasCoverage(*Paint, *Plain.Update()->front().Text->Mask);
			const FVector2f Pixels{803, 125};
			const auto Packet = Mona::FMonaElementBatcher::AddElements(*Paint, Pixels / Scale, Pixels);
			ASSERT_EQ(Packet.BatchData.Batches.size(), 1u);
			EXPECT_EQ(Packet.ResourceFor(Packet.BatchData.Batches.front().Mask).Text, Paint->front().Text->Mask);
			EXPECT_EQ(Packet.BatchData.GetQuads().size(), Paint->front().Text->Glyphs.size());
			const auto Resampled = Mona::FMonaElementBatcher::AddElements(*Paint, Pixels / Scale, Pixels * 1.1f);
			ASSERT_EQ(Resampled.BatchData.Batches.size(), 1u);
			EXPECT_NE(Resampled.ResourceFor(Resampled.BatchData.Batches.front().Mask).Text, Paint->front().Text->Mask);
			EXPECT_EQ(Resampled.BatchData.GetQuads().size(), 1u);
		}
	};
	Check("Axis2=-123.45m2", 16);
	Check("Display 显示", 16);
	Check("AV office 9.80", 21);
	Check("Line one\nLine two", 14);
	Check("位置 X=-8.125 m", 48);
	Check("Ájgy 9.5", 48);
	Mona::FMonaApplication::Shutdown();
}

TEST(FMonaControls, PhysicalInkBoundsSelectAtlasOrWholeLineAcrossDisplays)
{
	using namespace Durin;
	ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
	Mona::FMonaApplication::Create();
	FMonaWidgetRoot Root, Reference;
	FMonaLabelStyle Style{.Text = {.FontSize = 64}};
	auto Label = std::make_shared<MLabel>("", Style);
	Style.Text.bUseGlyphAtlas = false;
	auto Plain = std::make_shared<MLabel>("", Style);
	Root.SetContent(Label);
	Reference.SetContent(Plain);
	auto Check = [&](const char* Text, float Scale, bool ExpectAtlas) {
		SCOPED_TRACE(std::format("{} at {}", Text, Scale));
		Root.SetSurface({800, 300}, Scale);
		Reference.SetSurface({800, 300}, Scale);
		Label->SetText(Text);
		Plain->SetText(Text);
		auto Paint = Root.Update();
		const auto& Layout = *Paint->front().Text;
		EXPECT_EQ(!Layout.Glyphs.empty(), ExpectAtlas);
		auto Expected = Reference.Update()->front().Text->Mask;
		EXPECT_EQ(LineMask(*Paint)->Pixels, Expected->Pixels);
		return Layout.Mask;
	};
	auto Page = Check("位置 WÁjg", 1.5f, true);
	Check("位置 WÁjg", 1.75f, false);
	Check("Ájgy 9.5", 2.f, false);
	EXPECT_EQ(Check("位置 WÁjg", 1.5f, true), Page);
	Mona::FMonaApplication::Shutdown();
}

TEST(FMonaControls, AtlasFallsBackForUnsupportedRunsAndRecovers)
{
	using namespace Durin;
	ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
	Mona::FMonaApplication::Create();
	FMonaWidgetRoot Root;
	Root.SetSurface({4096, 1024}, 1);
	auto Label = std::make_shared<MLabel>("ABC العربية", FMonaLabelStyle{.Text = {.FontSize = 32, .bUseGlyphAtlas = true}});
	Root.SetContent(Label);
	auto RTL = Root.Update();
	Label->SetStyle({.Text = {.FontSize = 32, .bUseGlyphAtlas = false}});
	auto Expected = Root.Update();
	Label->SetStyle({.Text = {.FontSize = 32, .bUseGlyphAtlas = true}});
	std::string Many;
	for (int Line = 0; Line < 25; ++Line)
	{
		for (int I = 0; I < 80; ++I) Many += char('!' + (I + Line) % 90);
		Many += '\n';
	}
	Label->SetText(Many);
	auto Full = Root.Update();
	Label->SetStyle({.Text = {.FontSize = 32, .bUseGlyphAtlas = false}});
	EXPECT_EQ(Full->front().Text->Mask->Pixels, Root.Update()->front().Text->Mask->Pixels);
	Label->SetStyle({.Text = {.FontSize = 32}});
	Root.SetSurface({4096, 1024}, 2);
	auto Oversized = Root.Update();
	EXPECT_EQ(Oversized->front().Text->PixelSize, Full->front().Text->Size);
	EXPECT_EQ(Oversized->front().Text->Mask->Pixels, Full->front().Text->Mask->Pixels);
	Label->SetText("OK");
	auto Next = Root.Update();
	Mona::FMonaApplication::Shutdown();
	EXPECT_EQ(Next->front().Text->PixelSize, Next->front().Text->Size * 2.f);
	ASSERT_EQ(RTL->size(), 1u);
	EXPECT_TRUE(RTL->front().Text->Glyphs.empty());
	EXPECT_EQ(RTL->front().Text->Mask->Pixels, Expected->front().Text->Mask->Pixels);
	ASSERT_EQ(Full->size(), 1u);
	EXPECT_TRUE(Full->front().Text->Glyphs.empty());
	EXPECT_EQ(Next->front().Text->Glyphs.size(), 2u);
}

TEST(FMonaControls, AtlasAppendsWithoutChangingPublishedGlyphs)
{
	using namespace Durin;
	ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
	Mona::FMonaApplication::Create();
	FMonaWidgetRoot Root;
	Root.SetSurface({380, 50}, 1);
	FMonaLabelStyle Style{.Text = {.bUseGlyphAtlas = true}};
	auto Label = std::make_shared<MLabel>("XY", Style);
	Root.SetContent(Label);
	auto First = Root.Update();
	Label->SetText("X");
	auto Short = Root.Update();
	const auto Original = LineMask(*First);
	Label->SetText("XZ");
	auto Extended = Root.Update();
	Style.Text.FontSize = 42;
	Label->SetStyle(Style);
	auto Large = Root.Update();
	Mona::FMonaApplication::Shutdown();
	ASSERT_EQ(First->front().Text->Glyphs.size(), 2u);
	ASSERT_EQ(Short->front().Text->Glyphs.size(), 1u);
	ASSERT_EQ(Extended->front().Text->Glyphs.size(), 2u);
	auto Page = First->front().Text->Mask;
	ASSERT_TRUE(Page);
	CheckAtlasCoverage(*First, *Original);
	EXPECT_EQ(std::span(Page->Pixels).size_bytes(), 512u * 512u);
	EXPECT_EQ(Page, Short->front().Text->Mask);
	EXPECT_EQ(First->front().Text->Glyphs.front().UV.Min, Short->front().Text->Glyphs.front().UV.Min);
	EXPECT_EQ(Page, Extended->front().Text->Mask);
	EXPECT_EQ(First->front().Text->Glyphs.front().UV.Min, Extended->front().Text->Glyphs.front().UV.Min);
	auto Packet = Mona::FMonaElementBatcher::AddElements(*First, {380, 50}, {380, 50});
	ASSERT_EQ(Packet.BatchData.Batches.size(), 1u);
	EXPECT_EQ(Packet.ResourceFor(Packet.BatchData.Batches.front().Mask).Text, Page);
	EXPECT_EQ(Packet.BatchData.GetQuads().size(), 2u);
	ASSERT_EQ(Large->size(), 1u);
	EXPECT_EQ(Large->front().Text->Glyphs.size(), 2u);
}

TEST(FMonaControls, NumericRunsPreserveCaptionsAndUnitsAcrossRebinding)
{
	using namespace Durin;
	ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
	FMonaWidgetRoot Root;
	Root.SetSurface({380, 80}, 1);
	auto Drag = MNumericDrag::Create(0., FMonaNumber{}, MNumericDrag::FNumericEdit{});
	Mona::FMonaApplication::Create();
	auto Check = [&](std::string Caption, double Value, std::string Units) {
		Root.SetContent({});
		ASSERT_TRUE(Drag->RebindNumber(Value, {.Precision = 2, .Caption = Caption, .Units = Units}, {}));
		Root.SetContent(Drag);
		auto Paint = Root.Update();
		size_t Index = 1;
		for (const auto& Run : {Caption, std::format("{:.2f}", Value), Units})
		{
			if (Run.empty()) continue;
			FMonaWidgetRoot Plain;
			Plain.SetSurface({380, 80}, 1);
			Plain.SetContent(std::make_shared<MLabel>(Run, FMonaLabelStyle{.Text = {.bUseGlyphAtlas = false}}));
			ASSERT_LT(Index, Paint->size());
			CheckAtlasCoverage({Paint->at(Index++)}, *Plain.Update()->front().Text->Mask);
		}
		EXPECT_EQ(Index, Paint->size());
	};
	Check("X2=", 1.25, "m2");
	Check("X2=", 1.25, "cm");
	Check("FOV", 1.25, "deg");
	Check("位置3", -1.25, "米");
	Check("", 0, "");
	Mona::FMonaApplication::Shutdown();
}

TEST(FMonaControls, AtlasDynamicNumbersMatchDirectWriteCoverage)
{
	using namespace Durin;
	ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
	auto Render = [] {
		FMonaWidgetRoot Root;
		Root.SetSurface({380, 80}, 1);
		std::vector<std::shared_ptr<const FMonaTextMask>> Masks;
		for (const auto& [Caption, Units] : std::array{
			std::pair{"X     ", ""}, std::pair{"Y     ", ""}, std::pair{"Z     ", ""},
			std::pair{"Field of view     ", ""}, std::pair{"", ""}, std::pair{"Axis2=", "m2"}})
		{
			auto Control = MNumericDrag::Create(0.,
				FMonaNumber{.Precision = 3, .Caption = Caption, .Units = Units}, MNumericDrag::FNumericEdit{});
			Root.SetContent(Control);
			for (int I = 0; I < 130; ++I)
			{
				double Value = ((I * 7919) % 10000) / 1000.;
				if (I < 10) Value = I * 1.111;
				else if (I < 20) Value = (I - 10) + (19 - I) * 0.111;
				Control->SetNumber(I < 110 ? Value : -10 - Value);
				auto List = Root.Update();
				const auto& Digits = List->at(*Caption ? 2 : 1);
				if (Mona::FMonaApplication::IsInitialized()) EXPECT_FALSE(Digits.Text->Glyphs.empty());
				Masks.push_back(LineMask({Digits}));
			}
		}
		return Masks;
	};
	const auto Reference = Render();
	Mona::FMonaApplication::Create();
	const auto Actual = Render();
	Mona::FMonaApplication::Shutdown();
	ASSERT_EQ(Reference.size(), 780u);
	ASSERT_EQ(Actual.size(), Reference.size());
	for (size_t I = 0; I < Actual.size(); ++I)
	{
		ASSERT_EQ(Actual[I]->Width, Reference[I]->Width);
		ASSERT_EQ(Actual[I]->Height, Reference[I]->Height);
		ASSERT_EQ(Actual[I]->Pixels, Reference[I]->Pixels) << I;
	}
}

TEST(FMonaControls, NumericLabelPaintsIndependentlyOfRangeBar)
{
	using namespace Durin;
	for (auto Format : {FMonaNumber{}, FMonaNumber{.Minimum = -5}, FMonaNumber{.Maximum = 5},
		FMonaNumber{.Minimum = 0, .Maximum = 0}, FMonaNumber{.Minimum = -5, .Maximum = 5}})
	{
		Format.Caption = "X     ";
		Format.Precision = 3;
		auto Row = MNumericDrag::Create(0., Format, MNumericDrag::FNumericEdit{});
		FMonaWidgetRoot Root;
		Root.SetSurface({380, 40}, 1);
		ASSERT_TRUE(Root.SetContent(Row));
		auto Paint = Root.Update();
		const bool bBar = Format.Minimum && Format.Maximum && *Format.Maximum > *Format.Minimum;
		ASSERT_EQ(Paint->size(), bBar ? 4u : 3u);
		ASSERT_TRUE(Paint->back().Text);
		EXPECT_TRUE(std::ranges::any_of(Paint->back().Text->Mask->Pixels, [](uint8 Pixel) { return Pixel != 0; }));
	}
}

TEST(FMonaControls, MixedScriptLayoutDrivesPaintAndInvalidation)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	FMonaLabelStyle Style;
	auto Label = std::make_shared<MLabel>("Display 显示");
	ASSERT_TRUE(Root.SetSurface({500, 100}, 1));
	ASSERT_TRUE(Root.SetContent(Label));
	auto Paint = Root.Update();
	ASSERT_EQ(Paint->size(), 1u);
	auto Mask = Paint->front().Text->Mask;
	ASSERT_TRUE(Mask);
	EXPECT_TRUE(std::ranges::any_of(Mask->Pixels, [](uint8 Pixel) { return Pixel != 0; }));
	EXPECT_LT(Mask->Width, 300u);
	EXPECT_LT(Mask->Height, 80u);
	EXPECT_EQ(Paint->front().Bounds.Max - Paint->front().Bounds.Min, FVector2f(Mask->Width, Mask->Height));
	EXPECT_EQ(Label->GetCachedDesiredSize().x, Mask->Width + 2 * Style.Padding);
	auto Packet = Mona::FMonaElementBatcher::AddElements(*Paint, {500, 100}, {750, 150});
	ASSERT_EQ(Packet.BatchData.Batches.size(), 1u);
	EXPECT_EQ(Packet.ResourceFor(Packet.BatchData.Batches.front().Mask).Text, Mask);
	Label->SetText("Display 显示");
	Label->SetStyle(Style);
	EXPECT_EQ(Root.Update(), Paint);
	Style.Text.Foreground = 0xffabcdef;
	Label->SetStyle(Style);
	auto Repaint = Root.Update();
	ASSERT_EQ(Repaint->size(), 1u);
	EXPECT_EQ(Repaint->front().Text->Mask, Mask);
	EXPECT_EQ(Repaint->front().Color, Style.Text.Foreground);
	Style.Text.FontSize *= 2;
	Label->SetStyle(Style);
	ASSERT_EQ(Root.Update()->size(), 1u);
	EXPECT_GT(Root.GetSnapshot()->front().Text->Mask->Height, Mask->Height);
}
#endif

TEST(FMonaControls, TreeRowSearchPaintFollowsClustersAndClearsOnQueryChange)
{
	using namespace Durin;
	auto Tree = std::make_shared<MTreeView>(MTreeRow::RegularHeight,
		FMonaTreeItemsSource::Create(std::array{FMonaTreeItemsSource::FItem{{1}, {}}}),
		[](FMonaListItemId, std::shared_ptr<MWidget>) {
			auto Row = std::make_shared<MTreeRow>();
			Row->BuildRow({});
			Row->SetItem({}, "Box位置BOX", "Camera");
			return Row;
		});
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({480, 80}, 1));
	ASSERT_TRUE(Root.SetContent(Tree));
	const auto Count = Root.Update()->size();
	auto Row = std::static_pointer_cast<MTreeRow>(Tree->GetVisibleRow(FMonaListItemId{1}));
	ASSERT_TRUE(Row);
	Row->SetHighlightText("box");
	EXPECT_EQ(Root.Update()->size(), Count + 2);
	Row->SetHighlightText("位置");
	EXPECT_EQ(Root.Update()->size(), Count + 1);
	Row->SetHighlightText("CAM");
	EXPECT_EQ(Root.Update()->size(), Count + 1);
	Row->SetHighlightText("");
	EXPECT_EQ(Root.Update()->size(), Count);
}

TEST(FMonaControls, HierarchyRowsDeferModifiedClicksAndResolveCurrentMenuTargets)
{
	using namespace Durin;
	using FId = FMonaListItemId;
	using EGesture = FMonaTreeSelection::EGesture;
	std::vector<FMonaTreeItemsSource::FItem> Nodes{{{4}, {}}, {{8}, {}}, {{2}, {}}};
	FId Context;
	auto Tree = std::make_shared<MTreeView>(MTreeRow::RegularHeight, FMonaTreeItemsSource::Create(Nodes),
		[&](FId Id, std::shared_ptr<MWidget> Recycled) {
			auto Row = std::static_pointer_cast<MTreeRow>(Recycled);
			if (!Row)
			{
				Row = std::make_shared<MTreeRow>();
				Row->BuildRow([&](FId Current, FVector2f) { Context = Current; });
			}
			Row->SetItem({}, std::to_string(Id.Value));
			return Row;
		});
	std::vector<EGesture> Seen;
	ASSERT_TRUE(FMonaTreeSelection::Bind(*Tree, [&](EGesture Gesture, FId) {
		Seen.push_back(Gesture);
		return true;
	}));
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({240, 160}, 1));
	ASSERT_TRUE(Root.SetContent(Tree));
	Root.Update();
	const auto Range = FMonaTreeSelection::Range(*Tree->GetItemsSource(), {2}, {4});
	ASSERT_EQ(Range.size(), 3u);
	EXPECT_EQ(Range[1].Value, 8u);
	const FVector2f Point{120, 12};
	ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Down, .Position = Point, .Mods = EKeyModFlags::Control}));
	EXPECT_TRUE(Seen.empty());
	Root.Dispatch({EMonaInput::Move, {120, 60}});
	Root.Dispatch({EMonaInput::Up, Point});
	EXPECT_TRUE(Seen.empty());
	ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Down, .Position = Point, .Mods = EKeyModFlags::Control | EKeyModFlags::Shift}));
	Root.Dispatch({EMonaInput::Up, Point});
	ASSERT_EQ(Seen, std::vector{EGesture::AddRange});
	ASSERT_TRUE(Root.Dispatch({EMonaInput::ContextMenu, Point}));
	EXPECT_EQ(Context.Value, 4u);
	Nodes.front().Id = {10};
	ASSERT_TRUE(Tree->RefreshTree(FMonaTreeItemsSource::Create(Nodes)));
	Root.Update();
	ASSERT_TRUE(Root.Dispatch({EMonaInput::ContextMenu, Point}));
	EXPECT_EQ(Context.Value, 10u);
	EXPECT_EQ(Seen.size(), 1u);
}

TEST(FMonaControls, TreeMenuShowsOneHoveredOrPressedRowOnAStableSurface)
{
	using namespace Durin;
	FMonaStyles Styles;
	Styles.Tool.Frame.Background = Styles.Tool.Frame.Disabled = FMonaBrush::Solid(0);
	Styles.Tool.Frame.Hovered = Styles.Border.Hovered;
	auto Layer = std::make_shared<MModalLayer>();
	auto Host = std::make_shared<MOverlay>();
	auto Restore = MNew<MButton>({.Caption = "Scene", .OnClick = [] {}});
	Host->AddChild(Restore);
	Host->AddChild(Layer, 1);
	FMonaWidgetRoot Root;
	Root.SetStyleSet(FMonaStyleSet::Create(Styles));
	ASSERT_TRUE(Root.SetSurface({400, 300}, 1));
	ASSERT_TRUE(Root.SetContent(Host));
	Root.Update();
	auto Menu = std::make_shared<MTreeMenu>();
	auto Copy = Menu->MakeEntry("Copy", [] {});
	auto Paste = Menu->MakeEntry("Paste", [] {}, false);
	int Clicks = 0;
	auto Duplicate = Menu->MakeEntry("Duplicate", [&] { ++Clicks; });
	for (auto Row : {Copy, Paste, Duplicate}) Menu->AddChild(Row);
	Menu->Open(Layer, Restore, Restore, {30, 30});
	Root.Update();
	auto Count = [&](uint32 Tint) {
		return std::ranges::count_if(*Root.Update(), [Tint](const auto& Element) {
			return !Element.Text && Element.Color == Tint;
		});
	};
	auto Center = [](const auto& Row) {
		const auto Bounds = Row->GetArrangedGeometry().Bounds;
		return (Bounds.Min + Bounds.Max) * .5f;
	};
	const auto Point = Center(Duplicate);
	Root.Dispatch({EMonaInput::Move, Point});
	EXPECT_EQ(Count(Styles.Border.Background.Tint), 1);
	EXPECT_EQ(Count(Styles.Border.Hovered.Tint), 0);
	EXPECT_EQ(Count(Styles.Tool.Frame.Focus.Tint), 0);
	EXPECT_EQ(Count(Styles.Menu.Option.Highlight.Tint), 1);
	Root.Dispatch({EMonaInput::Down, Point});
	EXPECT_EQ(Count(Styles.Menu.Option.Frame.Pressed.Tint), 1);
	EXPECT_EQ(Count(Styles.Menu.Option.Highlight.Tint), 0);
	Root.Dispatch({EMonaInput::Move, Center(Copy)});
	EXPECT_EQ(Count(Styles.Menu.Option.Frame.Pressed.Tint), 0);
	Root.Dispatch({EMonaInput::Up, Center(Copy)});
	EXPECT_EQ(Clicks, 0);
	Root.Dispatch({EMonaInput::Move, Center(Paste)});
	EXPECT_EQ(Count(Styles.Menu.Option.Highlight.Tint), 0);
	Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Up});
	EXPECT_EQ(Root.GetFocus(), Copy);
	EXPECT_EQ(Count(Styles.Tool.Frame.Focus.Tint), 1);
	Root.Dispatch({EMonaInput::Move, Point});
	EXPECT_EQ(Count(Styles.Tool.Frame.Focus.Tint), 0);
	EXPECT_EQ(Count(Styles.Menu.Option.Highlight.Tint), 1);
	Root.Dispatch({EMonaInput::Down, Point});
	Root.Dispatch({EMonaInput::Up, Point});
	EXPECT_EQ(Clicks, 1);
	EXPECT_TRUE(Layer->IsCollapsed());
}

TEST(FMonaControls, TreeMenuSkipsDisabledCommandsAndRestoresFocus)
{
	using namespace Durin;
	auto Layer = std::make_shared<MModalLayer>();
	auto Host = std::make_shared<MOverlay>();
	auto Restore = MNew<MButton>({.Caption = "Tree", .OnClick = [] {}});
	Host->AddChild(Restore);
	Host->AddChild(Layer, 1);
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({300, 240}, 1));
	ASSERT_TRUE(Root.SetContent(Host));
	Root.Update();
	auto Menu = std::make_shared<MTreeMenu>();
	auto First = Menu->MakeEntry("Copy", [] {});
	auto Last = Menu->MakeEntry("Rename", [] {});
	Menu->AddChild(First);
	Menu->AddChild(Menu->MakeEntry("Paste", [] {}, false));
	Menu->AddChild(Last);
	Menu->Open(Layer, Restore, Restore, {280, 220});
	Root.Update();
	EXPECT_EQ(Root.GetFocus(), First);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Down}));
	EXPECT_EQ(Root.GetFocus(), Last);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Escape}));
	Root.Update();
	EXPECT_TRUE(Layer->IsCollapsed());
	EXPECT_EQ(Root.GetFocus(), Restore);
}

TEST(FMonaControls, TreeExpanderUsesTheBoundColumnRowAndTracksReparenting)
{
	using namespace Durin;
	using FId = FMonaListItemId;
	struct FRow final : MMultiColumnTableRow
	{
		std::shared_ptr<MTreeExpander> Arrow;
		auto GenerateWidgetForColumn(FName, FId) -> std::shared_ptr<MWidget> override
		{
			auto Box = std::make_shared<MHorizontalBox>();
			Arrow = std::make_shared<MTreeExpander>();
			Box->AddChild(Arrow);
			Box->AddChild(std::make_shared<MBox>(FVector2f{60, 20}, 1), FMonaBoxSize::Fill());
			return Box;
		}
	};
	std::vector<FMonaTreeItemsSource::FItem> Nodes = {{{1}, {}}, {{2}, {1}}, {{3}, {2}}};
	auto Tree = std::make_shared<MTreeView>(20.f, FMonaTreeItemsSource::Create(Nodes),
		[](FId, std::shared_ptr<MWidget> Row) { return Row ? Row : std::make_shared<FRow>(); });
	ASSERT_TRUE(Tree->SetSelectionMode(EMonaSelectionMode::Single));
	auto Header = MHeaderRow::Create({{"Node", "Node"}});
	FMonaWidgetRoot Root;
	Root.SetSurface({200, 180}, 1);
	Root.SetContent(MTableView::Create(Tree, Header));
	Root.Update();
	const float Top = Header->GetCachedDesiredSize().y;
	ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Down, .Position = {8, Top + 10}, .Mods = EKeyModFlags::Shift}));
	Root.Dispatch({EMonaInput::Up, {8, Top + 10}});
	Root.Update();
	ASSERT_TRUE(Tree->IsItemExpanded({2}));
	EXPECT_TRUE(Tree->GetSelectedItems().empty());
	auto Child = std::dynamic_pointer_cast<FRow>(Tree->GetVisibleRow(FId{2}));
	ASSERT_TRUE(Child && Child->Arrow);
	EXPECT_EQ(Child->Arrow->GetCachedDesiredSize().x, 32.f);
	ASSERT_TRUE(Tree->SetSelection({3}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {24, Top + 30}}));
	Root.Dispatch({EMonaInput::Up, {24, Top + 30}});
	Root.Update();
	EXPECT_FALSE(Tree->GetVisibleRow(FId{3}));
	EXPECT_TRUE(Tree->GetSelectedItems().empty());
	Nodes[1].Parent = {};
	ASSERT_TRUE(Tree->RefreshTree(FMonaTreeItemsSource::Create(Nodes)));
	Root.Update();
	EXPECT_EQ(Child, Tree->GetVisibleRow(FId{2}));
	EXPECT_EQ(Child->Arrow->GetCachedDesiredSize().x, 16.f);
}

TEST(FMonaControls, TableViewPinsHeaderAndSharesTheBodyWidthAndScrollState)
{
	using namespace Durin;
	using FId = FMonaListItemId;
	struct FRow final : MMultiColumnTableRow
	{
		auto GenerateWidgetForColumn(FName Id, FId) -> std::shared_ptr<MWidget> override
		{
			return std::make_shared<MBox>(FVector2f{100, 20}, Id == "A" ? 1 : 2);
		}
	};
	auto Header = MHeaderRow::Create({{"A", "First"}, {"B", "Second"}});
	std::vector<FId> Items;
	for (uint64 I = 1; I <= 10000; ++I) Items.push_back({I});
	int Generated = 0;
	auto Body = std::make_shared<MListView>(20.f, FMonaListItemsSource::Create(Items),
		[&](FId, std::shared_ptr<MWidget> Row) {
			++Generated;
			return Row ? Row : std::make_shared<FRow>();
		});
	ASSERT_TRUE(Body->SetSelectionMode(EMonaSelectionMode::Single));
	auto Table = MTableView::Create(Body, Header);
	ASSERT_TRUE(Table);
	EXPECT_EQ(Table->GetBody(), Body);
	EXPECT_EQ(Table->GetHeaderRow(), Header);
	EXPECT_FALSE(MTableView::Create(Body));
	FMonaWidgetRoot Root;
	FMonaStyles Styles;
	Styles.TableScrollBar.Thickness = 20;
	Styles.TableScrollBar.MinimumThumb = 16;
	Root.SetStyleSet(FMonaStyleSet::Create(Styles));
	Root.SetSurface({200, 120}, 1);
	Root.SetContent(Table);
	Root.Update();
	const float Top = Header->GetCachedDesiredSize().y;
	ASSERT_GT(Top, 0.f);
	Root.SetSurface({200, Top + 80}, 1);
	Root.Update();
	EXPECT_LT(Generated, 10);
	EXPECT_EQ(Body->GetScrollMetrics().Viewport, 80);
	auto Row = std::dynamic_pointer_cast<FRow>(Body->GetVisibleRow(0));
	ASSERT_TRUE(Row);
	ASSERT_TRUE(Row->GetWidgetForColumn("A"));
	EXPECT_EQ(Root.Pick({89, Top + 1}), Row->GetWidgetForColumn("A"));
	EXPECT_EQ(Root.Pick({90, Top + 1}), Row->GetWidgetForColumn("B"));
	auto Pinned = Root.Pick({89, 2});
	ASSERT_TRUE(Header->ContainsWidget(Pinned));
	EXPECT_NE(Pinned, Root.Pick({90, 2}));
	EXPECT_EQ(Root.Pick({190, Top + 1}), Table->GetScrollBar());
	ASSERT_TRUE(Root.SetFocus(Body));
	ASSERT_TRUE(Body->SetSelection({1}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {190, Top + 50}}));
	EXPECT_EQ(Body->GetOffset(), 80);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {190, Top + 5}}));
	EXPECT_EQ(Root.GetCapture(), Table->GetScrollBar());
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {190, Top + 100}}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, {190, Top + 100}}));
	Root.Update();
	EXPECT_EQ(Body->GetOffset(), 199920);
	EXPECT_TRUE(Body->GetVisibleRow(FId{10000}));
	EXPECT_EQ(Root.Pick({89, 2}), Pinned);
	EXPECT_EQ(Root.GetFocus(), Body);
	EXPECT_TRUE(Body->GetSelection().IsSelected({1}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {190, Top + 75}}));
	ASSERT_TRUE(Root.GetCapture());
	Items.resize(2);
	ASSERT_TRUE(Body->RefreshItems(FMonaListItemsSource::Create(Items)));
	Root.Update();
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_EQ(Body->GetOffset(), 0);
	EXPECT_EQ(Root.Pick({99, 2}), Pinned);
	EXPECT_NE(Root.Pick({190, Top + 1}), Table->GetScrollBar());
	Table->SetScrollBarVisibility(EMonaTableScrollBar::Always);
	EXPECT_EQ(Root.Pick({190, Top + 1}), Table->GetScrollBar());
	Table->SetScrollBarVisibility(EMonaTableScrollBar::Hidden);
	EXPECT_NE(Root.Pick({190, Top + 1}), Table->GetScrollBar());
}

TEST(FMonaControls, MultiColumnRowsKeepCellsByNameAndRebindByItem)
{
	using namespace Durin;
	using FId = FMonaListItemId;
	using ESize = EMonaColumnSize;
	struct FRow final : MMultiColumnTableRow
	{
		using MMultiColumnTableRow::MMultiColumnTableRow;
		int Generated = 0;
		auto GenerateWidgetForColumn(FName Id, FId Item) -> std::shared_ptr<MWidget> override
		{
			++Generated;
			if (Id == "Gap") return {};
			if (Id == "Editor") return MNew<MButton>({.Caption = std::to_string(Item.Value), .OnClick = [] {}});
			return std::make_shared<MBox>(FVector2f{500, 20}, static_cast<uint32>(Item.Value));
		}
	};
	MHeaderRow::FColumns Columns = {
		{"Name", "Name", ESize::Fixed, 60},
		{"Gap", "Gap", ESize::Fill, 1},
		{"Editor", "Editable", ESize::Fill, 2},
		{"Extra", "Extra", ESize::Fixed, 40, false}
	};
	auto Header = MHeaderRow::Create(Columns);
	ASSERT_TRUE(Header);
	EXPECT_FALSE(Header->SetColumns({Columns.front(), Columns.front()}));
	EXPECT_FALSE(Header->SetColumns({{}}));
	EXPECT_FALSE(Header->SetColumnWidth("Gap", 0));
	EXPECT_FALSE(Header->SetColumnWidth("Name", std::numeric_limits<float>::infinity()));
	EXPECT_EQ(Header->GetColumns(), Columns);
	const FId Order[] = {{1}, {2}, {3}};
	auto List = std::make_shared<MListView>(30.f, FMonaListItemsSource::Create(Order),
		[Header](FId, std::shared_ptr<MWidget> Old) { return Old ? Old : std::make_shared<FRow>(Header); });
	FMonaWidgetRoot Root;
	auto Panel = std::make_shared<MVerticalBox>();
	Panel->AddChild(Header, {.Limits = {30.f, 30.f}});
	Panel->AddChild(List, FMonaBoxSize::Fill());
	Root.SetSurface({300, 90}, 1);
	Root.SetContent(Panel);
	Root.Update();
	auto Row = std::dynamic_pointer_cast<FRow>(List->GetVisibleRow(0));
	ASSERT_TRUE(Row);
	EXPECT_EQ(Row->Generated, 3);
	auto Name = Row->GetWidgetForColumn("Name");
	auto Editor = Row->GetWidgetForColumn("Editor");
	ASSERT_TRUE(Name);
	ASSERT_TRUE(Editor);
	EXPECT_FALSE(Row->GetWidgetForColumn("Gap"));
	EXPECT_FALSE(Row->GetWidgetForColumn("Extra"));
	EXPECT_EQ(Root.Pick({59, 40}), Name);
	EXPECT_NE(Root.Pick({60, 40}), Name);
	EXPECT_FALSE(Editor->ContainsWidget(Root.Pick({139, 40})));
	EXPECT_TRUE(Editor->ContainsWidget(Root.Pick({140, 40})));
	EXPECT_NE(Root.Pick({139, 10}), Root.Pick({140, 10}));
	ASSERT_TRUE(Root.SetFocus(Editor));
	ASSERT_TRUE(Header->SetColumnWidth("Name", 90));
	Root.Update();
	EXPECT_FALSE(Editor->ContainsWidget(Root.Pick({159, 40})));
	EXPECT_TRUE(Editor->ContainsWidget(Root.Pick({160, 40})));
	EXPECT_EQ(Row->Generated, 3);
	std::swap(Columns[0], Columns[2]);
	ASSERT_TRUE(Header->SetColumns(Columns));
	Root.Update();
	EXPECT_EQ(Root.GetFocus(), Editor);
	EXPECT_EQ(Row->GetWidgetForColumn("Editor"), Editor);
	EXPECT_TRUE(Editor->ContainsWidget(Root.Pick({10, 40})));
	EXPECT_EQ(Root.Pick({299, 40}), Name);
	ASSERT_TRUE(Header->SetColumnVisible("Extra", true));
	Root.Update();
	EXPECT_EQ(Row->Generated, 4);
	ASSERT_TRUE(Row->GetWidgetForColumn("Extra"));
	ASSERT_TRUE(Header->SetColumnVisible("Editor", false));
	Root.Update();
	EXPECT_FALSE(Root.GetFocus());
	EXPECT_FALSE(Row->GetWidgetForColumn("Editor"));
	EXPECT_EQ(Row->GetWidgetForColumn("Name"), Name);
	const FId Sorted[] = {{2}, {1}, {3}};
	ASSERT_TRUE(List->RefreshItems(FMonaListItemsSource::Create(Sorted)));
	Root.Update();
	EXPECT_EQ(List->GetVisibleRow(1), Row);
	EXPECT_EQ(Row->GetWidgetForColumn("Name"), Name);
	EXPECT_EQ(Row->Generated, 4);
	ASSERT_TRUE(List->RefreshItems(FMonaListItemsSource::Create(Order)));
	Root.Update();
	ASSERT_TRUE(List->ScrollBy(30));
	Root.Update();
	EXPECT_EQ(Row->GetItemId(), FId{3});
	EXPECT_NE(Row->GetWidgetForColumn("Name"), Name);
	EXPECT_EQ(Row->Generated, 7);
}

TEST(FMonaControls, HeaderSortIsOwnerControlledAndManualWidthTracksThePointer)
{
	using namespace Durin;
	using ESort = EMonaColumnSort;
	using ESize = EMonaColumnSize;
	std::vector<ESort> Requests;
	auto Header = MHeaderRow::Create({{"Name", "Name", ESize::Manual, 100, true, ESort::Descending},
		{"Detail", "Detail"}}, [&](FName Id, ESort Mode) {
			EXPECT_EQ(Id, FName("Name"));
			Requests.push_back(Mode);
		});
	ASSERT_TRUE(Header);
	FMonaWidgetRoot Root;
	Root.SetSurface({250, 40}, 1);
	Root.SetContent(Header);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {10, 10}}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, {10, 10}}));
	EXPECT_EQ(Requests, (std::vector{ESort::Descending}));
	EXPECT_EQ(Header->GetSortMode(), ESort::None);
	EXPECT_FALSE(Header->SetSort("Detail", ESort::Ascending));
	ASSERT_TRUE(Header->SetSort("Name", ESort::Descending));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
	EXPECT_EQ(Requests, (std::vector{ESort::Descending, ESort::Ascending}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {99, 10}}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {119, 10}}));
	EXPECT_EQ(Header->GetColumns()[0].Width, 120);
	Root.LoseCapture();
	EXPECT_EQ(Header->GetColumns()[0].Width, 100);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {99, 10}}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, {129, 10}}));
	EXPECT_EQ(Header->GetColumns()[0].Width, 130);
	EXPECT_EQ(Requests.size(), 2u);
	// A trailing manual column grows to the left and preserves the fill minimum.
	ASSERT_TRUE(Header->SetColumns({{"Detail", "Detail", ESize::Fill, 1, true, ESort::None, {}, 120},
		{"Name", "Name", ESize::Manual, 90, true, ESort::Ascending, {}, 60}}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {162, 10}}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {142, 10}}));
	EXPECT_EQ(Header->GetColumns()[1].Width, 110);
	Root.LoseCapture();
	EXPECT_EQ(Header->GetColumns()[1].Width, 90);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {162, 10}}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, {20, 10}}));
	EXPECT_EQ(Header->GetColumns()[1].Width, 130);
	EXPECT_FALSE(Header->SetColumnWidth("Name", 59));
	ASSERT_TRUE(Header->SetColumns({{"Detail", "Detail"}}));
	EXPECT_EQ(Header->GetSortMode(), ESort::None);
	EXPECT_TRUE(Header->GetSortedColumn().IsNone());
}

TEST(FMonaControls, TableRowsPublishAfterBindingAndResetBeforeReuse)
{
	using namespace Durin;
	using FId = FMonaListItemId;
	struct FRow final : MTableRow
	{
		int Begins = 0, Ends = 0;
		auto InitializeRow() -> void override
		{
			++Begins;
			ASSERT_TRUE(GetOwnerList());
			ASSERT_TRUE(GetItemId());
			EXPECT_EQ(GetOwnerList()->GetVisibleRow(*GetItemId()).get(), this);
		}
		auto ResetRow() -> void override
		{
			++Ends;
			EXPECT_FALSE(GetParent());
			EXPECT_FALSE(GetItemId());
			EXPECT_FALSE(GetIndexInList());
			EXPECT_FALSE(IsItemSelected());
		}
	};
	const FId Order[] = {{1}, {2}, {3}};
	auto List = std::make_shared<MListView>(20.f, FMonaListItemsSource::Create(Order),
		[](FId, std::shared_ptr<MWidget> Recycled) {
			auto Row = std::static_pointer_cast<FRow>(Recycled);
			if (!Row) Row = std::make_shared<FRow>();
			EXPECT_EQ(Row->Begins, Row->Ends);
			EXPECT_FALSE(Row->GetOwnerList());
			return Row;
		});
	FMonaWidgetRoot Root;
	Root.SetSurface({100, 40}, 1);
	Root.SetContent(List);
	ASSERT_TRUE(List->SetSelectionMode(EMonaSelectionMode::Single));
	ASSERT_TRUE(List->SetSelection({1}));
	Root.Update();
	auto Row = std::dynamic_pointer_cast<FRow>(List->GetVisibleRow(0));
	ASSERT_TRUE(Row);
	EXPECT_EQ(Row->Begins, 1);
	EXPECT_TRUE(Row->IsItemSelected());
	const FId Sorted[] = {{2}, {1}, {3}};
	ASSERT_TRUE(List->RefreshItems(FMonaListItemsSource::Create(Sorted)));
	EXPECT_FALSE(Row->GetItemId());
	Root.Update();
	EXPECT_EQ(Row->GetIndexInList(), 1);
	EXPECT_EQ(Row->GetItemId(), FId{1});
	EXPECT_EQ(Row->Begins, 1);
	ASSERT_TRUE(List->ScrollBy(20));
	Root.Update();
	ASSERT_TRUE(List->ScrollBy(-20));
	Root.Update();
	EXPECT_EQ(Row->Begins, 1);
	const FId Filtered[] = {{2}, {3}};
	ASSERT_TRUE(List->RefreshItems(FMonaListItemsSource::Create(Filtered)));
	Root.Update();
	EXPECT_EQ(Row->Ends, 1);
	EXPECT_EQ(Row->Begins, 2);
	EXPECT_EQ(Row->GetItemId(), FId{3});
	EXPECT_FALSE(Row->IsItemSelected());
}

TEST(FMonaControls, HeldRowsRemainDetachedAndRebuildReleasesUnusedRows)
{
	using namespace Durin;
	std::vector<FMonaListItemId> Items;
	for (uint64 Id = 1; Id <= 40; ++Id) Items.push_back({Id});
	const auto Full = FMonaListItemsSource::Create(Items);
	const auto One = FMonaListItemsSource::Create(std::span(Items).first(1));
	auto List = std::make_shared<MListView>(20.f, Full,
		[&](FMonaListItemId, std::shared_ptr<MWidget> Row) {
			if (!Row) return std::make_shared<MTableRow>();
			auto TableRow = std::static_pointer_cast<MTableRow>(Row);
			EXPECT_FALSE(TableRow->GetOwnerList());
			EXPECT_FALSE(TableRow->GetParent());
			return TableRow;
		});
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({100, 800}, 1));
	ASSERT_TRUE(Root.SetContent(List));
	Root.Update();
	ASSERT_EQ(List->GetRealizedRows().size(), 40u);
	auto Held = List->GetVisibleRow(1);
	ASSERT_TRUE(Held);
	std::vector<std::weak_ptr<MWidget>> Detached;
	for (int I = 2; I < 40; ++I) Detached.push_back(List->GetVisibleRow(I));
	ASSERT_TRUE(List->RefreshItems(One));
	Root.Update();
	EXPECT_EQ(List->GetRealizedRows().size(), 1u);
	EXPECT_FALSE(Held->GetParent());
	ASSERT_TRUE(List->RefreshItems(Full));
	Root.Update();
	EXPECT_FALSE(Held->GetParent());
	EXPECT_EQ(List->GetRealizedRows().size(), 40u);
	ASSERT_TRUE(List->RefreshItems(One));
	Root.Update();
	List->RebuildList();
	EXPECT_TRUE(std::ranges::all_of(Detached, [](const auto& Row) { return Row.expired(); }));
}

TEST(FMonaControls, TableRowDefersCollapseUntilReleaseAndCancelsOnDragOrRefresh)
{
	using namespace Durin;
	using FId = FMonaListItemId;
	struct FRow final : MTableRow
	{
		int Drags = 0;
		auto OnDragDetected(const FMonaInput&) -> std::shared_ptr<FMonaDragDropOperation> override
		{
			++Drags;
			return {};
		}
	};
	const FId Order[] = {{1}, {2}};
	auto List = std::make_shared<MListView>(20.f, FMonaListItemsSource::Create(Order),
		[](FId, std::shared_ptr<MWidget>) { return std::make_shared<FRow>(); });
	FMonaWidgetRoot Root;
	Root.SetSurface({100, 40}, 1);
	Root.SetContent(List);
	ASSERT_TRUE(List->SetSelectionMode(EMonaSelectionMode::Multi));
	ASSERT_TRUE(List->SelectAll());
	const FMonaInput Down{EMonaInput::Down, {5, 5}}, Up{EMonaInput::Up, {5, 5}};
	ASSERT_TRUE(Root.Dispatch(Down));
	auto Row = std::dynamic_pointer_cast<FRow>(Root.GetCapture());
	ASSERT_TRUE(Row);
	EXPECT_EQ(Root.GetFocus(), List);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {20, 5}}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {30, 5}}));
	EXPECT_EQ(Row->Drags, 1);
	ASSERT_TRUE(Root.Dispatch(Up));
	EXPECT_EQ(List->GetSelection().GetSelectedCount(), 2);
	ASSERT_TRUE(Root.Dispatch(Down));
	Root.LoseCapture();
	Root.Dispatch(Up);
	EXPECT_EQ(List->GetSelection().GetSelectedCount(), 2);
	ASSERT_TRUE(Root.Dispatch(Down));
	ASSERT_TRUE(List->SetItemSelection({2}, false));
	ASSERT_TRUE(List->SetItemSelection({2}, true));
	Root.Dispatch(Up);
	EXPECT_EQ(List->GetSelection().GetSelectedCount(), 2);
	ASSERT_TRUE(Root.Dispatch(Down));
	ASSERT_TRUE(List->RefreshItems(FMonaListItemsSource::Create(Order)));
	Root.Dispatch(Up);
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_EQ(List->GetSelection().GetSelectedCount(), 2);
	ASSERT_TRUE(Root.Dispatch(Down));
	EXPECT_EQ(List->GetSelection().GetSelectedCount(), 2);
	ASSERT_TRUE(Root.Dispatch(Up));
	EXPECT_EQ(List->GetSelection().GetSelectedCount(), 1);
	EXPECT_TRUE(Row->HasSelectorFocus());
	ASSERT_TRUE(List->SetSelectionMode(EMonaSelectionMode::SingleToggle));
	ASSERT_TRUE(Root.Dispatch(Down));
	EXPECT_TRUE(Row->IsItemSelected());
	ASSERT_TRUE(Root.Dispatch(Up));
	EXPECT_FALSE(Row->IsItemSelected());
	EXPECT_TRUE(Row->HasSelectorFocus());
}

TEST(FMonaControls, TableRowDropZonesPaintOverContentAndRevalidateAtRelease)
{
	using namespace Durin;
	using FZone = EMonaItemDropZone;
	struct FRow final : MTableRow
	{
		bool bAllowed = true;
		std::optional<FZone> Redirect, Committed;
		auto OnDragDetected(const FMonaInput&) -> std::shared_ptr<FMonaDragDropOperation> override
		{
			return std::make_shared<FMonaDragDropOperation>();
		}
		auto OnCanAcceptDrop(const FMonaDragDropEvent&, FZone Proposed, FMonaListItemId Id) const
			-> std::optional<FZone> override
		{
			if (!bAllowed || Id.Value == 1) return {};
			return Redirect.value_or(Proposed);
		}
		auto OnAcceptDrop(const FMonaDragDropEvent&, FZone Zone, FMonaListItemId Id) -> bool override
		{
			EXPECT_EQ(Id.Value, 2u);
			Committed = Zone;
			return true;
		}
	};
	const FMonaListItemId Items[] = {{1}, {2}, {3}};
	auto List = std::make_shared<MListView>(20.f, FMonaListItemsSource::Create(Items),
		[](FMonaListItemId, std::shared_ptr<MWidget>) {
			auto Row = std::make_shared<FRow>();
			Row->SetContent(std::make_shared<MBox>(FVector2f{100, 20}, 0xff112233));
			return Row;
		});
	List->SetSelectionMode(EMonaSelectionMode::Single);
	FMonaWidgetRoot Root;
	FMonaStyles Styles;
	Styles.TableRow.DropAbove = FMonaBrush::Solid(0xff123456, {0, 3});
	Styles.TableRow.DropBelow = FMonaBrush::Solid(0xff654321, {0, 4});
	Root.SetStyleSet(FMonaStyleSet::Create(Styles));
	Root.SetSurface({100, 60}, 2);
	Root.SetContent(List);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {8, 8}}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {8, 48}}));
	auto Row = std::dynamic_pointer_cast<FRow>(List->GetVisibleRow(1));
	ASSERT_TRUE(Row);
	EXPECT_EQ(Row->GetItemDropZone(), FZone::AboveItem);
	auto Paint = Root.Update(0.f);
	ASSERT_FALSE(Paint->empty());
	EXPECT_EQ(Paint->back().Color, Styles.TableRow.DropAbove.Tint);
	EXPECT_EQ(Paint->back().Bounds.Min.y, 20.f);
	EXPECT_EQ(Paint->back().Bounds.Max.y, 23.f);
	for (float Y : {50.f, 70.f})
	{
		ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {8, Y}}));
		EXPECT_EQ(Row->GetItemDropZone(), FZone::OntoItem);
		EXPECT_EQ(Root.Update(0.f)->back().Color, Styles.TableRow.DropOnto.Tint);
	}
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {8, 72}}));
	EXPECT_EQ(Row->GetItemDropZone(), FZone::BelowItem);
	Paint = Root.Update(0.f);
	EXPECT_EQ(Paint->back().Color, Styles.TableRow.DropBelow.Tint);
	EXPECT_EQ(Paint->back().Bounds.Min.y, 36.f);
	EXPECT_EQ(Paint->back().Bounds.Max.y, 40.f);
	Row->bAllowed = false;
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, {8, 72}}));
	EXPECT_FALSE(Row->Committed);
	EXPECT_FALSE(Row->GetItemDropZone());
	EXPECT_EQ(Root.Update()->back().Color, 0xff112233u);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {8, 8}}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {8, 48}}));
	EXPECT_FALSE(Row->GetItemDropZone());
	Row->bAllowed = true;
	Row->Redirect = FZone::BelowItem;
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {8, 48}}));
	EXPECT_EQ(Row->GetItemDropZone(), FZone::BelowItem);
	Row->Redirect.reset();
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, {8, 60}}));
	EXPECT_EQ(Row->Committed, FZone::OntoItem);
	EXPECT_FALSE(Row->GetItemDropZone());
}

TEST(FMonaControls, TableRowLeavesChildActivationAndCaptureToTheChild)
{
	using namespace Durin;
	int Clicks = 0;
	auto Button = MNew<MButton>({.Caption = "Child", .OnClick = [&] { ++Clicks; }});
	auto Row = std::make_shared<MTableRow>();
	ASSERT_TRUE(Row->SetContent(Button));
	const FMonaListItemId Order[] = {{1}};
	auto List = std::make_shared<MListView>(40.f, FMonaListItemsSource::Create(Order),
		[Row](FMonaListItemId, std::shared_ptr<MWidget>) { return Row; });
	ASSERT_TRUE(List->SetSelectionMode(EMonaSelectionMode::Single));
	FMonaWidgetRoot Root;
	Root.SetSurface({100, 40}, 1);
	Root.SetContent(List);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {10, 10}}));
	EXPECT_EQ(Root.GetCapture(), Button);
	EXPECT_EQ(Root.GetFocus(), Button);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, {10, 10}}));
	EXPECT_EQ(Clicks, 1);
	EXPECT_FALSE(Row->IsItemSelected());
}

TEST(FMonaControls, TableRowStyleAndNavigationUseSnapshotEligibility)
{
	using namespace Durin;
	using FId = FMonaListItemId;
	const FId Order[] = {{1}, {2}, {3}, {4}, {5}};
	const FId Excluded[] = {{1}, {3}, {5}};
	const FId Unknown[] = {{6}};
	EXPECT_FALSE(FMonaListItemsSource::Create(Order, Unknown));
	auto List = std::make_shared<MListView>(20.f, FMonaListItemsSource::Create(Order, Excluded),
		[](FId, std::shared_ptr<MWidget>) { return std::make_shared<MTableRow>(); });
	FMonaWidgetRoot Root;
	FMonaStyles Styles;
	Styles.TableRow.Even = FMonaBrush::Solid(0xff123456);
	Styles.TableRow.Odd = FMonaBrush::Solid(0xff654321);
	Root.SetStyleSet(FMonaStyleSet::Create(Styles));
	Root.SetSurface({100, 40}, 1);
	Root.SetContent(List);
	ASSERT_TRUE(List->SetSelectionMode(EMonaSelectionMode::Multi));
	EXPECT_FALSE(List->SetItemsSelection(Order, true));
	EXPECT_FALSE(List->SetSelection({3}));
	auto Paint = Root.Update();
	ASSERT_EQ(Paint->size(), 2u);
	EXPECT_EQ(Paint->front().Color, Styles.TableRow.Even.Tint);
	EXPECT_EQ(Paint->back().Color, Styles.TableRow.Odd.Tint);
	EXPECT_FALSE(Root.Dispatch({EMonaInput::Down, {4, 4}}));
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_TRUE(Root.Dispatch({EMonaInput::Down, {4, 24}}));
	EXPECT_TRUE(Root.Dispatch({EMonaInput::Up, {4, 24}}));
	Paint = Root.Update();
	ASSERT_EQ(Paint->size(), 3u);
	EXPECT_EQ((*Paint)[1].Color, Styles.TableRow.Active.Tint);
	EXPECT_EQ(Paint->back().Color, Styles.TableRow.Selector.Tint);
	ASSERT_TRUE(Root.SetFocus({}));
	EXPECT_EQ(Root.Update()->back().Color, Styles.TableRow.Inactive.Tint);
	ASSERT_TRUE(Root.SetFocus(List));
	ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::Down, .Mods = EKeyModFlags::Shift}));
	EXPECT_EQ(List->GetSelectedItems(), (std::vector<FId>{{2}, {4}}));
	EXPECT_EQ(List->GetSelection().GetSelectorItem(), FId{4});
	EXPECT_FALSE(List->SelectAll());
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Up}));
	EXPECT_EQ(List->GetSelection().GetSelectorItem(), FId{2});
	ASSERT_TRUE(List->RefreshItems(FMonaListItemsSource::Create(Order, Order)));
	EXPECT_FALSE(List->GetSelection().GetSelectorItem());
	EXPECT_EQ(List->GetSelection().GetSelectedCount(), 0);
	EXPECT_FALSE(List->SelectAll());
}

TEST(FMonaControls, ListSelectionFollowsItemIdentityAndCurrentDisplayOrder)
{
	using namespace Durin;
	using FId = FMonaListItemId;
	using FItems = std::vector<FId>;
	const FId Order[] = {{1}, {2}, {3}, {4}, {5}};
	auto Source = FMonaListItemsSource::Create(Order);
	MListView Anonymous(20, MListView::FGenerate{});
	EXPECT_FALSE(Anonymous.SetSelectionMode(EMonaSelectionMode::Multi));
	MListView List(20, Source, {});
	MListView Other(20, Source, {});
	const auto& State = List.GetSelection();
	EXPECT_FALSE(List.SetSelection({2}));
	ASSERT_TRUE(List.SetSelectionMode(EMonaSelectionMode::Single));
	std::vector<EMonaSelectInfo> Events;
	List.SetOnSelectionChanged([&](const auto& Model, EMonaSelectInfo Info) {
		EXPECT_EQ(&Model, &State);
		Events.push_back(Info);
	});
	EXPECT_TRUE(List.SetSelection({4}));
	ASSERT_TRUE(List.SetSelectionMode(EMonaSelectionMode::Multi));
	EXPECT_FALSE(List.SetSelection({4}));
	EXPECT_FALSE(List.SetSelection({6}));
	EXPECT_TRUE(List.SelectRange({2}));
	EXPECT_EQ(List.GetSelectedItems(), (FItems{{2}, {3}, {4}}));
	EXPECT_EQ(State.GetRangeAnchor(), FId{4});
	EXPECT_EQ(State.GetSelectorItem(), FId{2});
	EXPECT_EQ(Events.size(), 2u);
	EXPECT_EQ(Other.GetSelection().GetSelectedCount(), 0);

	const FId Sorted[] = {{3}, {2}, {5}, {4}, {1}};
	ASSERT_TRUE(List.RefreshItems(FMonaListItemsSource::Create(Sorted)));
	EXPECT_EQ(Events.size(), 2u);
	EXPECT_TRUE(List.SelectRange({2}));
	EXPECT_EQ(List.GetSelectedItems(), (FItems{{2}, {5}, {4}}));
	EXPECT_TRUE(List.SelectRange({1}, true));
	EXPECT_EQ(List.GetSelectedItems(), (FItems{{2}, {5}, {4}, {1}}));
	const FId Filtered[] = {{5}, {2}};
	ASSERT_TRUE(List.RefreshItems(FMonaListItemsSource::Create(Filtered)));
	EXPECT_EQ(Events.size(), 5u);
	EXPECT_EQ(Events.back(), EMonaSelectInfo::Refresh);
	EXPECT_FALSE(State.GetRangeAnchor());
	EXPECT_FALSE(State.GetSelectorItem());
	ASSERT_TRUE(List.RefreshItems(Source));
	EXPECT_EQ(List.GetSelectedItems(), (FItems{{2}, {5}}));
	EXPECT_TRUE(List.SetSelectionMode(EMonaSelectionMode::Single));
	EXPECT_EQ(State.GetSelectedCount(), 0);
	EXPECT_TRUE(List.SetItemSelection({2}, true));
	EXPECT_TRUE(List.SetItemSelection({5}, true));
	EXPECT_FALSE(List.SelectAll());
	EXPECT_FALSE(List.SelectRange({3}));
	EXPECT_EQ(List.GetSelectedItems(), (FItems{{5}}));
	EXPECT_TRUE(List.SetSelectionMode(EMonaSelectionMode::Multi));
	EXPECT_TRUE(List.SetItemSelection({5}, false));
	EXPECT_TRUE(List.SelectAll());
	EXPECT_FALSE(List.SelectAll());
	EXPECT_TRUE(List.ClearSelection());
	EXPECT_FALSE(List.ClearSelection());
	const FId BadBatch[] = {{1}, {9}};
	EXPECT_FALSE(List.SetItemsSelection(BadBatch, true));
	EXPECT_EQ(State.GetSelectedCount(), 0);
	const auto Before = Events.size();
	EXPECT_TRUE(List.SetItemsSelection(Filtered, true));
	EXPECT_EQ(Events.size(), Before + 1);
	EXPECT_EQ(State.GetRangeAnchor(), FId{5});
	EXPECT_EQ(State.GetSelectorItem(), FId{5});
	EXPECT_TRUE(List.SetItemsSelection(Filtered, false));
	EXPECT_EQ(State.GetSelectedCount(), 0);
}

TEST(FMonaControls, ListSelectionSeparatesPointerRangesNavigationAndRecycledRows)
{
	using namespace Durin;
	using FId = FMonaListItemId;
	using FItems = std::vector<FId>;
	using EMod = EKeyModFlags;
	FItems Order;
	for (uint64 I = 1; I <= 10000; ++I) Order.push_back({I});
	int Generated = 0;
	auto List = std::make_shared<MListView>(20.f, FMonaListItemsSource::Create(Order),
		[&](FId, std::shared_ptr<MWidget> Row) {
			++Generated;
			return Row ? Row : std::make_shared<MBox>(FVector2f{100, 20}, 1);
		});
	FMonaWidgetRoot Root;
	Root.SetSurface({100, 60}, 1);
	Root.SetContent(List);
	ASSERT_TRUE(List->SetSelectionMode(EMonaSelectionMode::Multi));
	std::vector<EMonaSelectInfo> Events;
	List->SetOnSelectionChanged([&](const auto&, EMonaSelectInfo Info) { Events.push_back(Info); });
	auto Click = [&](float Y, EMod Mods = EMod::None) {
		EXPECT_TRUE(Root.Dispatch({.Type = EMonaInput::Down, .Position = {5, Y}, .Mods = Mods}));
		Root.Dispatch({EMonaInput::Up, {5, Y}});
	};
	auto Key = [&](EKey Code, EMod Mods = EMod::None) {
		EXPECT_TRUE(Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = Code, .Mods = Mods}));
	};
	Click(5);
	ASSERT_EQ(Root.GetFocus(), List);
	Click(45, EMod::Control);
	Click(25, EMod::Shift);
	EXPECT_EQ(List->GetSelectedItems(), (FItems{{1}, {2}, {3}}));
	ASSERT_EQ(Events.size(), 3u);
	EXPECT_EQ(Events.back(), EMonaSelectInfo::MouseClick);
	Key(EKey::Down, EMod::Shift);
	EXPECT_EQ(List->GetSelectedItems(), (FItems{{3}}));
	Key(EKey::Up, EMod::Control);
	EXPECT_EQ(List->GetSelectedItems(), (FItems{{2}, {3}}));
	Key(EKey::Home, EMod::Shift | EMod::Control);
	EXPECT_EQ(List->GetSelectedItems(), (FItems{{1}, {2}, {3}}));
	EXPECT_EQ(Events.back(), EMonaSelectInfo::Navigation);
	Key(EKey::Space, EMod::Control);
	EXPECT_EQ(List->GetSelectedItems(), (FItems{{2}, {3}}));
	Key(EKey::A, EMod::Control);
	EXPECT_EQ(List->GetSelection().GetSelectedCount(), 10000);
	EXPECT_EQ(Events.back(), EMonaSelectInfo::KeyPress);
	EXPECT_EQ(Generated, 3);
	auto OldRow = List->GetVisibleRow(FId{1});
	Key(EKey::End);
	Root.Pick({5, 45});
	EXPECT_EQ(List->GetSelectedItems(), (FItems{{10000}}));
	EXPECT_TRUE(List->GetVisibleRow(FId{10000}));
	EXPECT_FALSE(List->GetVisibleRow(FId{1}));
	EXPECT_TRUE(List->GetItemId(*OldRow));
	EXPECT_EQ(Root.GetFocus(), List);
	List->RebuildList();
	Root.Pick({5, 45});
	EXPECT_TRUE(List->GetSelection().IsSelected({10000}));
	ASSERT_TRUE(List->SetSelectionMode(EMonaSelectionMode::SingleToggle));
	Click(45);
	EXPECT_EQ(List->GetSelection().GetSelectedCount(), 0);
	Key(EKey::Space);
	EXPECT_TRUE(List->GetSelection().IsSelected({10000}));
	ASSERT_TRUE(List->SetSelectionMode(EMonaSelectionMode::None));
	EXPECT_FALSE(Root.GetFocus());
	EXPECT_EQ(List->GetSelection().GetSelectedCount(), 0);
}

TEST(FMonaControls, SelectionCallbackCanReplaceSourceBeforeScroll)
{
	using namespace Durin;
	const FMonaListItemId Order[] = {{1}, {2}, {3}};
	auto List = std::make_shared<MListView>(20.f, FMonaListItemsSource::Create(Order),
		[](FMonaListItemId, std::shared_ptr<MWidget>) { return std::make_shared<MBox>(FVector2f{100, 20}, 1); });
	FMonaWidgetRoot Root;
	Root.SetSurface({100, 20}, 1);
	Root.SetContent(List);
	ASSERT_TRUE(List->SetSelectionMode(EMonaSelectionMode::Single));
	ASSERT_TRUE(Root.SetFocus(List));
	int Calls = 0;
	List->SetOnSelectionChanged([&](const auto& State, EMonaSelectInfo Info) {
		++Calls;
		if (Info == EMonaSelectInfo::Navigation)
		{
			EXPECT_TRUE(State.IsSelected({3}));
			const FMonaListItemId Remaining[] = {{1}, {2}};
			EXPECT_TRUE(List->RefreshItems(FMonaListItemsSource::Create(Remaining)));
		}
		else
		{
			EXPECT_EQ(Info, EMonaSelectInfo::Refresh);
			EXPECT_EQ(State.GetSelectedCount(), 0);
			List->SetOnSelectionChanged({});
			EXPECT_TRUE(List->RequestScrollIntoView({2}));
		}
	});
	EXPECT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::End}));
	Root.Pick({5, 5});
	EXPECT_EQ(Calls, 2);
	EXPECT_TRUE(List->GetVisibleRow(FMonaListItemId{2}));
}

TEST(FMonaControls, KeyedListKeepsTheFocusedEditorAcrossSortAndFilter)
{
	using namespace Durin;
	using FId = FMonaListItemId;
	std::vector<FId> Order;
	for (uint64 I = 1; I <= 10000; ++I) Order.push_back({I});
	auto Initial = FMonaListItemsSource::Create(Order);
	ASSERT_TRUE(Initial);
	std::ranges::reverse(Order);
	auto Sorted = FMonaListItemsSource::Create(Order);
	ASSERT_TRUE(Sorted);
	EXPECT_EQ(Initial->FindIndex({2}), 1);
	EXPECT_EQ(Sorted->FindIndex({2}), 9998);
	EXPECT_FALSE(Initial->FindIndex({10001}));
	int Commits = 0;
	auto List = std::make_shared<MListView>(40.f, Initial, [&](FId Item, std::shared_ptr<MWidget> Recycled) {
		auto Row = std::static_pointer_cast<MSizeBox>(Recycled);
		if (!Row) Row = std::make_shared<MSizeBox>();
		else EXPECT_FALSE(Row->GetParent());
		Row->SetContent(std::make_shared<MEditableText>(std::to_string(Item.Value),
			[&](const std::string&, EMonaTextCommit) { ++Commits; return true; }));
		return Row;
	});
	FMonaWidgetRoot Root;
	Root.SetSurface({100, 120}, 1);
	Root.SetContent(List);
	ASSERT_TRUE(List->SetSelectionMode(EMonaSelectionMode::Multi));
	auto Editor = std::dynamic_pointer_cast<MEditableText>(Root.Pick({4, 44}));
	ASSERT_TRUE(Editor);
	auto Row = Editor->GetParent();
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {90, 44}}));
	Root.Dispatch({EMonaInput::Up, {90, 44}});
	ASSERT_EQ(Root.GetFocus(), Editor);
	ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = 'x'}));
	ASSERT_EQ(Editor->GetDraft(), "2x");
	EXPECT_EQ(List->GetSelection().GetSelectedCount(), 0);
	EXPECT_EQ(List->GetItemId(*Row), FId{2});
	EXPECT_FALSE(List->GetItemId(*Editor));
	EXPECT_FALSE(List->GetVisibleRow(FId{10000}));
	ASSERT_TRUE(List->RefreshItems(Sorted));
	EXPECT_FALSE(List->GetVisibleRow(FId{2}));
	EXPECT_FALSE(List->GetItemId(*Row));
	Root.Update();
	EXPECT_EQ(List->GetOffset(), 9997 * 40);
	EXPECT_EQ(List->GetVisibleRow(9999), List->GetVisibleRow(FId{1}));
	EXPECT_EQ(List->GetVisibleRow(FId{2}), Row);
	EXPECT_EQ(Root.Pick({4, 44}), Editor);
	EXPECT_EQ(Root.GetFocus(), Editor);
	EXPECT_EQ(Editor->GetDraft(), "2x");

	const FId Filtered[] = {{5}, {2}, {1}};
	ASSERT_TRUE(List->RefreshItems(FMonaListItemsSource::Create(Filtered)));
	Root.Update();
	EXPECT_EQ(List->GetOffset(), 0);
	EXPECT_EQ(List->GetVisibleRow(1), Row);
	EXPECT_EQ(Root.GetFocus(), Editor);
	EXPECT_EQ(Editor->GetDraft(), "2x");
	const FId Removed[] = {{5}, {9}, {1}};
	ASSERT_TRUE(List->RefreshItems(FMonaListItemsSource::Create(Removed)));
	Root.Update();
	EXPECT_FALSE(Root.GetFocus());
	EXPECT_FALSE(Editor->IsEditingText());
	EXPECT_FALSE(List->GetVisibleRow(FId{2}));
	auto Replacement = List->GetVisibleRow(1);
	ASSERT_TRUE(Replacement);
	EXPECT_EQ(List->GetItemId(*Replacement), FId{9});
	EXPECT_EQ(Commits, 0);
}

TEST(FMonaControls, KeyedListRejectsInvalidSourcesAndSeparatesRefreshFromRebuild)
{
	using namespace Durin;
	using FId = FMonaListItemId;
	const FId EmptyId[] = {{0}};
	const FId Duplicate[] = {{7}, {4}, {7}};
	const FId Valid[] = {{7}, {4}, {3}};
	EXPECT_FALSE(FMonaListItemsSource::Create(EmptyId));
	auto Source = FMonaListItemsSource::Create(Valid);
	ASSERT_TRUE(Source);
	auto List = std::make_shared<MListView>(20.f, Source, [&](FId Item, std::shared_ptr<MWidget> Row) {
		auto Button = std::static_pointer_cast<MButton>(Row);
		if (!Button) Button = MNew<MButton>({.Caption = "", .OnClick = {}});
		Button->SetText(std::to_string(Item.Value));
		return Button;
	});
	FMonaWidgetRoot Root;
	Root.SetSurface({120, 40}, 1);
	Root.SetContent(List);
	ASSERT_TRUE(Root.Navigate(EMonaNavigation::Next));
	auto A = Root.GetFocus();
	ASSERT_TRUE(A);
	auto Clean = Root.Update();
	EXPECT_FALSE(List->RefreshItems(3));
	EXPECT_FALSE(List->RefreshItems(FMonaListItemsSource::Create(Duplicate)));
	EXPECT_TRUE(List->RefreshItems(Source));
	EXPECT_EQ(Root.Update(), Clean);
	EXPECT_EQ(List->GetVisibleRow(FId{7}), A);
	ASSERT_TRUE(Root.Navigate(EMonaNavigation::Down));
	ASSERT_TRUE(Root.Navigate(EMonaNavigation::Down));
	EXPECT_EQ(List->GetVisibleRow(FId{3}), Root.GetFocus());
	ASSERT_TRUE(Root.GetFocus());
	EXPECT_EQ(List->GetItemId(*Root.GetFocus()), FId{3});
	List->RebuildList();
	EXPECT_FALSE(List->GetVisibleRow(1));
	Root.Update();
	EXPECT_FALSE(Root.GetFocus());
	EXPECT_TRUE(List->GetVisibleRow(FId{3}));
	ASSERT_TRUE(List->RefreshItems(FMonaListItemsSource::Create({})));
	EXPECT_TRUE(Root.Update()->empty());
	EXPECT_EQ(List->GetOffset(), 0);
	EXPECT_FALSE(List->GetItemId(*A));
}

TEST(FMonaControls, KeyedScrollResolvesLatestOrderAndDropsRemovedTargets)
{
	using namespace Durin;
	using FId = FMonaListItemId;
	const FId Initial[] = {{1}, {2}, {3}, {4}, {5}};
	const FId Sorted[] = {{1}, {2}, {5}, {4}, {3}};
	const FId Filtered[] = {{1}, {2}, {5}, {4}};
	auto Source = FMonaListItemsSource::Create(Initial);
	auto Bind = [](FId Item, std::shared_ptr<MWidget> Row) {
		auto Box = std::static_pointer_cast<MBox>(Row);
		if (!Box) Box = std::make_shared<MBox>(FVector2f{80, 20}, 0);
		Box->SetColor(static_cast<uint32>(Item.Value));
		return Box;
	};
	auto List = std::make_shared<MListView>(20.f, Source, Bind);
	auto Other = std::make_shared<MListView>(20.f, Source, Bind);
	FMonaWidgetRoot Root, Second;
	Root.SetSurface({80, 40}, 1);
	Root.SetContent(List);
	Second.SetSurface({80, 40}, 1);
	Second.SetContent(Other);
	ASSERT_TRUE(List->RequestScrollIntoView({5}));
	ASSERT_TRUE(List->RefreshItems(FMonaListItemsSource::Create(Sorted)));
	Root.Update();
	ASSERT_TRUE(List->GetVisibleRow(FId{5}));
	EXPECT_EQ(Root.Pick({5, 39}), List->GetVisibleRow(FId{5}));
	EXPECT_EQ(List->GetOffset(), 20);
	EXPECT_FALSE(Root.GetFocus());
	EXPECT_EQ(Second.Update()->front().Color, 1u);
	EXPECT_EQ(Other->GetOffset(), 0);
	EXPECT_FALSE(Other->GetItemId(*List->GetVisibleRow(FId{5})));
	EXPECT_FALSE(List->RequestScrollIntoView({42}));
	ASSERT_TRUE(List->RequestScrollIntoView({3}));
	ASSERT_TRUE(List->RefreshItems(FMonaListItemsSource::Create(Filtered)));
	ASSERT_TRUE(List->RefreshItems(FMonaListItemsSource::Create(Sorted)));
	Root.Update();
	EXPECT_EQ(List->GetOffset(), 20);
	ASSERT_TRUE(List->RequestScrollIntoView({5}));
	ASSERT_TRUE(List->ScrollBy(-20));
	Root.Update();
	EXPECT_EQ(List->GetOffset(), 0);
}

TEST(FMonaControls, KeyedRemovalCancelsCaptureBeforeBindingAReplacement)
{
	using namespace Durin;
	using FId = FMonaListItemId;
	struct FRow final : MBox
	{
		FRow() : MBox({80, 20}, 1) {}
		FId Item;
		std::function<void(FId)> Cancel;
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (Event.Type == EMonaInput::Down) return {.bHandled = true, .bFocus = true, .bCapture = true};
			if (Event.Type == EMonaInput::CaptureLost) Cancel(Item);
			return {};
		}
	};
	const FId Initial[] = {{1}, {2}, {3}};
	const FId Sorted[] = {{2}, {1}, {3}};
	const FId Removed[] = {{2}, {4}, {3}};
	const FId Final[] = {{6}, {7}};
	std::shared_ptr<MListView> List;
	std::vector<uint64> Bound, Cancelled;
	List = std::make_shared<MListView>(20.f, FMonaListItemsSource::Create(Initial),
		[&](FId Item, std::shared_ptr<MWidget> Old) {
			auto Row = Old ? std::static_pointer_cast<FRow>(Old) : std::make_shared<FRow>();
			EXPECT_FALSE(Row->GetParent());
			Bound.push_back(Item.Value);
			Row->Item = Item;
			Row->Cancel = [&](FId Previous) {
				Cancelled.push_back(Previous.Value);
				EXPECT_TRUE(List->RefreshItems(FMonaListItemsSource::Create(Final)));
			};
			return Row;
		});
	FMonaWidgetRoot Root;
	Root.SetSurface({80, 40}, 1);
	Root.SetContent(List);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {5, 5}}));
	auto Captured = Root.GetCapture();
	ASSERT_TRUE(Captured);
	ASSERT_TRUE(List->RefreshItems(FMonaListItemsSource::Create(Sorted)));
	Root.Update();
	EXPECT_EQ(Root.GetCapture(), Captured);
	EXPECT_EQ(List->GetVisibleRow(FId{1}), Captured);
	ASSERT_TRUE(List->RefreshItems(FMonaListItemsSource::Create(Removed)));
	Root.Update();
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_FALSE(Root.GetFocus());
	EXPECT_EQ(Cancelled, (std::vector<uint64>{1}));
	EXPECT_EQ(Bound, (std::vector<uint64>{1, 2, 3, 6, 7}));
	EXPECT_EQ(List->GetVisibleRow(FId{6}), Root.Pick({5, 5}));
}

TEST(FMonaControls, KeyedRefreshStopsOnHolesAndHonorsReentrantReplacement)
{
	using namespace Durin;
	using FId = FMonaListItemId;
	const FId Original[] = {{1}, {2}, {3}};
	const FId WithHole[] = {{3}, {4}, {1}};
	const FId Replacement[] = {{9}, {8}};
	bool Fail = true;
	int Binds = 0;
	std::shared_ptr<MListView> List;
	List = std::make_shared<MListView>(20.f, FMonaListItemsSource::Create(Original),
		[&](FId Item, std::shared_ptr<MWidget> Row) -> std::shared_ptr<MWidget> {
			++Binds;
			if (Item.Value == 4)
			{
				if (Fail) return {};
				EXPECT_TRUE(List->RefreshItems(FMonaListItemsSource::Create(Replacement)));
			}
			auto Box = std::static_pointer_cast<MBox>(Row);
			if (!Box) Box = std::make_shared<MBox>(FVector2f{80, 20}, 0);
			Box->SetColor(static_cast<uint32>(Item.Value));
			return Box;
		});
	FMonaWidgetRoot Root;
	Root.SetSurface({80, 60}, 1);
	Root.SetContent(List);
	ASSERT_EQ(Root.Update()->size(), 3u);
	auto Kept = List->GetVisibleRow(FId{3});
	auto Removed = List->GetVisibleRow(FId{1});
	ASSERT_TRUE(List->RefreshItems(FMonaListItemsSource::Create(WithHole)));
	ASSERT_EQ(Root.Update()->size(), 1u);
	EXPECT_EQ(List->GetVisibleRow(0), Kept);
	EXPECT_FALSE(Removed->GetParent());
	EXPECT_FALSE(List->GetVisibleRow(FId{1}));
	EXPECT_FALSE(List->GetVisibleRow(1));
	const int AfterFailure = Binds;
	Root.Update();
	EXPECT_EQ(Binds, AfterFailure);
	Fail = false;
	Root.SetSurface({81, 60}, 1);
	const auto Paint = Root.Update();
	ASSERT_EQ(Paint->size(), 2u);
	EXPECT_EQ(Paint->front().Color, 9u);
	EXPECT_EQ(Paint->back().Color, 8u);
	EXPECT_FALSE(List->GetVisibleRow(FId{4}));
	ASSERT_TRUE(List->GetVisibleRow(1));
	EXPECT_EQ(List->GetItemId(*List->GetVisibleRow(1)), FId{8});
}

TEST(FMonaControls, ListKeepsActualRowsWhenGenerationFails)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	Root.SetSurface({80, 60}, 1);
	auto Owner = std::make_shared<MPanel>();
	auto Taken = std::make_shared<MBox>(FVector2f{80, 20}, 99);
	ASSERT_TRUE(Owner->AddChild(Taken));
	int32 Reject = 1;
	auto List = std::make_shared<MListView>(20.f, [&](int32 Index, std::shared_ptr<MWidget>) -> std::shared_ptr<MWidget> {
		if (Index == Reject) return Index == 0 ? Taken : nullptr;
		return std::make_shared<MBox>(FVector2f{80, 20}, Index);
	});
	List->RefreshItems(10);
	Root.SetContent(List);
	ASSERT_EQ(Root.Update()->size(), 1u);
	auto First = List->GetVisibleRow(0);
	ASSERT_TRUE(First);
	EXPECT_FALSE(List->GetVisibleRow(1));
	EXPECT_FALSE(List->GetVisibleRow(2));
	EXPECT_EQ(Root.Pick({1, 21}), List);
	Reject = -1;
	Root.SetSurface({81, 60}, 1);
	ASSERT_EQ(Root.Update()->size(), 3u);
	EXPECT_EQ(List->GetVisibleRow(0), First);
	auto Second = List->GetVisibleRow(1);
	List->ScrollBy(20);
	Root.Update();
	Reject = 0;
	List->ScrollBy(-20);
	auto Partial = Root.Update();
	ASSERT_EQ(Partial->size(), 2u);
	EXPECT_EQ(Partial->front().Bounds.Min.y, 20);
	EXPECT_EQ(Root.Pick({1, 21}), Second);
	EXPECT_EQ(Taken->GetParent(), Owner);
	Reject = -1;
	Root.SetSurface({80, 60}, 1);
	EXPECT_NE(Root.Pick({1, 1}), List);
	ASSERT_EQ(Root.Update()->size(), 3u);
	EXPECT_EQ(List->GetVisibleRow(1), Second);
}

TEST(FMonaControls, NestedListTracksClippingAndReattachment)
{
	using namespace Durin;
	auto Inner = std::make_shared<MListView>(20.f, [](int32 Index, std::shared_ptr<MWidget>) {
		return std::make_shared<MBox>(FVector2f{80, 20}, Index);
	});
	Inner->RefreshItems(4);
	auto Outer = std::make_shared<MListView>(40.f, [&](int32 Index, std::shared_ptr<MWidget>) -> std::shared_ptr<MWidget> {
		if (Index == 0) return Inner;
		return std::make_shared<MBox>(FVector2f{80, 40}, 42);
	});
	Outer->RefreshItems(2);
	FMonaWidgetRoot Root;
	Root.SetSurface({80, 40}, 1);
	Root.SetContent(Outer);
	ASSERT_EQ(Root.Update()->size(), 2u);
	Outer->ScrollBy(20);
	ASSERT_EQ(Root.Update()->size(), 2u);
	EXPECT_FALSE(Inner->GetVisibleRow(0));
	EXPECT_EQ(Root.Pick({1, 1}), Inner->GetVisibleRow(1));
	Outer->ScrollBy(20);
	ASSERT_EQ(Root.Update()->size(), 1u);
	EXPECT_FALSE(Inner->GetParent());
	Inner->RefreshItems(1);
	Outer->ScrollBy(-40);
	ASSERT_EQ(Root.Update()->size(), 1u);
	EXPECT_EQ(Root.Pick({1, 1}), Inner->GetVisibleRow(0));
	EXPECT_FALSE(Inner->GetVisibleRow(1));
}

TEST(FMonaControls, ListReleasesHiddenRowsAndCancelsCaptureOnce)
{
	using namespace Durin;
	int Cancels = 0;
	auto List = std::make_shared<MListView>(38.f, [&](int32 Index, std::shared_ptr<MWidget>) {
		return MNumericDrag::Create(Index, 0, 100, [&](EMonaEdit Phase, int32) {
			if (Phase == EMonaEdit::Cancel) ++Cancels;
		});
	});
	auto Parent = std::make_shared<MPanel>();
	Parent->AddChild(List);
	FMonaWidgetRoot Root;
	Root.SetContent(Parent);
	Root.SetSurface({150, 76}, 1);
	List->RefreshItems(8);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {4, 4}}));
	Root.Dispatch({EMonaInput::Move, {44, 4}});
	auto Row = Root.GetCapture();
	ASSERT_TRUE(Row);
	Root.SetSurface({0, 0}, 1);
	EXPECT_TRUE(Root.Update()->empty());
	EXPECT_FALSE(Row->GetParent());
	EXPECT_FALSE(List->GetVisibleRow(0));
	EXPECT_FALSE(Root.GetFocus());
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_EQ(Cancels, 1);
	List->RefreshItems(0);
	Root.SetSurface({150, 76}, 1);
	EXPECT_TRUE(Root.Update()->empty());
	List->RefreshItems(8);
	Root.Update();
	ASSERT_TRUE(List->GetVisibleRow(0));
	Parent->SetCollapsed(true);
	Root.Update();
	EXPECT_FALSE(List->GetVisibleRow(0));
	Parent->SetCollapsed(false);
	Root.Update();
	EXPECT_TRUE(List->GetVisibleRow(0));
	EXPECT_EQ(Cancels, 1);
}

TEST(FMonaControls, ListRealizesOnlyVisibleRowsAndPreservesOverlap)
{
	using namespace Durin;
	auto List = std::make_shared<MListView>(20.f, [](int32 Index, std::shared_ptr<MWidget> Row) {
		if (!Row) Row = std::make_shared<MBox>(FVector2f{80, 20}, 0);
		std::static_pointer_cast<MBox>(Row)->SetColor(Index);
		return Row;
	});
	FMonaWidgetRoot Root;
	Root.SetSurface({80, 200}, 1);
	Root.SetContent(List);
	EXPECT_TRUE(Root.Update()->empty());
	for (int Count : {200, 1000, 10000})
	{
		List->RefreshItems(Count);
		EXPECT_EQ(Root.Update()->size(), 10u);
		EXPECT_LT(List->GetRealizedRows().size(), size_t(Count));
	}
	auto Old = Root.GetSnapshot();
	auto First = List->GetVisibleRow(0);
	auto Second = List->GetVisibleRow(1);
	ASSERT_TRUE(List->ScrollBy(20));
	EXPECT_EQ(Root.Pick({1, 1}), Second);
	EXPECT_TRUE(List->GetVisibleRow(10));
	EXPECT_FALSE(List->GetVisibleRow(0));
	EXPECT_EQ(Root.Update()->back().Color, 10u);
	EXPECT_EQ(Old->front().Color, 0u);
	List->ScrollBy(-0.5f);
	EXPECT_EQ(Root.Update()->size(), 11u);
	EXPECT_EQ(Root.Pick({1, 0}), List->GetVisibleRow(0));
	EXPECT_EQ(Root.Pick({1, 1}), Second);
	List->ScrollBy(300000);
	EXPECT_EQ(Root.Update()->front().Color, 9990u);
	EXPECT_FALSE(List->ScrollBy(1));
	Root.SetSurface({80, 40}, 1);
	EXPECT_EQ(Root.Update()->size(), 2u);
	List->RefreshItems(1);
	ASSERT_EQ(Root.Update()->size(), 1u);
	EXPECT_EQ(List->GetOffset(), 0);
	List->RefreshItems(0);
	EXPECT_TRUE(Root.Update()->empty());
	EXPECT_FALSE(First->GetParent());
}

TEST(FMonaControls, ListCancelsOldEditBeforeRebindingAndKeepsVisibleCapture)
{
	using namespace Durin;
	int Cancelled = -1, Committed = -1;
	bool ClearOnCancel = false;
	std::shared_ptr<MListView> List;
	List = std::make_shared<MListView>(38.f, [&](int32 Index, std::shared_ptr<MWidget> Row) {
		EXPECT_FALSE(ClearOnCancel);
		auto Edit = [&, Index](EMonaEdit Phase, FNumericValue Value) -> std::optional<FNumericValue> {
			if (Phase == EMonaEdit::Cancel)
			{
				Cancelled = Index;
				if (ClearOnCancel) List->RefreshItems(0);
			}
			if (Phase == EMonaEdit::Commit) Committed = Index;
			return Value;
		};
		auto Drag = std::static_pointer_cast<MNumericDrag>(Row);
		if (Drag)
			EXPECT_TRUE(Drag->RebindNumber(Index, {}, Edit));
		else
			Drag = MNumericDrag::Create(Index, FMonaNumber{}, Edit);
		return Drag;
	});
	FMonaWidgetRoot Root;
	Root.SetSurface({150, 76}, 1);
	List->RefreshItems(10000);
	Root.SetContent(List);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {4, 44}}));
	auto Original = Root.GetCapture();
	ASSERT_TRUE(Original);
	EXPECT_FALSE(std::static_pointer_cast<MNumericDrag>(Original)->RebindNumber(0, {}, {}));
	Root.Dispatch({EMonaInput::Move, {44, 44}});
	List->ScrollBy(38);
	Root.Update();
	EXPECT_EQ(Root.GetCapture(), Original);
	EXPECT_EQ(Cancelled, -1);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Wheel, {4, 4}, EKey::None, -1}));
	Root.Update();
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_FALSE(Root.GetFocus());
	EXPECT_EQ(Cancelled, 1);
	EXPECT_EQ(List->GetVisibleRow(3), Original);
	Root.Dispatch({EMonaInput::Down, {4, 44}});
	Root.Dispatch({EMonaInput::Up, {44, 44}});
	EXPECT_EQ(Committed, 3);
	List->ScrollBy(-38);
	Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab});
	EXPECT_EQ(Root.GetFocus(), List->GetVisibleRow(1));

	Root.Dispatch({EMonaInput::Down, {4, 4}});
	Root.Dispatch({EMonaInput::Move, {44, 4}});
	ClearOnCancel = true;
	List->ScrollBy(38);
	EXPECT_TRUE(Root.Update()->empty());
	EXPECT_FALSE(Root.GetCapture());
}

TEST(FMonaControls, ScrollClipsVariableRowsAfterEdits)
{
	using namespace Durin;
	auto Stack = std::make_shared<MScrollBox>();
	std::vector<std::shared_ptr<MBox>> Rows;
	for (uint32 I = 0; I < 200; ++I)
	{
		Rows.push_back(std::make_shared<MBox>(FVector2f{80, I % 2 ? 30.f : 10.f}, I));
		ASSERT_TRUE(Stack->AddChild(Rows.back()));
	}
	FMonaWidgetRoot Root;
	Root.SetSurface({80, 40}, 1);
	Root.SetContent(Stack);
	auto Initial = Root.Update();
	ASSERT_EQ(Initial->size(), 2u);
	Stack->ScrollBy(3800);
	auto End = Root.Update();
	ASSERT_EQ(End->size(), 2u);
	EXPECT_EQ(End->front().Color, 190u);
	EXPECT_EQ(End->back().Color, 191u);
	EXPECT_EQ(Root.Pick({5, 10}), Rows[191]);
	Stack->ScrollBy(5.5f);
	auto Partial = Root.Update();
	ASSERT_EQ(Partial->size(), 3u);
	EXPECT_FLOAT_EQ(Partial->front().Bounds.Min.y, -5.5f);
	EXPECT_EQ(Partial->front().Clip.Min.y, 0);
	EXPECT_EQ(Partial->back().Clip.Max.y, 40);
	EXPECT_EQ(Initial->front().Color, 0u);
	Rows[190]->SetCollapsed(true);
	Rows[0]->SetSize({80, 15});
	Stack->ScrollBy(-0.5f);
	EXPECT_EQ(Root.Pick({5, 0}), Rows[191]);
	EXPECT_EQ(Root.Pick({5, 30}), Rows[192]);
	Stack->ScrollBy(500);
	Root.Update();
	EXPECT_EQ(Stack->GetOffset(), 3955);
	ASSERT_TRUE(Stack->RemoveChild(Rows.back()));
	EXPECT_EQ(Root.Pick({5, 39}), Rows[198]);
	EXPECT_EQ(Stack->GetOffset(), 3925);
	Root.SetSurface({80, 100}, 1);
	Root.Update();
	EXPECT_EQ(Stack->GetOffset(), 3865);
}

TEST(FMonaControls, ResizedLabelAndAncestorClipRefreshTheVisibleRange)
{
	using namespace Durin;
	auto Outer = std::make_shared<MScrollBox>();
	auto Inner = std::make_shared<MScrollBox>();
	auto Label = std::make_shared<MLabel>("X");
	Inner->AddChild(Label);
	auto Bottom = std::make_shared<MBox>(FVector2f{80, 20}, 2);
	Inner->AddChild(Bottom);
	Outer->AddChild(std::make_shared<MBox>(FVector2f{80, 10}, 1));
	Outer->AddChild(Inner);
	FMonaWidgetRoot Root;
	Root.SetSurface({80, 20}, 1);
	Root.SetContent(Outer);
	Root.Update();
	Outer->ScrollBy(1000);
	EXPECT_EQ(Root.Pick({5, 0}), Bottom);
	const auto OldWidth = Outer->GetCachedDesiredSize().x;
	Label->SetText("A longer label that changes the desired width");
	Root.Update();
	EXPECT_GT(Outer->GetCachedDesiredSize().x, OldWidth);
	EXPECT_EQ(Root.Pick({5, 0}), Bottom);
	Label->SetText("");
	Root.Update();
	EXPECT_EQ(Outer->GetOffset(), 10 + Label->GetCachedDesiredSize().y);
	EXPECT_EQ(Root.Pick({5, 0}), Bottom);
}

TEST(FMonaControls, TypedContentRejectsAmbiguousOwnershipAndBindsEventsAfterConstruction)
{
	using namespace Durin;
	auto A = std::make_shared<MBox>(FVector2f{20, 10}, 1);
	auto B = std::make_shared<MBox>(FVector2f{20, 10}, 2);
	EXPECT_FALSE(MNew<MResponsiveToolbar>({.Leading = A, .Middle = B, .Trailing = A}));
	EXPECT_FALSE(MNew<MSplitter>(EMonaOrientation::Horizontal, {.Panes = {{A}, {A}}}));
	EXPECT_FALSE(MNew<MButton>({.Caption = "Duplicate", .Content = A}));
	EXPECT_FALSE(A->GetParent());
	EXPECT_FALSE(B->GetParent());

	int Clicks = 0;
	auto Button = MNew<MButton>({.OnClick = [&] { ++Clicks; }, .Content = A});
	ASSERT_TRUE(Button);
	EXPECT_EQ(A->GetParent(), Button);
	EXPECT_FALSE(MNew<MResponsiveToolbar>({.Leading = B, .Middle = Button, .Trailing = A}));
	EXPECT_FALSE(B->GetParent());
	EXPECT_FALSE(Button->GetParent());
	ASSERT_EQ(A->GetParent(), Button);
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({120, 40}, 1));
	ASSERT_TRUE(Root.SetContent(Button));
	Root.Update();
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {60, 20}}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, {60, 20}}));
	EXPECT_EQ(Clicks, 1);
}

TEST(FMonaControls, SplitterLeavesBoundSharesUntilTheOwnerAccepts)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	auto Left = std::make_shared<MSizeBox>();
	auto Right = std::make_shared<MSizeBox>();
	float Requested = 0;
	auto Split = MNew<MSplitter>(EMonaOrientation::Horizontal, {.Panes = {{Left}, {Right}},
		.OnResizeRequested = [&](size_t, float Share, size_t, float) { Requested = Share; }});
	ASSERT_TRUE(Root.SetSurface({205, 40}, 1));
	ASSERT_TRUE(Root.SetContent(Split));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {101, 10}}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, {125, 10}}));
	EXPECT_GT(Requested, 1.f);
	EXPECT_EQ(Split->GetShare(0), 1.f);
	ASSERT_TRUE(Split->SetShare(0, Requested));
	EXPECT_EQ(Split->GetShare(0), Requested);
}

TEST(FMonaControls, SplitterPreviewsTheCommittedLayoutWhenAnotherPaneBorrowsSpace)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	auto Box = [] { return std::make_shared<MBox>(FVector2f{20, 40}, 0xffffffff); };
	auto Split = MNew<MSplitter>(EMonaOrientation::Horizontal, {.Panes = {{Box()}, {Box()}, {Box(), 1.f, 150}}});
	Root.SetSurface({310, 40}, 1);
	Root.SetContent(Split);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {101, 10}}));
	Root.Dispatch({EMonaInput::Move, {91, 10}});
	EXPECT_FLOAT_EQ(Root.Update()->at(0).Bounds.Max.x, 90);
	Root.Dispatch({EMonaInput::Move, {111, 10}});
	const float Preview = Root.Update()->at(0).Bounds.Max.x;
	EXPECT_FLOAT_EQ(Preview, 110);
	EXPECT_EQ(Split->GetShare(0), 1.f);
	Root.Dispatch({EMonaInput::Up, {111, 10}});
	EXPECT_FLOAT_EQ(Root.Update()->at(0).Bounds.Max.x, Preview);
	EXPECT_FLOAT_EQ(Root.Update()->at(2).Bounds.Min.x, 160);
}

TEST(FMonaControls, VerticalSplitterSkipsCollapsedPanesAndKeepsContentFixed)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	auto Box = [] { return std::make_shared<MBox>(FVector2f{20, 40}, 0xffffffff); };
	auto Hidden = Box();
	Hidden->SetCollapsed(true);
	auto Split = MNew<MSplitter>(EMonaOrientation::Vertical, {.Panes = {{Box(), std::nullopt}, {Box()}, {Hidden}, {Box()}, {Box()}}});
	Root.SetSurface({50, 355}, 1);
	ASSERT_TRUE(Root.SetContent(Split));
	auto List = Root.Update();
	ASSERT_EQ(List->size(), 7u);
	EXPECT_EQ(List->at(0).Bounds.Max.y, 40);
	EXPECT_EQ(List->at(1).Bounds.Max.y, 145);
	Root.Dispatch({EMonaInput::Down, {10, 42}});
	EXPECT_FALSE(Root.GetCapture());
	Root.Dispatch({EMonaInput::Up, {10, 42}});
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {10, 146}}));
	Root.Dispatch({EMonaInput::Up, {10, 171}});
	EXPECT_EQ(Split->GetShare(1), 1.25f);
	EXPECT_EQ(Split->GetShare(2), 1.f);
	EXPECT_EQ(Split->GetShare(3), .75f);
	EXPECT_EQ(Split->GetShare(4), 1.f);
	EXPECT_EQ(Root.Update()->at(0).Bounds.Max.y, 40);
	EXPECT_EQ(Root.Update()->at(1).Bounds.Max.y, 170);
	Root.SetSurface({50, 55}, 1);
	Root.Dispatch({EMonaInput::Down, {10, 46}});
	EXPECT_FALSE(Root.GetCapture());
}

TEST(FMonaControls, SplitterDiscardsStalePreviewsButKeepsPaletteChanges)
{
	using namespace Durin;
	enum class ECancel { Lost, Host, Disabled, Removed, Collapsed, Extent, Scale, Hit, Thickness };
	for (auto Reason : {ECancel::Lost, ECancel::Host, ECancel::Disabled, ECancel::Removed, ECancel::Collapsed,
		ECancel::Extent, ECancel::Scale, ECancel::Hit, ECancel::Thickness})
	{
		SCOPED_TRACE(int(Reason));
		FMonaWidgetRoot Root;
		auto Layers = std::make_shared<MOverlay>();
		auto A = std::make_shared<MBox>(FVector2f{10, 10}, 0xffffffff);
		auto B = std::make_shared<MBox>(FVector2f{10, 10}, 0xffffffff);
		int Finished = 0;
		auto Split = MNew<MSplitter>(EMonaOrientation::Horizontal, {.Panes = {{A}, {B}},
			.OnResizeRequested = [&](size_t, float, size_t, float) { ++Finished; }});
		ASSERT_TRUE(Layers->AddChild(Split));
		Root.SetSurface({205, 40}, 1);
		Root.SetContent(Layers);
		ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {101, 10}}));
		auto Handle = Root.GetCapture();
		Root.Dispatch({EMonaInput::Move, {131, 10}});
		FMonaStyles Styles;
		Styles.Splitter.Active.Tint = 0xff123456;
		Root.SetStyleSet(FMonaStyleSet::Create(Styles));
		EXPECT_EQ(Root.Update()->back().Bounds.Min.x, 130);
		EXPECT_EQ(Root.Update()->back().Color, Styles.Splitter.Active.Tint);
		ASSERT_EQ(Root.GetCapture(), Handle);
		switch (Reason)
		{
		case ECancel::Lost: Root.LoseCapture(); break;
		case ECancel::Host: Root.CancelInteraction(); break;
		case ECancel::Disabled: Split->SetEnabled(false); break;
		case ECancel::Removed: Layers->RemoveChild(Split); break;
		case ECancel::Collapsed: A->SetCollapsed(true); break;
		case ECancel::Extent: Root.SetSurface({220, 40}, 1); break;
		case ECancel::Scale: Root.SetSurface({205, 40}, 2); break;
		case ECancel::Hit:
		case ECancel::Thickness:
			if (Reason == ECancel::Hit) Styles.Splitter.HitWidth += 2;
			else Styles.Splitter.Thickness += 2;
			Root.SetStyleSet(FMonaStyleSet::Create(Styles));
			break;
		}
		Root.Dispatch({EMonaInput::Up, {131, 10}});
		EXPECT_FALSE(Root.GetCapture());
		EXPECT_EQ(Finished, 0);
		EXPECT_EQ(Split->GetShare(0), 1.f);
		EXPECT_EQ(Split->GetShare(1), 1.f);
	}
}

TEST(FMonaControls, NestedGridSharesScissorAndPreservesFractionalEdgesForPicking)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	auto Grid = std::make_shared<MGridPanel>();
	auto Row = std::make_shared<MHorizontalBox>();
	auto A = std::make_shared<MBox>(FVector2f{10, 10}, 0xff000001);
	auto B = std::make_shared<MBox>(FVector2f{10, 10}, 0xff000002);
	auto C = std::make_shared<MBox>(FVector2f{10, 10}, 0xff000003);
	ASSERT_TRUE(Row->AddChild(A, FMonaBoxSize::Fill()));
	ASSERT_TRUE(Row->AddChild(B, FMonaBoxSize::Fill()));
	ASSERT_TRUE(Grid->AddChild(Row));
	ASSERT_TRUE(Grid->AddChild(C, {.Column = 1}));
	Grid->SetColumnFill(0, 3);
	Grid->SetColumnFill(1, 1);
	Grid->SetRowFill(0, 1);
	Root.SetContent(Grid);
	const FVector2f Size{100, 40};
	for (float Scale : {1.f, 1.25f, 1.5f, 2.f})
	{
		Root.SetSurface(Size, Scale);
		const auto Paint = Root.Update();
		ASSERT_EQ(Paint->size(), 3u);
		auto Packet = Mona::FMonaElementBatcher::AddElements(*Paint, Size, Size * Scale);
		ASSERT_EQ(Packet.BatchData.Batches.size(), 1u);
		EXPECT_EQ(Packet.BatchData.Batches.front().Scissor, (std::array<int32, 4>{0, 0, int32(Size.x * Scale), int32(Size.y * Scale)}));
		ASSERT_EQ(Packet.BatchData.GetQuads().size(), 3u);
		EXPECT_EQ(Packet.BatchData.GetQuads()[0].Position.Max.x, Packet.BatchData.GetQuads()[1].Position.Min.x);
		EXPECT_EQ(Packet.BatchData.GetQuads()[1].Position.Max.x, Packet.BatchData.GetQuads()[2].Position.Min.x);
		EXPECT_EQ(Packet.BatchData.GetQuads()[0].Position.Max.x, -0.25f);
		EXPECT_EQ(Packet.BatchData.GetQuads()[1].Position.Max.x, 0.5f);
		EXPECT_EQ(Root.Pick({37.49f * Scale, 4}), A);
		EXPECT_EQ(Root.Pick({37.5f * Scale, 4}), B);
		EXPECT_EQ(Root.Pick({75.f * Scale, 4}), C);
		EXPECT_EQ(Root.Update(), Paint);
	}
}

TEST(FMonaControls, DirectionalSweepUsesClippedGridEdgesAndDefersToControls)
{
	using namespace Durin;
	struct FScope final : MPanel
	{
		bool Wrap = false;
		auto OnNavigation(EMonaNavigation, EMonaInputSource) const -> FMonaNavigationReply override
		{
			return {Wrap ? EMonaNavigationRule::Wrap : EMonaNavigationRule::Escape};
		}
	};
	auto Scope = std::make_shared<FScope>();
	auto Grid = std::make_shared<MGridPanel>();
	Scope->AddChild(Grid);
	auto Top = MNew<MButton>({.Caption = "Top", .OnClick = {}});
	auto Left = MNew<MButton>({.Caption = "Left", .OnClick = {}});
	auto Center = MNew<MButton>({.Caption = "Center", .OnClick = {}});
	auto Right = MNew<MButton>({.Caption = "Right", .OnClick = {}});
	auto Bottom = MNumericDrag::Create(5, 0, 10, {});
	auto Layers = std::make_shared<MOverlay>();
	auto Lower = MNew<MButton>({.Caption = "Lower", .OnClick = {}});
	Layers->AddChild(Right, 1);
	Layers->AddChild(Lower, 0);
	// Insertion order intentionally differs from visual order.
	Grid->AddChild(Center, {1, 1});
	Grid->AddChild(Top, {0, 0, 3});
	Grid->AddChild(Bottom, {1, 2});
	Grid->AddChild(Layers, {2, 1});
	Grid->AddChild(Left, {0, 1});
	for (int I = 0; I < 3; ++I)
	{
		Grid->SetColumnFill(I, I == 1 ? 2.f : 1.f);
		Grid->SetRowFill(I, 1);
	}
	FMonaWidgetRoot Root;
	Root.SetContent(Scope);
	auto Key = [&](EKey Code) { return Root.Dispatch({EMonaInput::KeyDown, {}, Code}); };
	for (float Scale : {1.f, 1.25f, 1.5f, 2.f})
	{
		Root.SetSurface({401, 241}, Scale);
		ASSERT_TRUE(Root.SetFocus(Center));
		EXPECT_TRUE(Key(EKey::Up));
		EXPECT_EQ(Root.GetFocus(), Top);
		EXPECT_TRUE(Key(EKey::Down));
		EXPECT_EQ(Root.GetFocus(), Center);
		EXPECT_TRUE(Key(EKey::Left));
		EXPECT_EQ(Root.GetFocus(), Left);
		EXPECT_FALSE(Key(EKey::Left));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, FVector2f{20, 120} * Scale}));
		ASSERT_TRUE(Root.GetCapture());
		EXPECT_FALSE(Key(EKey::Tab));
		EXPECT_FALSE(Root.Navigate(EMonaNavigation::Right));
		EXPECT_EQ(Root.GetFocus(), Left);
		Root.LoseCapture();
		Scope->Wrap = true;
		EXPECT_TRUE(Key(EKey::Left));
		EXPECT_EQ(Root.GetFocus(), Right);
		Scope->Wrap = false;
		Root.SetSurface({315, 173}, Scale);
		EXPECT_TRUE(Key(EKey::Left));
		EXPECT_EQ(Root.GetFocus(), Center);
		Layers->SetEnabled(false);
		EXPECT_FALSE(Key(EKey::Right));
		Layers->SetEnabled(true);
		EXPECT_TRUE(Key(EKey::Down));
		EXPECT_EQ(Root.GetFocus(), Bottom);
		const double Before = Bottom->GetNumber();
		EXPECT_TRUE(Key(EKey::Right));
		EXPECT_EQ(Bottom->GetNumber(), Before + 1);
		EXPECT_EQ(Root.GetFocus(), Bottom);
	}
}

TEST(FMonaControls, NavigationBoundaryKeepsArrowsInsideTheModalBranch)
{
	using namespace Durin;
	struct FModal final : MPanel
	{
		auto OnNavigation(EMonaNavigation, EMonaInputSource) const -> FMonaNavigationReply override
		{
			return {EMonaNavigationRule::Stop};
		}
	};
	auto Layers = std::make_shared<MOverlay>();
	auto Behind = MNew<MButton>({.Caption = "Behind", .OnClick = {}});
	auto Modal = std::make_shared<FModal>();
	auto Inside = MNew<MButton>({.Caption = "Inside", .OnClick = {}});
	Modal->AddChild(Inside);
	Layers->AddChild(Behind, 0, {.Horizontal = EMonaAlign::End});
	Layers->AddChild(Modal, 1, {.Horizontal = EMonaAlign::Start});
	FMonaWidgetRoot Root;
	Root.SetSurface({500, 60}, 1);
	Root.SetContent(Layers);
	ASSERT_TRUE(Root.SetFocus(Inside));
	EXPECT_TRUE(Root.Navigate(EMonaNavigation::Right));
	EXPECT_EQ(Root.GetFocus(), Inside);
	EXPECT_TRUE(Root.Navigate(EMonaNavigation::Next));
	EXPECT_EQ(Root.GetFocus(), Inside);
}

TEST(FMonaControls, DirectionalNavigationCrossesSplitHandlesAndSkipsClippedTargets)
{
	using namespace Durin;
	auto Row = std::make_shared<MHorizontalBox>();
	auto A = MNew<MButton>({.Caption = "A", .OnClick = {}});
	auto B = MNew<MButton>({.Caption = "B", .OnClick = {}});
	auto C = MNew<MButton>({.Caption = "C", .OnClick = {}});
	Row->AddChild(B);
	Row->AddChild(C);
	FMonaWidgetRoot Root;
	Root.SetSurface({300, 60}, 1);
	Root.SetContent(MNew<MSplitter>(EMonaOrientation::Horizontal, {.Panes = {{A}, {Row}}}));
	Root.Update();
	ASSERT_TRUE(Root.SetFocus(A));
	EXPECT_TRUE(Root.Navigate(EMonaNavigation::Right));
	EXPECT_EQ(Root.GetFocus(), B);
	EXPECT_TRUE(Root.Navigate(EMonaNavigation::Right));
	EXPECT_EQ(Root.GetFocus(), C);
	Root.SetSurface({B->GetCachedDesiredSize().x + 5, 60}, 1);
	ASSERT_TRUE(Root.SetFocus(A));
	EXPECT_TRUE(Root.Navigate(EMonaNavigation::Right));
	EXPECT_EQ(Root.GetFocus(), B);
	EXPECT_FALSE(Root.Navigate(EMonaNavigation::Right));
}

TEST(FMonaControls, OverlayZOrderLeavesTabOrderAndPopupLayerIntact)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	auto Layers = std::make_shared<MOverlay>();
	auto First = MNew<MButton>({.Caption = "First", .OnClick = [] {}});
	auto Combo = MNew<MComboBox>(MComboBox::FArguments{}.Caption("Mode").Options({"A", "B"}).OnSelect({}));
	const FMonaSlot Top{.Vertical = EMonaAlign::Start};
	ASSERT_TRUE(Layers->AddChild(First, 10));
	ASSERT_TRUE(Layers->AddChild(Combo, 0, Top));
	Root.SetSurface({240, 240}, 1);
	Root.SetContent(Layers);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}));
	EXPECT_EQ(Root.GetFocus(), First);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}));
	EXPECT_EQ(Root.GetFocus(), Combo);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
	Root.Update();
	ASSERT_TRUE(Combo->IsOpen());
	const FVector2f Point{5, Combo->GetCachedDesiredSize().y + 5};
	auto Option = Root.Pick(Point);
	ASSERT_TRUE(Option);
	EXPECT_FALSE(Layers->ContainsWidget(Option));
	Layers->SetSlot(First, -1);
	EXPECT_EQ(Root.Pick(Point), Option);
	EXPECT_EQ(Root.GetFocus(), Combo);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Escape}));
	EXPECT_TRUE(First->ContainsWidget(Root.Pick(Point)));
}

TEST(FMonaControls, InteractionHoverReusesStablePaintAndTracksSiblings)
{
	using namespace Durin;
	using Clock = std::chrono::steady_clock;
	using Us = std::chrono::duration<double, std::micro>;
	FMonaWidgetRoot Root;
	auto Row = std::make_shared<MHorizontalBox>();
	for (int I = 0; I < 2; ++I)
	{
		auto Button = MNew<MButton>({.OnClick = [] {}});
		Button->SetContent(std::make_shared<MBox>(FVector2f{12, 12}, 1));
		Row->AddChild(Button, FMonaBoxSize::Fill());
	}
	Root.SetSurface({200, 40}, 1);
	Root.SetContent(Row);
	auto Move = [&](float X) {
		Root.Dispatch({EMonaInput::Move, {X, 10}});
		return Root.Update();
	};
	const auto* Path = std::getenv("DURIN_MONA_CONTROLS");
	std::ofstream Out;
	if (Path)
	{
		Out.open(std::string(Path) + ".hover.csv", std::ios::out | std::ios::noreplace);
		ASSERT_TRUE(Out);
		Out << "same_us,cross_us\n";
	}
	auto Previous = Move(10);
	for (int I = 0; I < (Path ? 780 : 4); ++I)
	{
		const auto Start = Clock::now();
		auto Same = Move(I % 2 ? 120.f : 20.f);
		const auto Middle = Clock::now();
		auto Cross = Move(I % 2 ? 10.f : 110.f);
		const auto End = Clock::now();
		EXPECT_EQ(Same, Previous);
		EXPECT_NE(Same, Cross);
		EXPECT_TRUE(Row->IsHovered());
		Previous = std::move(Cross);
		if (I >= 180) Out << Us(Middle - Start).count() << ',' << Us(End - Middle).count() << '\n';
	}
}

TEST(FMonaControls, InteractionSeparatesHoverPressFocusAndDisabledState)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	auto Parent = std::make_shared<MPanel>();
	int Clicks = 0;
	FMonaButtonStyle Style;
	auto Button = MNew<MButton>({.Caption = "Apply", .OnClick = [&] { ++Clicks; }, .Style = Style});
	Parent->AddChild(Button);
	Root.SetSurface({160, 40}, 1);
	Root.SetContent(Parent);
	const auto Initial = Root.Update();
	auto Move = [&](float X) { Root.Dispatch({EMonaInput::Move, {X, 15}}); };
	Move(12);
	const auto Hovered = Root.Update();
	EXPECT_EQ(Hovered->front().Color, Style.Frame.Hovered.Tint);
	EXPECT_EQ(Hovered->back().Bounds, Initial->back().Bounds);
	Move(13);
	EXPECT_EQ(Root.Update(), Hovered);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {13, 15}}));
	EXPECT_EQ(Root.Update()->front().Color, Style.Frame.Pressed.Tint);
	Move(170);
	EXPECT_EQ(Root.Update()->front().Color, Style.Frame.Background.Tint);
	EXPECT_TRUE(Button->HasFocus());
	Move(15);
	EXPECT_EQ(Root.Update()->front().Color, Style.Frame.Pressed.Tint);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, {15, 15}}));
	EXPECT_EQ(Clicks, 1);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {15, 15}}));
	Parent->SetEnabled(false);
	const auto Disabled = Root.Update();
	EXPECT_EQ(Disabled->front().Color, Style.Frame.Disabled.Tint);
	EXPECT_EQ(Disabled->back().Color, Style.Label.Disabled);
	EXPECT_EQ(Disabled->back().Bounds, Initial->back().Bounds);
	Root.Dispatch({EMonaInput::Up, {15, 15}});
	EXPECT_EQ(Clicks, 1);
	EXPECT_FALSE(Root.GetFocus() || Root.GetCapture());
	Parent->SetEnabled(true);
	EXPECT_EQ(Root.Update()->front().Color, Style.Frame.Hovered.Tint);
}

TEST(FMonaControls, InteractionDisablesComposedControlsWithoutPublishing)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	auto Stack = std::make_shared<MVerticalBox>();
	int Requests = 0;
	auto Content = std::make_shared<MLabel>("Display");
	auto Check = MCheckBox::Create(Content, false, [&](bool) { ++Requests; });
	auto Combo = MNew<MComboBox>(MComboBox::FArguments{}.Caption("Mode").Options({"One", "Two"}).OnSelect([&](size_t) { ++Requests; }));
	Combo->SetSelection({}, "Unknown");
	Stack->AddChild(Check);
	Stack->AddChild(Combo);
	Root.SetSurface({240, 240}, 1);
	Root.SetContent(Stack);
	Root.Update();
	auto Click = [&](FVector2f P) {
		return Root.Dispatch({EMonaInput::Down, P}) && Root.Dispatch({EMonaInput::Up, P});
	};
	const float Top = Check->GetCachedDesiredSize().y;
	ASSERT_TRUE(Click({12, Top / 2}) && Click({60, Top / 2}) && Click({1, 1}));
	EXPECT_EQ(Requests, 3);
	EXPECT_FALSE(Check->IsChecked());
	const float H = Combo->GetCachedDesiredSize().y;
	ASSERT_TRUE(Click({12, Top + H / 2}));
	ASSERT_TRUE(Combo->IsOpen());
	ASSERT_TRUE(Click({228, Top + H / 2}));
	EXPECT_FALSE(Combo->IsOpen());
	ASSERT_TRUE(Click({80, Top + H / 2}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {20, Top + H + 10}}));
	std::weak_ptr<MWidget> Option = Root.GetCapture();
	ASSERT_FALSE(Option.expired());
	Stack->SetEnabled(false);
	Root.Update();
	EXPECT_TRUE(Option.expired());
	EXPECT_FALSE(Combo->IsOpen());
	EXPECT_FALSE(Combo->GetSelection());
	EXPECT_EQ(Requests, 3);
}

TEST(FMonaControls, InteractionDisablingCancelsNumericDragAndDraft)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	std::vector<EMonaEdit> Events;
	auto Number = MNumericDrag::Create(3, 0, 20, [&](EMonaEdit Phase, int32) { Events.push_back(Phase); });
	Root.SetSurface({180, 40}, 1);
	Root.SetContent(Number);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {8, 8}}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {24, 8}}));
	Number->SetEnabled(false);
	EXPECT_EQ(Events, (std::vector{EMonaEdit::Begin, EMonaEdit::Preview, EMonaEdit::Cancel}));
	Number->SetEnabled(true);
	ASSERT_TRUE(Root.SetFocus(Number));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
	ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = '-'}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
	EXPECT_TRUE(Number->HasValidationError());
	EXPECT_TRUE(Number->HasFocusWithin());
	Number->SetEnabled(false);
	EXPECT_FALSE(Number->IsEditingText());
	EXPECT_FALSE(Root.GetFocus());
	EXPECT_EQ(Number->GetValue(), 3);
	EXPECT_EQ(Events.size(), 3u);
}

TEST(FMonaControls, ComboCanReserveItsWidestOptionAcrossSelectionChanges)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	auto Combo = MNew<MComboBox>(MComboBox::FArguments{}.Caption("Type").Options({"All", "Very long category"}).OnSelect({}));
	Combo->SetSelection(0);
	Root.SetSurface({480, 60}, 1);
	ASSERT_TRUE(Root.SetContent(Combo));
	Root.Update();
	const float Short = Combo->GetCachedDesiredSize().x;
	Combo->SetFitOptions(true);
	Root.Update();
	const float Reserved = Combo->GetCachedDesiredSize().x;
	EXPECT_GT(Reserved, Short);
	Combo->SetSelection(1);
	Root.Update();
	EXPECT_EQ(Combo->GetCachedDesiredSize().x, Reserved);
	Combo->SetFitOptions(false);
	Combo->SetSelection(0);
	Root.Update();
	EXPECT_EQ(Combo->GetCachedDesiredSize().x, Short);
}

TEST(FMonaControls, CheckBoxAndComboBoxSeparateNavigationFromPublication)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({360, 500}, 1));
	auto Stack = std::make_shared<MVerticalBox>();
	int Changes = 0;
	auto Check = MCheckBox::Create("Enabled", false, [&](bool Next) {
		EXPECT_TRUE(Next);
		++Changes;
	});
	std::vector<size_t> Picks;
	auto Combo = MNew<MComboBox>(MComboBox::FArguments{}.Caption("State").Options(std::vector<std::string>{"Same", "Same", "Third"})
		.OnSelect([&](size_t Index) { Picks.push_back(Index); }));
	Combo->SetSelection(0);
	Stack->AddChild(Check);
	Stack->AddChild(Combo);
	ASSERT_TRUE(Root.SetContent(Stack));
	Root.Update();
	auto Key = [&](EKey Code) { return Root.Dispatch({EMonaInput::KeyDown, {}, Code}); };
	auto Press = [&](float Y) { return Root.Dispatch({EMonaInput::Down, {30, Y}}); };
	auto Release = [&](float Y) { return Root.Dispatch({EMonaInput::Up, {30, Y}}); };
	ASSERT_TRUE(Press(8));
	Root.CancelInteraction();
	Release(8);
	EXPECT_EQ(Changes, 0);
	ASSERT_TRUE(Press(8) && Release(8));
	EXPECT_EQ(Changes, 1);
	ASSERT_TRUE(Key(EKey::Space));
	Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::Space, .bRepeat = true});
	Check->SetChecked(true);
	EXPECT_TRUE(Check->IsChecked());
	EXPECT_EQ(Changes, 2);
	ASSERT_TRUE(Key(EKey::Tab));
	ASSERT_EQ(Root.GetFocus(), Combo);
	const float Height = Combo->GetCachedDesiredSize().y;
	const float Header = Check->GetCachedDesiredSize().y + Height / 2;
	ASSERT_TRUE(Key(EKey::Enter) && Key(EKey::Down));
	EXPECT_TRUE(Combo->IsOpen());
	EXPECT_EQ(Combo->GetSelection(), 0u);
	ASSERT_TRUE(Key(EKey::Escape));
	EXPECT_FALSE(Combo->IsOpen());
	ASSERT_TRUE(Key(EKey::Space) && Key(EKey::Down) && Key(EKey::Tab));
	EXPECT_FALSE(Combo->IsOpen());
	EXPECT_TRUE(Picks.empty());
	ASSERT_TRUE(Press(Header) && Release(Header));
	Root.Update();
	ASSERT_TRUE(Combo->IsOpen());
	ASSERT_TRUE(Press(Header + Height * 2));
	Root.CancelInteraction();
	EXPECT_FALSE(Combo->IsOpen());
	EXPECT_TRUE(Picks.empty());
	ASSERT_TRUE(Press(Header) && Release(Header));
	ASSERT_TRUE(Press(Header + Height * 2) && Release(Header + Height * 2));
	EXPECT_EQ(Picks, (std::vector<size_t>{1}));
	Combo->SetSelection(1);
	ASSERT_TRUE(Key(EKey::Enter) && Key(EKey::Down) && Key(EKey::Enter));
	EXPECT_EQ(Picks, (std::vector<size_t>{1, 2}));
	EXPECT_FALSE(Combo->IsOpen());
}

TEST(FMonaControls, MenuBarTransfersOnlyBetweenVisiblePeersAndConsumesOutsidePresses)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	auto Bar = std::make_shared<MMultiBoxWidget>();
	auto Make = [](const char* Name) {
		return MMenuAnchor::CreateMenu(Name, {{"Action"}});
	};
	auto File = Make("File"), Edit = Make("Edit"), Disabled = Make("Disabled"), Help = Make("Help");
	auto More = Make("Commands"), Other = Make("Other");
	ASSERT_TRUE(Bar->AddMenu(File) && Bar->AddMenu(Edit) && Bar->AddMenu(Disabled) && Bar->AddMenu(Help));
	ASSERT_TRUE(Bar->SetOverflow(More));
	Disabled->SetEnabled(false);
	auto Row = std::make_shared<MHorizontalBox>();
	Row->AddChild(Bar, FMonaBoxSize::Fill());
	Row->AddChild(Other);
	ASSERT_TRUE(Root.SetContent(Row));
	Root.SetPopupWorkArea(FMonaRect{{-100, -100}, {900, 600}});
	for (float Scale : {1.f, 1.5f, 2.f})
	{
		Root.SetSurface({600, 32}, Scale);
		Root.Update();
		auto Point = [&](const auto& Menu) {
			const auto Clip = Menu->GetArrangedGeometry().Clip;
			return (Clip.Min + Clip.Max) * (.5f * Scale);
		};
		auto Click = [&](const auto& Menu) {
			const auto Pos = Point(Menu);
			Root.Dispatch({EMonaInput::Down, Pos});
			Root.Dispatch({EMonaInput::Up, Pos});
			Root.Update();
		};
		auto Move = [&](const auto& Menu) {
			Root.Dispatch({EMonaInput::Move, Point(Menu)});
			Root.Update();
		};
		auto Key = [&](EKey Code) { return Root.Dispatch({EMonaInput::KeyDown, {}, Code}); };
		Move(File);
		EXPECT_FALSE(Bar->GetOpenMenu());
		Click(File);
		ASSERT_EQ(Bar->GetOpenMenu(), File);
		Tests::CaptureMonaBaseline(std::format("popup-{}", Scale), Root, [&](int I) {
			Root.Dispatch({EMonaInput::Move, Point(I % 2 ? File : Edit)});
			return FVector2f{600, 32};
		}, [&](int I) {
			EXPECT_EQ(Bar->GetOpenMenu(), I % 2 ? File : Edit);
			EXPECT_EQ(Root.GetFocus(), I % 2 ? File : Edit);
		}, Scale);
		Click(Edit);
		ASSERT_EQ(Bar->GetOpenMenu(), Edit);
		Move(Disabled);
		EXPECT_EQ(Bar->GetOpenMenu(), Edit);
		Move(File);
		ASSERT_EQ(Bar->GetOpenMenu(), File);
		EXPECT_EQ(Root.GetFocus(), File);
		EXPECT_EQ(Root.GetMenuCount(), 1u);
		Click(File);
		EXPECT_EQ(Bar->GetOpenMenu(), File);
		ASSERT_TRUE(Key(EKey::Left));
		EXPECT_EQ(Bar->GetOpenMenu(), Help);
		ASSERT_TRUE(Key(EKey::Left));
		EXPECT_EQ(Bar->GetOpenMenu(), Edit);
		ASSERT_TRUE(Key(EKey::Right));
		EXPECT_EQ(Bar->GetOpenMenu(), Help);
		Move(Other);
		EXPECT_EQ(Bar->GetOpenMenu(), Help);
		Click(Other);
		EXPECT_FALSE(Other->IsOpen());
		EXPECT_EQ(Root.GetMenuCount(), 0u);
		Root.SetSurface({File->GetCachedDesiredSize().x + More->GetCachedDesiredSize().x +
			Other->GetCachedDesiredSize().x + 2, 32}, Scale);
		Root.Update();
		ASSERT_TRUE(More->GetArrangedGeometry().IsArranged());
		Click(File);
		Move(More);
		EXPECT_EQ(Bar->GetOpenMenu(), More);
		ASSERT_TRUE(Key(EKey::Escape));
		Move(File);
		EXPECT_EQ(Root.GetMenuCount(), 0u);
	}
}

TEST(FMonaControls, OpenMenuFollowsCommandAvailabilityAndVisibility)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	Root.SetSurface({360, 240}, 1);
	auto List = std::make_shared<FMonaUICommandList>();
	FMonaInputBindingManager Manager;
	ASSERT_TRUE(Manager.RegisterContext({"Workspace"}));
	auto Command = Manager.RegisterCommand("Workspace", "Toggle", {}, "Play", "Stop");
	bool Enabled = true, Checked = false, Visible = true;
	int Calls = 0;
	ASSERT_TRUE(List->MapAction(Command, {
		.Execute = [&] { ++Calls; }, .CanExecute = [&] { return Enabled; },
		.IsChecked = [&] { return Checked; }, .IsVisible = [&] { return Visible; }}));
	bool SwitchTarget = false;
	int Target = 0;
	auto Toggle = FMonaMenuEntry::FromCommand(List, Command, [&] {
		if (SwitchTarget) ++Target;
		return true;
	});
	auto Menu = MMenuAnchor::CreateMenu("Commands", {Toggle, {"Fallback", {[&] { Calls += 10; }}}},
		[&] { return [&, Opened = Target] { return Target == Opened; }; });
	auto Bar = std::make_shared<MVerticalBox>();
	Bar->AddChild(Menu);
	ASSERT_TRUE(Root.SetContent(Bar));
	ASSERT_TRUE(Root.SetFocus(Menu));
	auto Key = [&](EKey Code) { return Root.Dispatch({EMonaInput::KeyDown, {}, Code}); };
	ASSERT_TRUE(Key(EKey::Enter));
	const auto Before = Root.Update();
	Checked = true;
	EXPECT_NE(Root.Update(), Before);
	Visible = false;
	Root.Update();
	ASSERT_TRUE(Key(EKey::Enter));
	EXPECT_EQ(Calls, 10);
	ASSERT_TRUE(Key(EKey::Enter));
	Visible = true;
	Root.Update();
	ASSERT_TRUE(Key(EKey::Up));
	Enabled = false;
	ASSERT_TRUE(Key(EKey::Enter));
	EXPECT_EQ(Calls, 10);
	Root.Update();
	ASSERT_TRUE(Key(EKey::Enter));
	EXPECT_EQ(Calls, 20);
	Enabled = true;
	ASSERT_TRUE(Key(EKey::Enter) && Key(EKey::Enter));
	EXPECT_EQ(Calls, 21);
	SwitchTarget = true;
	ASSERT_TRUE(Key(EKey::Enter) && Key(EKey::Enter));
	EXPECT_EQ(Calls, 21);
}

TEST(FMonaControls, MenuStackNavigatesAndDismissesOneBranchAtATime)
{
	using namespace Durin;
	for (bool Native : {false, true})
	{
		FMonaWidgetRoot Root;
		Root.SetSurface({640, 400}, 1);
		if (Native) Root.SetPopupWorkArea(FMonaRect{{-100, -100}, {800, 600}});
		int Calls = 0;
		bool Enabled = true;
		auto Leaves = std::make_shared<const FMonaMenu>(FMonaMenu{
			{"Unavailable", {.CanExecute = [] { return false; }}}, {"Action", {[&] { ++Calls; }}}});
		auto Branch = std::make_shared<const FMonaMenu>(FMonaMenu{
			{"Tools", {.CanExecute = [&] { return Enabled; }}, Leaves}});
		auto Anchor = MMenuAnchor::CreateMenu("Main", {{"Window", {}, Branch}});
		auto Bar = std::make_shared<MVerticalBox>();
		Bar->AddChild(Anchor);
		ASSERT_TRUE(Root.SetContent(Bar));
		ASSERT_TRUE(Root.SetFocus(Anchor));
		auto Key = [&](EKey Code) { return Root.Dispatch({EMonaInput::KeyDown, {}, Code}); };
		ASSERT_TRUE(Key(EKey::Enter) && Key(EKey::Right) && Key(EKey::Right));
		auto Open = Root.Update();
		ASSERT_EQ(Root.GetMenuCount(), 3u);
		EXPECT_EQ(Root.GetFocus(), Anchor);
		EXPECT_EQ(bool(Root.GetPopupLayer(2).Elements), Native);
		EXPECT_EQ(Root.Update(), Open);
		ASSERT_TRUE(Key(EKey::Escape));
		EXPECT_EQ(Root.GetMenuCount(), 2u);
		ASSERT_TRUE(Key(EKey::Left));
		EXPECT_EQ(Root.GetMenuCount(), 1u);
		ASSERT_TRUE(Key(EKey::Right) && Key(EKey::Enter) && Key(EKey::Enter));
		EXPECT_EQ(Calls, 1);
		EXPECT_EQ(Root.GetMenuCount(), 0u);
		ASSERT_TRUE(Key(EKey::Enter) && Key(EKey::Right) && Key(EKey::Right));
		Enabled = false;
		ASSERT_TRUE(Key(EKey::Enter));
		EXPECT_EQ(Calls, 1);
		EXPECT_EQ(Root.GetMenuCount(), 2u);
		auto Disabled = Root.Update();
		EXPECT_EQ(Root.Update(), Disabled);
		ASSERT_TRUE(Key(EKey::Enter));
		EXPECT_EQ(Calls, 1);
		Root.CancelInteraction();
		EXPECT_EQ(Root.GetMenuCount(), 0u);
		EXPECT_FALSE(Anchor->IsOpen());
	}
}

TEST(FMonaControls, MenuStackReplacesHoveredSiblingAndGuardsTheWholeChain)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	Root.SetSurface({160, 60}, 1.5f);
	Root.SetPopupWorkArea(FMonaRect{{-500, -400}, {200, 600}});
	int Chosen = -1;
	bool Current = true;
	FMonaMenu Entries;
	for (int I = 0; I < 2; ++I)
	{
		auto Actions = std::make_shared<const FMonaMenu>(FMonaMenu{
			{"Long command title", {[&, I] { Chosen = I; }}}});
		Entries.push_back({.Label = "Group", .SubMenu = Actions});
	}
	auto Anchor = MMenuAnchor::CreateMenu("Main", std::move(Entries),
		[&] { return [&] { return Current; }; });
	ASSERT_TRUE(Root.SetContent(Anchor));
	ASSERT_TRUE(Root.SetFocus(Anchor));
	auto Key = [&](EKey Code) { return Root.Dispatch({EMonaInput::KeyDown, {}, Code}); };
	ASSERT_TRUE(Key(EKey::Enter));
	Root.Update();
	const auto Menu = Root.GetPopupLayer().Bounds;
	auto Move = [&](float Fraction) {
		Root.Dispatch({EMonaInput::Move, (Menu.Min + (Menu.Max - Menu.Min) * FVector2f{.5f, Fraction}) * 1.5f});
		Root.Update();
	};
	Move(.25f);
	ASSERT_EQ(Root.GetMenuCount(), 2u);
	const auto First = Root.GetPopupLayer(1);
	EXPECT_LE(First.Bounds.Max.x, Menu.Min.x);
	Move(.75f);
	ASSERT_EQ(Root.GetMenuCount(), 2u);
	const auto Second = Root.GetPopupLayer(1);
	EXPECT_GT(Second.Bounds.Min.y, First.Bounds.Min.y);
	auto Point = (Second.Bounds.Min + Second.Bounds.Max) * .75f;
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, Point}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, Point}));
	EXPECT_EQ(Chosen, 1);
	EXPECT_EQ(Root.GetMenuCount(), 0u);
	ASSERT_TRUE(Key(EKey::Enter) && Key(EKey::Right));
	Current = false;
	ASSERT_TRUE(Key(EKey::Enter));
	EXPECT_EQ(Chosen, 1);
	EXPECT_EQ(Root.GetMenuCount(), 0u);
	Current = true;
	ASSERT_TRUE(Key(EKey::Enter) && Key(EKey::Right));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {270, 300}}));
	EXPECT_EQ(Root.GetMenuCount(), 0u);
}

TEST(FMonaControls, SubMenuIntentProtectsMatureBranchesInBothDirections)
{
	using namespace Durin;
	for (bool Left : {false, true})
	{
		FMonaWidgetRoot Root;
		Root.SetSurface({160, 60}, 1.5f);
		Root.SetPopupWorkArea(FMonaRect{{-500, -400}, {Left ? 170.f : 700.f, 600}});
		auto Model = std::make_shared<const FMonaMenu>(FMonaMenu{{"Long command title"}});
		auto Anchor = MMenuAnchor::CreateMenu("Main", {{"Group", {}, Model}, {"Group", {}, Model}});
		ASSERT_TRUE(Root.SetContent(Anchor));
		ASSERT_TRUE(Root.SetFocus(Anchor));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}, 0));
		Root.Update(0, 0);
		const auto Bounds = Root.GetPopupLayer().Bounds;
		auto Move = [&](double Time, float Along, float Row) {
			const auto Fraction = FVector2f{Left ? 1 - Along : Along, Row};
			const auto Point = Bounds.Min + (Bounds.Max - Bounds.Min) * Fraction;
			Root.Dispatch({EMonaInput::Move, Point * 1.5f}, Time);
			Root.Update(0, Time);
		};
		Move(1, .2f, .25f);
		ASSERT_EQ(Root.GetMenuCount(), 2u);
		const auto First = Root.GetPopupLayer(1).Bounds;
		EXPECT_EQ(First.Min.x < Bounds.Min.x, Left);
		// A quick sweep must not get stuck on a newly opened menu.
		Move(1.5, .3f, .75f);
		const auto Second = Root.GetPopupLayer(1).Bounds;
		ASSERT_GT(Second.Min.y, First.Min.y);
		Move(2.1, .4f, .25f);
		EXPECT_EQ(Root.GetPopupLayer(1).Bounds, Second);
		Move(2.4, .7f, .25f);
		auto Waiting = Root.GetSnapshot();
		EXPECT_EQ(Root.Update(0, 2.599), Waiting);
		EXPECT_EQ(Root.GetPopupLayer(1).Bounds, Second);
		// Stationary expiry uses the original entry deadline, even on a clean frame.
		Root.Update(0, 2.6);
		EXPECT_EQ(Root.GetPopupLayer(1).Bounds, First);
		Move(3.2, .1f, .75f);
		EXPECT_EQ(Root.GetPopupLayer(1).Bounds, Second);
		// Slate treats a vertical move as rightward.
		Move(4, .1f, .25f);
		EXPECT_EQ(Root.GetPopupLayer(1).Bounds, Left ? First : Second);
	}
}

TEST(FMonaControls, PopupPlacementUsesWorkBoundsAndFlipsAtDesktopEdges)
{
	using namespace Durin;
	const FMonaRect Area{{-500, -300}, {200, 120}};
	EXPECT_EQ(CalculatePopupWindowPosition({{100, 90}, {170, 115}}, {180, 150}, Area, EMonaPopupType::Menu),
		(FMonaRect{{20, -60}, {200, 90}}));
	EXPECT_EQ(CalculatePopupWindowPosition({{-470, -280}, {-320, -250}}, {50, 600}, Area, EMonaPopupType::Menu),
		(FMonaRect{{-470, -250}, {-320, 120}}));
	EXPECT_EQ(CalculatePopupWindowPosition({{-600, 80}, {-600, 104}}, {90, 64}, Area, EMonaPopupType::ToolTip),
		(FMonaRect{{-500, 16}, {-410, 80}}));
}

TEST(FMonaControls, ExternalMenuHasLocalPaintAndOwnerInputOutsideTheClient)
{
	using namespace Durin;
	for (float Scale : {1.f, 1.25f, 1.5f, 2.f})
	{
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({160, 40}, Scale));
		Root.SetPopupWorkArea(FMonaRect{{-400, -400}, {400, 48}});
		std::vector<size_t> Picks;
		auto Combo = MNew<MComboBox>(MComboBox::FArguments{}.Caption("Mode").Options({"One", "Two"}).OnSelect([&](size_t Index) { Picks.push_back(Index); }));
		ASSERT_TRUE(Root.SetContent(Combo));
		ASSERT_TRUE(Root.SetFocus(Combo));
		Root.Update();
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
		auto Base = Root.Update();
		const auto Layer = Root.GetPopupLayer();
		ASSERT_TRUE(Layer.Elements);
		ASSERT_FALSE(Layer.Elements->empty());
		EXPECT_LT(Layer.Bounds.Min.y, 0);
		EXPECT_EQ(Layer.Bounds.Max.y, 0);
		EXPECT_EQ(Root.Update(), Base);
		EXPECT_EQ(Root.GetPopupLayer().Elements, Layer.Elements);
		const auto Point = (Layer.Bounds.Min + FVector2f{12, 10}) * Scale;
		ASSERT_TRUE(Root.Pick(Point));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, Point}));
		EXPECT_TRUE(Root.GetCapture());
		EXPECT_EQ(Root.GetFocus(), Combo);
		ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, Point}));
		Root.Update();
		EXPECT_EQ(Picks, (std::vector<size_t>{0}));
		EXPECT_FALSE(Root.GetPopupLayer().Elements);
		EXPECT_FALSE(Root.Pick(Point));
		EXPECT_FALSE(Root.GetCapture());
	}
}

TEST(FMonaControls, ExternalHintPublishesWithoutCopyingOwnerAndCanFallBack)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	FMonaToolTipPresenter Tips;
	auto Button = MNew<MButton>({.Caption = "Save", .OnClick = [] {}});
	Button->SetToolTipText("Save this document");
	ASSERT_TRUE(Root.SetContent(Button));
	Root.SetSurface({150, 60}, 1);
	Root.SetPopupWorkArea(FMonaRect{{-200, -100}, {600, 400}});
	Root.Dispatch({EMonaInput::Move, {146, 55}});
	auto Base = Root.Update();
	EXPECT_EQ(Tips.Update(Root, 0), Base);
	Root.Update(0, .2);
	EXPECT_EQ(Tips.Update(Root, .2), Base);
	const auto Layer = Tips.GetPopupLayer();
	ASSERT_TRUE(Layer.Elements);
	EXPECT_GT(Layer.Bounds.Min.x, 150);
	EXPECT_FALSE(Root.Pick(Layer.Bounds.Min));
	Root.SetPopupWorkArea({});
	Root.Update(0, .3);
	EXPECT_NE(Tips.Update(Root, .3), Base);
	EXPECT_FALSE(Tips.GetPopupLayer().Elements);
}

TEST(FMonaControls, PopupTracksAnchorWithoutMovingRowsOrClickingThrough)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({240, 400}, 1));
	auto Stack = std::make_shared<MVerticalBox>();
	int Clicks = 0;
	auto First = MNew<MButton>({.Caption = "First", .OnClick = [&] { ++Clicks; }});
	Stack->AddChild(First);
	for (int I = 0; I < 3; ++I) Stack->AddChild(std::make_shared<MLabel>("Row"));
	std::vector<size_t> Picks;
	auto Combo = MNew<MComboBox>(MComboBox::FArguments{}.Caption("State").Options(std::vector<std::string>(20, "Same"))
		.OnSelect([&](size_t Index) {
			Picks.push_back(Index);
			Root.SetContent(std::make_shared<MLabel>("Replacement"));
		}));
	Stack->AddChild(Combo);
	auto Last = MNew<MButton>({.Caption = "Last", .OnClick = [&] { ++Clicks; }});
	Stack->AddChild(Last);
	ASSERT_TRUE(Root.SetContent(Stack));
	ASSERT_TRUE(Root.SetFocus(Combo));
	Root.Update();
	auto Key = [&](EKey Code) { return Root.Dispatch({EMonaInput::KeyDown, {}, Code}); };
	const auto Size = Stack->GetCachedDesiredSize();
	const float Bottom = Size.y - Last->GetCachedDesiredSize().y / 2;
	ASSERT_TRUE(Root.SetSurface({240, Size.y}, 1));
	ASSERT_TRUE(Key(EKey::Enter));
	const auto Open = Root.Update();
	EXPECT_EQ(Root.Update(), Open);
	EXPECT_EQ(Stack->GetCachedDesiredSize(), Size);
	Combo->SetStyle({.Option = {.Label = {.Text = {.Foreground = 0xff997733}}}});
	const auto Recolored = Root.Update();
	EXPECT_EQ(Recolored->back().Color, 0xff997733u);
	EXPECT_EQ(Recolored->back().Bounds, Open->back().Bounds);
	EXPECT_NE(Root.Pick({10, 5}), First);
	ASSERT_TRUE(Root.Pick({10, Bottom}));
	EXPECT_EQ(Root.Pick({10, Bottom})->GetParent(), Last);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {10, Bottom}}));
	Root.Dispatch({EMonaInput::Up, {10, Bottom}});
	EXPECT_FALSE(Combo->IsOpen());
	EXPECT_EQ(Clicks, 0);
	EXPECT_EQ(Root.GetFocus(), Combo);
	ASSERT_TRUE(Key(EKey::Enter) && Key(EKey::Up));
	ASSERT_TRUE(Root.SetSurface({240, Size.y}, 1.5f));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Wheel, {12, 12}, {}, 1}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {12, 12}}));
	ASSERT_TRUE(Root.GetCapture());
	Root.CancelInteraction();
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_FALSE(Combo->IsOpen());
	EXPECT_TRUE(Picks.empty());
	ASSERT_TRUE(Root.SetFocus(Combo));
	ASSERT_TRUE(Key(EKey::Enter) && Key(EKey::Up) && Key(EKey::Enter));
	EXPECT_EQ(Picks, (std::vector<size_t>{19}));
	EXPECT_FALSE(Combo->IsOpen());
	EXPECT_FALSE(Root.GetFocus());
}

TEST(FMonaControls, PopupAndTypingReuseCleanSnapshots)
{
	using namespace Durin;
	using Clock = std::chrono::steady_clock;
	using Us = std::chrono::duration<double, std::micro>;
	ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
	struct FRestoreApplication
	{
		std::shared_ptr<FGenericApplication> Previous = GApp;
		~FRestoreApplication() { Mona::FMonaApplication::Shutdown(); GApp = std::move(Previous); }
	} Restore;
	Mona::FMonaApplication::Create();
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({240, 200}, 1));
	auto Stack = std::make_shared<MVerticalBox>();
	auto Field = std::make_shared<MEditableText>("seed", MEditableText::FCommit{});
	Stack->AddChild(Field);
	ASSERT_TRUE(Root.SetContent(Stack));
	const auto* Path = std::getenv("DURIN_MONA_CONTROLS");
	std::ofstream Out;
	if (Path)
	{
		Out.open(Path, std::ios::out | std::ios::noreplace);
		ASSERT_TRUE(Out);
		Out << "typing_us,popup_us,idle_us,reopen_us\n";
	}
	for (int I = 0; I < (Path ? 3 * 780 : 1); ++I)
	{
		auto Combo = MNew<MComboBox>(MComboBox::FArguments{}.Caption("Mode").Options(std::vector<std::string>{"A", "B", "C"}).OnSelect([](size_t) {}));
		ASSERT_TRUE(Stack->AddChild(Combo));
		ASSERT_TRUE(Root.SetFocus(Field));
		Root.Update();
		const auto Start = Clock::now();
		const bool Typed = Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = 'x'});
		Root.Update();
		const auto Typing = Us(Clock::now() - Start).count();
		ASSERT_TRUE(Typed);
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Escape}));
		ASSERT_TRUE(Root.SetFocus(Combo));
		Root.Update();
		const auto Before = Clock::now();
		const bool Opened = Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter});
		const auto Snapshot = Root.Update();
		const auto End = Clock::now();
		const auto Clean = Root.Update();
		const auto Idle = Us(Clock::now() - End).count();
		ASSERT_TRUE(Opened && Combo->IsOpen());
		EXPECT_EQ(Snapshot, Clean);
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Escape}));
		Root.Update();
		const auto Again = Clock::now();
		const bool Reopened = Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter});
		Root.Update();
		const auto Reopen = Us(Clock::now() - Again).count();
		ASSERT_TRUE(Reopened && Combo->IsOpen());
		ASSERT_TRUE(Stack->RemoveChild(Combo));
		EXPECT_FALSE(Combo->IsOpen());
		if (I % 780 >= 180) Out << Typing << ',' << Us(End - Before).count() << ',' << Idle << ',' << Reopen << '\n';
	}
}

TEST(FMonaControls, CompoundButtonRoutesContentAndPaddingOnce)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({180, 50}, 1));
	int Outer = 0, Inner = 0;
	auto Nested = MNew<MButton>({.Caption = "Child", .OnClick = [&] { ++Inner; }});
	std::shared_ptr<MButton> Button;
	Button = MNew<MButton>({.OnClick = [&] {
		if (++Outer == 2) Button->SetContent(Nested);
	}});
	auto Row = std::make_shared<MHorizontalBox>();
	auto Label = std::make_shared<MLabel>("Label", FMonaLabelStyle{.Padding = 0});
	Row->AddChild(std::make_shared<MBox>(FVector2f{12, 12}, 1));
	Row->AddChild(Label, FMonaBoxSize::Fill());
	ASSERT_TRUE(Button->SetContent(Row, {.Padding = {4, 4, 4, 4}}));
	ASSERT_TRUE(Root.SetContent(Button));
	const auto Initial = Root.Update();
	const auto Size = Button->GetCachedDesiredSize();
	Button->SetFrameStyle({.Background = FMonaBrush::Solid(0xff123456)});
	const auto Repaint = Root.Update();
	EXPECT_EQ(Repaint->front().Color, 0xff123456u);
	EXPECT_EQ(Initial->back().Bounds, Repaint->back().Bounds);
	EXPECT_EQ(Repaint, Root.Update());
	EXPECT_EQ(Root.Pick({30, 12}), Label);
	auto Press = [&](float X) { return Root.Dispatch({EMonaInput::Down, {X, 12}}); };
	auto Release = [&](float X) { return Root.Dispatch({EMonaInput::Up, {X, 12}}); };
	ASSERT_TRUE(Press(30));
	EXPECT_EQ(Root.GetCapture(), Button);
	Root.Update();
	EXPECT_EQ(Size, Button->GetCachedDesiredSize());
	Root.CancelInteraction();
	Release(30);
	EXPECT_EQ(Outer, 0);
	ASSERT_TRUE(Press(30) && Release(30));
	ASSERT_TRUE(Press(1) && Release(1));
	EXPECT_FALSE(Row->GetParent());
	ASSERT_TRUE(Press(30) && Release(30));
	EXPECT_EQ(Inner, 1);
	EXPECT_EQ(Outer, 2);
}

namespace
{
	using namespace Durin;
	struct FRevealTarget final : MBox
	{
		using MBox::MBox;
		auto SupportsKeyboardFocus() const -> bool override { return true; }
	};
}

TEST(FMonaControls, ProjectsAnOffscreenSplitPaneBeforeScrollingItsRow)
{
	using namespace Durin;
	auto Target = std::make_shared<FRevealTarget>(FVector2f{40, 20}, 1);
	auto Grid = std::make_shared<MGridPanel>();
	Grid->AddChild(std::make_shared<MBox>(FVector2f{40, 100}, 2));
	Grid->AddChild(Target, {.Row = 1});
	Grid->AddChild(std::make_shared<MBox>(FVector2f{40, 80}, 3), {.Row = 2});
	auto Split = MNew<MSplitter>(EMonaOrientation::Horizontal, {.Panes = {{Grid, 1.f, 20}, {std::make_shared<MBox>(FVector2f{40, 10}, 4), 1.f, 20}}});
	auto Stack = std::make_shared<MScrollBox>();
	Stack->AddChild(std::make_shared<MBox>(FVector2f{100, 200}, 5));
	Stack->AddChild(Split);
	FMonaWidgetRoot Root;
	Root.SetSurface({100, 40}, 1);
	Root.SetContent(Stack);
	auto Published = Root.Update();
	ASSERT_TRUE(Root.SetFocus(Target));
	EXPECT_EQ(Stack->GetOffset(), 280);
	EXPECT_EQ(Root.GetSnapshot(), Published);
	EXPECT_EQ(Root.Pick({5, 39}), Target);
	EXPECT_EQ(Split->GetShare(0), 1.f);
	EXPECT_FALSE(Root.GetCapture());
}

TEST(FMonaControls, RevealsClippedGridDescendantsInsideOutAndStopsWhenIdle)
{
	using namespace Durin;
	struct FViewport final : MPanel
	{
		auto ComputeDesiredSize() const -> FVector2f override { return {80, 50}; }
	};
	auto Outer = std::make_shared<MScrollBox>();
	auto Inner = std::make_shared<MScrollBox>(100);
	auto View = std::make_shared<FViewport>();
	auto Grid = std::make_shared<MGridPanel>();
	auto First = std::make_shared<FRevealTarget>(FVector2f{80, 10}, 1);
	auto Last = std::make_shared<FRevealTarget>(FVector2f{80, 20}, 2);
	auto Huge = std::make_shared<FRevealTarget>(FVector2f{80, 90}, 3);
	Outer->AddChild(std::make_shared<MBox>(FVector2f{80, 100}, 0));
	Outer->AddChild(View);
	View->AddChild(Inner);
	Inner->AddChild(Grid);
	Grid->AddChild(First);
	Grid->AddChild(std::make_shared<MBox>(FVector2f{80, 100}, 0), {.Row = 1});
	Grid->AddChild(Last, {.Row = 2});
	Grid->AddChild(Huge, {.Row = 3});
	FMonaWidgetRoot Root;
	Root.SetSurface({80, 40}, 1);
	Root.SetContent(Outer);
	ASSERT_TRUE(Root.SetFocus(Last));
	Root.Update();
	EXPECT_EQ(Inner->GetOffset(), 95);
	EXPECT_EQ(Outer->GetOffset(), 100);
	EXPECT_EQ(Root.Pick({5, 15}), Last);
	EXPECT_EQ(Root.Pick({5, 34}), Last);
	const auto Settled = Root.Update();
	EXPECT_EQ(Root.Update(), Settled);
	ASSERT_TRUE(Root.Navigate(EMonaNavigation::Up));
	EXPECT_EQ(Root.GetFocus(), First);
	EXPECT_EQ(Root.Pick({5, 0}), First);
	ASSERT_TRUE(Root.Navigate(EMonaNavigation::Down));
	EXPECT_EQ(Root.GetFocus(), Last);
	Root.Update();
	ASSERT_TRUE(Root.SetFocus(Huge));
	EXPECT_EQ(Root.Pick({5, 0}), Huge);
	EXPECT_EQ(Inner->GetOffset(), 130);
	Inner->ScrollBy(10);
	Root.Update();
	EXPECT_EQ(Inner->GetOffset(), 140);
}

TEST(FMonaControls, VirtualNavigationCanMoveAnAncestorAndRevokesStaleRequests)
{
	using namespace Durin;
	struct FViewport final : MPanel
	{
		auto ComputeDesiredSize() const -> FVector2f override { return {80, 100}; }
	};
	FMonaWidgetRoot Root;
	auto Stack = std::make_shared<MScrollBox>();
	auto View = std::make_shared<FViewport>();
	auto Redirect = MNew<MButton>({.Caption = "Other", .OnClick = {}});
	std::function<void()> DuringBind;
	auto List = std::make_shared<MListView>(20.f, [&](int32, std::shared_ptr<MWidget> Row) {
		if (auto Callback = std::exchange(DuringBind, {})) Callback();
		if (Row) Row->SetEnabled(true);
		return Row ? Row : MNew<MButton>({.Caption = "Row", .OnClick = {}});
	});
	List->RefreshItems(10000);
	View->AddChild(List);
	Stack->AddChild(View);
	Stack->AddChild(Redirect);
	Root.SetSurface({80, 40}, 1);
	Root.SetContent(Stack);
	Root.Update();
	ASSERT_TRUE(Root.SetFocus(List->GetVisibleRow(1)));
	ASSERT_TRUE(Root.Navigate(EMonaNavigation::Down));
	EXPECT_EQ(List->GetOffset(), 0);
	EXPECT_EQ(Stack->GetOffset(), 20);
	ASSERT_TRUE(Root.GetFocus());
	EXPECT_EQ(Root.GetFocus(), List->GetVisibleRow(2));
	DuringBind = [&] { Root.GetFocus()->SetEnabled(false); };
	EXPECT_TRUE(Root.Navigate(EMonaNavigation::Down));
	EXPECT_FALSE(Root.GetFocus());
	ASSERT_TRUE(Root.SetFocus(List->GetVisibleRow(3)));
	DuringBind = [&] { Root.SetFocus(Redirect); };
	EXPECT_TRUE(Root.Navigate(EMonaNavigation::Down));
	EXPECT_EQ(Root.GetFocus(), Redirect);
	Stack->ScrollBy(-1000);
	Root.Update();
	ASSERT_TRUE(Root.SetFocus(List->GetVisibleRow(1)));
	DuringBind = [&] {
		Root.SetContent({});
		Root.SetContent(Stack);
	};
	EXPECT_TRUE(Root.Navigate(EMonaNavigation::Down));
	EXPECT_FALSE(Root.GetFocus());
}

TEST(FMonaControls, VirtualNavigationFollowsItemsAndHandlesInterruptedBinding)
{
	using namespace Durin;
	struct FTarget final : MBox
	{
		FTarget() : MBox({80, 20}, 1) {}
		auto SupportsKeyboardFocus() const -> bool override { return true; }
	};
	FMonaWidgetRoot Root;
	std::function<void()> DuringBind;
	bool Fail = false;
	auto List = std::make_shared<MListView>(20.f, [&](int32, std::shared_ptr<MWidget> Row) -> std::shared_ptr<MWidget> {
		if (auto Callback = std::exchange(DuringBind, {})) Callback();
		if (Fail) return {};
		if (!Row)
		{
			auto Panel = std::make_shared<MPanel>();
			Panel->AddChild(std::make_shared<FTarget>());
			Row = Panel;
		}
		return Row;
	});
	List->RefreshItems(10000);
	Root.SetSurface({80, 40}, 1);
	Root.SetContent(List);
	Root.Update();
	ASSERT_TRUE(Root.Navigate(EMonaNavigation::Next));
	EXPECT_FALSE(Root.Navigate(EMonaNavigation::Up));
	ASSERT_TRUE(Root.Navigate(EMonaNavigation::Down));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Down}));
	ASSERT_TRUE(Root.GetFocus());
	EXPECT_EQ(Root.GetFocus()->GetParent(), List->GetVisibleRow(2));
	const auto Settled = Root.Update();
	EXPECT_EQ(Root.Update(), Settled);
	EXPECT_EQ(Root.GetFocus()->GetParent(), List->GetVisibleRow(2));
	ASSERT_TRUE(Root.Navigate(EMonaNavigation::Next));
	EXPECT_EQ(Root.GetFocus()->GetParent(), List->GetVisibleRow(1));
	ASSERT_TRUE(Root.Navigate(EMonaNavigation::Up));
	EXPECT_EQ(Root.GetFocus()->GetParent(), List->GetVisibleRow(0));
	List->ScrollBy(200000);
	Root.Update();
	ASSERT_TRUE(Root.Navigate(EMonaNavigation::Previous));
	EXPECT_EQ(Root.GetFocus()->GetParent(), List->GetVisibleRow(9999));
	EXPECT_FALSE(Root.Navigate(EMonaNavigation::Down));
	Root.SetSurface({80, 20}, 1);
	Root.Update();
	ASSERT_TRUE(Root.Navigate(EMonaNavigation::Next));
	ASSERT_TRUE(Root.Navigate(EMonaNavigation::Down));
	ASSERT_TRUE(Root.GetFocus());
	EXPECT_EQ(Root.GetFocus()->GetParent(), List->GetVisibleRow(9999));
	DuringBind = [&] { List->RefreshItems(10000); };
	EXPECT_TRUE(Root.Navigate(EMonaNavigation::Up));
	EXPECT_FALSE(Root.GetFocus());
	ASSERT_TRUE(Root.Navigate(EMonaNavigation::Next));
	DuringBind = [&] { Root.CancelInteraction(); };
	EXPECT_TRUE(Root.Navigate(EMonaNavigation::Up));
	EXPECT_FALSE(Root.GetFocus());
	ASSERT_TRUE(Root.Navigate(EMonaNavigation::Next));
	Fail = true;
	EXPECT_TRUE(Root.Navigate(EMonaNavigation::Up));
	EXPECT_FALSE(Root.GetFocus());
	Root.Update();
	EXPECT_FALSE(Root.GetFocus());
}

TEST(FMonaControls, NavigatesClippedStackAndActivatesOnce)
{
	using namespace Durin;
	int Clicks = 0;
	auto Stack = std::make_shared<MScrollBox>();
	auto First = MNew<MButton>({.Caption = "First", .OnClick = [&] { ++Clicks; }});
	auto Last = MNew<MButton>({.Caption = "Last", .OnClick = [&] { ++Clicks; }});
	Stack->AddChild(First);
	Stack->AddChild(std::make_shared<MBox>(FVector2f{20, 100}, 0));
	Stack->AddChild(Last);
	FMonaWidgetRoot Root;
	Root.SetSurface({200, 60}, 1);
	Root.SetContent(Stack);
	EXPECT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}));
	EXPECT_EQ(Root.GetFocus(), First);
	Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter});
	Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter, 0, EKeyModFlags::None, true});
	Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab});
	EXPECT_EQ(Root.GetFocus(), Last);
	EXPECT_GT(Stack->GetOffset(), 0);
	EXPECT_EQ(Root.Pick({5, 59}), Last);
	Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab, 0, EKeyModFlags::Shift});
	EXPECT_EQ(Root.GetFocus(), First);
	EXPECT_EQ(Stack->GetOffset(), 0);
	Root.Dispatch({EMonaInput::Down, {5, 5}});
	Root.Dispatch({EMonaInput::Up, {210, 5}});
	EXPECT_EQ(Clicks, 1);
	Root.Dispatch({EMonaInput::Down, {5, 5}});
	Root.Dispatch({EMonaInput::Up, {5, 5}});
	EXPECT_EQ(Clicks, 2);
	EXPECT_TRUE(Root.Dispatch({EMonaInput::Wheel, {5, 5}, EKey::None, -1}));
	EXPECT_EQ(Stack->GetOffset(), 36);
	Stack->ScrollBy(-36);
	Root.Dispatch({EMonaInput::Down, {5, 5}});
	Root.Dispatch({EMonaInput::Wheel, {5, 5}, EKey::None, -4});
	Root.Dispatch({EMonaInput::Up, {5, 5}});
	EXPECT_EQ(Clicks, 2);
}

TEST(FMonaControls, FractionalDragKeepsPrecisionAndReleasesOnRejection)
{
	using namespace Durin;
	int Begins = 0, Commits = 0, Cancels = 0;
	auto Drag = MNumericDrag::Create(-1.125, FMonaNumber{.Maximum = 1, .Step = 0.1, .Precision = 1},
		[&](EMonaEdit Phase, FNumericValue Value) -> std::optional<FNumericValue> {
			if (Phase == EMonaEdit::Begin) ++Begins;
			if (Phase == EMonaEdit::Commit) ++Commits;
			if (Phase == EMonaEdit::Cancel) ++Cancels;
			if (Phase == EMonaEdit::Preview && Value == 1) return {};
			return Value;
		});
	FMonaWidgetRoot Root;
	Root.SetSurface({150, 40}, 1);
	Root.SetContent(Drag);
	Root.Dispatch({EMonaInput::Down, {4, 4}});
	Root.Dispatch({EMonaInput::Up, {12, 4}});
	EXPECT_DOUBLE_EQ(Drag->GetNumber(), -0.925);
	Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Left});
	EXPECT_DOUBLE_EQ(Drag->GetNumber(), -1.025);
	Drag->SetNumber(-2.12345);
	Root.Dispatch({EMonaInput::Down, {4, 4}});
	Root.Dispatch({EMonaInput::Move, {200, 4}});
	EXPECT_FALSE(Root.GetCapture());
	EXPECT_DOUBLE_EQ(Drag->GetNumber(), -2.12345);
	EXPECT_EQ(Begins, 3);
	EXPECT_EQ(Commits, 2);
	EXPECT_EQ(Cancels, 1);
}

TEST(FMonaControls, BoundCaptionAndCheckStateFollowTheModelWithoutPublishingInput)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({240, 80}, 1));
	std::optional<bool> State;
	auto Check = MCheckBox::Create("Option", TAttribute<std::optional<bool>>::CreateLambda([&] { return State; }),
		[](bool) { ADD_FAILURE(); });
	auto Button = MNew<MButton>({.Caption = TAttribute<std::string>::CreateLambda([&] {
		return State.value_or(false) ? "Disable" : "Enable";
	}), .OnClick = {}});
	auto Stack = std::make_shared<MVerticalBox>();
	Stack->AddChild(Check);
	Stack->AddChild(Button);
	ASSERT_TRUE(Root.SetContent(Stack));
	Root.Update();
	EXPECT_TRUE(Check->IsUndetermined());
	EXPECT_EQ(Button->GetCaption(), "Enable");
	State = true;
	Root.Update();
	EXPECT_TRUE(Check->IsChecked());
	EXPECT_EQ(Button->GetCaption(), "Disable");
}

TEST(FMonaControls, SearchReportsOnlyChangesToVisibleText)
{
	using namespace Durin;
	std::vector<std::string> Queries;
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({240, 40}, 1));
	auto Search = MNew<MSearchBox>(MSearchBox::FArguments{}
		.OnTextChanged([&](std::string_view Text) { Queries.emplace_back(Text); }));
	ASSERT_TRUE(Root.SetContent(Search));
	ASSERT_TRUE(Root.SetFocus(Search->GetInput()));
	ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = 'a'}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
	ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = 'b'}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Escape}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Escape}));
	EXPECT_EQ(Queries, (std::vector<std::string>{"a", "ab", "a", ""}));
}

TEST(FMonaControls, SelectionFollowsOwnerWithoutSendingRequestsOrRetainingOwner)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	Root.SetSurface({240, 240}, 1);
	auto Model = std::make_shared<size_t>(1);
	int Requests = 0;
	auto Combo = MNew<MComboBox>(MComboBox::FArguments{}.Options({"A", "B"})
		.Selection_Weak(std::weak_ptr(Model), [](size_t Value) { return Value; })
		.FallbackText("Custom").OnSelect([&](size_t) { ++Requests; }));
	ASSERT_TRUE(Root.SetContent(Combo));
	Root.Update();
	EXPECT_EQ(Combo->GetSelection(), 1u);
	*Model = 3;
	Root.Update();
	EXPECT_FALSE(Combo->GetSelection());
	*Model = 0;
	Root.Update();
	EXPECT_EQ(Combo->GetSelection(), 0u);
	Model.reset();
	Root.Update();
	EXPECT_FALSE(Combo->GetSelection());
	size_t Index = 1;
	Combo->SetSelection(TAttribute<std::optional<size_t>>::CreateLambda([&] { return Index; }));
	Root.Update();
	Combo->SetSelection(1);
	Index = 0;
	Root.Update();
	EXPECT_EQ(Combo->GetSelection(), 1u);
	EXPECT_EQ(Requests, 0);
}

TEST(FMonaControls, LocalEditsPreserveSourcesAndExplicitAssignmentsReplaceThem)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	Root.SetSurface({240, 80}, 1);
	std::string Source = "before";
	bool Locked = false;
	auto Text = std::make_shared<MEditableText>(TAttribute<std::string>::CreateLambda([&] { return Source; }),
		[&](const std::string& Value, EMonaTextCommit) {
			Source = Value + "!";
			return true;
		});
	Text->SetReadOnly(TAttribute<bool>::CreateLambda([&] { return Locked; }));
	ASSERT_TRUE(Root.SetContent(Text));
	Root.Update();
	ASSERT_TRUE(Root.SetFocus(Text));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::A, 0, EKeyModFlags::Control}));
	ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = 'x'}));
	Root.Update();
	EXPECT_EQ(Text->GetDraft(), "x");
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
	Root.Update();
	EXPECT_EQ(Text->GetText(), "x!");
	ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = 'y'}));
	Locked = true;
	Root.Update();
	EXPECT_FALSE(Text->IsEditingText());
	EXPECT_EQ(Text->GetText(), "x!");
	Text->SetText(Source);
	Source = "external";
	Root.Update();
	EXPECT_EQ(Text->GetText(), "x!");

	int32 N = 4;
	auto Number = MNumericDrag::Create(TAttribute<int32>::CreateLambda([&] { return N; }), 0, 10, {});
	ASSERT_TRUE(Root.SetContent(Number));
	Root.Update();
	ASSERT_EQ(Number->GetValue(), 4);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {4, 4}}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {12, 4}}));
	Root.Update();
	EXPECT_EQ(Number->GetValue(), 6);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, {12, 4}}));
	Root.Update();
	EXPECT_EQ(Number->GetValue(), N);
	Number->SetValue(N);
	N = 8;
	Root.Update();
	EXPECT_EQ(Number->GetValue(), 4);
}

TEST(FMonaControls, OptionalNumberPreservesDraftUntilTheSourceChanges)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	Root.SetSurface({240, 80}, 1);
	std::optional<FNumericValue> Source;
	auto Field = MNumericDrag::Create(uint64(0), FMonaNumber{.bInteger = true}, {});
	Field->SetOptionalNumber(TAttribute<std::optional<FNumericValue>>::CreateLambda([&] { return Source; }), "Mixed");
	ASSERT_TRUE(Root.SetContent(Field));
	Root.Update();
	ASSERT_TRUE(Field->IsUndetermined());
	ASSERT_TRUE(Root.SetFocus(Field));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
	Root.Update();
	ASSERT_TRUE(Field->IsEditingText());
	Source = uint64(0);
	Root.Update();
	EXPECT_FALSE(Field->IsEditingText());
	EXPECT_FALSE(Field->IsUndetermined());
	Source = std::numeric_limits<uint64>::max();
	Root.Update();
	EXPECT_EQ(Field->GetNumericValue(), *Source);
	Source.reset();
	Root.Update();
	EXPECT_TRUE(Field->IsUndetermined());
	Field->SetNumber(uint64(3));
	Root.Update();
	EXPECT_FALSE(Field->IsUndetermined());
	EXPECT_EQ(Field->GetNumber(), 3.);
}

TEST(FMonaControls, SingleLineTextKeepsUnicodeDraftLocalUntilAccepted)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({90, 42}, 1.5f));
	std::vector<EMonaTextCommit> Commits;
	auto Text = std::make_shared<MEditableText>("seed", [&](const std::string& Value, EMonaTextCommit Reason) {
		if (Value == "!") return false;
		Commits.push_back(Reason);
		return true;
	});
	ASSERT_TRUE(Root.SetContent(Text));
	ASSERT_TRUE(Root.SetFocus(Text));
	auto Key = [&](EKey Code, EKeyModFlags Mods = EKeyModFlags::None) {
		return Root.Dispatch({EMonaInput::KeyDown, {}, Code, 0, Mods});
	};
	auto Type = [&](uint32 Code) { return Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = Code}); };
	ASSERT_TRUE(Key(EKey::A, EKeyModFlags::Control));
	ASSERT_TRUE(Type(0x4e2d) && Type(0x1f680) && Type('\n'));
	EXPECT_EQ(Text->GetDraft().size(), 7u);
	ASSERT_TRUE(Key(EKey::Backspace));
	EXPECT_EQ(Text->GetDraft().size(), 3u);
	ASSERT_TRUE(Key(EKey::Z, EKeyModFlags::Control));
	EXPECT_EQ(Text->GetDraft().size(), 7u);
	ASSERT_TRUE(Key(EKey::Y, EKeyModFlags::Control));
	EXPECT_EQ(Text->GetDraft().size(), 3u);
	ASSERT_TRUE(Key(EKey::Home) && Key(EKey::Right, EKeyModFlags::Shift) && Type('!'));
	ASSERT_TRUE(Key(EKey::Enter));
	EXPECT_TRUE(Text->HasValidationError());
	EXPECT_EQ(Text->GetText(), "seed");
	ASSERT_TRUE(Key(EKey::Escape));
	ASSERT_TRUE(Key(EKey::A, EKeyModFlags::Control));
	ASSERT_TRUE(Type('x') && Type(' ') && Type('y'));
	ASSERT_TRUE(Key(EKey::Home) && Key(EKey::Delete) && Key(EKey::End));
	ASSERT_TRUE(Key(EKey::Enter));
	EXPECT_EQ(Text->GetText(), " y");
	ASSERT_TRUE(Root.SetFocus({}));
	EXPECT_EQ(Commits, (std::vector{EMonaTextCommit::Enter}));
	ASSERT_TRUE(Root.SetFocus(Text));
	ASSERT_TRUE(Type('z'));
	ASSERT_TRUE(Root.SetFocus({}));
	EXPECT_EQ(Text->GetText(), " yz");
	EXPECT_EQ(Commits.back(), EMonaTextCommit::FocusTransfer);
	ASSERT_TRUE(Root.SetFocus(Text));
	Text->SetText("reset");
	ASSERT_TRUE(Type('e') && Type(0x301));
#if defined(_WIN32)
	ASSERT_TRUE(Key(EKey::Backspace));
	EXPECT_EQ(Text->GetDraft(), "reset");
#endif
	for (int I = 0; I < 15; ++I) ASSERT_TRUE(Type('W'));
	const auto Stable = Root.Update();
	EXPECT_EQ(Root.Update(), Stable);
	FMonaEditableStyle Style;
	Text->SetStyle(Style);
	EXPECT_EQ(Root.Update(), Stable);
	const auto Size = Text->GetCachedDesiredSize();
	Style.Selection.Tint ^= 0x00ffffff;
	Text->SetStyle(Style);
	EXPECT_NE(Root.Update(), Stable);
	EXPECT_EQ(Text->GetCachedDesiredSize(), Size);
	Style.Label.Padding += 2;
	Text->SetStyle(Style);
	Root.Update();
	EXPECT_GT(Text->GetCachedDesiredSize().y, Size.y);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {30, 18}}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {80, 18}}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, {80, 18}}));
	Root.CancelInteraction();
	EXPECT_EQ(Text->GetText(), "reset");
	Text->SetReadOnly(true);
	EXPECT_FALSE(Root.SetFocus(Text));
	EXPECT_EQ(Commits.size(), 2u);
}

TEST(FMonaControls, SemanticSubmitAndBackPreserveNumericEditBoundaries)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	Root.SetSurface({200, 40}, 1);
	std::vector<EMonaEdit> Events;
	auto Number = MNumericDrag::Create(3, 0, 10, [&](EMonaEdit Phase, int32) { Events.push_back(Phase); });
	Root.SetContent(Number);
	ASSERT_TRUE(Root.SetFocus(Number));
	auto Pad = [&](EMonaAction Action, bool Repeat = false) {
		return Root.Dispatch({.Type = EMonaInput::Action, .bRepeat = Repeat,
			.Source = EMonaInputSource::Gamepad, .Action = Action});
	};
	Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Space});
	Pad(EMonaAction::Accept, true);
	EXPECT_FALSE(Number->IsEditingText());
	ASSERT_TRUE(Pad(EMonaAction::Accept));
	ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = '-'}));
	ASSERT_TRUE(Pad(EMonaAction::Accept));
	EXPECT_TRUE(Number->HasValidationError());
	ASSERT_TRUE(Pad(EMonaAction::Back));
	EXPECT_EQ(Root.GetFocus(), Number);
	EXPECT_TRUE(Events.empty());
	ASSERT_TRUE(Pad(EMonaAction::Accept));
	ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = '7'}));
	ASSERT_TRUE(Pad(EMonaAction::Accept));
	EXPECT_EQ(Number->GetNumber(), 7);
	EXPECT_EQ(Events, (std::vector{EMonaEdit::Begin, EMonaEdit::PreviewText, EMonaEdit::Commit}));
}

TEST(FMonaControls, NumericTextPreservesSourceAndRejectsPartialOrStaleDrafts)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({200, 40}, 1));
	std::vector<EMonaEdit> Events;
	const double Original = 1.234567890123;
	auto Number = MNumericDrag::Create(Original, FMonaNumber{.Precision = 1, .Caption = "Range", .Units = "m"},
		[&](EMonaEdit Phase, FNumericValue Value) { Events.push_back(Phase); return std::optional(Value); });
	ASSERT_TRUE(Root.SetContent(Number));
	ASSERT_TRUE(Root.SetFocus(Number));
	auto Key = [&](EKey Code) { return Root.Dispatch({EMonaInput::KeyDown, {}, Code}); };
	auto Type = [&](std::string_view Input) {
		for (char Code : Input) EXPECT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = uint32(Code)}));
	};
	ASSERT_TRUE(Key(EKey::Enter) && Key(EKey::Enter));
	EXPECT_EQ(Number->GetNumber(), Original);
	EXPECT_TRUE(Events.empty());
	for (auto Invalid : {"-", "1a", "1e500", "nan", "inf"})
	{
		ASSERT_TRUE(Key(EKey::Enter));
		Type(Invalid);
		ASSERT_TRUE(Key(EKey::Enter));
		EXPECT_TRUE(Number->HasValidationError());
		ASSERT_TRUE(Key(EKey::Escape));
	}
	EXPECT_TRUE(Events.empty());
	ASSERT_TRUE(Key(EKey::Enter));
	Type("7.5");
	Number->SetNumber(3.);
	EXPECT_FALSE(Number->IsEditingText());
	ASSERT_TRUE(Key(EKey::Enter));
	Type("-1.25");
	ASSERT_TRUE(Key(EKey::Enter));
	EXPECT_EQ(Number->GetNumber(), -1.25);
	EXPECT_EQ(Events, (std::vector{EMonaEdit::Begin, EMonaEdit::PreviewText, EMonaEdit::Commit}));
	auto Integer = MNumericDrag::Create(2, -10, 10, MNumericDrag::FEdit{});
	ASSERT_TRUE(Root.SetContent(Integer));
	ASSERT_TRUE(Root.SetFocus(Integer));
	ASSERT_TRUE(Key(EKey::Enter));
	Type("3.5");
	ASSERT_TRUE(Key(EKey::Enter));
	EXPECT_TRUE(Integer->HasValidationError());
	ASSERT_TRUE(Root.SetFocus({}));
	EXPECT_EQ(Integer->GetNumber(), 2);
}

TEST(FMonaControls, NumericInputPreservesWideIntegersAndHonorsTextOnlyFields)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({320, 40}, 1));
	auto Key = [&](EKey Code) { return Root.Dispatch({EMonaInput::KeyDown, {}, Code}); };
	auto Type = [&](std::string_view Input) {
		ASSERT_TRUE(Key(EKey::Enter));
		for (char Code : Input) ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = uint32(Code)}));
		ASSERT_TRUE(Key(EKey::Enter));
	};
	constexpr uint64 Max = std::numeric_limits<uint64>::max();
	std::vector<FNumericValue> Commits;
	auto Edit = [&](EMonaEdit Phase, FNumericValue Next) {
		if (Phase == EMonaEdit::Commit) Commits.push_back(Next);
		return std::optional(Next);
	};
	auto Number = MNumericDrag::Create(Max - 3, {.Step = 2, .bInteger = true}, Edit);
	ASSERT_TRUE(Root.SetContent(Number));
	ASSERT_TRUE(Root.SetFocus(Number));
	ASSERT_TRUE(Key(EKey::Right));
	EXPECT_EQ(Number->GetNumericValue(), Max - 1);
	ASSERT_TRUE(Key(EKey::Right));
	EXPECT_EQ(Number->GetNumericValue(), Max);
	ASSERT_TRUE(Key(EKey::Right));
	EXPECT_EQ(Commits.size(), 2u);
	Type("18446744073709551616");
	EXPECT_TRUE(Number->HasValidationError());
	ASSERT_TRUE(Key(EKey::Escape));
	Type("9007199254740993");
	EXPECT_EQ(Number->GetNumericValue().ToString(), "9007199254740993");
	EXPECT_EQ(Commits.back(), 9007199254740993ull);
	auto Signed = MNumericDrag::Create(int64(-1), {.Step = Max, .bInteger = true}, Edit);
	ASSERT_TRUE(Root.SetContent(Signed));
	ASSERT_TRUE(Root.SetFocus(Signed));
	ASSERT_TRUE(Key(EKey::Left));
	EXPECT_EQ(Signed->GetNumericValue(), std::numeric_limits<int64>::lowest());
	ASSERT_TRUE(Key(EKey::Right));
	EXPECT_EQ(Signed->GetNumericValue(), std::numeric_limits<int64>::max());
	auto Typed = MNumericDrag::Create(1., {.Precision = 17, .AllowSpin = false}, Edit);
	ASSERT_TRUE(Root.SetContent(Typed));
	ASSERT_TRUE(Root.SetFocus(Typed));
	Key(EKey::Right);
	EXPECT_EQ(Typed->GetNumber(), 1.);
	Type("1.0000000000000002");
	EXPECT_EQ(Typed->GetNumericValue().ToString(17), "1.00000000000000022");
}

TEST(FMonaControls, NumericCompositionKeepsSiblingsAndOneTabStop)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	auto Stack = std::make_shared<MScrollBox>();
	int Commits = 0;
	auto Number = MNumericDrag::Create(3., {.Caption = "Size", .Units = "cm"},
		[&](EMonaEdit Phase, FNumericValue Value) {
			if (Phase == EMonaEdit::Commit) ++Commits;
			return std::optional(Value);
		});
	auto Next = MNew<MButton>({.Caption = "Next", .OnClick = [] {}});
	Stack->AddChild(Number);
	Stack->AddChild(Next);
	Root.SetSurface({240, 48}, 1.25f);
	Root.SetContent(Stack);
	const auto A = Root.Update();
	Number->SetNumber(100.);
	const auto B = Root.Update();
	ASSERT_GE(A->size(), 4u);
	ASSERT_GE(B->size(), 4u);
	EXPECT_EQ(Number->GetNumber(), 100.);
	EXPECT_EQ(A->at(1).Bounds, B->at(1).Bounds);
	EXPECT_EQ(A->at(3).Bounds, B->at(3).Bounds);
	EXPECT_NE(LineMask({A->at(2)})->Pixels, LineMask({B->at(2)})->Pixels);
	auto Key = [&](EKey Code, EKeyModFlags Mods = EKeyModFlags::None) {
		return Root.Dispatch({EMonaInput::KeyDown, {}, Code, 0, Mods});
	};
	ASSERT_TRUE(Key(EKey::Tab) && Key(EKey::Enter));
	ASSERT_TRUE(Number->IsEditingText());
	EXPECT_NE(Root.GetFocus(), Number);
	ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = '7'}));
	ASSERT_TRUE(Key(EKey::Tab));
	EXPECT_EQ(Number->GetNumber(), 7.);
	EXPECT_EQ(Commits, 1);
	EXPECT_EQ(Root.GetFocus(), Next);
	ASSERT_TRUE(Key(EKey::Tab, EKeyModFlags::Shift));
	EXPECT_EQ(Root.GetFocus(), Number);
	ASSERT_TRUE(Key(EKey::Enter) && Key(EKey::Escape));
	EXPECT_EQ(Root.GetFocus(), Number);
	ASSERT_TRUE(Key(EKey::Enter));
	Root.CancelInteraction();
	EXPECT_FALSE(Number->IsEditingText());
	EXPECT_FALSE(Root.GetFocus());
	EXPECT_EQ(Commits, 1);
}

TEST(FMonaControls, NumericChangesHaveOneTerminalEvent)
{
	using namespace Durin;
	std::vector<EMonaEdit> Events;
	auto Drag = MNumericDrag::Create(5, 0, 10, [&](EMonaEdit Phase, int32) { Events.push_back(Phase); });
	FMonaWidgetRoot Root;
	Root.SetSurface({100, 40}, 1);
	Root.SetContent(Drag);
	Root.Dispatch({EMonaInput::Down, {8, 4}});
	Root.Dispatch({EMonaInput::Up, {8, 4}});
	EXPECT_TRUE(Events.empty());
	ASSERT_TRUE(Drag->IsEditingText());
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Escape}));
	for (int Case = 0; Case < 3; ++Case)
	{
		Events.clear();
		Root.Dispatch({EMonaInput::Down, {8, 4}});
		Root.Dispatch({EMonaInput::Move, {120, 4}});
		EXPECT_EQ(Drag->GetValue(), 10);
		if (Case == 0) Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Escape});
		if (Case == 1) Root.CancelInteraction();
		if (Case == 2) Root.Dispatch({EMonaInput::Up, {8, 4}});
		EXPECT_EQ(Drag->GetValue(), 5);
		EXPECT_EQ(std::ranges::count(Events, EMonaEdit::Cancel), 1);
		EXPECT_EQ(std::ranges::count(Events, EMonaEdit::Commit), 0);
		EXPECT_FALSE(Root.GetCapture());
	}
	Events.clear();
	Root.Dispatch({EMonaInput::Down, {8, 4}});
	Root.Dispatch({EMonaInput::Up, {16, 4}});
	EXPECT_EQ(Drag->GetValue(), 7);
	EXPECT_EQ(Events, (std::vector{EMonaEdit::Begin, EMonaEdit::Preview, EMonaEdit::Commit}));
	Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Left});
	EXPECT_EQ(Drag->GetValue(), 6);
}

TEST(FMonaWindowTests, ReplacementDetachesOldTreeAndPreservesWindowLookup)
{
	using namespace Durin;
	auto Window = std::make_shared<MWindow>();
	auto Panel = std::make_shared<MPanel>();
	auto Leaf = std::make_shared<MWidget>();
	ASSERT_TRUE(Panel->AddChild(Leaf));
	ASSERT_TRUE(Window->SetContent(Panel));
	EXPECT_FALSE(Window->SetContent(Leaf));
	EXPECT_EQ(Mona::FMonaApplication::FindWidgetWindow(Leaf), Window);
	ASSERT_TRUE(Window->SetContent(std::make_shared<MWidget>()));
	EXPECT_EQ(Mona::FMonaApplication::FindWidgetWindow(Leaf), nullptr);
	EXPECT_EQ(Leaf->GetParent(), Panel);
}

namespace
{
	class FTestClientAreaWindow : public Durin::FGenericWindow
	{
	public:
		bool bMinimized = false;
		auto IsMinimized() const -> bool override { return bMinimized; }
		auto ReshapeWindow(int32, int32, int32, int32) -> void override {}
		auto ResizeWindow(int32, int32) -> void override {}
		auto GetWindowPosition() const -> Durin::FIntPoint override { return {100, 150}; }
		auto GetWindowSize() const -> Durin::FIntPoint override { return {1624, 1064}; }
		auto GetViewportSize() const -> Durin::FIntPoint override { return {3248, 2128}; }
	};

	class FTestTexture final : public Durin::FRHITexture
	{
	public:
		~FTestTexture() override = default;
	};

	class FTestPresentationViewport final : public Durin::FRHIViewport
	{
	public:
		auto GetBackBuffer(Durin::FRHICommandListImmediate&) -> Durin::FTextureRHIRef override { return nullptr; }
		auto GetFormat() const -> Durin::EPixelFormat override { return Durin::EPixelFormat::SRGBA8_UNORM; }
		auto RequestPresentationPolicy(Durin::EViewportPresentationPolicy Policy) -> void override
		{
			RequestedPolicy = Policy;
			++RequestCount;
		}
		auto GetPresentMode() const -> Durin::EViewportPresentMode override { return ActualMode; }
		Durin::EViewportPresentationPolicy RequestedPolicy = Durin::EViewportPresentationPolicy::FramePaced;
		Durin::EViewportPresentMode ActualMode = Durin::EViewportPresentMode::Fifo;
		uint32 RequestCount = 0;
	};

	class FTestDisplaySource final : public Durin::IViewportDisplaySource
	{
	public:
		auto PrepareDisplay(const Durin::FVector2f& DesiredSize) -> void override
		{
			Events.emplace_back("prepare");
			LastDesiredSize = DesiredSize;
		}

		auto GetDisplayTexture() const -> const Durin::FTextureRHIRef& override
		{
			Events.emplace_back("get");
			return Texture;
		}

		Durin::FTextureRHIRef Texture;
		std::shared_ptr<Durin::FViewportOutputReceipt> Receipt;
		auto GetOutputReceipt() const -> std::shared_ptr<Durin::FViewportOutputReceipt> override { return Receipt; }
		auto OnDisplaySubmitted() -> void override { ++SubmittedCount; }
		uint32 SubmittedCount = 0;
		Durin::FVector2f LastDesiredSize = {};
		mutable std::vector<std::string> Events;
	};

}

TEST(FMonaApplicationLifetimeTests, ClosesStartupWindowsWithoutRHIOrRenderAdmission)
{
	using namespace Durin;
	if (!GIsGameThreadIdInitialized)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		GIsGameThreadIdInitialized = true;
	}
	ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
	ASSERT_EQ(GApp, nullptr);
	ASSERT_EQ(GDynamicRHI, nullptr);
	const bool PreviousExit = GIsRequestingExit;
	struct FRestoreApplication
	{
		bool PreviousExit;
		~FRestoreApplication() { Mona::FMonaApplication::Shutdown(); GIsRequestingExit = PreviousExit; }
	} Restore{PreviousExit};
	Mona::FMonaApplication::Create();
	auto Window = std::make_shared<MWindow>();
	auto Native = std::make_shared<FTestClientAreaWindow>();
	std::weak_ptr<FTestClientAreaWindow> WeakNative = Native;
	Window->SetNativeWindow(Native);
	Native.reset();
	std::weak_ptr<MWindow> WeakWindow = Window;
	Mona::FMonaApplication::Get().AddWindow(Window, false);
	Window.reset();
	EXPECT_FALSE(WeakWindow.expired());
	Mona::FMonaApplication::Shutdown();
	EXPECT_TRUE(WeakWindow.expired());
	EXPECT_TRUE(WeakNative.expired());
	EXPECT_EQ(GApp, nullptr);
	EXPECT_FALSE(Mona::FMonaApplication::IsInitialized());
	EXPECT_EQ(GDynamicRHI, nullptr);
	Mona::FMonaApplication::Shutdown();
}

TEST(FMonaApplicationLifetimeTests, RendererReceivesOneOrderedBatchWithoutAdoptingForeignHandles)
{
	using namespace Durin;
	if (!GIsGameThreadIdInitialized)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		GIsGameThreadIdInitialized = true;
	}
	ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
	struct FRestore
	{
		bool PreviousExit = GIsRequestingExit;
		~FRestore() { Mona::FMonaApplication::Shutdown(); GIsRequestingExit = PreviousExit; }
	} Restore;
	struct FRenderer final : Mona::FMonaNullRenderer
	{
		std::vector<MWindow*> Order;
		int Batches = 0;
		auto DrawWindows(std::span<Mona::FMonaWindowDraw> Draws) -> void override
		{
			++Batches;
			for (const auto& Draw : Draws) Order.push_back(Draw.Window.get());
		}
	};
	struct FVisibleWindow final : FTestClientAreaWindow
	{
		bool Visible = false;
		auto IsVisible() const -> bool override { return Visible; }
		auto Show() -> void override { Visible = true; }
	};
	struct FForeignWindow final : FTestClientAreaWindow
	{
		FForeignWindow() { OSNativeWindowHandle = this; }
	};
	Mona::FMonaApplication::Create();
	auto& App = Mona::FMonaApplication::Get();
	auto Renderer = std::make_unique<FRenderer>();
	auto& Capture = *Renderer;
	App.InitializeRenderer(std::move(Renderer));
	auto Foreign = std::make_shared<MWindow>();
	Foreign->SetNativeWindow(std::make_shared<FForeignWindow>());
	EXPECT_FALSE(App.AddNativeWindow(Foreign, nullptr, false));
	EXPECT_TRUE(App.GetWindows().empty());
	for (int Index = 0; Index < 2; ++Index)
	{
		auto Window = std::make_shared<MWindow>();
		Window->SetNativeWindow(std::make_shared<FVisibleWindow>());
		ASSERT_TRUE(Window->SetContent(std::make_shared<MBox>(FVector2f{20, 20}, 1)));
		ASSERT_TRUE(App.AddNativeWindow(Window, nullptr, false));
		EXPECT_FALSE(Capture.HasViewport(*Window));
		EXPECT_FALSE(Capture.IsWindowPresented(*Window));
	}
	App.PrepareSurfaces();
	App.SubmitSurfaces();
	EXPECT_EQ(Capture.Batches, 0);
	for (const auto& Window : App.GetWindows()) Window->ShowWindow();
	App.PrepareSurfaces();
	App.SubmitSurfaces();
	App.SubmitSurfaces();
	EXPECT_EQ(Capture.Batches, 1);
	ASSERT_EQ(Capture.Order.size(), 2u);
	EXPECT_EQ(Capture.Order[0], App.GetWindows()[0].get());
	EXPECT_EQ(Capture.Order[1], App.GetWindows()[1].get());
}

TEST(FMonaApplicationLifetimeTests, OwnedSurfaceFollowsApprovedHostDestruction)
{
	using namespace Durin;
	if (!GIsGameThreadIdInitialized)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		GIsGameThreadIdInitialized = true;
	}
	ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
	struct FRestore
	{
		bool PreviousExit = GIsRequestingExit;
		~FRestore() { Mona::FMonaApplication::Shutdown(); GIsRequestingExit = PreviousExit; }
	} Restore;
	GIsRequestingExit = false;
	Mona::FMonaApplication::Create();
	auto& App = Mona::FMonaApplication::Get();
	App.InitializeRenderer(std::make_unique<Mona::FMonaNullRenderer>());
	struct FNativeWindow final : FTestClientAreaWindow
	{
		int FocusRequests = 0;
		auto IsFocused() const -> bool override { return true; }
		auto IsVisible() const -> bool override { return !bMinimized; }
		auto Focus() -> void override { ++FocusRequests; }
	};
	auto Host = std::make_shared<MWindow>();
	auto NativeHost = std::make_shared<FNativeWindow>();
	Host->SetNativeWindow(NativeHost);
	App.AddWindow(Host, false);
	auto OpenCompanion = [&] {
		auto Window = std::make_shared<MWindow>();
		Window->SetNativeWindow(std::make_shared<FNativeWindow>());
		EXPECT_TRUE(App.AddNativeWindow(Window, nullptr, false));
		Host->AddChildWindow(Window);
		return Window;
	};
	auto Companion = OpenCompanion();
	auto* Input = App.GetMessageHandler();
	Input->OnWindowFocus(Companion->GetNativeWindow(), true);
	NativeHost->bMinimized = true;
	EXPECT_FALSE(App.AreAllWindowsMinimized());
	Companion->RequestCloseWindow();
	App.PrepareSurfaces();
	EXPECT_TRUE(App.AreAllWindowsMinimized());
	EXPECT_TRUE(Host->GetChildWindows().empty());
	EXPECT_FALSE(GIsRequestingExit);

	EXPECT_EQ(NativeHost->FocusRequests, 0);
	NativeHost->bMinimized = false;
	Companion = OpenCompanion();
	Input->OnWindowFocus(Companion->GetNativeWindow(), true);
	auto Background = OpenCompanion();
	Background->RequestCloseWindow();
	App.FlushPendingWindowDestroys();
	EXPECT_EQ(NativeHost->FocusRequests, 0);
	EXPECT_EQ(App.GetFocusedWindow(), Companion->GetNativeWindow());
	Companion->RequestCloseWindow();
	App.FlushPendingWindowDestroys();
	EXPECT_EQ(NativeHost->FocusRequests, 1);

	// A dismissed branch must release children first, even without a replacement.
	struct FBranchWindow final : FTestClientAreaWindow
	{
		std::weak_ptr<FGenericWindow> Child;
		~FBranchWindow() override { EXPECT_TRUE(Child.expired()); }
	};
	std::weak_ptr<FBranchWindow> Closing;
	{
		auto Parent = std::make_shared<MWindow>();
		auto NativeParent = std::make_shared<FBranchWindow>();
		Closing = NativeParent;
		Parent->SetNativeWindow(NativeParent);
		auto Child = std::make_shared<MWindow>();
		Child->SetNativeWindow(std::make_shared<FTestClientAreaWindow>());
		NativeParent->Child = Child->GetNativeWindow();
		Host->AddChildWindow(Parent);
		Parent->AddChildWindow(Child);
		App.AddWindow(Child, false);
		App.RequestDestroyWindow(Parent);
	}
	EXPECT_FALSE(Closing.expired());
	App.PrepareSurfaces();
	EXPECT_TRUE(Closing.expired());
	EXPECT_TRUE(Host->GetChildWindows().empty());

	Companion = OpenCompanion();
	Input->OnWindowFocus(Companion->GetNativeWindow(), true);
	bool bRequested = false;
	Host->SetCloseRequestHandler([&] { bRequested = true; });
	Host->RequestCloseWindow();
	App.FlushPendingWindowDestroys();
	EXPECT_TRUE(bRequested);
	EXPECT_EQ(App.GetWindows().size(), 2u);
	EXPECT_TRUE(Companion->IsRetainedSurface());
	Host->RequestDestroyWindow();
	// Even the last surface must retire before scene submission, without another event pump.
	App.PrepareSurfaces();
	EXPECT_TRUE(App.GetWindows().empty());
	EXPECT_FALSE(Companion->IsRetainedSurface());
	EXPECT_EQ(NativeHost->FocusRequests, 1);
	EXPECT_TRUE(GIsRequestingExit);
}

TEST(FMonaWindowGeometryTests, BindsActualClientGeometryBeforeTheFirstResizeEvent)
{
	Durin::MWindow Window;
	Window.SetCachedScreenPosition({0.0f, 0.0f});
	Window.SetCachedSize({1600.0f, 1000.0f});
	Window.SetNativeWindow(std::make_shared<FTestClientAreaWindow>());

	EXPECT_EQ(Window.GetScreenPosition(), Durin::FVector2f(100.0f, 150.0f));
	EXPECT_EQ(Window.GetWindowSize(), Durin::FVector2f(1624.0f, 1064.0f));
	EXPECT_EQ(Window.GetViewportSize(), Durin::FVector2f(3248.0f, 2128.0f));
}

TEST(FMonaWindowGeometryTests, KeepsActualClientGeometryAfterStartupReshape)
{
	Durin::MWindow Window;
	Window.SetNativeWindow(std::make_shared<FTestClientAreaWindow>());
	Window.ReshapeWindow({80.0f, 120.0f}, {1600.0f, 1000.0f});

	EXPECT_EQ(Window.GetScreenPosition(), Durin::FVector2f(100.0f, 150.0f));
	EXPECT_EQ(Window.GetWindowSize(), Durin::FVector2f(1624.0f, 1064.0f));
	EXPECT_EQ(Window.GetViewportSize(), Durin::FVector2f(3248.0f, 2128.0f));
}

TEST(FMonaWindowGeometryTests, KeepsActualClientSizeAfterResize)
{
	Durin::MWindow Window;
	Window.SetNativeWindow(std::make_shared<FTestClientAreaWindow>());
	Window.ResizeWindow({1600.0f, 1000.0f});

	EXPECT_EQ(Window.GetWindowSize(), Durin::FVector2f(1624.0f, 1064.0f));
	EXPECT_EQ(Window.GetViewportSize(), Durin::FVector2f(3248.0f, 2128.0f));
}

TEST(FViewportPresentationTests, MissingNativeTargetDoesNotRegisterAViewport)
{
	auto Window = std::make_shared<Durin::MWindow>();
	Durin::Mona::FMonaRHIRenderer Renderer;
	EXPECT_FALSE(Renderer.CreateViewport(Window));
	Window->SetNativeWindow(std::make_shared<FTestClientAreaWindow>());
	EXPECT_FALSE(Renderer.CreateViewport(Window));
	EXPECT_FALSE(Renderer.HasViewport(*Window));
}

TEST(FViewportPresentationTests, WindowPresentationQueryUsesOnlyTheCurrentWindowViewport)
{
	using namespace Durin;
	auto Window = std::make_shared<MWindow>();
	MWindow OtherWindow;
	Mona::FMonaRHIRenderer Renderer;
	const Mona::FMonaRenderer& Query = Renderer;
	EXPECT_FALSE(Query.IsWindowPresented(*Window));
	auto Primary = MakeRefCount<FTestPresentationViewport>();
	auto Auxiliary = MakeRefCount<FTestPresentationViewport>();
	auto Replacement = MakeRefCount<FTestPresentationViewport>();
	auto& Resize = Mona::FMonaViewportTestAccess::Register(Renderer, *Window, Primary);
	Renderer.RequestResize(Window, 1280, 720);
	Auxiliary->RecordSuccessfulPresentation();
	EXPECT_FALSE(Query.IsWindowPresented(*Window));
	Primary->RecordSuccessfulPresentation();
	EXPECT_TRUE(Query.IsWindowPresented(*Window));
	EXPECT_FALSE(Query.IsWindowPresented(OtherWindow));
	EXPECT_EQ(Primary->RequestCount, 0u);
	EXPECT_TRUE(Resize.PendingExtent.has_value());
	EXPECT_EQ(Resize.SubmittedExtent, FIntPoint(640, 480));
	Renderer.OnWindowDestroyed(Window);
	Mona::FMonaViewportTestAccess::Register(Renderer, *Window, Replacement);
	EXPECT_FALSE(Query.IsWindowPresented(*Window));
	Replacement->RecordSuccessfulPresentation();
	EXPECT_TRUE(Query.IsWindowPresented(*Window));
	Renderer.OnWindowDestroyed(Window);
	EXPECT_FALSE(Query.IsWindowPresented(*Window));
}

TEST(FViewportPresentationTests, ReceiptsBelongToOneViewportGeneration)
{
	auto Primary = Durin::MakeRefCount<FTestPresentationViewport>();
	auto Auxiliary = Durin::MakeRefCount<FTestPresentationViewport>();
	const uint64 Baseline = Primary->GetPresentationSerial();
	Auxiliary->RecordSuccessfulPresentation();
	EXPECT_EQ(Primary->GetPresentationSerial(), Baseline);
	Primary->RecordSuccessfulPresentation();
	EXPECT_GT(Primary->GetPresentationSerial(), Baseline);
	const uint64 NextBaseline = Primary->GetPresentationSerial();
	EXPECT_EQ(Primary->GetPresentationSerial(), NextBaseline);
	auto Replacement = Durin::MakeRefCount<FTestPresentationViewport>();
	EXPECT_EQ(Replacement->GetPresentationSerial(), 0u);
	Primary->RecordSuccessfulPresentation();
	EXPECT_EQ(Replacement->GetPresentationSerial(), 0u);
}

TEST(FViewportPresentationTests, SceneOutputRequiresMatchingGenerationAndPresentingViewport)
{
	using namespace Durin;
	const FViewportRHIRef Primary = new FTestPresentationViewport();
	const FViewportRHIRef Auxiliary = new FTestPresentationViewport();
	FViewportOutputReceipt Receipt;
	Receipt.RecordProduced(17);
	EXPECT_FALSE(Receipt.IsPresented(17, Primary.GetReference()));
	Receipt.RecordPresented(Receipt.GetProduced(), Auxiliary);
	EXPECT_FALSE(Receipt.IsPresented(17, Primary.GetReference()));
	EXPECT_TRUE(Receipt.IsPresented(17, Auxiliary.GetReference()));
	Receipt.RecordPresented(17, Primary);
	EXPECT_TRUE(Receipt.IsPresented(17, Primary.GetReference()));
	EXPECT_FALSE(Receipt.IsPresented(18, Primary.GetReference()));
	Receipt.RecordPresented(0, Primary);
	EXPECT_FALSE(Receipt.IsPresented(0, Primary.GetReference()));
	// A replacement producer has no receipt, even when it reuses the same texture.
	FViewportOutputReceipt Replacement;
	EXPECT_FALSE(Replacement.IsPresented(17, Primary.GetReference()));
}

TEST(FViewportDisplaySourceTests, AppliesGlobalPresentationOverrideWithoutReportingRequestedModeAsActual)
{
	Durin::MWindow Window;
	Window.SetViewportPresentationPolicy(Durin::EViewportPresentationPolicy::BestEffort);
	Durin::Mona::FMonaRHIRenderer Renderer;
	auto Viewport = Durin::MakeRefCount<FTestPresentationViewport>();
	Durin::Mona::FMonaViewportTestAccess::Register(Renderer, Window, Viewport, {640, 480},
		Durin::EViewportPresentationPolicy::BestEffort);
	EXPECT_FALSE(Renderer.GetPresentationPolicyOverride());
	Renderer.SetPresentationPolicyOverride(Durin::EViewportPresentationPolicy::Unsynchronized);
	EXPECT_EQ(Renderer.PrepareViewportForDraw(Window).GetReference(), Viewport.GetReference());
	EXPECT_EQ(Viewport->RequestedPolicy, Durin::EViewportPresentationPolicy::Unsynchronized);
	EXPECT_EQ(Renderer.GetViewportPresentMode(Window), Durin::EViewportPresentMode::Fifo);
	Renderer.PrepareViewportForDraw(Window);
	EXPECT_EQ(Viewport->RequestCount, 1u);
	Viewport->ActualMode = Durin::EViewportPresentMode::Immediate;
	EXPECT_EQ(Renderer.GetViewportPresentMode(Window), Durin::EViewportPresentMode::Immediate);
	Renderer.SetPresentationPolicyOverride(Durin::EViewportPresentationPolicy::FramePaced);
	Renderer.PrepareViewportForDraw(Window);
	EXPECT_EQ(Viewport->RequestedPolicy, Durin::EViewportPresentationPolicy::FramePaced);
	EXPECT_EQ(Viewport->RequestCount, 2u);
}

TEST(FMonaSurfaceTests, MenuWindowsFollowPushLifetimeWhileHintsRemainReusable)
{
	using namespace Durin;
	struct FNative final : FTestClientAreaWindow
	{
		bool Visible = false;
		int Reshapes = 0;
		auto Show() -> void override { Visible = true; }
		auto Hide() -> void override { Visible = false; }
		auto IsVisible() const -> bool override { return Visible; }
		auto ReshapeWindow(int32, int32, int32, int32) -> void override { ++Reshapes; }
	};
	auto Owner = std::make_shared<MWindow>();
	Mona::FPopupWindows Cache;
	int Created = 0;
	auto Create = [&](const std::shared_ptr<MWindow>& Parent) {
		++Created;
		auto Entry = std::make_shared<Mona::FPopupWindow>();
		Entry->Window = std::make_shared<MWindow>();
		Entry->Window->SetNativeWindow(std::make_shared<FNative>());
		Parent->AddChildWindow(Entry->Window);
		return Entry;
	};
	FMonaWidgetRoot Root;
	Root.SetSurface({320, 240}, 1);
	Root.SetPopupWorkArea(FMonaRect{{0, 0}, {1000, 800}});
	auto Branch = std::make_shared<const FMonaMenu>(FMonaMenu{{"Leaf"}, {"Leaf"}});
	auto Anchor = MMenuAnchor::CreateMenu("Commands", {{"Group", {}, Branch}, {"Group", {}, Branch}});
	ASSERT_TRUE(Root.SetContent(Anchor));
	ASSERT_TRUE(Root.SetFocus(Anchor));
	auto Key = [&](EKey Code) { return Root.Dispatch({EMonaInput::KeyDown, {}, Code}); };
	ASSERT_TRUE(Key(EKey::Enter) && Key(EKey::Right));
	Root.Update();
	const auto ParentId = Root.GetPopupLayer(0).MenuId;
	const auto ChildId = Root.GetPopupLayer(1).MenuId;
	ASSERT_NE(ParentId, 0u);
	ASSERT_NE(ChildId, 0u);
	EXPECT_FALSE(Cache.Acquire(Owner, ChildId, 1, Create));
	EXPECT_FALSE(Cache.Acquire(Owner, ParentId, 0, [](const auto&) {
		return std::shared_ptr<Mona::FPopupWindow>{};
	}));
	EXPECT_TRUE(Cache.Menus.empty());
	auto Tip = Cache.Acquire(Owner, 0, 0, Create);
	auto Menu = Cache.Acquire(Owner, ParentId, 0, Create);
	auto Sub = Cache.Acquire(Owner, ChildId, 1, Create);
	ASSERT_TRUE(Tip && Menu && Sub);
	EXPECT_NE(Tip, Menu);
	EXPECT_EQ(Tip->Window->GetParentWindow(), Owner);
	EXPECT_EQ(Sub->Window->GetParentWindow(), Menu->Window);
	const FMonaPopupLayer Layer{{}, std::make_shared<FMonaWindowElementList>()};
	auto Show = [&](const auto& Entry) {
		Entry->Present(Layer, {812, 532}, {100, 150}, {1624, 1064});
	};
	Show(Tip);
	ASSERT_TRUE(Tip->Submission);
	EXPECT_EQ(Tip->Submission->Pixels, FVector2f(3248, 2128));
	Tip->Hide();
	EXPECT_FALSE(Tip->Submission);
	Show(Menu);
	Show(Sub);
	ASSERT_TRUE(Key(EKey::Down));
	Root.Update();
	EXPECT_FALSE(Cache.DetachObsolete(Root));
	EXPECT_EQ(Cache.Acquire(Owner, Root.GetPopupLayer().MenuId, 0, Create), Menu);
	EXPECT_EQ(Cache.Acquire(Owner, Root.GetPopupLayer(1).MenuId, 1, Create), Sub);
	EXPECT_EQ(Created, 3);
	EXPECT_EQ(std::static_pointer_cast<FNative>(Menu->Window->GetNativeWindow())->Reshapes, 0);

	// A close and reopen can happen between preparations with the same depth,
	// anchor and content model. The parent stays live and the child changes.
	ASSERT_TRUE(Key(EKey::Escape) && Key(EKey::Right));
	Root.Update();
	const auto NewChildId = Root.GetPopupLayer(1).MenuId;
	ASSERT_NE(NewChildId, 0u);
	EXPECT_NE(NewChildId, ChildId);
	EXPECT_EQ(Cache.DetachObsolete(Root), Sub->Window);
	EXPECT_FALSE(Sub->Submission);
	EXPECT_FALSE(Sub->Window->GetNativeWindow()->IsVisible());
	EXPECT_TRUE(Menu->Submission);
	auto Replacement = Cache.Acquire(Owner, NewChildId, 1, Create);
	ASSERT_TRUE(Replacement);
	EXPECT_NE(Replacement, Sub);
	EXPECT_FALSE(Cache.DetachMenu(Sub->Window));
	Show(Replacement);
	const auto Closing = Cache.DetachMenu(Replacement->Window);
	ASSERT_EQ(Closing, NewChildId);
	ASSERT_TRUE(Root.GetApplication().GetMenuStack().Dismiss(Closing));
	Root.Update();
	EXPECT_EQ(Root.GetMenuCount(), 1u);
	EXPECT_EQ(Root.GetPopupLayer().MenuId, ParentId);
	EXPECT_TRUE(Menu->Submission);
	ASSERT_TRUE(Key(EKey::Escape) && Key(EKey::Enter));
	Root.Update();
	const auto ReopenedId = Root.GetPopupLayer().MenuId;
	ASSERT_NE(ReopenedId, 0u);
	EXPECT_NE(ReopenedId, ParentId);
	EXPECT_EQ(Cache.DetachObsolete(Root), Menu->Window);
	EXPECT_TRUE(Cache.Menus.empty());
	EXPECT_FALSE(Menu->Submission);
	EXPECT_FALSE(Replacement->Submission);
	auto Reopened = Cache.Acquire(Owner, ReopenedId, 0, Create);
	ASSERT_TRUE(Reopened);
	EXPECT_NE(Reopened, Menu);
	EXPECT_EQ(Cache.Acquire(Owner, 0, 0, Create), Tip);
	EXPECT_EQ(Created, 5);
	ASSERT_TRUE(Key(EKey::Escape));
	Root.Update();
	EXPECT_EQ(Cache.DetachObsolete(Root), Reopened->Window);
	EXPECT_TRUE(Cache.Menus.empty());
}

TEST(FViewportDisplaySourceTests, RetainedDrawReconcilesCachedFramebufferBeforeResize)
{
	using namespace Durin;
	auto Window = std::make_shared<MWindow>();
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetContent(Window));
	Mona::FMonaRHIRenderer Renderer;
	auto Viewport = MakeRefCount<FTestPresentationViewport>();
	auto& Resize = Mona::FMonaViewportTestAccess::Register(Renderer, *Window, Viewport);
	Renderer.RequestResize(Window, 800, 600);
	ASSERT_TRUE(Resize.PendingExtent);
	Window->SetCachedViewportSize({0, 0});
	EXPECT_FALSE(Renderer.PrepareViewportForDraw(*Window));
	Window->SetCachedViewportSize({640, 480});
	EXPECT_EQ(Renderer.PrepareViewportForDraw(*Window).GetReference(), Viewport.GetReference());
	EXPECT_FALSE(Resize.PendingExtent);
}

TEST(FViewportDisplaySourceTests, CoalescesWindowResizeRequestsUntilPrepared)
{
	Durin::Mona::FMonaViewportResizeState ViewportInfo;
	ViewportInfo.SubmittedExtent = {640, 480};

	ViewportInfo.QueueResize({640, 480});
	EXPECT_FALSE(ViewportInfo.PendingExtent.has_value());

	ViewportInfo.QueueResize({800, 600});
	ViewportInfo.QueueResize({640, 480});
	EXPECT_FALSE(ViewportInfo.TakePendingResize().has_value());

	ViewportInfo.QueueResize({800, 600});
	ViewportInfo.QueueResize({1024, 768});
	ASSERT_TRUE(ViewportInfo.PendingExtent.has_value());
	EXPECT_EQ(*ViewportInfo.PendingExtent, Durin::FIntPoint(1024, 768));

	const std::optional<Durin::FIntPoint> PendingExtent =
		ViewportInfo.TakePendingResize();
	ASSERT_TRUE(PendingExtent.has_value());
	EXPECT_EQ(*PendingExtent, Durin::FIntPoint(1024, 768));
	EXPECT_FALSE(ViewportInfo.PendingExtent.has_value());
	EXPECT_EQ(ViewportInfo.SubmittedExtent, Durin::FIntPoint(640, 480));

	ViewportInfo.SubmittedExtent = *PendingExtent;
	ViewportInfo.QueueResize({1024, 768});
	EXPECT_FALSE(ViewportInfo.PendingExtent.has_value());
}

#if defined(_WIN32)
TEST(FMonaSurfaceTests, NativeDpiUnifiesLayoutTextClippingAndInput)
{
	using namespace Durin;
	struct FWindow final : FTestClientAreaWindow
	{
		float Dpi = 1.25f;
		auto IsVisible() const -> bool override { return true; }
		auto GetDpiScale() const -> float override { return Dpi; }
		auto GetWindowSize() const -> FIntPoint override { return {400, 100}; }
		auto GetViewportSize() const -> FIntPoint override { return GetWindowSize(); }
		auto GetCursorPosition() const -> FVector2d override { return {390, 95}; }
	};
	ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
	struct FRestore
	{
		bool PreviousExit = GIsRequestingExit;
		~FRestore() { Mona::FMonaApplication::Shutdown(); GIsRequestingExit = PreviousExit; }
	} Restore;
	Mona::FMonaApplication::Create();
	auto& App = Mona::FMonaApplication::Get();
	auto* Handler = App.GetMessageHandler();
	auto Native = std::make_shared<FWindow>();
	auto Window = std::make_shared<MWindow>();
	Window->SetNativeWindow(Native);
	auto Form = std::make_shared<MScrollBox>();
	auto Drag = MNumericDrag::Create(0., FMonaNumber{.Caption = "位置 X="}, MNumericDrag::FNumericEdit{});
	Form->AddChild(Drag);
	// Separate the caption from later labels even when they share the mask page.
	Form->AddChild(std::make_shared<MBox>(FVector2f{1, 1}, 0xffffffff));
	for (int I = 0; I < 5; ++I) Form->AddChild(std::make_shared<MLabel>("Camera"));
	Window->SetContent(Form);
	Mona::FMonaSurfaceSubmission Last;
	int Count = 0;
	App.InitializeRenderer(std::make_unique<Durin::Tests::FMonaTestRenderer>([&](Mona::FMonaSurfaceSubmission Packet) {
		Last = std::move(Packet);
		++Count;
	}));
	ASSERT_TRUE(App.AddNativeWindow(Window, nullptr, false));
	auto Frame = [&] { App.PrepareSurfaces(); App.SubmitSurfaces(); };
	Frame();
	const auto Desired = Drag->GetCachedDesiredSize();
	for (float Scale : {1.25f, 1.5f, 2.f, 1.25f})
	{
		Native->Dpi = Scale;
		Frame();
		ASSERT_FALSE(Last.BatchData.Batches.empty());
		EXPECT_EQ(Last.Pixels, FVector2f(400, 100));
		EXPECT_EQ(Drag->GetCachedDesiredSize(), Desired);
		EXPECT_EQ(Drag->GetArrangedGeometry().Clip.Max.y, Desired.y);
		EXPECT_EQ(Last.BatchData.Batches.front().Scissor[3], 100);
		const auto& Text = Last.BatchData.Batches.front();
		const auto& Mask = Last.ResourceFor(Text.Mask).Text;
		ASSERT_TRUE(Mask);
		uint32 GlyphCount = 0;
		// Each glyph occupies its own ink rectangle inside the padded line.
		for (uint32 I = Text.First; I < Text.First + Text.Count; ++I)
		{
			const auto& Quad = Last.BatchData.GetQuads()[I];
			if (Quad.Source != Mona::FMonaQuadInstance::Mask)
			{
				if (GlyphCount) break;
				continue;
			}
			++GlyphCount;
			const auto Start = (Quad.Position.Min + FVector2f{1, 1}) * Last.Pixels * 0.5f;
			const auto End = (Quad.Position.Max + FVector2f{1, 1}) * Last.Pixels * 0.5f;
			EXPECT_NEAR(Start.x, std::round(Start.x), 0.001);
			EXPECT_NEAR(Start.y, std::round(Start.y), 0.001);
			EXPECT_NEAR(End.x - Start.x, (Quad.UV.Max.x - Quad.UV.Min.x) * Mask->Width, 0.001);
			EXPECT_NEAR(End.y - Start.y, (Quad.UV.Max.y - Quad.UV.Min.y) * Mask->Height, 0.001);
			EXPECT_GE(std::round(Start.x), 8 * Scale);
			EXPECT_GE(std::round(Start.y), 8 * Scale);
			EXPECT_LE(std::round(End.x), std::ceil((Desired.x - 8) * Scale));
			EXPECT_LE(std::round(End.y), std::ceil((Desired.y - 8) * Scale));
		}
		EXPECT_GT(GlyphCount, 1u);
		EXPECT_EQ(Last.BatchData.Batches.back().Scissor[1] + Last.BatchData.Batches.back().Scissor[3], 100);
	}
	const int Before = Count;
	App.PrepareSurfaces();
	Native->Dpi = 1.5f;
	App.SubmitSurfaces();
	EXPECT_EQ(Count, Before);
	// Events can precede the next paint. A drag step is four logical units.
	Handler->OnMouseDown(Native, EMouseButton::Left, {300, 50});
	Handler->OnMouseMove(Native, {312, 50});
	EXPECT_EQ(Drag->GetNumber(), 2);
	Native->Dpi = 2;
	Handler->OnMouseUp(Native, EMouseButton::Left, {312, 50});
	EXPECT_EQ(Drag->GetNumber(), 0);
	Handler->OnMouseWheel(Native, 0, -1);
	EXPECT_GT(Form->GetOffset(), 0);
}
#endif

TEST(FMonaSurfaceTests, MenuEntryWithoutMotionAndArrowKeysUseTheFocusedOwner)
{
	using namespace Durin;
	struct FWindow final : FTestClientAreaWindow
	{
		FVector2d Cursor{};
		auto GetDpiScale() const -> float override { return 1; }
		auto GetCursorPosition() const -> FVector2d override { return Cursor; }
		auto IsVisible() const -> bool override { return true; }
		auto IsHovered() const -> bool override { return true; }
	};
	ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
	struct FRestore
	{
		bool PreviousExit = GIsRequestingExit;
		~FRestore() { Mona::FMonaApplication::Shutdown(); GIsRequestingExit = PreviousExit; }
	} Restore;
	if (!GIsGameThreadIdInitialized)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		GIsGameThreadIdInitialized = true;
	}
	Mona::FMonaApplication::Create();
	auto& App = Mona::FMonaApplication::Get();
	App.InitializeRenderer(std::make_unique<Mona::FMonaNullRenderer>());
	auto* Input = App.GetMessageHandler();
	auto Native = std::make_shared<FWindow>();
	auto Window = std::make_shared<MWindow>();
	Window->SetNativeWindow(Native);
	auto Stack = std::make_shared<MVerticalBox>();
	auto Bar = std::make_shared<MMultiBoxWidget>();
	int Pick = -1;
	auto Branch = std::make_shared<const FMonaMenu>(FMonaMenu{
		{"Child", {[&] { Pick = 0; }}}, {"Child", {[&] { Pick = 1; }}}});
	auto File = MMenuAnchor::CreateMenu("File", {{"Action"}});
	auto More = MMenuAnchor::CreateMenu("Commands", {{"Group", {}, Branch}});
	ASSERT_TRUE(Bar->AddMenu(File) && Bar->AddMenu(More));
	Stack->AddChild(Bar);
	ASSERT_TRUE(Window->SetContent(Stack));
	ASSERT_TRUE(App.AddNativeWindow(Window, nullptr, false));
	Input->OnWindowFocus(Native, true);
	App.PrepareSurfaces();
	auto Key = [&](EKey Code) {
		Input->OnKeyDown(Native, Code, EKeyModFlags::None, false);
		Input->OnKeyUp(Native, Code, EKeyModFlags::None);
		App.PrepareSurfaces();
	};
	More->RequestFocus();
	Key(EKey::Enter);
	ASSERT_EQ(Bar->GetOpenMenu(), More);
	const auto Bounds = More->GetArrangedGeometry().Clip;
	Native->Cursor = {Bounds.Min.x + 6, Bounds.Max.y + 8};
	Input->OnMouseEnter(Native);
	App.PrepareSurfaces();
	Key(EKey::Down);
	Key(EKey::Enter);
	EXPECT_EQ(Pick, 1);
	EXPECT_FALSE(Bar->GetOpenMenu());
	Pick = -1;
	Key(EKey::Enter);
	Key(EKey::Right);
	Key(EKey::Left);
	EXPECT_EQ(Bar->GetOpenMenu(), More);
	Key(EKey::Left);
	EXPECT_EQ(Bar->GetOpenMenu(), File);
	Key(EKey::Right);
	EXPECT_EQ(Bar->GetOpenMenu(), More);
	Key(EKey::Right);
	Key(EKey::Up);
	Key(EKey::Enter);
	EXPECT_EQ(Pick, 1);
	EXPECT_EQ(App.GetFocusedWindow(), Native);
}

namespace
{
	using namespace Durin;
	class FMonaModalTests : public testing::Test
	{
	protected:
		struct FWindow final : FTestClientAreaWindow
		{
			bool Visible = false;
			int FocusCount = 0;
			std::function<void()> Pump;
			auto IsVisible() const -> bool override { return Visible; }
			auto Show() -> void override { Visible = true; }
			auto Hide() -> void override { Visible = false; }
			auto IsFocused() const -> bool override { return Visible; }
			auto Focus() -> void override { ++FocusCount; }
			auto PollEvents() const -> void override { if (Pump) Pump(); }
			auto WaitEventsTimeout(double) const -> void override { PollEvents(); }
		};

		struct FRenderer final : Mona::FMonaNullRenderer
		{
			std::vector<MWindow*> Drawn;
			bool Fail = false;
			auto CreateSurfaceViewport(const std::shared_ptr<MWindow>&, Mona::FPrepareSurfaceShaders) -> bool override
			{ return !Fail; }
			auto DrawWindows(std::span<Mona::FMonaWindowDraw> Draws) -> void override
			{ for (auto& Draw : Draws) Drawn.push_back(Draw.Window.get()); }
		};
		bool PreviousExit = GIsRequestingExit;
		std::shared_ptr<FWindow> OwnerNative = std::make_shared<FWindow>();
		std::shared_ptr<MWindow> Owner = std::make_shared<MWindow>();
		std::shared_ptr<MButton> Original;
		FRenderer* Renderer = nullptr;
		int Activated = 0;
		auto SetUp() -> void override
		{
			if (!GIsGameThreadIdInitialized)
			{
				GGameThreadId = FPlatformLTS::GetCurrentThreadId();
				GIsGameThreadIdInitialized = true;
			}
			GIsRequestingExit = false;
			Mona::FMonaApplication::Create();
			auto& App = Mona::FMonaApplication::Get();
			auto Driver = std::make_unique<FRenderer>();
			Renderer = Driver.get();
			App.InitializeRenderer(std::move(Driver));
			Owner->SetNativeWindow(OwnerNative);
			Original = MNew<MButton>({.Caption = "Owner", .OnClick = [this] { ++Activated; }});
			ASSERT_TRUE(Owner->SetContent(Original));
			ASSERT_TRUE(App.AddNativeWindow(Owner, nullptr));
			App.OnWindowFocus(OwnerNative, true);
			Original->RequestFocus();
			App.PrepareSurfaces();
		}
		auto TearDown() -> void override
		{
			Mona::FMonaApplication::Shutdown();
			GIsRequestingExit = PreviousExit;
		}
	};

	TEST_F(FMonaModalTests, ModalBlocksNewSiblingsAndOnlyLastIndependentCloseExits)
	{
		auto& App = Mona::FMonaApplication::Get();
		auto Make = [] {
			auto Window = std::make_shared<MWindow>();
			Window->SetNativeWindow(std::make_shared<FWindow>());
			return Window;
		};
		auto Other = Make();
		ASSERT_TRUE(App.AddNativeWindow(Other, nullptr));
		auto Child = Make();
		auto Dialog = Make();
		ASSERT_TRUE(App.AddModalWindow(Dialog, {.Parent = Owner, .OnTick = [&] {
			EXPECT_FALSE(App.AddWindowAsNativeChild(Child, Owner));
			Dialog->RequestDestroyWindow();
		}}));
		ASSERT_TRUE(App.AddWindowAsNativeChild(Child, Owner));
		Owner->RequestDestroyWindow();
		App.FlushPendingWindowDestroys();
		EXPECT_FALSE(Child->IsMounted());
		EXPECT_FALSE(GIsRequestingExit);
		Other->RequestDestroyWindow();
		App.FlushPendingWindowDestroys();
		EXPECT_TRUE(GIsRequestingExit);
	}

	TEST_F(FMonaModalTests, ModalClockExcludesTheOwnerAndStopsCaretOnFocusTransfer)
	{
		auto& App = Mona::FMonaApplication::Get();
		auto Dialog = std::make_shared<MWindow>();
		auto Native = std::make_shared<FWindow>();
		Dialog->SetNativeWindow(Native);
		auto Edit = std::make_shared<MEditableText>("text", [](const auto&, auto) { return true; });
		auto Model = std::make_shared<const FMonaMenu>(FMonaMenu{{"Command"}});
		auto Menu = MMenuAnchor::CreateMenu("Main", {{"Group", {}, Model}});
		auto Row = std::make_shared<MHorizontalBox>();
		ASSERT_TRUE(Row->AddChild(Edit, FMonaBoxSize::Fill()));
		ASSERT_TRUE(Row->AddChild(Menu, {}, {.Vertical = EMonaAlign::Start}));
		ASSERT_TRUE(Dialog->SetContent(Row));
		int Pumps = 0;
		OwnerNative->Pump = [&] {
			if (++Pumps == 1)
			{
				EXPECT_TRUE(Edit->HasFocus());
				EXPECT_TRUE(App.GetWakeSchedule(0).Deadline);
				Menu->RequestFocus();
				EXPECT_TRUE(Menu->HasFocus());
				EXPECT_FALSE(Edit->HasFocus());
				EXPECT_FALSE(App.GetWakeSchedule(0).Deadline);
				for (auto Key : {EKey::Enter, EKey::Right})
				{
					App.GetMessageHandler()->OnKeyDown(Native, Key, {}, false);
					App.GetMessageHandler()->OnKeyUp(Native, Key, {});
				}
				return;
			}
			EXPECT_TRUE(Menu->IsOpen());
			Dialog->RequestDestroyWindow();
			if (Pumps > 3) RequestEngineExit();
		};
		EXPECT_TRUE(App.AddModalWindow(Dialog, {.Parent = Owner, .InitialFocus = Edit}));
		EXPECT_EQ(Pumps, 2);
		EXPECT_TRUE(Original->HasFocus());
	}

	TEST_F(FMonaModalTests, NestedWindowsIsolateDispatchAndPreserveSuspendedSubmissions)
	{
		auto& App = Mona::FMonaApplication::Get();
		auto Outer = std::make_shared<MWindow>();
		auto Native = std::make_shared<FWindow>();
		Outer->SetNativeWindow(Native);
		int Closed = 0;
		auto Button = MNew<MButton>({.Caption = "Close", .OnClick = [&] { ++Closed; Outer->RequestDestroyWindow(); }});
		ASSERT_TRUE(Outer->SetContent(Button));
		ASSERT_TRUE(App.AddNativeWindow(Outer, nullptr, false));
		auto Inner = std::make_shared<MWindow>();
		Inner->SetNativeWindow(std::make_shared<FWindow>());
		ASSERT_TRUE(Inner->SetContent(std::make_shared<MLabel>("Inner")));
		int Pumps = 0;
		auto* Input = App.GetMessageHandler();
		OwnerNative->Pump = [&] {
			++Pumps;
			EXPECT_FALSE(App.CanAddModalWindow());
			EXPECT_FALSE(App.AddModalWindow(std::make_shared<MWindow>()));
			Input->OnWindowCloseRequested(OwnerNative);
			Input->OnWindowFocus(OwnerNative, true);
			Input->OnKeyDown(OwnerNative, EKey::Enter, {}, false);
			Input->OnKeyUp(OwnerNative, EKey::Enter, {});
			EXPECT_EQ(Activated, 0);
			if (App.GetActiveModalWindow() == Inner)
			{
				EXPECT_EQ(App.GetFocusedWindow(), Inner->GetNativeWindow());
				Input->OnWindowCloseRequested(Inner->GetNativeWindow());
			}
			else
			{
				EXPECT_EQ(App.GetActiveModalWindow(), Outer);
				EXPECT_EQ(App.GetFocusedWindow(), Native);
				Input->OnKeyDown(Native, EKey::Enter, {}, false);
				Input->OnKeyUp(Native, EKey::Enter, {});
			}
			if (Pumps > 3) RequestEngineExit();
		};
		int Ticks = 0;
		EXPECT_TRUE(App.AddModalWindow(Outer, {.Parent = Owner, .InitialFocus = Button, .OnTick = [&] {
			if (++Ticks != 1) return;
			EXPECT_TRUE(Button->HasFocus());
			EXPECT_FALSE(App.AddModalWindow(Outer));
			EXPECT_FALSE(App.AddModalWindow(Inner, {.Parent = Owner}));
			EXPECT_TRUE(App.AddModalWindow(Inner));
			EXPECT_EQ(App.GetActiveModalWindow(), Outer);
			EXPECT_TRUE(Button->HasFocus());
		}}));
		EXPECT_EQ(Pumps, 2);
		EXPECT_EQ(Closed, 1);
		EXPECT_FALSE(App.GetActiveModalWindow());
		EXPECT_TRUE(Original->HasFocus());
		EXPECT_EQ(App.GetFocusedWindow(), OwnerNative);
		EXPECT_FALSE(Native->Visible);
		EXPECT_GT(OwnerNative->FocusCount, 0);
		EXPECT_EQ(App.GetWindows().size(), 1u);
		EXPECT_TRUE(Owner->GetChildWindows().empty());
		App.SubmitSurfaces();
		EXPECT_EQ(Renderer->Drawn, (std::vector<MWindow*>{Inner.get(), Outer.get(), Owner.get()}));
	}

	TEST_F(FMonaModalTests, SlowTaskReturnsToItsOwnerAndOnlyTheTopWindowCanPump)
	{
		auto& App = Mona::FMonaApplication::Get();
		auto Task = std::make_shared<MWindow>();
		Task->SetNativeWindow(std::make_shared<FWindow>());
		ASSERT_TRUE(Task->SetContent(std::make_shared<MLabel>("Working")));
		int Pumps = 0;
		OwnerNative->Pump = [&] {
			++Pumps;
			App.TickModalWindow(Task);
			App.GetMessageHandler()->OnKeyDown(OwnerNative, EKey::Enter, {}, false);
			App.OnWindowCloseRequested(OwnerNative);
		};
		ASSERT_TRUE(App.AddModalWindow(Task, {.Parent = Owner, .bSlowTaskWindow = true}));
		EXPECT_EQ(Pumps, 0);
		EXPECT_EQ(App.GetActiveModalWindow(), Task);
		App.TickModalWindow(Task);
		EXPECT_EQ(Pumps, 1);
		EXPECT_EQ(Activated, 0);
		EXPECT_EQ(Renderer->Drawn, (std::vector<MWindow*>{Task.get()}));

		auto Nested = std::make_shared<MWindow>();
		Nested->SetNativeWindow(std::make_shared<FWindow>());
		ASSERT_TRUE(Nested->SetContent(std::make_shared<MLabel>("Confirm")));
		EXPECT_TRUE(App.AddModalWindow(Nested, {.OnTick = [&] {
			App.TickModalWindow(Task);
			EXPECT_EQ(Pumps, 1);
			Nested->RequestDestroyWindow();
		}}));
		EXPECT_EQ(App.GetActiveModalWindow(), Task);
		Task->RequestDestroyWindow();
		App.FlushPendingWindowDestroys();
		EXPECT_FALSE(App.GetActiveModalWindow());
		EXPECT_TRUE(Original->HasFocus());
		App.TickModalWindow(Task);
		EXPECT_EQ(Pumps, 1);
	}

	TEST_F(FMonaModalTests, FailureVetoOwnerRetirementAndExitReleaseTheStack)
	{
		auto& App = Mona::FMonaApplication::Get();
		auto Make = [] {
			auto Window = std::make_shared<MWindow>();
			Window->SetNativeWindow(std::make_shared<FWindow>());
			Window->SetContent(std::make_shared<MLabel>("Modal"));
			return Window;
		};
		Renderer->Fail = true;
		EXPECT_FALSE(App.AddModalWindow(Make()));
		EXPECT_EQ(App.GetWindows().size(), 1u);
		EXPECT_TRUE(Original->HasFocus());
		Renderer->Fail = false;
		auto Failed = Make();
		EXPECT_THROW(App.AddModalWindow(Failed, {.Parent = Owner, .OnTick = [] { throw 1; }}), int);
		EXPECT_FALSE(App.GetActiveModalWindow());
		EXPECT_TRUE(Original->HasFocus());
		EXPECT_EQ(App.GetWindows().size(), 1u);
		auto Dialog = Make();
		int Ticks = 0;
		int Attempts = 0;
		Dialog->SetCloseRequestHandler([&] { ++Attempts; });
		EXPECT_TRUE(App.AddModalWindow(Dialog, {.Parent = Owner, .OnTick = [&] {
			App.OnWindowCloseRequested(Dialog->GetNativeWindow());
			if (++Ticks >= 2) RequestEngineExit();
		}}));
		EXPECT_EQ(Attempts, 2);
		EXPECT_FALSE(App.GetActiveModalWindow());
		EXPECT_FALSE(App.CanAddModalWindow());
		EXPECT_FALSE(Dialog->IsMounted());
		GIsRequestingExit = false;
		auto Last = Make();
		EXPECT_TRUE(App.AddModalWindow(Last, {.Parent = Owner, .OnTick = [&] { Owner->RequestDestroyWindow(); }}));
		EXPECT_TRUE(App.GetWindows().empty());
		EXPECT_FALSE(App.GetActiveModalWindow());
		EXPECT_FALSE(Last->IsMounted());
	}
}

TEST(FMonaSurfaceTests, DesktopHitsAndCapturedDeliveryUseIndependentWindowGeometry)
{
	using namespace Durin;
	struct FWindow final : FTestClientAreaWindow
	{
		bool Visible = true, Hovered = false;
		FIntPoint Origin{-160, 40};
		FVector2d Cursor{};
		float Scale = 1;
		auto GetWindowPosition() const -> FIntPoint override { return Origin; }
		auto GetWindowSize() const -> FIntPoint override { return {200, 120}; }
		auto GetViewportSize() const -> FIntPoint override { return {400, 240}; }
		auto GetDpiScale() const -> float override { return Scale; }
		auto GetCursorPosition() const -> FVector2d override { return Cursor; }
		auto IsVisible() const -> bool override { return Visible; }
		auto IsHovered() const -> bool override { return Hovered; }
	};
	struct FProbe final : MBox
	{
		FProbe() : MBox({200, 120}, 1) {}
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		FMonaInput Last;
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			Last = Event;
			return {.bHandled = true, .bCapture = Event.Type == EMonaInput::Down};
		}
	};
	ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
	struct FRestore
	{
		bool PreviousExit = GIsRequestingExit;
		~FRestore() { Mona::FMonaApplication::Shutdown(); GIsRequestingExit = PreviousExit; }
	} Restore;
	if (!GIsGameThreadIdInitialized)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		GIsGameThreadIdInitialized = true;
	}
	Mona::FMonaApplication::Create();
	auto& App = Mona::FMonaApplication::Get();
	App.InitializeRenderer(std::make_unique<Mona::FMonaNullRenderer>());
	auto* Input = App.GetMessageHandler();
	auto A = std::make_shared<FWindow>();
	auto B = std::make_shared<FWindow>();
	B->Origin = {-60, 40};
	B->Scale = 2;
	auto Parent = std::make_shared<MWindow>();
	auto Child = std::make_shared<MWindow>();
	auto Left = std::make_shared<FProbe>();
	auto Right = std::make_shared<FProbe>();
	Parent->SetNativeWindow(A);
	Child->SetNativeWindow(B);
	ASSERT_TRUE(Parent->SetContent(Left));
	ASSERT_TRUE(Child->SetContent(Right));
	ASSERT_TRUE(App.AddNativeWindow(Parent, nullptr, false));
	ASSERT_TRUE(App.AddNativeWindow(Child, nullptr, false));
	Parent->AddChildWindow(Child);
	const FVector2d Overlap{-40, 60};
	auto Hit = App.LocateWindowUnderMouse(Overlap);
	ASSERT_EQ(Hit.Window, Child);
	ASSERT_FALSE(Hit.Path.empty());
	EXPECT_EQ(Hit.Path.front().Widget, Right);
	EXPECT_EQ(Hit.ClientPosition, FVector2d(20, 20));
	EXPECT_FALSE(App.LocateWindowUnderMouse({140, 60}).Window);
	A->Hovered = true;
	A->Cursor = {120, 20};
	EXPECT_EQ(App.LocateWindowUnderMouse(Overlap).Window, Parent);
	A->Hovered = false;
	B->bMinimized = true;
	EXPECT_EQ(App.LocateWindowUnderMouse(Overlap).Window, Parent);
	B->bMinimized = false;
	B->Visible = false;
	EXPECT_EQ(App.LocateWindowUnderMouse(Overlap).Window, Parent);
	Input->OnMouseMove(B, {20, 20});
	EXPECT_FALSE(Left->IsHovered());
	B->Visible = true;

	Input->OnWindowFocus(A, true);
	Input->OnMouseMove(A, {10, 10});
	EXPECT_TRUE(Left->IsHovered());
#if defined(__APPLE__)
	Left->RequestFocus();
	Input->OnKeyDown(A, EKey::Z, EKeyModFlags::Super | EKeyModFlags::Shift, false);
	EXPECT_EQ(Left->Last.Mods, EKeyModFlags::Control | EKeyModFlags::Shift);
	Input->OnKeyUp(A, EKey::Z, EKeyModFlags::Super);
	EXPECT_EQ(Left->Last.Mods, EKeyModFlags::Control);
#endif
	Input->OnMouseMove(A, {120, 20});
	EXPECT_FALSE(Left->IsHovered());
	EXPECT_TRUE(Right->IsHovered());
	EXPECT_EQ(Right->Last.DesktopPosition, Overlap);
	EXPECT_EQ(Right->Last.Geometry.SurfaceToPixels(Right->Last.Position), FVector2f(40, 40));
#if defined(_WIN32)
	EXPECT_EQ(Right->Last.GetLocalPosition(), FVector2f(10, 10));
#else
	EXPECT_EQ(Right->Last.GetLocalPosition(), FVector2f(20, 20));
#endif
	EXPECT_EQ(App.GetFocusedWindow(), A);
	Input->OnMouseDown(A, EMouseButton::Left, {10, 10});
	ASSERT_EQ(App.GetPointerCaptureWindow(), A);
	Input->OnMouseMove(B, {20, 20});
	EXPECT_TRUE(Left->Last.bPointerOccluded);
	EXPECT_EQ(Left->Last.Position, FVector2f(120, 20));
	Input->OnMouseMove(B, {120, 20});
	EXPECT_EQ(Left->Last.Position, FVector2f(220, 20));
	EXPECT_EQ(Left->Last.DesktopPosition, FVector2d(60, 60));
	EXPECT_EQ(App.LocateWindowUnderMouse({60, 60}).Window, Child);
	Input->OnMouseUp(B, EMouseButton::Left, {120, 20});
	EXPECT_EQ(Left->Last.Type, EMonaInput::Up);
	EXPECT_FALSE(App.GetPointerCaptureWindow());

	auto Blocker = std::make_shared<MWindow>();
	Blocker->SetNativeWindow(std::make_shared<FWindow>());
	App.AddWindow(Blocker, false);
	auto Blocked = App.LocateWindowUnderMouse(Overlap);
	EXPECT_EQ(Blocked.Window, Blocker);
	EXPECT_TRUE(Blocked.Path.empty());
	App.RequestDestroyWindow(Blocker);
	EXPECT_EQ(App.LocateWindowUnderMouse(Overlap).Window, Child);
	Input->OnWindowMoved(B, 300, 200);
	EXPECT_EQ(App.LocateWindowUnderMouse(Overlap).Window, Parent);
	EXPECT_EQ(App.LocateWindowUnderMouse({320, 220}).Window, Child);
	App.RequestDestroyWindow(Child);
	EXPECT_FALSE(App.LocateWindowUnderMouse({320, 220}).Window);
}

TEST(FMonaSurfaceTests, DesktopDragTransfersPathsWithoutMovingNativeFocus)
{
	using namespace Durin;
	struct FWindow final : FTestClientAreaWindow
	{
		int32 X = -200;
		auto GetWindowPosition() const -> FIntPoint override { return {X, 10}; }
		auto GetWindowSize() const -> FIntPoint override { return {160, 100}; }
		auto GetDpiScale() const -> float override { return X < 0 ? 1.f : 2.f; }
		auto IsVisible() const -> bool override { return true; }
	};
	struct FOperation final : FMonaDragDropOperation
	{
		std::vector<EMonaDropResult> Results;
		int Moves = 0;
		auto OnDragged(const FMonaInput&, bool) -> void override { ++Moves; }
		auto OnDrop(EMonaDropResult Result, const FMonaInput&) -> void override { Results.push_back(Result); }
	};
	struct FProbe final : MBox
	{
		FProbe() : MBox({160, 100}, 1) {}
		std::shared_ptr<FOperation> Operation;
		int Enters = 0, Leaves = 0, Overs = 0, Drops = 0;
		FMonaInput Last;
		std::function<void()> OnCommit, OnLeave;
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (Event.Type == EMonaInput::Down) return {.bHandled = true, .bDetectDrag = true};
			if (Event.Type != EMonaInput::DragDetected) return {};
			Operation = std::make_shared<FOperation>();
			return {.bHandled = true, .DragDrop = Operation};
		}
		auto OnDragEnter(const FMonaDragDropEvent&) -> void override { ++Enters; }
		auto OnDragLeave(const FMonaDragDropEvent& Event) -> void override
		{
			++Leaves;
			Last = Event.Pointer;
			if (OnLeave) OnLeave();
		}
		auto OnDragOver(const FMonaDragDropEvent& Event) -> bool override
		{
			++Overs;
			Last = Event.Pointer;
			return Event.GetOperationAs<FOperation>() != nullptr;
		}
		auto OnDrop(const FMonaDragDropEvent& Event) -> bool override
		{
			++Drops;
			Last = Event.Pointer;
			if (OnCommit) OnCommit();
			return true;
		}
		using MWidget::IsDragOverHandler;
	};
	ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
	struct FRestore
	{
		bool PreviousExit = GIsRequestingExit;
		~FRestore() { Mona::FMonaApplication::Shutdown(); GIsRequestingExit = PreviousExit; }
	} Restore;
	if (!GIsGameThreadIdInitialized)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		GIsGameThreadIdInitialized = true;
	}
	Mona::FMonaApplication::Create();
	auto& App = Mona::FMonaApplication::Get();
	App.InitializeRenderer(std::make_unique<Mona::FMonaNullRenderer>());
	auto* Input = App.GetMessageHandler();
	auto A = std::make_shared<FWindow>();
	auto B = std::make_shared<FWindow>();
	B->X = 0;
	auto Source = std::make_shared<MWindow>();
	auto Destination = std::make_shared<MWindow>();
	auto Left = std::make_shared<FProbe>();
	auto Right = std::make_shared<FProbe>();
	Source->SetNativeWindow(A);
	Destination->SetNativeWindow(B);
	ASSERT_TRUE(Source->SetContent(Left));
	ASSERT_TRUE(Destination->SetContent(Right));
	ASSERT_TRUE(App.AddNativeWindow(Source, nullptr, false));
	ASSERT_TRUE(App.AddNativeWindow(Destination, nullptr, false));
	Input->OnWindowFocus(A, true);
	auto Begin = [&] {
		Input->OnMouseDown(A, EMouseButton::Left, {10, 10});
		Input->OnMouseMove(A, {220, 20});
		EXPECT_TRUE(App.IsDragDropping());
		EXPECT_EQ(App.GetPointerCaptureWindow(), A);
		EXPECT_EQ(App.GetFocusedWindow(), A);
		return Left->Operation;
	};
	auto First = Begin();
	ASSERT_TRUE(First);
	EXPECT_EQ(First->Moves, 1);
	Input->OnMouseCaptureLost(B);
	EXPECT_TRUE(App.IsDragDropping());
	EXPECT_EQ(Left->Enters, 0);
	EXPECT_EQ(Right->Overs, 1);
	EXPECT_TRUE(Right->IsDragOverHandler());
	EXPECT_EQ(Right->Last.DesktopPosition, FVector2d(20, 30));
#if defined(_WIN32)
	EXPECT_EQ(Right->Last.GetLocalPosition(), FVector2f(10, 10));
#endif
	Input->OnMouseMove(B, {-180, 20});
	EXPECT_EQ(Right->Leaves, 1);
	EXPECT_EQ(Right->Last.DesktopPosition, FVector2d(-180, 30));
	EXPECT_EQ(Left->Enters, 1);
	EXPECT_FALSE(Right->IsDragOverHandler());
	Right->OnCommit = [&] {
		EXPECT_FALSE(App.IsDragDropping());
		App.CancelDragDrop();
		Input->OnMouseCaptureLost(A);
	};
	Input->OnMouseUp(A, EMouseButton::Left, {240, 20});
	EXPECT_EQ(Right->Last.DesktopPosition, FVector2d(40, 30));
	EXPECT_EQ(First->Results, (std::vector{EMonaDropResult::Accepted}));
	EXPECT_FALSE(App.GetPointerCaptureWindow());

	auto Miss = Begin();
	ASSERT_TRUE(Miss);
	Input->OnMouseUp(A, EMouseButton::Left, {180, 20});
	EXPECT_EQ(Miss->Results, (std::vector{EMonaDropResult::Rejected}));

	auto Interrupted = Begin();
	ASSERT_TRUE(Interrupted);
	Right->OnLeave = [&] { App.CancelDragDrop(); };
	Input->OnMouseUp(B, EMouseButton::Left, {-180, 20});
	Right->OnLeave = {};
	EXPECT_EQ(Interrupted->Results, (std::vector{EMonaDropResult::Cancelled}));
	EXPECT_FALSE(App.IsDragDropping());
	for (int Cause = 0; Cause < 4; ++Cause)
	{
		auto Cancelled = Begin();
		ASSERT_TRUE(Cancelled);
		switch (Cause)
		{
		case 0: Input->OnKeyDown(A, EKey::Escape, EKeyModFlags::None, false); break;
		case 1: Input->OnMouseCaptureLost(A); break;
		case 2: Input->OnWindowFocus(A, false); Input->OnWindowFocus(A, true); break;
		case 3: App.RequestDestroyWindow(Destination); break;
		}
		EXPECT_FALSE(App.IsDragDropping());
		EXPECT_EQ(Cancelled->Results, (std::vector{EMonaDropResult::Cancelled}));
	}
	EXPECT_EQ(Left->Enters, Left->Leaves);
	EXPECT_EQ(Right->Enters, Right->Leaves);
	EXPECT_EQ(Right->Drops, 1);
	EXPECT_EQ(Left->Drops, 0);
}

TEST(FMonaSurfaceTests, HiddenStartupAttachmentRejectsOwnedTargetsAndRollsBackViewportFailure)
{
	using namespace Durin;
	ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
	struct FRestore
	{
		bool PreviousExit = GIsRequestingExit;
		~FRestore() { Mona::FMonaApplication::Shutdown(); GIsRequestingExit = PreviousExit; }
	} Restore;
	Mona::FMonaApplication::Create();
	auto& App = Mona::FMonaApplication::Get();
	App.InitializeRenderer(std::make_unique<Mona::FMonaRHIRenderer>());
	auto& Renderer = static_cast<Mona::FMonaRHIRenderer&>(*App.GetRenderer());
	struct FStartupWindow final : FTestClientAreaWindow
	{
		bool bVisible = false;
		mutable int TargetRequests = 0;
		auto GetPresentationTarget() const -> std::shared_ptr<const FNativePresentationTarget> override
		{
			++TargetRequests;
			return {};
		}
		auto IsVisible() const -> bool override { return bVisible; }
	};
	auto Native = std::make_shared<FStartupWindow>();
	auto Window = std::make_shared<MWindow>();
	Window->SetNativeWindow(Native);
	EXPECT_FALSE(App.AttachNativeSurface(Window, nullptr));
	App.AddWindow(Window, false);
	Native->bVisible = true;
	EXPECT_FALSE(App.AttachNativeSurface(Window, nullptr));
	Native->bVisible = false;
	Mona::FMonaViewportTestAccess::Register(Renderer, *Window, MakeRefCount<FTestPresentationViewport>());
	EXPECT_FALSE(App.AttachNativeSurface(Window, nullptr));
	Renderer.OnWindowDestroyed(Window);
	EXPECT_EQ(Native->TargetRequests, 0);
	EXPECT_FALSE(App.AttachNativeSurface(Window, nullptr));
	EXPECT_EQ(Native->TargetRequests, 1);
	EXPECT_FALSE(Window->IsRetainedSurface());
	EXPECT_FALSE(Renderer.HasViewport(*Window));
	EXPECT_EQ(App.FindWindowByPlatformWindow(Native), Window);
}

TEST(FMonaSurfaceTests, RoutesOnlyToOwnerAndDropsStaleAndClosedFrames)
{
	using namespace Durin;
	struct FProbe final : MBox
	{
		FProbe() : MBox({100, 100}, 1) {}
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		auto OnStyleChanged() -> void override { SetColor(FMonaStyleSet::Resolve(GetStyleSet()).Label.Text.Foreground); }
		int Begins = 0, Ends = 0, Losses = 0, Escapes = 0;
		int DoublePresses = 0, DoubleReleases = 0;
		std::function<void()> OnLoss;
		EKeyModFlags DownMods = EKeyModFlags::None;
		std::vector<uint32> Characters;
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (Event.Type == EMonaInput::Character) Characters.push_back(Event.Codepoint);
			if (Event.Type == EMonaInput::Down)
			{
				++Begins;
				if (Event.bDoubleClick) ++DoublePresses;
				DownMods = Event.Mods;
				return {.bHandled = true, .bFocus = true, .bCapture = true};
			}
			if (Event.Type == EMonaInput::KeyDown && Event.Key == EKey::Escape)
			{
				EXPECT_TRUE(Event.Has(EKeyModFlags::Control));
				EXPECT_TRUE(Event.bRepeat);
				++Escapes;
				return {.bHandled = true, .bRelease = true};
			}
			if (Event.Type == EMonaInput::Up)
			{
				++Ends;
				if (Event.bDoubleClick) ++DoubleReleases;
			}
			if (Event.Type == EMonaInput::CaptureLost)
			{
				++Losses;
				if (OnLoss) OnLoss();
			}
			return {.bHandled = true};
		}
	};
	struct FObserver final : Mona::FMonaGameEventHandler
	{
		int Down = 0, Up = 0;
		int Characters = 0, Releases = 0;
		auto OnKeyChar(const std::shared_ptr<FGenericWindow>&, uint32) -> bool override
		{
			++Characters;
			return true;
		}
		auto OnKeyUp(const std::shared_ptr<FGenericWindow>&, EKey, EKeyModFlags) -> bool override
		{
			++Releases;
			return true;
		}
		auto OnMouseDown(const std::shared_ptr<FGenericWindow>&, EMouseButton, FVector2d, EKeyModFlags) -> bool override
		{
			++Down;
			return false;
		}
		auto OnMouseUp(const std::shared_ptr<FGenericWindow>&, EMouseButton, FVector2d) -> bool override
		{
			++Up;
			return false;
		}
	};
	if (!GIsGameThreadIdInitialized)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		GIsGameThreadIdInitialized = true;
	}
	ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
	struct FRestore
	{
		bool PreviousExit = GIsRequestingExit;
		~FRestore() { Mona::FMonaApplication::Shutdown(); GIsRequestingExit = PreviousExit; }
	} Restore;
	Mona::FMonaApplication::Create();
	auto& App = Mona::FMonaApplication::Get();
	auto* Handler = App.GetMessageHandler();
	auto Game = std::make_unique<FObserver>();
	auto* Gameplay = Game.get();
	App.SetGameEventHandler(std::move(Game));

	struct FVisibleWindow final : FTestClientAreaWindow
	{
		auto IsVisible() const -> bool override { return true; }
	};
	auto Native = std::make_shared<FVisibleWindow>();
	auto Window = std::make_shared<MWindow>();
	Window->SetNativeWindow(Native);
	auto Probe = std::make_shared<FProbe>();
	ASSERT_TRUE(Window->SetContent(Probe));
	EXPECT_FALSE(App.AddNativeWindow(Window, nullptr, false));
	EXPECT_TRUE(App.GetWindows().empty());
	EXPECT_FALSE(Window->IsRetainedSurface());
	int Submits = 0;
	FVector2f LastExtent{};
	App.InitializeRenderer(std::make_unique<Durin::Tests::FMonaTestRenderer>([&](Mona::FMonaSurfaceSubmission Packet) {
		ASSERT_EQ(Packet.BatchData.Batches.size(), 1u);
		ASSERT_FALSE(Packet.BatchData.GetQuads().empty());
		EXPECT_EQ(Packet.BatchData.GetQuads().front().Color, 0xff020304u);
		LastExtent = Packet.Pixels;
		++Submits;
	}));
	ASSERT_TRUE(App.AddNativeWindow(Window, nullptr, false));
	EXPECT_FALSE(App.AddNativeWindow(Window, nullptr, false));
	FMonaStyles Palette;
	Palette.Label.Text.Foreground = 0xff020304;
	ASSERT_TRUE(App.SetSurfaceStyleSet(Window, FMonaStyleSet::Create(Palette)));
	auto OtherWindow = std::make_shared<MWindow>();
	OtherWindow->SetNativeWindow(std::make_shared<FTestClientAreaWindow>());
	App.AddWindow(OtherWindow, false);
	auto Direct = std::make_shared<MWindow>();
	Direct->SetNativeWindow(std::make_shared<FTestClientAreaWindow>());
	App.AddWindow(Direct, false);
	EXPECT_FALSE(App.AddNativeWindow(Direct, nullptr, false));
	App.PrepareSurfaces();
	App.SubmitSurfaces();
	App.SubmitSurfaces();
	EXPECT_EQ(Submits, 1);
	App.PrepareSurfaces();
	Handler->OnWindowViewportResize(Native, 800, 600, false);
	App.SubmitSurfaces();
	EXPECT_EQ(Submits, 1);
	App.PrepareSurfaces();
	Native->bMinimized = true;
	App.SubmitSurfaces();
	App.PrepareSurfaces();
	Native->bMinimized = false;
	App.SubmitSurfaces();
	EXPECT_EQ(Submits, 1);
	Handler->OnWindowViewportResize(Native, 960, 720, false);
	App.PrepareSurfaces();
	App.SubmitSurfaces();
	App.SubmitSurfaces();
	EXPECT_EQ(Submits, 2);
	EXPECT_EQ(LastExtent, FVector2f(960, 720));
	EXPECT_TRUE(App.GetInputCapture(Native).bMouse);
	EXPECT_TRUE(Handler->OnMouseDown(Native, EMouseButton::Left, {10, 10}, EKeyModFlags::Shift));
	EXPECT_EQ(Probe->DownMods, EKeyModFlags::Shift);
	EXPECT_EQ(App.GetPointerCaptureWindow(), Native);
	EXPECT_TRUE(Handler->OnMouseUp(Native, EMouseButton::Left, {-10, -10}));
	Handler->OnMouseCaptureLost(Native);
	EXPECT_EQ(Probe->Begins, 1);
	EXPECT_EQ(Probe->Ends, 1);
	EXPECT_FALSE(App.GetPointerCaptureWindow());
	Handler->OnMouseMove(Native, {10, 10});
	EXPECT_TRUE(Probe->IsHovered());
	Handler->OnMouseLeave(Native);
	EXPECT_FALSE(Probe->IsHovered());
	EXPECT_TRUE(Probe->HasFocus());
	EXPECT_EQ(Probe->Losses, 0);
	EXPECT_EQ(Gameplay->Down, 0);
	EXPECT_EQ(Gameplay->Up, 1);
	Handler->OnMouseDown(OtherWindow->GetNativeWindow(), EMouseButton::Left, {10, 10});
	EXPECT_EQ(Gameplay->Down, 1);
	EXPECT_EQ(Probe->Begins, 1);
	Handler->OnMouseDown(Native, EMouseButton::Left, {10, 10});
	EXPECT_TRUE(Handler->OnKeyChar(Native, 0x1f680));
	EXPECT_TRUE(Handler->OnKeyChar(Native, 0xd800));
	EXPECT_EQ(Probe->Characters, (std::vector<uint32>{0x1f680}));
	EXPECT_EQ(Gameplay->Characters, 0);
	EXPECT_TRUE(Handler->OnKeyChar(OtherWindow->GetNativeWindow(), 'a'));
	EXPECT_EQ(Gameplay->Characters, 0);
	Handler->OnKeyDown(Native, EKey::Escape, EKeyModFlags::Control, true);
	Handler->OnKeyUp(Native, EKey::Escape, EKeyModFlags::None);
	EXPECT_EQ(Gameplay->Releases, 1);
	Handler->OnMouseCaptureLost(Native);
	EXPECT_EQ(Probe->Escapes, 1);
	EXPECT_EQ(Probe->Losses, 0);
	Handler->OnMouseDown(Native, EMouseButton::Left, {10, 10});
	Handler->OnMouseCaptureLost(Native);
	Handler->OnWindowFocus(Native, false);
	EXPECT_EQ(Probe->Losses, 1);
	Handler->OnMouseDown(Native, EMouseButton::Left, {10, 10});
	Probe->OnLoss = [&] { Handler->OnWindowFocus(Direct->GetNativeWindow(), true); };
	Handler->OnWindowFocus(OtherWindow->GetNativeWindow(), true);
	EXPECT_EQ(App.GetFocusedWindow(), Direct->GetNativeWindow());
	EXPECT_EQ(App.GetActiveTopLevelWindow(), Direct);
	EXPECT_FALSE(App.GetPointerCaptureWindow());
	EXPECT_TRUE(Handler->OnKeyChar(Direct->GetNativeWindow(), 'a'));
	EXPECT_EQ(Gameplay->Characters, 1);
	Direct->GetNativeWindow()->SetCursorMode(ECursorMode::Captured);
	EXPECT_EQ(App.GetPointerCaptureWindow(), Direct->GetNativeWindow());
	Direct->GetNativeWindow()->SetCursorMode(ECursorMode::Free);
	Probe->OnLoss = {};
	Handler->OnWindowFocus(Native, true);
	Handler->OnMouseDown(Native, EMouseButton::Left, {10, 10});
	Handler->OnWindowResize(Native, 0, 0, true);
	EXPECT_FALSE(App.GetFocusedWindow());
	EXPECT_FALSE(App.GetPointerCaptureWindow());
	Handler->OnWindowResize(Native, 960, 720, false);
	Handler->OnWindowFocus(Native, true);
	// GLFW releases native capture after each completed click, including the first of a pair.
	for (int Click = 0; Click < 3; ++Click)
	{
		Handler->OnMouseDown(Native, EMouseButton::Left, {10, 10});
		Handler->OnMouseUp(Native, EMouseButton::Left, {10, 10});
		Handler->OnMouseCaptureLost(Native);
		EXPECT_FALSE(App.GetPointerCaptureWindow());
		EXPECT_EQ(Probe->DoublePresses, Click == 0 ? 0 : 1);
		EXPECT_EQ(Probe->DoubleReleases, Probe->DoublePresses);
	}
	Handler->OnMouseDown(Native, EMouseButton::Left, {10, 10});
	App.PrepareSurfaces();
	App.RequestDestroyWindow(Window);
	App.SubmitSurfaces();
	EXPECT_EQ(Submits, 2);
	EXPECT_EQ(Probe->Losses, 4);
	EXPECT_FALSE(App.GetPointerCaptureWindow());
	Handler->OnWindowFocus(Native, true);
	EXPECT_FALSE(App.GetFocusedWindow());
	EXPECT_FALSE(Window->IsRetainedSurface());
	EXPECT_FALSE(App.SetSurfaceStyleSet(Window, {}));
}

TEST(FMonaControls, DispatchDefersThemeChangesAndRecycledRowsForgetTheirHost)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	Root.SetSurface({240, 40}, 1);
	FMonaStyles Values;
	Values.Numeric.Field.Frame.Background = FMonaBrush::Solid(0xff102030);
	Values.Numeric.Field.Frame.Hovered = FMonaBrush::Solid(0xff304050);
	Values.Numeric.Field.Label.Padding = 12;
	auto Theme = FMonaStyleSet::Create(Values);
	auto Row = MNumericDrag::Create(5, 0, 10, [](EMonaEdit, int32) { ADD_FAILURE(); });
	auto Button = MNew<MButton>({.Caption = "Switch", .OnClick = [&] {
		const auto Before = Root.GetSnapshot();
		Root.SetStyleSet(Theme);
		EXPECT_EQ(Root.Update(), Before);
		Root.SetContent(Row);
	}});
	Root.SetContent(Button);
	Root.Update();
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {10, 10}}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, {10, 10}}));
	EXPECT_EQ(Root.Update()->front().Color, 0xff304050u);
	Root.PointerLeave();
	auto Themed = Root.Update();
	ASSERT_EQ(Themed->front().Color, 0xff102030u);
	const auto Size = Row->GetCachedDesiredSize();
	ASSERT_TRUE(Root.SetContent({}));
	ASSERT_TRUE(Row->RebindNumber(6, {}, {}));
	FMonaWidgetRoot Other;
	Other.SetSurface({240, 40}, 1);
	ASSERT_TRUE(Other.SetContent(Row));
	auto Plain = Other.Update();
	EXPECT_EQ(Plain->front().Color, FMonaNumericStyle{}.Field.Frame.Background.Tint);
	EXPECT_LT(Row->GetCachedDesiredSize().y, Size.y);
}

TEST(FMonaControls, NamedRolesAndStateImagesChangeWithoutMovingHitTargets)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	auto Stack = std::make_shared<MVerticalBox>();
	auto Heading = std::make_shared<MLabel>("Form", &FMonaStyles::Heading);
	auto Check = MCheckBox::Create("Check", false, [](bool) { ADD_FAILURE(); });
	auto Combo = MNew<MComboBox>(MComboBox::FArguments{}.Caption("Pick").Options({"One", "Two"}).OnSelect([](size_t) { ADD_FAILURE(); }));
	auto Action = MNew<MButton>({.Caption = "Apply", .OnClick = [] {}});
	Action->SetStyleRole(&FMonaStyles::Primary);
	Stack->AddChild(Heading);
	Stack->AddChild(Check);
	Stack->AddChild(Combo);
	Stack->AddChild(Action);
	Root.SetSurface({360, 360}, 1);
	Root.SetContent(Stack);
	FMonaStyles Styles;
	Styles.CheckBox.Indicator.Normal.Size = {12, 12};
	Styles.Combo.Arrow.Alternate.Size = {12, 12};
	Styles.Heading.Text.Foreground = 0xff123456;
	Styles.Primary.Frame.Background = FMonaBrush::Solid(0xff445566);
	Root.SetStyleSet(FMonaStyleSet::Create(Styles));
	auto First = Root.Update();
	auto HasIcon = [](const FMonaWindowElementList& Paint, const FMonaBrush& Brush) {
		return std::ranges::any_of(Paint, [&](const FMonaDrawElement& Box) {
			return Box.Artwork && Box.Artwork == Brush.Image && Box.Color == Brush.Tint;
		});
	};
	ASSERT_TRUE(HasIcon(*First, Styles.CheckBox.Indicator.Normal));
	ASSERT_TRUE(HasIcon(*First, Styles.Combo.Arrow.Normal));
	EXPECT_EQ(First->front().Color, Styles.Heading.Text.Foreground);
	EXPECT_EQ(First->at(First->size() - 2).Color, Styles.Primary.Frame.Background.Tint);
	const auto Size = Stack->GetCachedDesiredSize();
	const FVector2f Point{12, Heading->GetCachedDesiredSize().y + Check->GetCachedDesiredSize().y / 2};
	const auto Target = Root.Pick(Point);
	ASSERT_TRUE(Check->ContainsWidget(Target));
	Check->SetChecked(true);
	EXPECT_TRUE(HasIcon(*Root.Update(), Styles.CheckBox.Indicator.Alternate));
	EXPECT_EQ(Root.Pick(Point), Target);
	ASSERT_TRUE(Root.SetFocus(Combo));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
	EXPECT_TRUE(HasIcon(*Root.Update(), Styles.Combo.Arrow.Alternate));
	EXPECT_EQ(Stack->GetCachedDesiredSize(), Size);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Escape}));
	Styles.Heading.Text.Foreground = 0xff987654;
	Styles.Primary.Frame.Background = FMonaBrush::Solid(0xff887766);
	Styles.CheckBox.Indicator.Alternate.Tint = 0xff654321;
	Root.SetStyleSet(FMonaStyleSet::Create(Styles));
	auto Second = Root.Update();
	EXPECT_EQ(Second->front().Color, Styles.Heading.Text.Foreground);
	EXPECT_EQ(Second->front().Bounds, First->front().Bounds);
	EXPECT_EQ(Second->at(Second->size() - 2).Color, Styles.Primary.Frame.Background.Tint);
	EXPECT_TRUE(HasIcon(*Second, Styles.CheckBox.Indicator.Alternate));
	EXPECT_TRUE(HasIcon(*Second, Styles.Combo.Arrow.Normal));
	EXPECT_EQ(Stack->GetCachedDesiredSize(), Size);
	EXPECT_EQ(Root.Pick(Point), Target);
	EXPECT_EQ(Root.Update(), Second);
}

TEST(FMonaControls, CaretBlinkUsesThePublicationClockAndStopsOnFocusLoss)
{
	using namespace Durin;
	FMonaStyles Styles;
	Styles.Editable.Caret.Tint = 0xff123abc;
	auto Edit = std::make_shared<MEditableText>("text", [](const auto&, auto) { return true; });
	auto Row = std::make_shared<MHorizontalBox>();
	Row->AddChild(Edit, FMonaBoxSize::Fill());
	Row->AddChild(std::make_shared<MBox>(FVector2f{30, 20}, 0xff123456));
	double Now = 10.;
	FMonaWidgetRoot Root([&] { return Now; });
	Root.SetStyleSet(FMonaStyleSet::Create(Styles));
	Root.SetSurface({200, 40}, 1);
	Root.SetContent(Row);
	ASSERT_TRUE(Root.SetFocus(Edit));
	auto HasCaret = [&](const auto& List) {
		return std::ranges::any_of(*List, [&](const auto& Element) { return Element.Color == Styles.Editable.Caret.Tint; });
	};
	const auto On = Root.Update();
	EXPECT_EQ(Root.GetWakeSchedule(Now).Deadline, 10.5);
	EXPECT_TRUE(HasCaret(On));
	EXPECT_EQ(Root.Update(0, 10.49), On);
	const auto Off = Root.Update(0, 10.5);
	EXPECT_FALSE(HasCaret(Off));
	EXPECT_EQ(Root.Update(0, 12.75), Off);
	Now = 12.8;
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Left}));
	EXPECT_TRUE(HasCaret(Root.Update(0, 12.8)));
	EXPECT_FALSE(HasCaret(Root.Update(0, 13.4)));
	EXPECT_TRUE(HasCaret(Root.Update(0, 13.8)));
	Root.SetFocus({});
	const auto Idle = Root.Update(0, 14.);
	EXPECT_FALSE(HasCaret(Idle));
	EXPECT_FALSE(Root.GetWakeSchedule(14.).Deadline);
	EXPECT_EQ(Root.Update(0, 14.5), Idle);
	EXPECT_EQ(Root.Update(0, 15.), Idle);
}

TEST(FMonaControls, NumericDragUpdatesItsRangeEvenWhenTheLabelKeepsItsSize)
{
	using namespace Durin;
	FMonaNumericStyle Style;
	// Keep 22 and 23 the same width even when the system font uses proportional digits.
	Style.Field.Label.Text.Family = "Courier New";
	Style.Range = FMonaBrush::Solid(0xff345678, {0, 2});
	auto Field = MNumericDrag::Create(22, 0, 100, {}, Style);
	auto RangeWidth = [&](const auto& Paint) {
		const auto It = std::ranges::find(*Paint, Style.Range.Tint, &FMonaDrawElement::Color);
		return It == Paint->end() ? -1.f : It->Bounds.Max.x - It->Bounds.Min.x;
	};
	auto Row = std::make_shared<MHorizontalBox>();
	Row->AddChild(Field, FMonaBoxSize::Fill());
	Row->AddChild(std::make_shared<MBox>(FVector2f{30, 20}, 0xff123456));
	FMonaWidgetRoot Root;
	Root.SetSurface({230, 40}, 1);
	Root.SetContent(Row);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {10, 10}}));
	const auto Before = Root.Update();
	EXPECT_FLOAT_EQ(RangeWidth(Before), 44.f);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::Move, {14, 10}}));
	const auto Changed = Root.Update();
	EXPECT_EQ(Field->GetValue(), 23);
	EXPECT_FLOAT_EQ(RangeWidth(Changed), 46.f);
	EXPECT_EQ(Root.Update(), Changed);
	Root.RequestFullRebuild();
	EXPECT_EQ(RangeWidth(Root.Update()), RangeWidth(Changed));
	Root.LoseCapture();
	EXPECT_EQ(Field->GetValue(), 22);
	EXPECT_EQ(RangeWidth(Root.Update()), RangeWidth(Before));
}

TEST(FMonaControls, ScrollingUpdatesVisibleRowsAndPreservesStaticSiblings)
{
	using namespace Durin;
	auto Scroll = std::make_shared<MScrollBox>();
	for (uint32 I = 0; I < 8; ++I)
		Scroll->AddChild(std::make_shared<MBox>(FVector2f{80, 20}, 0xff220000 + I));
	auto Row = std::make_shared<MHorizontalBox>();
	Row->AddChild(Scroll, FMonaBoxSize::Fill());
	Row->AddChild(std::make_shared<MBox>(FVector2f{20, 40}, 0xff123456));
	FMonaWidgetRoot Root;
	const FVector2f Size{100, 40};
	Root.SetSurface(Size, 1);
	Root.SetContent(Row);
	Mona::FMonaElementBatcher Batcher;
	auto Submit = [&] { return Batcher.AddCachedElements(Root.Update(), Size, Size, &Root); };
	ASSERT_EQ(Submit().BatchData.GetQuads().size(), 3u);
	Scroll->ScrollBy(5);
	EXPECT_EQ(Root.Pick({5, 39})->GetArrangedGeometry().Bounds.Min.y, 35);
	const auto Partial = Submit();
	ASSERT_EQ(Partial.BatchData.GetQuads().size(), 4u);
	EXPECT_EQ(Partial.BatchData.GetQuads().back().Color, 0xff123456u);
	Scroll->ScrollBy(15);
	Root.Update();
	Scroll->ScrollBy(20);
	const auto Next = Submit();
	ASSERT_EQ(Next.BatchData.GetQuads().size(), 3u);
	EXPECT_EQ(Next.BatchData.GetQuads().front().Color, 0xff220002u);
	EXPECT_EQ(Next.BatchData.GetQuads().back().Color, 0xff123456u);
	Root.RequestFullRebuild();
	const auto Full = Submit();
	ASSERT_EQ(Next.BatchData.GetQuads().size(), Full.BatchData.GetQuads().size());
	for (size_t I = 0; I < Full.BatchData.GetQuads().size(); ++I)
	{
		EXPECT_EQ(Next.BatchData.GetQuads()[I].Position, Full.BatchData.GetQuads()[I].Position);
		EXPECT_EQ(Next.BatchData.GetQuads()[I].Color, Full.BatchData.GetQuads()[I].Color);
	}
}

TEST(FMonaControls, TextSelectionConsumesClipboardShortcutsWithoutPlatformServices)
{
	using namespace Durin;
	ASSERT_FALSE(IsApplicationCoreInitialized());
	FMonaWidgetRoot Root;
	auto Field = std::make_shared<MEditableText>("文本", MEditableText::FCommit{});
	ASSERT_TRUE(Root.SetSurface({200, 40}, 1) && Root.SetContent(Field));
	ASSERT_TRUE(Root.SetFocus(Field));
	for (auto Key : {EKey::A, EKey::C, EKey::X, EKey::V})
	{
		ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, Key, 0, EKeyModFlags::Super}));
		EXPECT_EQ(Field->GetDraft(), "文本");
	}
}

TEST(FMonaControls, EditBrushesPreserveCaretScrollSelectionAndLocalUndo)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	auto Text = std::make_shared<MEditableText>("WWWWWWWWWWWW", [](const auto&, auto) { return false; });
	Root.SetSurface({80, 40}, 1);
	Root.SetContent(Text);
	ASSERT_TRUE(Root.SetFocus(Text));
	ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = 'x'}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Left, 0, EKeyModFlags::Shift}));
	auto First = Root.Update();
	ASSERT_EQ(First->size(), 5u);
	EXPECT_LT(First->at(2).Bounds.Min.x, 0);
	FMonaStyles Styles;
	Styles.Editable.Selection.Tint = 0xff223344;
	Styles.Editable.Caret.Tint = 0xff334455;
	Styles.Editable.Error = FMonaBrush::Solid(0xff445566, {0, 4});
	Styles.Editable.ReadOnly = FMonaBrush::Solid(0xff556677, {5, 0});
	Root.SetStyleSet(FMonaStyleSet::Create(Styles));
	auto Second = Root.Update();
	ASSERT_EQ(Second->size(), First->size());
	for (size_t I = 0; I < First->size(); ++I) EXPECT_EQ(First->at(I).Bounds, Second->at(I).Bounds);
	EXPECT_EQ(Second->at(1).Color, Styles.Editable.Selection.Tint);
	EXPECT_EQ(Second->at(3).Color, Styles.Editable.Caret.Tint);
	EXPECT_EQ(Root.GetFocus(), Text);
	EXPECT_EQ(Text->GetDraft(), "WWWWWWWWWWWWx");
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Z, 0, EKeyModFlags::Control}));
	EXPECT_EQ(Text->GetDraft(), Text->GetText());
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Y, 0, EKeyModFlags::Control}));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
	ASSERT_TRUE(Text->HasValidationError());
	EXPECT_EQ(Root.Update()->back().Color, Styles.Editable.Error.Tint);
	EXPECT_EQ(Root.Update()->back().Bounds.Min.y, 36);
	Text->SetReadOnly(true);
	EXPECT_EQ(Root.Update()->back().Color, Styles.Editable.ReadOnly.Tint);
	EXPECT_EQ(Root.Update()->back().Bounds.Max.x, 5);
}

TEST(FMonaControls, StandaloneLabelRasterizesCoverageAtDeviceScale)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	auto Label = std::make_shared<MLabel>("Mona 显示", FMonaLabelStyle{.Text = {.bUseGlyphAtlas = false}});
	ASSERT_TRUE(Root.SetContent(Label));
	FVector2f LogicalSize{};
	for (float Scale : {1.f, 2.f})
	{
		ASSERT_TRUE(Root.SetSurface({640, 160}, Scale));
		const auto Paint = Root.Update();
		ASSERT_EQ(Paint->size(), 1u);
		const auto& Run = Paint->front().Text;
		ASSERT_TRUE(Run && Run->Mask);
		if (Scale == 1) LogicalSize = Run->Size;
		EXPECT_EQ(Run->Size, LogicalSize);
		EXPECT_EQ(Run->Mask->Width, LogicalSize.x * Scale);
		EXPECT_EQ(Run->Mask->Height, LogicalSize.y * Scale);
		EXPECT_TRUE(std::ranges::any_of(Run->Mask->Pixels, [](uint8 Value) { return Value != 0; }));
	}
}

TEST(FMonaControls, HostRolesCoalesceAndLocalOverridesSurviveReparenting)
{
	using namespace Durin;
	FMonaWidgetRoot A, B;
	A.SetSurface({240, 80}, 1);
	B.SetSurface({240, 80}, 1);
	auto Label = std::make_shared<MLabel>("Label");
	auto Other = std::make_shared<MLabel>("Other");
	ASSERT_TRUE(A.SetContent(Label));
	ASSERT_TRUE(B.SetContent(Other));
	const auto Plain = A.Update();
	const auto Independent = B.Update();
	ASSERT_EQ(Plain->size(), 1u);
	FMonaStyles Values;
	Values.Label.Text.Foreground = 0xff102030;
	const auto Dark = FMonaStyleSet::Create(Values);
	Values.Label.Text.FontSize = 25;
	const auto Large = FMonaStyleSet::Create(Values);
	A.SetStyleSet(Large);
	A.SetStyleSet(Dark);
	const auto Tinted = A.Update();
	ASSERT_EQ(Tinted->size(), 1u);
	EXPECT_EQ(Tinted->front().Bounds, Plain->front().Bounds);
	EXPECT_EQ(Tinted->front().Color, 0xff102030u);
	EXPECT_EQ(B.Update(), Independent);
	A.SetStyleSet(FMonaStyleSet::Create(Dark->Values));
	EXPECT_EQ(A.Update(), Tinted);
	Label->SetStyle(Dark->Values.Label);
	A.SetStyleSet(Large);
	EXPECT_EQ(A.Update(), Tinted);
	Label->ClearStyle();
	const auto Resized = A.Update();
	EXPECT_GT(Resized->front().Text->Size.y, Plain->front().Text->Size.y);
	A.SetStyleSet(Dark);
	EXPECT_EQ(A.Update()->front().Text->Size, Plain->front().Text->Size);
	ASSERT_TRUE(A.SetContent({}));
	ASSERT_TRUE(B.SetContent(Label));
	EXPECT_EQ(B.Update()->front().Color, Plain->front().Color);
	EXPECT_EQ(Tinted->front().Color, 0xff102030u);
}

TEST(FMonaControls, InvalidRolesFallBackAndPublishedArtOutlivesItsStyleSet)
{
	using namespace Durin;
	std::shared_ptr<const FMonaWindowElementList> Held;
	std::weak_ptr<const FMonaImageData> Pixels;
	std::weak_ptr<const FMonaStyleSet> Theme;
	auto Button = MNew<MButton>({.Caption = "Apply", .OnClick = [] {}});
	{
		FMonaWidgetRoot Root;
		Root.SetSurface({140, 50}, 1);
		Root.SetContent(Button);
		auto Initial = Root.Update();
		FMonaStyles Values;
		Values.Combo.Option.Label.Padding = -1;
		Values.Numeric.Range = {.Draw = EMonaBrushDraw::Image, .Size = {4, 4}};
		Values.Button.Frame.Background = {.Draw = EMonaBrushDraw::Image,
			.Image = FMonaImageData::Create(1, 1, std::array<uint8, 4>{1, 2, 3, 255}), .Size = {4, 4}};
		Values.Border.Hovered = Values.Button.Frame.Background;
		auto Set = FMonaStyleSet::Create(Values);
		EXPECT_EQ(Set->FallbackRoles, (std::vector<std::string_view>{"Combo", "Numeric"}));
		EXPECT_EQ(Set->Values.Numeric, FMonaNumericStyle{});
		EXPECT_EQ(Set->Values.Combo, FMonaComboStyle{});
		ASSERT_EQ(Set->GetResources().size(), 7u);
		Theme = Set;
		Pixels = Set->Values.Button.Frame.Background.Image;
		Root.SetStyleSet(Set);
		Held = Root.Update();
		EXPECT_EQ(Held->front().Artwork, Pixels.lock());
		EXPECT_EQ(Held->back().Bounds, Initial->back().Bounds);
		auto Derived = Set->Values;
		Derived.Button.Frame.Background.Image = FMonaImageData::Create(1, 1, std::array<uint8, 4>{4, 3, 2, 255});
		Root.SetStyleSet(FMonaStyleSet::Create(Derived));
		auto Replaced = Root.Update();
		EXPECT_NE(Replaced->front().Artwork, Pixels.lock());
		EXPECT_EQ(Replaced->back().Bounds, Held->back().Bounds);
	}
	EXPECT_TRUE(Theme.expired());
	ASSERT_TRUE(Held->front().Artwork);
	EXPECT_EQ(Held->front().Artwork->Pixels[0], 1);
	Held.reset();
	EXPECT_TRUE(Pixels.expired());
}

TEST(FMonaControls, HostChangesReachOpenOptionsAndPreserveDraftShaping)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	auto Combo = MNew<MComboBox>(MComboBox::FArguments{}.Caption("Mode").Options({"One", "Two"}).OnSelect([](size_t) { ADD_FAILURE(); }));
	auto Stack = std::make_shared<MVerticalBox>();
	auto Check = MCheckBox::Create("Check", false, [](bool) { ADD_FAILURE(); });
	auto Edit = std::make_shared<MEditableText>("Draft", [](const std::string&, EMonaTextCommit) {
		ADD_FAILURE();
		return false;
	});
	Stack->AddChild(Combo);
	Stack->AddChild(Check);
	Stack->AddChild(Edit);
	Root.SetSurface({360, 400}, 1);
	Root.SetContent(Stack);
	ASSERT_TRUE(Root.SetFocus(Combo));
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter}));
	auto Open = Root.Update();
	ASSERT_TRUE(Combo->IsOpen());
	const auto CheckSize = Check->GetCachedDesiredSize();
	FMonaStyles Values;
	Values.Combo.Option.Label.Text.Foreground = 0xff012345;
	Values.Combo.Button.Label.Padding += 5;
	Values.CheckBox.Indicator.Alternate.Size.x += 12;
	Root.SetStyleSet(FMonaStyleSet::Create(Values));
	auto Next = Root.Update();
	ASSERT_TRUE(Combo->IsOpen());
	EXPECT_EQ(Root.GetFocus(), Combo);
	EXPECT_EQ(Next->back().Color, 0xff012345u);
	EXPECT_EQ(Next->back().Text->Size, Open->back().Text->Size);
	EXPECT_GT(Next->back().Bounds.Min.y, Open->back().Bounds.Min.y);
	EXPECT_GT(Check->GetCachedDesiredSize().x, CheckSize.x);
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Escape}));
	ASSERT_TRUE(Root.SetFocus(Edit));
	ASSERT_TRUE(Edit->IsEditingText());
	const auto Draft = Root.Update();
	auto LastText = [](const FMonaWindowElementList& List) {
		for (auto It = List.rbegin(); It != List.rend(); ++It)
			if (It->Text) return It->Text;
		return std::shared_ptr<const FMonaTextLayout>{};
	};
	ASSERT_TRUE(LastText(*Draft));
	Values.Editable.Label.Padding += 4;
	Values.Editable.Label.Text.Foreground = 0xff112244;
	Root.SetStyleSet(FMonaStyleSet::Create(Values));
	EXPECT_EQ(LastText(*Root.Update()), LastText(*Draft));
	Values.Editable.Label.Text.FontSize += 8;
	Root.SetStyleSet(FMonaStyleSet::Create(Values));
	EXPECT_NE(LastText(*Root.Update()), LastText(*Draft));
	EXPECT_EQ(Edit->GetDraft(), "Draft");
	EXPECT_EQ(Root.GetFocus(), Edit);
}

TEST(FMonaControls, BrushesShareSliceEdgesAndRejectInvalidGeometry)
{
	using namespace Durin;
	const FMonaRect Bounds{{0.25f, 1.5f}, {40, 30}}, Clip{{1, 2}, {39, 28}};
	FMonaWindowElementList List;
	FMonaBrush{}.Paint(List, Bounds, Clip);
	FMonaBrush::Solid(0x00112233).Paint(List, Bounds, Clip);
	FMonaBrush Brush{EMonaBrushDraw::Image, 0x80402010, {}, {16, 8}, {{0.25f, 0}, {0.75f, 1}}};
	Brush.Paint(List, Bounds, Clip);
	EXPECT_TRUE(List.empty());
	Brush.Image = FMonaImageData::Create(2, 1, std::array<uint8, 8>{});
	ASSERT_TRUE(Brush.Image);
	Brush.Paint(List, {}, Clip);
	Brush.Paint(List, Bounds, {});
	EXPECT_TRUE(List.empty());
	FMonaBrush::Solid(0xff112233).Paint(List, Bounds, Clip);
	Brush.Paint(List, Bounds, Clip);
	ASSERT_EQ(List.size(), 2u);
	EXPECT_FALSE(List.front().Artwork);
	EXPECT_EQ(List.back().Artwork, Brush.Image);
	EXPECT_EQ(List.back().Bounds, Bounds);
	EXPECT_EQ(List.back().UV, Brush.UV);
	EXPECT_EQ(List.back().Color, Brush.Tint);

	List.clear();
	Brush.Draw = EMonaBrushDraw::Box;
	Brush.Margin = {0.25f, 0.125f, 0.5f, 0.25f};
	Brush.Paint(List, Bounds, Clip);
	ASSERT_EQ(List.size(), 9u);
	EXPECT_EQ(List[4].Bounds, (FMonaRect{{4.25f, 2.5f}, {32, 28}}));
	EXPECT_EQ(List[4].UV, (FMonaRect{{0.375f, 0.125f}, {0.5f, 0.75f}}));
	for (size_t I = 0; I < List.size(); ++I)
	{
		EXPECT_EQ(List[I].Clip, Clip);
		EXPECT_EQ(List[I].Artwork, Brush.Image);
		if (I % 3)
		{
			EXPECT_EQ(List[I].Bounds.Min.x, List[I - 1].Bounds.Max.x);
			EXPECT_EQ(List[I].UV.Min.x, List[I - 1].UV.Max.x);
		}
		if (I >= 3)
		{
			EXPECT_EQ(List[I].Bounds.Min.y, List[I - 3].Bounds.Max.y);
			EXPECT_EQ(List[I].UV.Min.y, List[I - 3].UV.Max.y);
		}
	}
	const auto Packet = Mona::FMonaElementBatcher::AddElements(List, {40, 32}, {50, 40});
	ASSERT_EQ(Packet.BatchData.Batches.size(), 1u);
	ASSERT_EQ(Packet.BatchData.GetQuads().size(), 9u);
	EXPECT_EQ(Packet.BatchData.GetQuads()[0].Position.Max.x, Packet.BatchData.GetQuads()[1].Position.Min.x);
	List.clear();
	Brush.Paint(List, {{0, 0}, {6, 1.5f}}, Bounds);
	ASSERT_EQ(List.size(), 4u);
	EXPECT_EQ(List[0].Bounds.Max, FVector2f(2, 0.5f));
	EXPECT_EQ(List[3].Bounds.Min, List[0].Bounds.Max);
	List.clear();
	Brush.Margin.Right = 0.8f;
	Brush.Paint(List, Bounds, Clip);
	Brush.Margin = {};
	Brush.UV.Max.x = 2;
	Brush.Paint(List, Bounds, Clip);
	Brush.UV.Max.x = 1;
	Brush.Size.x = std::numeric_limits<float>::quiet_NaN();
	Brush.Paint(List, Bounds, Clip);
	EXPECT_TRUE(List.empty());
}

TEST(FMonaControls, BoundBrushTracksPaintAndSizeUntilReplaced)
{
	using namespace Durin;
	auto Brush = FMonaBrush::Solid(0xff112233, {10, 8});
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({80, 40}, 1));
	auto Leaf = std::make_shared<MImage>(TAttribute<FMonaBrush>::CreateLambda([&] { return Brush; }));
	ASSERT_TRUE(Root.SetContent(Leaf));
	auto Before = Root.Update();
	ASSERT_EQ(Before->size(), 1u);
	EXPECT_EQ(Leaf->GetCachedDesiredSize(), Brush.Size);
	EXPECT_EQ(Root.Update(), Before);
	Brush.Tint = 0xff445566;
	auto Painted = Root.Update();
	ASSERT_EQ(Painted->size(), 1u);
	EXPECT_EQ(Painted->front().Color, Brush.Tint);
	EXPECT_EQ(Before->front().Color, 0xff112233u);
	Brush.Size.x = 24;
	auto Resized = Root.Update();
	EXPECT_EQ(Leaf->GetCachedDesiredSize(), Brush.Size);
	Leaf->SetBrush(Brush);
	Brush.Tint = 0xff778899;
	EXPECT_EQ(Root.Update(), Resized);
}

TEST(FMonaControls, ImageLeafAndFrameKeepPublishedArtIndependentOfTree)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	ASSERT_TRUE(Root.SetSurface({80, 40}, 1));
	FMonaBrush Brush{EMonaBrushDraw::Image, 0xffffffff, FMonaImageData::Create(1, 1, std::array<uint8, 4>{}), {10, 8}};
	auto Leaf = std::make_shared<MImage>(Brush);
	auto Border = std::make_shared<MBorder>(FMonaFrameStyle{.Background = Brush});
	ASSERT_TRUE(Border->SetContent(Leaf, {.Padding = {2, 3, 4, 5}}));
	ASSERT_TRUE(Root.SetContent(Border));
	auto Before = Root.Update();
	ASSERT_EQ(Before->size(), 2u);
	EXPECT_EQ(Border->GetCachedDesiredSize(), FVector2f(16, 16));
	Leaf->SetBrush(Brush);
	EXPECT_EQ(Root.Update(), Before);
	std::weak_ptr<const FMonaImageData> Old = Brush.Image;
	Brush.Image = FMonaImageData::Create(1, 1, std::array<uint8, 4>{1, 2, 3, 4});
	Leaf->SetBrush(Brush);
	Border->SetFrameStyle({.Background = Brush});
	auto Next = Root.Update();
	ASSERT_EQ(Next->size(), 2u);
	EXPECT_EQ(Next->back().Artwork, Brush.Image);
	EXPECT_EQ(Next->back().Bounds, Before->back().Bounds);
	EXPECT_EQ(Before->front().Artwork, Old.lock());
	Before.reset();
	EXPECT_TRUE(Old.expired());
	Brush.Size.x = 20;
	Brush.Image.reset();
	Leaf->SetBrush(Brush);
	EXPECT_EQ(Root.Update()->size(), 1u);
	EXPECT_EQ(Border->GetCachedDesiredSize(), FVector2f(26, 16));
}

#if defined(_WIN32)
namespace
{
	using namespace Durin;
	struct FLayoutProbe final : MVerticalBox
	{
		int StylePasses = 0;
		mutable int Measures = 0, Arrangements = 0;
		auto OnStyleChanged() -> void override { ++StylePasses; }
		auto ComputeDesiredSize() const -> FVector2f override
		{
			++Measures;
			return MVerticalBox::ComputeDesiredSize();
		}
		auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void override
		{
			++Arrangements;
			MVerticalBox::OnArrangeChildren(Bounds, Arrange);
		}
	};
}

TEST(FMonaControls, MixedStateHoverAndKeyboardFocusPreserveHitGeometry)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	auto Form = std::make_shared<FLayoutProbe>();
	std::optional<bool> Requested;
	auto Check = MCheckBox::Create("Enabled", std::nullopt, [&](bool Next) { Requested = Next; });
	Form->AddChild(Check);
	Root.SetSurface({240, 80}, 1);
	Root.SetContent(Form);
	FMonaStyles Styles;
	Styles.CheckBox.Undetermined = FMonaBrush::Solid(0xff123456, {20, 3});
	Styles.CheckBox.Button.Label.HorizontalPadding = 6;
	Root.SetStyleSet(FMonaStyleSet::Create(Styles));
	const auto Initial = Root.Update();
	const auto Size = Check->GetCachedDesiredSize();
	const FVector2f Point{12, Size.y / 2};
	const auto Target = Root.Pick(Point);
	ASSERT_TRUE(Check->ContainsWidget(Target));
	Root.Dispatch({EMonaInput::Move, Point});
	EXPECT_NE(Root.Update(), Initial);
	ASSERT_TRUE(Root.SetFocus(Check));
	Root.Update();
	ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Space}));
	EXPECT_EQ(Requested, false);
	EXPECT_TRUE(Check->IsUndetermined());
	for (auto Value : {std::optional<bool>{false}, std::optional<bool>{true}, std::optional<bool>{}})
	{
		Check->SetChecked(Value);
		Root.Update();
		EXPECT_EQ(Check->GetCachedDesiredSize(), Size);
		EXPECT_EQ(Root.Pick(Point), Target);
	}
}

TEST(FMonaControls, KeyboardNavigationRevealsFocusedRows)
{
	using namespace Durin;
	using Clock = std::chrono::steady_clock;
	using Us = std::chrono::duration<double, std::micro>;
	ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
	struct FRestore
	{
		std::shared_ptr<FGenericApplication> Previous = GApp;
		~FRestore() { Mona::FMonaApplication::Shutdown(); GApp = std::move(Previous); }
	} Restore;
	Mona::FMonaApplication::Create();
	struct FRow final : MLabel
	{
		int& Visits;
		explicit FRow(int& Count) : MLabel(""), Visits(Count) {}
		auto SupportsKeyboardFocus() const -> bool override { ++Visits; return true; }
		auto ComputeDesiredSize() const -> FVector2f override
		{
			return {MLabel::ComputeDesiredSize().x, 40};
		}
	};
	const auto* Path = std::getenv("DURIN_MONA_CONTROLS");
	std::ofstream Out;
	if (Path)
	{
		Out.open(std::string(Path) + ".navigation.csv", std::ios::out | std::ios::noreplace);
		ASSERT_TRUE(Out);
		Out << "pair,frame,mode,us,focus_queries,measure,arrange,visible,binds,reused\n";
	}
	const int Frames = Path ? 780 : 4;
	auto Run = [&](int Pair, std::string_view Mode) {
		SCOPED_TRACE(std::string(Mode));
		const bool Recycle = Mode == "recycle";
		const bool Scroll = Recycle || Mode == "reveal";
		const bool Idle = Mode == "idle";
		int Visits = 0, Binds = 0;
		auto Generate = [&](int32 Index, std::shared_ptr<MWidget> Old) {
			++Binds;
			auto Row = Old ? std::static_pointer_cast<FRow>(Old) : std::make_shared<FRow>(Visits);
			Row->SetText(std::format("Row {}", Index));
			return Row;
		};
		FMonaWidgetRoot Root;
		auto Form = std::make_shared<FLayoutProbe>();
		Root.SetSurface({240, 400}, 1);
		Root.SetContent(Form);
		if (Recycle)
		{
			auto List = std::make_shared<MListView>(40.f, Generate);
			List->RefreshItems(10000);
			Form->AddChild(List, FMonaBoxSize::Fill());
		}
		else
		{
			auto Stack = std::make_shared<MScrollBox>();
			for (int I = 0; I < 10 + (Scroll ? Frames : 0); ++I) Stack->AddChild(Generate(I, {}));
			Form->AddChild(Stack, FMonaBoxSize::Fill());
		}
		ASSERT_TRUE(Root.SetFocus(Root.Pick({10, Scroll ? 380.f : 180.f})));
		auto Previous = Root.Update();
		ASSERT_EQ(Previous->size(), 10u);
		for (int I = 0; I < Frames; ++I)
		{
			const bool Reverse = !Scroll && I % 2;
			const bool Tab = Mode == "tab";
			const FMonaInput Key{EMonaInput::KeyDown, {}, Tab ? EKey::Tab : Reverse ? EKey::Up : EKey::Down,
				0, Tab && Reverse ? EKeyModFlags::Shift : EKeyModFlags::None};
			Visits = Binds = Form->Measures = Form->Arrangements = 0;
			const auto Start = Clock::now();
			const bool Handled = Idle || Root.Dispatch(Key);
			auto Current = Root.Update();
			const auto Duration = Us(Clock::now() - Start).count();
			ASSERT_TRUE(Handled);
			ASSERT_EQ(Current->size(), 10u);
			EXPECT_EQ(Current == Previous, Idle);
			EXPECT_EQ(Root.GetFocus(), Root.Pick({10, Scroll ? 380.f : Reverse || Idle ? 180.f : 220.f}));
			EXPECT_LE(Visits, Idle ? 0 : 20);
			int Reused = 0;
			for (size_t J = 0; J < Current->size() - Scroll; ++J)
				if (Current->at(J).Text && Current->at(J).Text == Previous->at(J + Scroll).Text) ++Reused;
			if (I >= 180)
				Out << Pair << ',' << I << ',' << Mode << ',' << Duration << ',' << Visits << ','
					<< Form->Measures << ',' << Form->Arrangements << ',' << Current->size() << ',' << Binds << ',' << Reused << '\n';
			Previous = std::move(Current);
		}
	};
	for (int Pair = 0; Pair < (Path ? 3 : 1); ++Pair)
	{
		Run(Pair, "idle");
		Run(Pair, Pair % 2 ? "direction" : "tab");
		Run(Pair, Pair % 2 ? "tab" : "direction");
		Run(Pair, "reveal");
		Run(Pair, "recycle");
	}
}

#if !DURIN_BUILD_SHIPPING
TEST(FMonaControls, SettingsAndGridStayVisibleAcrossResizeAndSplitterDrag)
{
	using namespace Durin;
	using Clock = std::chrono::steady_clock;
	using Us = std::chrono::duration<double, std::micro>;
	ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
	struct FRestore
	{
		std::shared_ptr<FGenericApplication> Previous = GApp;
		~FRestore() { Mona::FMonaApplication::Shutdown(); GApp = std::move(Previous); }
	} Restore;
	Mona::FMonaApplication::Create();
	const auto Theme = MonaSample::SettingsTheme();
	// Keyboard navigation should reveal the grid fields and Reset even when
	// the settings pane is shorter than the form.
	{
		FMonaWidgetRoot Root;
		Root.SetSurface({240, 200}, 1);
		Root.SetStyleSet(Theme);
		Root.SetContent(MonaSample::BuildSettings(Theme->Values));
		const float Edge = Root.Update()->back().Bounds.Min.y;
		for (int Step = 0; Step < 3; ++Step)
		{
			ASSERT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}));
			Root.Update();
			auto Focus = Root.GetFocus();
			ASSERT_TRUE(Focus);
			bool Visible = false;
			for (int Y = 0; Y < Edge && !Visible; ++Y)
				Visible = Focus->ContainsWidget(Root.Pick({180, float(Y)}));
			EXPECT_TRUE(Visible);
		}
	}
	const auto* Path = std::getenv("DURIN_MONA_CONTROLS");
	std::ofstream Out;
	if (Path)
	{
		Out.open(std::string(Path) + ".layout.csv", std::ios::out | std::ios::noreplace);
		ASSERT_TRUE(Out);
		Out << "pair,frame,mode,us,measure,arrange,widgets,runs,reshaped,boxes\n";
	}

	// Identical four labels and equal tracks in the grid and box reference.
	auto Table = [](bool Grid) -> std::shared_ptr<MWidget> {
		auto Cells = std::make_shared<MGridPanel>();
		auto Stack = std::make_shared<MVerticalBox>();
		for (int Y = 0; Y < 2; ++Y)
		{
			Cells->SetColumnFill(Y, 1);
			Cells->SetRowFill(Y, 1);
			auto Row = std::make_shared<MHorizontalBox>();
			for (int X = 0; X < 2; ++X)
			{
				auto Label = std::make_shared<MLabel>(std::format("Cell {} {}", X, Y));
				if (Grid) Cells->AddChild(Label, {X, Y});
				else Row->AddChild(Label, FMonaBoxSize::Fill());
			}
			if (!Grid) Stack->AddChild(Row, FMonaBoxSize::Fill());
		}
		if (Grid) return Cells;
		return Stack;
	};

	auto Run = [&](int Pair, std::string_view Mode) {
		SCOPED_TRACE(std::string(Mode));
		FMonaWidgetRoot Root;
		Root.SetSurface({420, 464}, 1);
		Root.SetStyleSet(Theme);
		auto Form = std::make_shared<FLayoutProbe>();
		const bool Sample = Mode != "grid" && Mode != "boxes";
		Form->AddChild(Sample ? MonaSample::BuildSettings(Theme->Values) : Table(Mode == "grid"), FMonaBoxSize::Fill());
		ASSERT_TRUE(Root.SetContent(Form));
		auto Previous = Root.Update();
		ASSERT_FALSE(Previous->empty());
		const float Edge = Previous->back().Bounds.Min.y;
		if (Mode == "drag")
		{
			ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {100, Edge}}));
			ASSERT_TRUE(Root.GetCapture());
			Previous = Root.Update();
		}
		const auto Count = Root.GetArrangedWidgetCount();
		for (int Frame = 0; Frame < (Path ? 780 : 4); ++Frame)
		{
			Form->Measures = Form->Arrangements = 0;
			const float Shift = Frame % 2 ? -8.f : 8.f;
			const auto Start = Clock::now();
			if (Mode == "drag") Root.Dispatch({EMonaInput::Move, {100, Edge + Shift}});
			else if (Mode != "idle") Root.SetSurface({420 + Shift, 464}, 1);
			auto Current = Root.Update();
			const auto Duration = Us(Clock::now() - Start).count();

			EXPECT_EQ(Current == Previous, Mode == "idle");
			ASSERT_EQ(Current->size(), Previous->size());
			if (Mode == "drag") EXPECT_FLOAT_EQ(Current->back().Bounds.Min.y, Edge + Shift);
			int Runs = 0, Reshaped = 0;
			for (size_t I = 0; I < Current->size(); ++I)
			{
				if (Current->at(I).Text) ++Runs;
				if (Current->at(I).Text != Previous->at(I).Text) ++Reshaped;
			}
			EXPECT_GT(Runs, 0);
			if (Frame >= 180)
				Out << Pair << ',' << Frame << ',' << Mode << ',' << Duration << ',' << Form->Measures << ','
					<< Form->Arrangements << ',' << Count << ',' << Runs << ',' << Reshaped << ',' << Current->size() << '\n';
			Previous = std::move(Current);
		}
		if (Mode == "drag")
		{
			Root.Dispatch({EMonaInput::Up, {100, Edge - 8}});
			EXPECT_FALSE(Root.GetCapture());
			EXPECT_FLOAT_EQ(Root.Update()->back().Bounds.Min.y, Edge - 8);
		}
	};
	for (int Pair = 0; Pair < (Path ? 3 : 1); ++Pair)
	{
		Run(Pair, "idle");
		Run(Pair, "resize");
		Run(Pair, Pair % 2 ? "grid" : "boxes");
		Run(Pair, Pair % 2 ? "boxes" : "grid");
		Run(Pair, "drag");
	}
}
#endif

TEST(FMonaControls, ThemeChangesUpdateColorsPaddingAndFontMetrics)
{
	using namespace Durin;
	using Clock = std::chrono::steady_clock;
	using Us = std::chrono::duration<double, std::micro>;
	ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
	struct FRestore
	{
		std::shared_ptr<FGenericApplication> Previous = GApp;
		~FRestore() { Mona::FMonaApplication::Shutdown(); GApp = std::move(Previous); }
	} Restore;
	Mona::FMonaApplication::Create();
	FMonaWidgetRoot Root;
	const FVector2f Size{400, 360};
	ASSERT_TRUE(Root.SetSurface(Size, 1));
	auto Form = std::make_shared<FLayoutProbe>();
	auto Heading = std::make_shared<MLabel>("Settings", &FMonaStyles::Heading);
	Form->AddChild(Heading);
	Form->AddChild(MCheckBox::Create("Show", true, {}));
	auto Combo = MNew<MComboBox>(MComboBox::FArguments{}.Caption("Mode").Options({"One", "Two"}).OnSelect({}));
	Combo->SetSelection(0);
	Form->AddChild(Combo);
	Form->AddChild(std::make_shared<MEditableText>("Draft", MEditableText::FCommit{}));
	Form->AddChild(MNumericDrag::Create(5, 0, 10, {}));
	auto Button = MNew<MButton>({.Caption = "Apply", .OnClick = {}});
	Form->AddChild(Button);
	ASSERT_TRUE(Root.SetContent(Form));

	// Build once. Each step flips one independent axis of the same form.
	std::array<std::shared_ptr<const FMonaStyleSet>, 8> Sets;
	for (size_t I = 0; I < Sets.size(); ++I)
	{
		FMonaStyles S;
		if (I & 1)
		{
			S.Heading.Text.Foreground = 0xff70a0ff;
			S.CheckBox.Indicator.Alternate.Tint = 0xff00aaff;
			S.Combo.Button.Frame.Background.Tint = 0xff835422;
			S.Editable.Label.Text.Foreground = 0xff90a0ff;
			S.Numeric.Range.Tint = 0xff10a0ff;
			S.Button.Frame.Background.Tint = 0xff553333;
		}
		if (I & 2) S.Button.Label.Padding += 3;
		if (I & 4) S.Heading.Text.FontSize += 4;
		Sets[I] = FMonaStyleSet::Create(std::move(S));
	}
	const auto* Path = std::getenv("DURIN_MONA_CONTROLS");
	std::ofstream Out;
	if (Path)
	{
		Out.open(std::string(Path) + ".theme.csv", std::ios::out | std::ios::noreplace);
		ASSERT_TRUE(Out);
		Out << "frame,mode,us,styles,measure,arrange,runs,reshaped,boxes,quads,batches,images\n";
	}
	size_t Index = 0;
	Root.SetStyleSet(Sets[Index]);
	auto Previous = Root.Update();
	ASSERT_FALSE(Previous->empty());
	for (int Frame = 0; Frame < (Path ? 780 : 4); ++Frame)
	{
		for (const int Axis : {0, 1, 2, 4})
		{
			const auto HeadingSize = Heading->GetCachedDesiredSize();
			const auto ButtonSize = Button->GetCachedDesiredSize();
			Form->StylePasses = Form->Measures = Form->Arrangements = 0;
			Index ^= Axis;
			const auto Start = Clock::now();
			if (Axis) Root.SetStyleSet(Sets[Index]);
			auto Current = Root.Update();
			const auto Duration = Us(Clock::now() - Start).count();

			ASSERT_EQ(Current->size(), Previous->size());
			EXPECT_EQ(Current == Previous, Axis == 0);
			int Runs = 0, Reshaped = 0;
			for (size_t I = 0; I < Current->size(); ++I)
			{
				const auto& Before = Previous->at(I);
				const auto& After = Current->at(I);
				if (Axis < 2) EXPECT_EQ(After.Bounds, Before.Bounds);
				if (After.Text) ++Runs;
				if (After.Text != Before.Text) ++Reshaped;
			}
			if (Axis == 2) EXPECT_NE(Button->GetCachedDesiredSize(), ButtonSize);
			if (Axis == 4) EXPECT_NE(Heading->GetCachedDesiredSize(), HeadingSize);
			if (Axis == 1) EXPECT_NE(Current->front().Color, Previous->front().Color);
			const auto Packet = Mona::FMonaElementBatcher::AddElements(*Current, Size, Size);
			const auto Images = std::ranges::count_if(Packet.Resources, [](const auto& Resource) { return bool(Resource.Artwork); });
			if (Frame >= 180)
				Out << Frame << ',' << Axis << ',' << Duration << ',' << Form->StylePasses << ',' << Form->Measures
					<< ',' << Form->Arrangements << ',' << Runs << ',' << Reshaped << ',' << Current->size()
					<< ',' << Packet.BatchData.GetQuads().size() << ',' << Packet.BatchData.Batches.size() << ',' << Images << '\n';
			Previous = std::move(Current);
		}
	}
}
#endif

TEST(FMonaControls, ThemeSwapsRetireAllButCurrentAndInFlightArtwork)
{
	using namespace Durin;
	std::weak_ptr<const FMonaImageData> First, Last;
	Mona::FMonaSurfaceSubmission InFlight{};
	FTextureRHIRef HeldTexture;
	{
		Mona::FSurfaceImageCache Cache;
		FMonaWidgetRoot Root;
		const FVector2f Size{80, 40};
		ASSERT_TRUE(Root.SetSurface(Size, 1));
		ASSERT_TRUE(Root.SetContent(std::make_shared<MBorder>()));
		int Uploads = 0;
		auto Upload = [&](const FMonaImageData&) -> FTextureRHIRef {
			++Uploads;
			return new FTestTexture();
		};
		std::weak_ptr<const FMonaStyleSet> Previous;
		for (int I = 0; I < 128; ++I)
		{
			FMonaStyles Values;
			Values.Border.Background = {EMonaBrushDraw::Box, 0xffffffff,
				FMonaImageData::Create(2, 2, std::array<uint8, 16>{uint8(I)}), {16, 16},
				{{0, 0}, {1, 1}}, {0.25f, 0.25f, 0.25f, 0.25f}};
			auto Set = FMonaStyleSet::Create(std::move(Values));
			Root.SetStyleSet(Set);
			const auto Snapshot = Root.Update();
			EXPECT_TRUE(Previous.expired());
			Previous = Set;
			ASSERT_EQ(Snapshot->size(), 9u);
			auto Packet = Mona::FMonaElementBatcher::AddElements(*Snapshot, Size, Size);
			ASSERT_EQ(Packet.BatchData.Batches.size(), 1u);
			const auto Bindings = Cache.Resolve(Packet, Upload);
			if (I > 1) EXPECT_TRUE(Last.expired());
			Last = Packet.ResourceFor(Packet.BatchData.Batches.front().Image).Artwork;
			if (!I)
			{
				First = Last;
				InFlight = Packet;
				HeldTexture = Bindings.Textures[Packet.BatchData.Batches.front().Image];
			}
			auto Repeat = Mona::FMonaElementBatcher::AddElements(*Root.Update(), Size, Size);
			const auto Again = Cache.Resolve(Repeat, Upload);
			EXPECT_EQ(Again.Textures[Repeat.BatchData.Batches.front().Image], Bindings.Textures[Packet.BatchData.Batches.front().Image]);
			EXPECT_EQ(Uploads, I + 1);
		}
		Root.SetStyleSet({});
		auto Plain = Mona::FMonaElementBatcher::AddElements(*Root.Update(), Size, Size);
		Cache.Resolve(Plain, Upload);
		EXPECT_TRUE(Previous.expired());
		EXPECT_TRUE(Last.expired());
	}
	ASSERT_FALSE(First.expired());
	EXPECT_TRUE(HeldTexture);
	EXPECT_EQ(InFlight.ResourceFor(InFlight.BatchData.Batches.front().Image).Artwork->Pixels[0], 0);
	InFlight = {};
	EXPECT_TRUE(First.expired());
}

TEST(FMonaControls, StaticArtworkBatchesByIdentityAndRetiresAfterLastPacket)
{
	using namespace Durin;
	const FMonaRect Bounds{{0, 0}, {30, 20}};
	const std::array<uint8, 4> Bytes{11, 22, 33, 44};
	auto Source = std::make_shared<FTestDisplaySource>();
	Source->Texture = new FTestTexture();
	FMonaDrawElement Art{.Bounds = Bounds, .Clip = Bounds, .Color = 0xffffffff, .Artwork = FMonaImageData::Create(1, 1, Bytes)};
	auto Other = Art;
	Other.Artwork = FMonaImageData::Create(1, 1, Bytes);
	auto Inset = Art;
	Inset.Clip.Min.x = 1;
	auto Invalid = Art;
	Invalid.Image = Source;
	auto Prepare = [](FMonaWindowElementList List) { return Mona::FMonaElementBatcher::AddElements(List, {30, 20}, {30, 20}); };
	auto First = Prepare({Art, Art, Other, Inset, Invalid});
	EXPECT_EQ(First.PaintItems, 5u);
	ASSERT_EQ(First.BatchData.Batches.size(), 3u);
	EXPECT_EQ(First.BatchData.Batches.front().Count, 2u);
	EXPECT_EQ(First.ResourceFor(First.BatchData.Batches[1].Image).Artwork, Other.Artwork);
	EXPECT_TRUE(Source->Events.empty());
	for (const auto& Batch : First.BatchData.Batches)
	{
		EXPECT_FALSE(First.ResourceFor(Batch.Image).Texture);
		EXPECT_FALSE(First.ReceiptFor(Batch));
		EXPECT_FALSE(First.ResourceFor(Batch.Mask).Text);
	}
	auto Text = std::make_shared<FMonaTextLayout>();
	Text->Mask = std::make_shared<FMonaTextMask>();
	auto Mixed = Prepare({Art, {Bounds, Bounds, 0xffffffff}, Art,
		{.Bounds = Bounds, .Clip = Bounds, .Color = 0xffffffff, .Text = Text},
		{Bounds, Bounds, 0xffffffff, Source}, Art});
	ASSERT_EQ(Mixed.BatchData.Batches.size(), 3u);
	EXPECT_EQ(Mixed.BatchData.Batches[0].Count, 4u);
	EXPECT_EQ(Mixed.ResourceFor(Mixed.BatchData.Batches[0].Mask).Text, Text->Mask);
	EXPECT_EQ(Mixed.ResourceFor(Mixed.BatchData.Batches[1].Image).Texture, Source->Texture);
	EXPECT_EQ(Source->SubmittedCount, 1u);
	EXPECT_EQ(Mixed.BatchData.GetQuads().at(3).Source, Mona::FMonaQuadInstance::Mask);
	EXPECT_EQ(Mixed.BatchData.GetQuads().at(5).Source, Mona::FMonaQuadInstance::Image);

	Mona::FSurfaceImageCache Cache;
	int Uploads = 0;
	auto Upload = [&](const FMonaImageData& Data) -> FTextureRHIRef {
		++Uploads;
		EXPECT_EQ(Data.Pixels[2], 33);
		return new FTestTexture();
	};
	const auto FirstBindings = Cache.Resolve(First, Upload);
	EXPECT_EQ(Cache.GetPixelBytes(), 2 * Bytes.size());
	EXPECT_EQ(Uploads, 2);
	EXPECT_EQ(FirstBindings.Textures[First.BatchData.Batches.front().Image], FirstBindings.Textures[First.BatchData.Batches.back().Image]);
	std::weak_ptr<const FMonaImageData> Old = Other.Artwork;
	Other.Artwork.reset();
	const auto MixedBindings = Cache.Resolve(Mixed, Upload);
	EXPECT_EQ(Cache.GetPixelBytes(), Bytes.size());
	EXPECT_EQ(Uploads, 2);
	EXPECT_EQ(MixedBindings.Textures[Mixed.BatchData.Batches.front().Image], FirstBindings.Textures[First.BatchData.Batches.front().Image]);
	EXPECT_FALSE(Old.expired());
	First = {};
	EXPECT_TRUE(Old.expired());
	Mona::FMonaSurfaceSubmission Empty{};
	Cache.Resolve(Empty, Upload);
	EXPECT_EQ(Cache.GetPixelBytes(), 0u);
	EXPECT_TRUE(MixedBindings.Textures[Mixed.BatchData.Batches.front().Image]);
	Cache.Resolve(Mixed, Upload);
	EXPECT_EQ(Uploads, 3);
}

TEST(FMonaSurfaceTests, MultiScaleIconsRemainBoundedAcrossWindowsAndRevisions)
{
	using namespace Durin;
	const FVector2f Size{16, 16};
	Mona::FMonaSurfaceSubmission Held;
	std::weak_ptr<const FMonaImageData> Old;
	{
		std::array<uint8, 8 + (16 + 25 + 36 + 64) * 4> Bytes{};
		Bytes[7] = 1;
		auto Load = [&](uint64 Revision, std::span<const uint8> Data) {
			return FMonaBrush::Icon(FMonaIconResource::Load("Search", Revision, 4, Data), 0xff112233);
		};
		auto Brush = Load(1, Bytes);
		FMonaWidgetRoot A, B;
		auto Icon = std::make_shared<MImage>(Brush);
		ASSERT_TRUE(A.SetContent(Icon));
		ASSERT_TRUE(B.SetContent(std::make_shared<MImage>(Brush)));
		int Uploads = 0;
		auto Upload = [&](const FMonaImageData&) -> FTextureRHIRef {
			++Uploads;
			return new FTestTexture();
		};
		Mona::FSurfaceImageCache Cache;
		for (float Scale : {1.f, 1.25f, 1.5f, 2.f, 1.5f, 2.f, 1.f})
		{
			A.SetSurface(Size, Scale);
			B.SetSurface(Size, Scale);
			auto Snapshot = A.Update();
			ASSERT_EQ(Snapshot->size(), 1u);
			ASSERT_EQ(B.Update()->size(), 1u);
			const auto& Artwork = Snapshot->front().Artwork;
			ASSERT_TRUE(Artwork);
			EXPECT_EQ(Artwork, B.GetSnapshot()->front().Artwork);
			EXPECT_EQ(Artwork, Brush.IconSource->Resolve(Scale));
			EXPECT_EQ(Artwork->Width, 4 * Scale);
			EXPECT_EQ(Icon->GetCachedDesiredSize(), FVector2f(4.f));
			const int Before = Uploads;
			for (int Frame = 0; Frame < 10; ++Frame)
			{
				EXPECT_EQ(A.Update(), Snapshot);
				auto Packet = Mona::FMonaElementBatcher::AddElements(*Snapshot, Size, Size * Scale);
				Cache.Resolve(Packet, Upload);
				EXPECT_EQ(Uploads, Before + 1);
				Held = std::move(Packet);
			}
		}
		Old = Held.ResourceFor(Held.BatchData.Batches.front().Image).Artwork;
		for (auto Invalid : {Load(2, Bytes), Load(1, {}), Load(1, std::span(Bytes).first(90))})
		{
			Icon->SetBrush(Invalid);
			EXPECT_TRUE(A.Update()->empty());
			EXPECT_EQ(Icon->GetAccessibleText(), "Search");
			EXPECT_EQ(Icon->GetCachedDesiredSize(), FVector2f(4.f));
		}
		Bytes[7] = 2;
		Icon->SetBrush(Load(2, Bytes));
		ASSERT_EQ(A.Update()->size(), 1u);
		EXPECT_NE(A.GetSnapshot()->front().Artwork, Old.lock());
	}
	EXPECT_FALSE(Old.expired());
	Held = {};
	EXPECT_TRUE(Old.expired());
}

TEST(FMonaSurfaceTests, RoundedShapesRemainIndependentOfClipResizeAndRetirement)
{
	using namespace Durin;
	const FMonaRect Bounds{{0, 0}, {40, 20}}, Clip{{10, 4}, {28, 16}};
	FMonaWindowElementList Paint;
	FMonaBrush::Rounded(0, 5, 1.5f, 0xff123456).Paint(Paint, Bounds, Clip);
	FMonaBrush::Rounded(0xffabcdef, 99, 99, 0xff222222).Paint(Paint, {{11, 5}, {11.5f, 9}}, Clip);
	FMonaBrush::Rounded(0xff112233, 0).Paint(Paint, Bounds, Clip);
	FMonaBrush::Rounded(0, 3).Paint(Paint, Bounds, Clip);
	FMonaBrush::Rounded(0xffffffff, -1).Paint(Paint, Bounds, Clip);
	FMonaBrush::Rounded(0xffffffff, 2, std::numeric_limits<float>::infinity()).Paint(Paint, Bounds, Clip);
	ASSERT_EQ(Paint.size(), 3u);
	const auto Packet = Mona::FMonaElementBatcher::AddElements(Paint, {40, 20}, {50, 25});
	ASSERT_EQ(Packet.BatchData.Batches.size(), 1u);
	EXPECT_EQ(Packet.BatchData.Batches.front().Scissor, (std::array<int32, 4>{13, 5, 22, 15}));
	EXPECT_EQ(Packet.BatchData.Batches.front().Count, 3u);
	ASSERT_EQ(Packet.BatchData.GetQuads().size(), 3u);
	EXPECT_EQ(Packet.BatchData.GetQuads()[0].HalfExtent, FVector2f(20, 10));
	EXPECT_EQ(Packet.BatchData.GetQuads()[0].Shape, Paint[0].Shape);
	EXPECT_EQ(Packet.BatchData.GetQuads()[1].Shape.Radius, 0.25f);
	EXPECT_EQ(Packet.BatchData.GetQuads()[1].Shape.OutlineWidth, 0.25f);
	EXPECT_TRUE(Packet.BatchData.GetQuads()[2].Shape.IsPlain());
	EXPECT_FALSE(Packet.ResourceFor(Packet.BatchData.Batches.front().Image).Artwork);
	EXPECT_FALSE(Packet.ResourceFor(Packet.BatchData.Batches.front().Image).Texture);
	EXPECT_LT(sizeof(Mona::FMonaQuadInstance), 6u * 24u);

	std::shared_ptr<const FMonaWindowElementList> Held;
	Mona::FMonaSurfaceSubmission InFlight;
	{
		FMonaWidgetRoot Root;
		auto Border = std::make_shared<MBorder>();
		Root.SetSurface({40, 20}, 1.25f);
		ASSERT_TRUE(Root.SetContent(Border));
		FMonaFrameStyle Frame;
		Frame.Background = FMonaBrush::Rounded(0xffabcdef, 8, 1, 0xff000000);
		Border->SetFrameStyle(Frame);
		Held = Root.Update();
		EXPECT_EQ(Root.Update(), Held);
		InFlight = Mona::FMonaElementBatcher::AddElements(*Held, {40, 20}, {50, 25});
		Root.SetSurface({8, 4}, 1.5f);
		auto Small = Mona::FMonaElementBatcher::AddElements(*Root.Update(), {8, 4}, {12, 6});
		ASSERT_EQ(Small.BatchData.GetQuads().size(), 1u);
		EXPECT_EQ(Small.BatchData.GetQuads().front().Shape.Radius, 2);
		Border->ClearFrameStyle();
		EXPECT_TRUE(Root.Update()->front().Shape.IsPlain());
	}
	ASSERT_EQ(Held->size(), 1u);
	EXPECT_EQ(Held->front().Shape.Radius, 8);
	Held.reset();
	ASSERT_EQ(InFlight.BatchData.GetQuads().size(), 1u);
	EXPECT_EQ(InFlight.BatchData.GetQuads().front().Shape.Radius, 8);
}

TEST(FMonaSurfaceTests, FrozenViewportMatchesIndependentFullRebuild)
{
	using namespace Durin;
	for (const float Scale : {1.f, 1.25f, 1.5f, 2.f})
	{
		const FVector2f Size{40, 20};
		auto Replay = [&](bool Force) {
			FMonaWidgetRoot Root;
			auto Source = std::make_shared<FTestDisplaySource>();
			Source->Texture = new FTestTexture();
			Source->Receipt = std::make_shared<FViewportOutputReceipt>();
			Source->Receipt->RecordProduced(7);
			auto Widget = std::make_shared<MViewport>();
			Widget->SetDisplaySource(Source);
			Root.SetContent(Widget);
			Root.SetSurface(Size, Scale);
			const auto First = Root.Update(0);
			Mona::FMonaElementBatcher Batcher;
			const auto Cold = Batcher.AddCachedElements(First, Size, Size * Scale);
			if (Force) Root.RequestFullRebuild();
			const auto Next = Root.Update(0);
			EXPECT_EQ(Root.Pick(Size * (Scale / 2)), Widget);
			auto Result = Force ? Mona::FMonaElementBatcher::AddElements(*Next, Size, Size * Scale)
				: Batcher.AddCachedElements(Next, Size, Size * Scale);
			EXPECT_EQ(Result.BatchData.GetQuads().size(), Cold.BatchData.GetQuads().size());
			EXPECT_EQ(Source->SubmittedCount, 2u);
			EXPECT_EQ(Source->LastDesiredSize, Size * Scale);
			return Result;
		};
		const auto Actual = Replay(false);
		const auto Full = Replay(true);
		for (const auto* Result : {&Actual, &Full})
		{
			ASSERT_EQ(Result->PaintItems, 1u);
			ASSERT_EQ(Result->BatchData.GetQuads().size(), 1u);
			ASSERT_EQ(Result->BatchData.Batches.size(), 1u);
			const auto& Batch = Result->BatchData.Batches.front();
			EXPECT_EQ(Batch.Scissor, (Mona::FMonaScissorRect{0, 0, int32(40 * Scale), int32(20 * Scale)}));
			EXPECT_EQ(Batch.Image, 0u);
			ASSERT_TRUE(Result->ReceiptFor(Batch));
			EXPECT_EQ(Result->ReceiptFor(Batch)->GetProduced(), 7u);
		}
		EXPECT_EQ(Actual.BatchData.GetQuads().front().Position, Full.BatchData.GetQuads().front().Position);
		EXPECT_EQ(Actual.BatchData.GetQuads().front().UV, Full.BatchData.GetQuads().front().UV);
		EXPECT_NE(Actual.ReceiptFor(Actual.BatchData.Batches.front()), Full.ReceiptFor(Full.BatchData.Batches.front()));
		EXPECT_NE(Actual.Resources.front().Texture, Full.Resources.front().Texture);
	}
}

TEST(FMonaSurfaceTests, ReviewSeparatesClipAndTextureSplitsFromOverlappingReceiptChanges)
{
	using namespace Durin;
	auto Source = std::make_shared<FTestDisplaySource>();
	Source->Texture = new FTestTexture();
	const FMonaRect Bounds{{0, 0}, {40, 20}};
	FMonaDrawElement Plain{Bounds, Bounds, 0xffffffff};
	auto Inset = Plain;
	Inset.Clip.Min.x = 1;
	auto Image = Inset;
	Image.Image = Source;
	Source->Receipt = std::make_shared<FViewportOutputReceipt>();
	auto Other = std::make_shared<FTestDisplaySource>();
	Other->Texture = Source->Texture;
	Other->Receipt = std::make_shared<FViewportOutputReceipt>();
	auto Barrier = Image;
	Barrier.Image = Other;
	auto Packet = Mona::FMonaElementBatcher::AddElements({Plain, Inset, Image, Image, Barrier, Plain}, {40, 20}, {40, 20});
	ASSERT_EQ(Packet.BatchData.Batches.size(), 5u);
	ASSERT_EQ(Packet.Resources.size(), 1u);
	EXPECT_EQ(Packet.BatchData.Batches[2].Image, Packet.BatchData.Batches[3].Image);
	EXPECT_EQ(Packet.BatchData.Batches[2].Count, 2u);
	EXPECT_EQ(Packet.ReceiptFor(Packet.BatchData.Batches[2]), Source->Receipt);
	EXPECT_EQ(Packet.ReceiptFor(Packet.BatchData.Batches[3]), Other->Receipt);
	EXPECT_EQ(Source->SubmittedCount, 2u);
	EXPECT_EQ(Other->SubmittedCount, 1u);
	const auto Stats = Mona::Review::MeasureBatches(Packet, {{Source->Texture}});
	EXPECT_EQ(Stats.ScissorRuns, 3u);
	EXPECT_EQ(Stats.ClipOnly, 1u);
	EXPECT_EQ(Stats.TextureOnly, 1u);
	EXPECT_EQ(Stats.Both, 1u);
	EXPECT_EQ(Stats.Neither, 1u);
	EXPECT_EQ(Stats.ReceiptChanges, 3u);
	EXPECT_EQ(Stats.ReceiptBatches, 2u);
}

TEST(FMonaSurfaceTests, ArtworkAtlasDilatesEdgesRemapsSubrectsAndKeepsPublishedPagesImmutable)
{
	using namespace Durin;
	const FVector2f Size{32, 32};
	const FMonaRect Rect{{}, Size};
	const std::array<uint8, 16> Pixels{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
	FMonaDrawElement A{.Bounds = Rect, .Clip = Rect, .Color = 0xffffffff,
		.UV = {{.25f, .5f}, {1, 1}}, .Artwork = FMonaImageData::Create(2, 2, Pixels)};
	auto B = A;
	B.Artwork = FMonaImageData::Create(2, 2, Pixels);
	Mona::FArtworkAtlas Atlas;
	auto Build = [&](const FMonaWindowElementList& Paint) { return Mona::FMonaElementBatcher::AddElements(Paint, Size, Size, &Atlas); };
	auto Packet = Build({A, B, A});
	ASSERT_EQ(Packet.BatchData.Batches.size(), 1u);
	ASSERT_EQ(Packet.Resources.size(), 1u);
	const auto& Page = Packet.Resources.front().Artwork;
	ASSERT_TRUE(Page);
	ASSERT_EQ(Page->Width, Mona::FArtworkAtlas::Side);
	for (uint32 Y = 0; Y < 4; ++Y)
		for (uint32 X = 0; X < 4; ++X)
			for (uint32 C = 0; C < 4; ++C)
				EXPECT_EQ(Page->Pixels[(Y * Page->Width + X) * 4 + C], Pixels[((Y / 2) * 2 + X / 2) * 4 + C]);
	const auto& UV = Packet.BatchData.GetQuads().front().UV;
	EXPECT_EQ(UV.Min, FVector2f(1.5f, 2) / float(Page->Width));
	EXPECT_EQ(UV.Max, FVector2f(3, 3) / float(Page->Width));
	EXPECT_EQ(UV, Packet.BatchData.GetQuads().back().UV);
	EXPECT_NE(UV, Packet.BatchData.GetQuads()[1].UV);
	auto Repeat = Build({B, A});
	EXPECT_EQ(Repeat.Resources.front().Artwork, Page);
	EXPECT_EQ(Repeat.BatchData.GetQuads().back().UV, UV);
	auto Tiled = B;
	Tiled.UV.Max.x = 2;
	auto Large = B;
	Large.Artwork = FMonaImageData::Create(33, 1, std::array<uint8, 132>{});
	auto Fallback = Build({A, B, Tiled, Large});
	ASSERT_EQ(Fallback.BatchData.Batches.size(), 3u);
	EXPECT_EQ(Fallback.ResourceFor(Fallback.BatchData.Batches[1].Image).Artwork, B.Artwork);
	EXPECT_EQ(Fallback.BatchData.GetQuads()[2].UV, Tiled.UV);
	EXPECT_EQ(Fallback.ResourceFor(Fallback.BatchData.Batches[2].Image).Artwork, Large.Artwork);
	Build({});
	EXPECT_EQ(Build({B}).Resources.front().Artwork, B.Artwork);
	EXPECT_NE(Build({B, A}).Resources.front().Artwork, Page);
	EXPECT_EQ(Page->Pixels[0], 1);
}

TEST(FMonaSurfaceTests, AtlasBoundsResidencyAcrossOverflowWindowsDpiAndStyleChanges)
{
	using namespace Durin;
	using FAtlas = Mona::FArtworkAtlas;
	const FVector2f Size{64, 64};
	const FMonaRect Rect{{}, Size};
	std::weak_ptr<const FMonaImageData> Retired;
	for (int Window = 0; Window < 3; ++Window)
	{
		FAtlas Atlas;
		Mona::FSurfaceImageCache Cache;
		int Uploads = 0;
		auto Upload = [&](const FMonaImageData&) -> FTextureRHIRef { ++Uploads; return new FTestTexture(); };
		for (uint32 Side : {16u, 20u, 24u, 32u, 16u})
		{
			FMonaWindowElementList Paint;
			for (uint8 I = 0; I < 51; ++I)
				Paint.push_back({.Bounds = Rect, .Clip = Rect, .Color = 0xffffffff,
					.Artwork = FMonaImageData::Create(Side, Side, std::vector<uint8>(Side * Side * 4, I))});
			auto Packet = Mona::FMonaElementBatcher::AddElements(Paint, Size, Size, &Atlas);
			Cache.Resolve(Packet, Upload);
			EXPECT_TRUE(Retired.expired());
			ASSERT_EQ(Packet.Resources.size(), 3u);
			ASSERT_EQ(Packet.BatchData.Batches.size(), 3u);
			EXPECT_EQ(Packet.BatchData.Batches.front().Count, 25u);
			EXPECT_EQ(Packet.BatchData.Batches[1].Count, 25u);
			EXPECT_EQ(Packet.Resources.back().Artwork, Paint.back().Artwork);
			EXPECT_EQ(Cache.GetPixelBytes(), FAtlas::MaxPages * FAtlas::Side * FAtlas::Side * 4 + Side * Side * 4);
			const int Before = Uploads;
			auto Repeat = Mona::FMonaElementBatcher::AddElements(Paint, Size, Size, &Atlas);
			Cache.Resolve(Repeat, Upload);
			EXPECT_EQ(Uploads, Before);
			Retired = Packet.Resources.front().Artwork;
		}
	}
	EXPECT_TRUE(Retired.expired());
}

TEST(FMonaSurfaceTests, ResourceTableReusesNonAdjacentPagesAndRetriesFailedArtworkOncePerPacket)
{
	using namespace Durin;
	const FMonaRect Rect{{}, {16, 16}};
	const std::array<uint8, 4> Pixel{1, 2, 3, 4};
	FMonaDrawElement Icon{.Bounds = Rect, .Clip = Rect, .Color = 0xffffffff, .Artwork = FMonaImageData::Create(1, 1, Pixel)};
	auto Label = [&] {
		auto Run = std::make_shared<FMonaTextLayout>();
		Run->Mask = std::make_shared<FMonaTextMask>();
		return FMonaDrawElement{.Bounds = Rect, .Clip = Rect, .Color = 0xffffffff, .Text = Run};
	};
	const auto A = Label(), B = Label();
	auto Packet = Mona::FMonaElementBatcher::AddElements({A, Icon, A, B, Icon, A}, {16, 16}, {16, 16});
	ASSERT_EQ(Packet.Resources.size(), 3u);
	ASSERT_EQ(Packet.BatchData.Batches.size(), 3u);
	EXPECT_EQ(Packet.BatchData.Batches[0].Count, 3u);
	EXPECT_EQ(Packet.BatchData.Batches[0].Image, Packet.BatchData.Batches[1].Image);
	EXPECT_EQ(Packet.BatchData.Batches[0].Mask, Packet.BatchData.Batches[2].Mask);
	EXPECT_NE(Packet.BatchData.Batches[0].Mask, Packet.BatchData.Batches[1].Mask);
	Mona::FSurfaceImageCache Cache;
	int Attempts = 0;
	auto Upload = [&](const FMonaImageData&) -> FTextureRHIRef {
		if (++Attempts == 1) return {};
		return new FTestTexture();
	};
	auto Resolved = Cache.Resolve(Packet, Upload);
	EXPECT_EQ(Attempts, 1);
	EXPECT_FALSE(Resolved.Textures[Packet.BatchData.Batches[1].Image]);
	EXPECT_FALSE(Resolved.Textures[Packet.BatchData.Batches[0].Image]);
	Resolved = Cache.Resolve(Packet, Upload);
	EXPECT_EQ(Attempts, 2);
	EXPECT_TRUE(Resolved.Textures[Packet.BatchData.Batches[0].Image]);
}

TEST(FMonaSurfaceTests, PixelEquivalentClipsMergeOnlyContiguousOrderedInstances)
{
	using namespace Durin;
	const FMonaRect Bounds{{}, {32, 32}};
	const std::array<uint8, 4> White{255, 255, 255, 255};
	auto Image = FMonaImageData::Create(1, 1, White);
	FMonaDrawElement A{.Bounds = Bounds, .Clip = Bounds, .Color = 0x800000ff, .Artwork = Image};
	FMonaDrawElement B{.Bounds = Bounds, .Clip = Bounds, .Color = 0x8000ff00, .Artwork = FMonaImageData::Create(1, 1, White)};
	auto Rounded = A;
	Rounded.Clip = {{-1, .1f}, {31.9f, 33}};
	Rounded.Color = 0x80ff0000;
	auto Empty = B;
	Empty.Clip.Max.x = .1f;
	auto Nested = A;
	Nested.Clip = {{4, 4}, {20, 20}};
	const auto Packet = Mona::FMonaElementBatcher::AddElements({A, Empty, Rounded, B, A, Nested, A}, {32, 32}, {40, 40});
	ASSERT_EQ(Packet.Resources.size(), 2u);
	ASSERT_EQ(Packet.BatchData.Batches.size(), 5u);
	ASSERT_EQ(Packet.BatchData.GetQuads().size(), 6u);
	EXPECT_EQ(Packet.BatchData.Batches[0].Count, 2u);
	EXPECT_EQ(Packet.BatchData.Batches[3].Scissor, (std::array<int32, 4>{5, 5, 20, 20}));
	uint32 First = 0;
	for (const auto& Batch : Packet.BatchData.Batches)
	{
		EXPECT_EQ(Batch.First, First);
		EXPECT_EQ(Packet.ResourceFor(Batch.Image).Artwork, First == 2 ? B.Artwork : Image);
		First += Batch.Count;
	}
	EXPECT_EQ(First, Packet.BatchData.GetQuads().size());
	EXPECT_EQ(Packet.BatchData.GetQuads()[1].Color, Rounded.Color);
	EXPECT_EQ(Packet.BatchData.GetQuads()[2].Color, B.Color);
	EXPECT_EQ(Packet.BatchData.GetQuads()[3].Color, A.Color);
}

TEST(FMonaSurfaceTests, BatchesAdjacentQuadsWithoutLosingClipOrStacking)
{
	using namespace Durin;
	const FMonaRect Bounds{{0, 0}, {100, 50}};
	FMonaDrawElement Box{Bounds, Bounds, 0xffeebb11};
	FMonaDrawElement Inset{Bounds, {{2, 4}, {82, 44}}, 0x80665544};
	const auto Packet = Mona::FMonaElementBatcher::AddElements({Box, Box, Inset, Box}, {100, 50}, {125, 100});
	ASSERT_EQ(Packet.BatchData.Batches.size(), 3u);
	EXPECT_EQ(Packet.BatchData.Batches[0].Count, 2u);
	EXPECT_EQ(Packet.BatchData.Batches[1].First, 2u);
	EXPECT_EQ(Packet.BatchData.Batches[1].Scissor, (std::array<int32, 4>{3, 8, 100, 80}));
	EXPECT_EQ(Packet.BatchData.Batches[2].First, 3u);
	ASSERT_EQ(Packet.BatchData.GetQuads().size(), 4u);
	EXPECT_EQ(Packet.BatchData.GetQuads()[0].Position.Min, FVector2f(-1, -1));
	EXPECT_EQ(Packet.BatchData.GetQuads()[0].Position.Max, FVector2f(1, 1));
	EXPECT_EQ(Packet.BatchData.GetQuads()[2].Color, Inset.Color);
	EXPECT_EQ(Packet.BatchData.GetQuads()[2].UV.Min, FVector2f(0, 0));
	EXPECT_EQ(Packet.BatchData.GetQuads()[2].UV.Max, FVector2f(1, 1));
	EXPECT_TRUE(Mona::FMonaElementBatcher::AddElements({Box}, {100, 50}, {}).BatchData.Batches.empty());
}

TEST(FMonaSurfaceTests, SparseWidgetPhasesRepairOffsetsAndBatchBoundariesAcrossSkippedFrames)
{
	using namespace Durin;
	struct MFrame final : MPanel
	{
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			Out.push_back({Bounds, Clip, 0x80000011});
		}
		auto OnPaintAfterChildren(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			EXPECT_TRUE(Out.empty());
			Out.push_back({Bounds, Clip, 0x80000044});
		}
	};
	struct MOverflow final : MLeafWidget
	{
		bool Visible = false;
		auto Toggle() -> void
		{
			Visible = !Visible;
			Invalidate(EMonaInvalidateWidgetReason::Paint);
		}
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			if (!Visible) return;
			Bounds.Max.x += 5;
			Clip.Max.y -= 2;
			Out.push_back({Bounds, Clip, 0x80000022});
		}
	};
	const FVector2f Logical{80, 40};
	const auto Pixels = Logical * 1.25f;
	auto Frame = std::make_shared<MFrame>();
	auto Overlay = std::make_shared<MOverlay>();
	auto Changing = std::make_shared<MOverflow>();
	auto Sibling = std::make_shared<MBox>(Logical, 0x80000033);
	ASSERT_TRUE(Overlay->AddChild(Changing, 0, {.Padding = {0, 0, 10, 0}}));
	ASSERT_TRUE(Overlay->AddChild(Sibling, 1, {.Padding = {0, 0, 10, 0}}));
	ASSERT_TRUE(Frame->AddChild(Overlay));
	FMonaWidgetRoot Root;
	Root.SetSurface(Logical, 1.25f);
	Root.SetContent(Frame);
	Mona::FMonaElementBatcher Batcher;
	auto Submit = [&] { return Batcher.AddCachedElements(Root.Update(), Logical, Pixels, &Root); };
	const auto Initial = Submit();
	ASSERT_EQ(Initial.BatchData.Batches.size(), 1u);
	const auto Old = Root.GetSnapshot();
	Changing->Toggle();
	const auto Split = Submit();
	ASSERT_EQ(Split.BatchData.Batches.size(), 3u);
	const auto& Quads = Split.BatchData.GetQuads();
	ASSERT_EQ(Quads.size(), 4u);
	EXPECT_EQ(Quads[0].Color, 0x80000011u);
	EXPECT_EQ(Quads[1].Color, 0x80000022u);
	EXPECT_EQ(Quads[2].Color, 0x80000033u);
	EXPECT_EQ(Quads[3].Color, 0x80000044u);
	EXPECT_EQ(Root.GetSnapshot()->at(1).Bounds.Max.x, 75.f);
	EXPECT_EQ(Root.Pick({72 * 1.25f, 5}), Overlay);
	Changing->Toggle();
	Root.Update();
	Changing->Toggle();
	const auto Restored = Submit();
	EXPECT_EQ(Restored.BatchData.GetQuads().size(), Split.BatchData.GetQuads().size());
	Changing->Toggle();
	const auto Merged = Submit();
	ASSERT_EQ(Merged.BatchData.Batches.size(), 1u);
	EXPECT_EQ(Merged.BatchData.Batches.front().Count, 3u);
	EXPECT_EQ(Merged.BatchData.GetQuads().back().Color, 0x80000044u);
	EXPECT_EQ(Old->size(), 3u);
}

TEST(FMonaSurfaceTests, WidgetRangesSurviveMultipleEditsSkippedPublicationsAndChangingElementCounts)
{
	using namespace Durin;
	struct MStrip final : MLeafWidget
	{
		uint32 Count = 1;
		auto SetCount(uint32 Value) -> void { Count = Value; Invalidate(EMonaInvalidateWidgetReason::Paint); }
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			for (uint32 I = 0; I < Count; ++I) Out.push_back({Bounds, Clip, 0xff000010 + I});
		}
	};
	const FVector2f Size{100, 50};
	auto Stack = std::make_shared<MOverlay>();
	auto Strip = std::make_shared<MStrip>();
	auto Middle = std::make_shared<MBox>(Size, 0xff000020);
	auto Last = std::make_shared<MBox>(Size, 0xff000030);
	ASSERT_TRUE(Stack->AddChild(Strip, 0));
	ASSERT_TRUE(Stack->AddChild(Middle, 1));
	ASSERT_TRUE(Stack->AddChild(Last, 2));
	FMonaWidgetRoot Root;
	Root.SetSurface(Size, 1);
	Root.SetContent(Stack);
	Mona::FMonaElementBatcher Batcher;
	auto Submit = [&] { return Batcher.AddCachedElements(Root.Update(0), Size, Size, &Root); };
	const auto First = Submit();
	ASSERT_EQ(First.BatchData.GetQuads().size(), 3u);
	Strip->SetCount(3);
	Last->SetColor(0xff000031);
	const auto Next = Submit();
	ASSERT_EQ(Next.BatchData.GetQuads().size(), 5u);
	EXPECT_EQ(Next.BatchData.GetQuads()[3].Color, 0xff000020);
	EXPECT_EQ(Next.BatchData.GetQuads()[4].Color, 0xff000031);
	EXPECT_EQ(First.BatchData.GetQuads().back().Color, 0xff000030);
	Middle->SetColor(0xff000021);
	Root.Update(0);
	Strip->SetCount(0);
	const auto Reduced = Submit();
	ASSERT_EQ(Reduced.BatchData.GetQuads().size(), 2u);
	EXPECT_EQ(Reduced.BatchData.GetQuads().front().Color, 0xff000021);
	EXPECT_EQ(Reduced.BatchData.GetQuads().back().Color, 0xff000031);
	ASSERT_EQ(Reduced.BatchData.Batches.size(), 1u);
	EXPECT_EQ(Reduced.BatchData.Batches.front().Count, 2u);
	const auto Scaled = Batcher.AddCachedElements(Root.GetSnapshot(), Size, Size * 2.f, &Root);
	const auto Reference = Mona::FMonaElementBatcher::AddElements(*Root.GetSnapshot(), Size, Size * 2.f);
	ASSERT_EQ(Scaled.BatchData.GetQuads().size(), 2u);
	ASSERT_EQ(Reference.BatchData.GetQuads().size(), 2u);
	EXPECT_EQ(Scaled.BatchData.GetQuads().front().Position, Reference.BatchData.GetQuads().front().Position);
	Root.RequestFullRebuild();
	const auto Full = Submit();
	ASSERT_EQ(Full.BatchData.GetQuads().size(), 2u);
	EXPECT_EQ(Full.BatchData.GetQuads().back().Color, Reduced.BatchData.GetQuads().back().Color);
}

TEST(FMonaSurfaceTests, DisabledStateOnlyAffectsDescendants)
{
	using namespace Durin;
	struct MIndicator final : MLeafWidget
	{
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			Out.push_back({Bounds, Clip, IsEffectivelyEnabled() ? 0xffffffffu : 0xff000000u});
		}
	};
	auto Group = std::make_shared<MOverlay>();
	auto Stack = std::make_shared<MOverlay>();
	ASSERT_TRUE(Group->AddChild(std::make_shared<MIndicator>(), 0));
	ASSERT_TRUE(Group->AddChild(std::make_shared<MIndicator>(), 1));
	ASSERT_TRUE(Stack->AddChild(Group, 0));
	ASSERT_TRUE(Stack->AddChild(std::make_shared<MIndicator>(), 1));
	FMonaWidgetRoot Root;
	const FVector2f Size{40, 20};
	Root.SetSurface(Size, 1);
	Root.SetContent(Stack);
	Mona::FMonaElementBatcher Batcher;
	auto Submit = [&] { return Batcher.AddCachedElements(Root.Update(0), Size, Size, &Root); };
	ASSERT_EQ(Submit().BatchData.GetQuads().size(), 3u);
	Group->SetEnabled(false);
	const auto Dimmed = Submit();
	ASSERT_EQ(Dimmed.BatchData.GetQuads().size(), 3u);
	EXPECT_EQ(Dimmed.BatchData.GetQuads()[0].Color, 0xff000000u);
	EXPECT_EQ(Dimmed.BatchData.GetQuads()[1].Color, 0xff000000u);
	EXPECT_EQ(Dimmed.BatchData.GetQuads()[2].Color, 0xffffffffu);
}

TEST(FMonaSurfaceTests, UnchangedWidgetFollowsArtworkPromotionToAnAtlas)
{
	using namespace Durin;
	struct MIcon final : MLeafWidget
	{
		std::shared_ptr<const FMonaImageData> Image;
		auto Show(uint8 Color) -> void
		{
			Image = FMonaImageData::Create(1, 1, std::array<uint8, 4>{Color, 0, 0, 255});
			Invalidate(EMonaInvalidateWidgetReason::Paint);
		}
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			if (Image) Out.push_back({.Bounds = Bounds, .Clip = Clip, .Color = 0xffffffff, .Artwork = Image});
		}
	};
	const FVector2f Size{40, 20};
	auto Stack = std::make_shared<MOverlay>();
	auto A = std::make_shared<MIcon>(), B = std::make_shared<MIcon>();
	A->Show(10);
	ASSERT_TRUE(Stack->AddChild(A, 0));
	ASSERT_TRUE(Stack->AddChild(B, 1));
	FMonaWidgetRoot Root;
	Root.SetSurface(Size, 1);
	Root.SetContent(Stack);
	Mona::FMonaElementBatcher Batcher;
	auto Submit = [&] { return Batcher.AddCachedElements(Root.Update(0), Size, Size, &Root); };
	const auto Single = Submit();
	ASSERT_EQ(Single.Resources.size(), 1u);
	EXPECT_EQ(Single.Resources.front().Artwork, A->Image);
	B->Show(20);
	const auto Pair = Submit();
	ASSERT_EQ(Pair.Resources.size(), 1u);
	EXPECT_NE(Pair.Resources.front().Artwork, A->Image);
	Mona::FArtworkAtlas Atlas;
	const auto Full = Mona::FMonaElementBatcher::AddElements(*Root.GetSnapshot(), Size, Size, &Atlas);
	ASSERT_EQ(Pair.BatchData.GetQuads().size(), 2u);
	EXPECT_EQ(Pair.BatchData.GetQuads()[0].UV, Full.BatchData.GetQuads()[0].UV);
	EXPECT_EQ(Pair.BatchData.GetQuads()[1].UV, Full.BatchData.GetQuads()[1].UV);
}

TEST(FMonaSurfaceTests, CachedRangesRebindSharedTexturesAndCompactMissingProducersInOrder)
{
	using namespace Durin;
	const FVector2f Size{40, 20};
	const FMonaRect Rect{{}, Size};
	auto A = std::make_shared<FTestDisplaySource>();
	auto B = std::make_shared<FTestDisplaySource>();
	A->Texture = new FTestTexture();
	B->Texture = A->Texture;
	A->Receipt = B->Receipt = std::make_shared<FViewportOutputReceipt>();
	const FMonaDrawElement Solid{Rect, Rect, 0xffffffff};
	auto Icon = [&](uint8 Color) {
		return FMonaDrawElement{.Bounds = Rect, .Clip = Rect, .Color = 0xffffffff,
			.Artwork = FMonaImageData::Create(1, 1, std::array<uint8, 4>{Color, 0, 0, 255})};
	};
	const auto Left = Icon(1), Right = Icon(2);
	auto Images = std::make_shared<const FMonaWindowElementList>(FMonaWindowElementList{
		{Rect, Rect, 0xffffffff, A}, {Rect, Rect, 0xffffffff, B}});
	Mona::FMonaElementBatcher Batcher;
	auto Submit = [&] { return Batcher.AddCachedElements(Images, Size, Size); };
	const auto Shared = Submit();
	ASSERT_EQ(Shared.BatchData.Batches.size(), 1u);
	EXPECT_EQ(Shared.BatchData.Batches.front().Count, 2u);
	B->Receipt = std::make_shared<FViewportOutputReceipt>();
	const auto Split = Submit();
	ASSERT_EQ(Split.BatchData.Batches.size(), 2u);
	EXPECT_EQ(Split.Resources.size(), 1u);
	EXPECT_EQ(Split.Receipts.size(), 2u);
	B->Texture = new FTestTexture();
	const auto Changed = Submit();
	EXPECT_EQ(Changed.Resources.size(), 2u);
	EXPECT_EQ(A->SubmittedCount, 3u);
	EXPECT_EQ(B->SubmittedCount, 3u);
	// Tiled UVs require standalone images, keeping the two image slots incompatible.
	auto First = Left, Last = Right;
	First.UV.Max.x = Last.UV.Max.x = 2;
	Images = std::make_shared<const FMonaWindowElementList>(FMonaWindowElementList{
		First, Images->front(), Images->back(), Solid, Last});
	const auto Live = Submit();
	ASSERT_EQ(Live.Resources.size(), 4u);
	EXPECT_EQ(Live.Resources[1].Texture, A->Texture);
	EXPECT_EQ(Live.Resources[2].Texture, B->Texture);
	A->Texture = nullptr;
	B.reset();
	const auto Absent = Submit();
	EXPECT_TRUE(Absent.Receipts.empty());
	ASSERT_EQ(Absent.BatchData.GetQuads().size(), 3u);
	ASSERT_EQ(Absent.BatchData.Batches.size(), 2u);
	EXPECT_EQ(Absent.BatchData.Batches.front().Count, 2u);
	EXPECT_EQ(Absent.BatchData.Batches.back().First, 2u);
	EXPECT_EQ(Absent.BatchData.Batches.back().Image, 1u);
	A->Texture = new FTestTexture();
	const auto Restored = Submit();
	EXPECT_EQ(Restored.BatchData.GetQuads().size(), 4u);
	EXPECT_EQ(A->SubmittedCount, 5u);
	EXPECT_EQ(Live.BatchData.GetQuads().size(), 5u);
}

TEST(FMonaSurfaceTests, FontReplacementInvalidatesGeometryAtConstantExtent)
{
	using namespace Durin;
	const FVector2f Size{320, 64};
	FMonaWidgetRoot Root;
	FMonaLabelStyle Style;
	Style.Text.FontSize = 12;
	auto Label = std::make_shared<MLabel>("Camera", Style);
	ASSERT_TRUE(Root.SetContent(Label));
	ASSERT_TRUE(Root.SetSurface(Size, 1));
	Mona::FMonaElementBatcher Batcher;
	auto Submit = [&] { return Batcher.AddCachedElements(Root.Update(0), Size, Size); };
	const auto Small = Submit();
	ASSERT_FALSE(Small.BatchData.GetQuads().empty());
	Style.Text.FontSize = 24;
	Label->SetStyle(Style);
	const auto Large = Submit();
	ASSERT_FALSE(Large.BatchData.GetQuads().empty());
	EXPECT_NE(Small.BatchData.GetQuads().front().Position, Large.BatchData.GetQuads().front().Position);
	const auto Hit = Submit();
	Root.RequestFullRebuild();
	const auto Full = Mona::FMonaElementBatcher::AddElements(*Root.Update(0), Size, Size);
	ASSERT_EQ(Hit.BatchData.GetQuads().size(), Full.BatchData.GetQuads().size());
	ASSERT_FALSE(Hit.BatchData.GetQuads().empty());
	EXPECT_EQ(Hit.BatchData.GetQuads().front().Position, Full.BatchData.GetQuads().front().Position);
	EXPECT_EQ(Hit.Resources.at(0).Text->Pixels, Full.Resources.at(0).Text->Pixels);
}

TEST(FMonaSurfaceTests, CachedGeometryFollowsPublicationExtentAtlasEvictionAndSurfaceLifetime)
{
	using namespace Durin;
	Mona::FMonaElementBatcher Batcher;
	const FVector2f Size{40, 20};
	const FMonaRect Rect{{}, Size};
	auto Make = [&](uint8 Value) {
		FMonaWindowElementList Paint;
		for (uint8 I = 0; I < 2; ++I)
			Paint.push_back({.Bounds = Rect, .Clip = Rect, .Color = 0xffffffff,
				.Artwork = FMonaImageData::Create(1, 1, std::array<uint8, 4>{Value, I, 0, 255})});
		return std::make_shared<const FMonaWindowElementList>(std::move(Paint));
	};
	auto List = Make(1);
	auto First = Batcher.AddCachedElements(List, Size, Size);
	std::weak_ptr<const FMonaImageData> OldPage = First.Resources.at(0).Artwork;
	std::weak_ptr<const std::vector<Mona::FMonaQuadInstance>> OldInstances = First.BatchData.Instances;
	auto Check = [&](FVector2f Logical, FVector2f Pixels) {
		const auto Cold = Batcher.AddCachedElements(List, Logical, Pixels);
		const auto Warm = Batcher.AddCachedElements(List, Logical, Pixels);
		EXPECT_EQ(Warm.BatchData.GetQuads().size(), Cold.BatchData.GetQuads().size());
		Mona::FArtworkAtlas Atlas;
		const auto Full = Mona::FMonaElementBatcher::AddElements(*List, Logical, Pixels, &Atlas);
		ASSERT_EQ(Warm.BatchData.Batches.size(), 1u);
		EXPECT_EQ(Warm.BatchData.Batches.front().Scissor, Full.BatchData.Batches.front().Scissor);
		EXPECT_EQ(Warm.BatchData.GetQuads().front().Position, Full.BatchData.GetQuads().front().Position);
		EXPECT_EQ(Warm.BatchData.GetQuads().back().UV, Full.BatchData.GetQuads().back().UV);
		EXPECT_EQ(Warm.Resources.at(0).Artwork->Pixels, Full.Resources.at(0).Artwork->Pixels);
	};
	Check(Size, Size * 1.25f);
	Check(Size * 2.f, Size * 1.25f);
	List = Make(2);
	Check(Size * 2.f, Size * 1.25f);
	Batcher = {};
	EXPECT_FALSE(OldPage.expired());
	EXPECT_FALSE(OldInstances.expired());
	First = {};
	EXPECT_TRUE(OldPage.expired());
	EXPECT_TRUE(OldInstances.expired());
	Check(Size * 2.f, Size * 1.25f);
}

TEST(FMonaSurfaceTests, InFlightSubmissionKeepsItsOwnGenerationAfterProducerReplacement)
{
	using namespace Durin;
	auto Source = std::make_shared<FTestDisplaySource>();
	Source->Texture = new FTestTexture();
	const FVector2f Size{32, 16};
	const FMonaRect Bounds{{}, Size};
	const FMonaWindowElementList Elements{{Bounds, Bounds, 0xffffffff, Source}};
	auto Prepare = [&] {
		Source->Receipt = std::make_shared<FViewportOutputReceipt>();
		return Mona::FMonaElementBatcher::AddElements(Elements, Size, Size);
	};
	const auto Old = Prepare();
	const auto New = Prepare();
	Source.reset();
	ASSERT_EQ(Old.Receipts.size(), 1u);
	ASSERT_EQ(New.Receipts.size(), 1u);
	ASSERT_EQ(Old.Resources.size(), 1u);
	ASSERT_EQ(New.Resources.size(), 1u);
	EXPECT_EQ(Old.Resources.front().Texture, New.Resources.front().Texture);
	EXPECT_NE(Old.Receipts.front(), New.Receipts.front());
	auto Target = FViewportRHIRef(new FTestPresentationViewport());
	New.Receipts.front()->RecordProduced(9);
	New.Receipts.front()->RecordPresented(9, Target);
	Old.Receipts.front()->RecordProduced(7);
	Old.Receipts.front()->RecordPresented(7, Target);
	EXPECT_TRUE(New.Receipts.front()->IsPresented(9, Target.GetReference()));
	EXPECT_FALSE(New.Receipts.front()->IsPresented(7, Target.GetReference()));
	EXPECT_TRUE(Old.Receipts.front()->IsPresented(7, Target.GetReference()));
	EXPECT_TRUE(Mona::FMonaElementBatcher::AddElements(Elements, Size, Size).BatchData.Batches.empty());
}

TEST(FMonaSurfaceTests, CachedImageRenewsDemandAndRetainsOnlySubmittedTextures)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	auto Stack = std::make_shared<MVerticalBox>();
	auto View = std::make_shared<MViewport>();
	auto Source = std::make_shared<FTestDisplaySource>();
	View->SetDisplaySource(Source);
	View->SetDesiredSize({80, 60});
	ASSERT_TRUE(Stack->AddChild(View));
	ASSERT_TRUE(Root.SetContent(Stack));
	ASSERT_TRUE(Root.SetSurface({80, 40}, 1));
	auto Paint = Root.Update();
	auto Prepare = [&] {
		const auto Work = Root.GetWakeSchedule(0);
		auto Current = Work.NeedsUpdate() ? Root.Update() : Root.GetSnapshot();
		return Mona::FMonaElementBatcher::AddElements(*Current, {80, 40}, {120, 80});
	};
	EXPECT_TRUE(Prepare().BatchData.Batches.empty());
	EXPECT_EQ(Source->SubmittedCount, 0u);
	Source->Texture = new FTestTexture();
	auto First = Prepare();
	ASSERT_EQ(First.BatchData.Batches.size(), 1u);
	EXPECT_EQ(First.ResourceFor(First.BatchData.Batches[0].Image).Texture, Source->Texture);
	EXPECT_EQ(Source->LastDesiredSize, FVector2f(120, 120));
	EXPECT_EQ(First.BatchData.Batches[0].Scissor, (std::array<int32, 4>{0, 0, 120, 80}));
	for (int Frame = 0; Frame < 120; ++Frame)
	{
		Source->Texture = new FTestTexture();
		EXPECT_TRUE(Root.GetWakeSchedule(0).Has(EMonaWakeReason::Viewport));
		EXPECT_FALSE(Root.GetWakeSchedule(0).NeedsUpdate());
		auto Packet = Prepare();
		ASSERT_EQ(Packet.BatchData.Batches.size(), 1u);
		EXPECT_EQ(Packet.ResourceFor(Packet.BatchData.Batches[0].Image).Texture, Source->Texture);
		EXPECT_NE(First.ResourceFor(First.BatchData.Batches[0].Image).Texture, Source->Texture);
		EXPECT_EQ(Root.GetSnapshot(), Paint);
	}
	EXPECT_EQ(Source->SubmittedCount, 121u);
	auto Clipped = Paint->front();
	Clipped.Clip.Max = Clipped.Clip.Min;
	EXPECT_TRUE(Mona::FMonaElementBatcher::AddElements({Clipped}, {80, 40}, {120, 80}).BatchData.Batches.empty());
	EXPECT_EQ(Source->SubmittedCount, 121u);
	View->SetCollapsed(true);
	EXPECT_TRUE(Prepare().BatchData.Batches.empty());
	EXPECT_EQ(Source->SubmittedCount, 121u);
	View->SetCollapsed(false);
	Source.reset();
	EXPECT_TRUE(Prepare().BatchData.Batches.empty());
}

TEST(FViewportDisplaySourceTests, RebindingAndDensityChangesUseTheCurrentRetainedSource)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	auto View = std::make_shared<MViewport>();
	auto A = std::make_shared<FTestDisplaySource>();
	auto B = std::make_shared<FTestDisplaySource>();
	A->Texture = new FTestTexture();
	B->Texture = new FTestTexture();
	const FVector2f Logical{320, 180};
	View->SetDesiredSize(Logical);
	View->SetDisplaySource(A);
	ASSERT_TRUE(Root.SetSurface(Logical, 1));
	ASSERT_TRUE(Root.SetContent(View));
	auto Prepare = [&](FVector2f Pixels) {
		return Mona::FMonaElementBatcher::AddElements(*Root.Update(), Logical, Pixels);
	};
	auto First = Prepare({640, 360});
	ASSERT_EQ(First.BatchData.Batches.size(), 1u);
	EXPECT_EQ(A->Events, (std::vector<std::string>{"prepare", "get"}));
	EXPECT_EQ(A->LastDesiredSize, FVector2f(640, 360));
	auto Snapshot = Root.GetSnapshot();
	Prepare({480, 360});
	EXPECT_EQ(Root.GetSnapshot(), Snapshot);
	EXPECT_EQ(A->LastDesiredSize, FVector2f(480, 360));
	EXPECT_EQ(A->SubmittedCount, 2u);

	View->SetDisplaySource(B);
	auto Second = Prepare(Logical);
	ASSERT_EQ(Second.BatchData.Batches.size(), 1u);
	EXPECT_EQ(B->LastDesiredSize, Logical);
	EXPECT_EQ(First.ResourceFor(First.BatchData.Batches[0].Image).Texture, A->Texture);
	EXPECT_EQ(Second.ResourceFor(Second.BatchData.Batches[0].Image).Texture, B->Texture);
	EXPECT_EQ(A->SubmittedCount, 2u);
	View->SetDisplaySource({});
	EXPECT_TRUE(Prepare(Logical).BatchData.Batches.empty());
	EXPECT_EQ(B->SubmittedCount, 1u);
	View->SetDisplaySource(A);
	A.reset();
	EXPECT_FALSE(View->GetDisplaySource());
	EXPECT_TRUE(Prepare(Logical).BatchData.Batches.empty());
}

TEST(FViewportDisplaySourceTests, WindowOutputQueryIsReadOnlyAndValidatesWindowGenerationAndReplacement)
{
	using namespace Durin;
	auto Window = std::make_shared<MWindow>();
	MWindow OtherWindow;
	Mona::FMonaRHIRenderer Renderer;
	const Mona::FMonaRenderer& Query = Renderer;
	FViewportOutputReceipt Receipt;
	Receipt.RecordProduced(17);
	EXPECT_FALSE(Query.IsOutputPresented(*Window, Receipt, 17));
	auto Primary = MakeRefCount<FTestPresentationViewport>();
	auto Auxiliary = MakeRefCount<FTestPresentationViewport>();
	auto Replacement = MakeRefCount<FTestPresentationViewport>();
	auto& Resize = Mona::FMonaViewportTestAccess::Register(Renderer, *Window, Primary);
	Renderer.RequestResize(Window, 1280, 720);
	Renderer.SetPresentationPolicyOverride(EViewportPresentationPolicy::Unsynchronized);
	EXPECT_FALSE(Query.IsOutputPresented(*Window, Receipt, 17));
	Receipt.RecordPresented(17, Auxiliary);
	EXPECT_FALSE(Query.IsOutputPresented(*Window, Receipt, 17));
	Receipt.RecordPresented(16, Primary);
	EXPECT_FALSE(Query.IsOutputPresented(*Window, Receipt, 17));
	Receipt.RecordPresented(17, Primary);
	for (int Poll = 0; Poll < 3; ++Poll)
		EXPECT_TRUE(Query.IsOutputPresented(*Window, Receipt, 17));
	EXPECT_TRUE(Resize.PendingExtent.has_value());
	EXPECT_EQ(Resize.SubmittedExtent, FIntPoint(640, 480));
	EXPECT_EQ(Primary->RequestCount, 0u);
	EXPECT_EQ(Primary->GetPresentationSerial(), 0u);
	EXPECT_FALSE(Query.IsOutputPresented(OtherWindow, Receipt, 17));
	EXPECT_FALSE(Query.IsOutputPresented(*Window, Receipt, 0));
	EXPECT_FALSE(Query.IsOutputPresented(*Window, Receipt, 18));
	Renderer.OnWindowDestroyed(Window);
	Mona::FMonaViewportTestAccess::Register(Renderer, *Window, Replacement);
	EXPECT_FALSE(Query.IsOutputPresented(*Window, Receipt, 17));
	Receipt.RecordPresented(17, Replacement);
	EXPECT_TRUE(Query.IsOutputPresented(*Window, Receipt, 17));
	Renderer.OnWindowDestroyed(Window);
	EXPECT_FALSE(Query.IsOutputPresented(*Window, Receipt, 17));
}
