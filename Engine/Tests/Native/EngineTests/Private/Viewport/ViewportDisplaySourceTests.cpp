#include "gtest/gtest.h"

#include "Application/MonaApplication.h"
#include "ApplicationCoreGlobals.h"
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "MonaCoreGlobals.h"
#include "MonaGlobals.h"
#include "MonaUIBackend.h"
#include "MonaTestFixtures.h"
#include "Rendering/MonaRHIRenderer.h"
#include "Rendering/MonaSurface.h"
#include "DynamicRHI.h"
#include "Rendering/ViewportDisplaySource.h"
#include "Widgets/MControls.h"
#include "Widgets/MViewport.h"
#include "Widgets/MWindow.h"
#include "Widgets/MonaWidgetRoot.h"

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
		Root.SetContent(std::make_shared<MLabel>("Display 显示"));
		auto List = Root.Update();
		return List && List->size() == 1 ? List->front().Text : nullptr;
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

TEST(FMonaApplicationLifetimeTests, ChangingLabelsMatchStandaloneMasksAfterTargetReuse)
{
	using namespace Durin;
	ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
	auto Render = [] {
		FMonaWidgetRoot Root;
		Root.SetSurface({1024, 256}, 1);
		auto Label = std::make_shared<MLabel>("X     8.888");
		Root.SetContent(Label);
		std::vector<std::shared_ptr<const FMonaTextMask>> Masks;
		for (const auto& Text : {std::string("X     8.888"), std::string("X     1.111"),
			std::string("位置 Y"), std::string(48, 'W'), std::string("X     0.000")})
		{
			Label->SetText(Text);
			auto List = Root.Update();
			if (List && List->size() == 1 && List->front().Text) Masks.push_back(List->front().Text);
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

TEST(FMonaControls, RecombinedDigitsMatchDirectWriteCoverage)
{
	using namespace Durin;
	ASSERT_FALSE(Mona::FMonaApplication::IsInitialized());
	auto Render = [] {
		FMonaWidgetRoot Root;
		Root.SetSurface({380, 80}, 1);
		std::vector<std::shared_ptr<const FMonaTextMask>> Masks;
		for (const char* Caption : {"X     ", "Y     ", "Z     ", "Field of view     ", ""})
		{
			auto Control = std::make_shared<MNumericDrag>(0., FMonaNumber{.Precision = 3, .Caption = Caption},
				MNumericDrag::FNumericEdit{});
			Root.SetContent(Control);
			// Populate each column, then combine digits never seen together.
			for (int I = 0; I < 130; ++I)
			{
				double Value = ((I * 7919) % 10000) / 1000.;
				if (I < 10) Value = I * 1.111;
				else if (I < 20) Value = (I - 10) + (19 - I) * 0.111;
				Control->SetNumber(I < 110 ? Value : -10 - Value);
				auto List = Root.Update();
				if (List && !List->empty() && List->back().Text) Masks.push_back(List->back().Text);
			}
		}
		return Masks;
	};
	const auto Reference = Render();
	Mona::FMonaApplication::Create();
	const auto Actual = Render();
	Mona::FMonaApplication::Shutdown();
	ASSERT_EQ(Reference.size(), 650u);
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
		auto Row = std::make_shared<MNumericDrag>(0., Format, MNumericDrag::FNumericEdit{});
		FMonaWidgetRoot Root;
		Root.SetSurface({380, 40}, 1);
		ASSERT_TRUE(Root.SetContent(Row));
		auto Paint = Root.Update();
		const bool bBar = Format.Minimum && Format.Maximum && *Format.Maximum > *Format.Minimum;
		ASSERT_EQ(Paint->size(), bBar ? 3u : 2u);
		ASSERT_TRUE(Paint->back().Text);
		EXPECT_TRUE(std::ranges::any_of(Paint->back().Text->Pixels, [](uint32 Pixel) { return Pixel >> 24; }));
	}
}

TEST(FMonaControls, MixedScriptLayoutDrivesPaintAndInvalidation)
{
	using namespace Durin;
	FMonaWidgetRoot Root;
	FMonaStyle Style;
	auto Label = std::make_shared<MLabel>("Display 显示");
	ASSERT_TRUE(Root.SetSurface({500, 100}, 1));
	ASSERT_TRUE(Root.SetContent(Label));
	auto Paint = Root.Update();
	ASSERT_EQ(Paint->size(), 1u);
	auto Mask = Paint->front().Text;
	ASSERT_TRUE(Mask);
	EXPECT_TRUE(std::ranges::any_of(Mask->Pixels, [](uint32 Pixel) { return Pixel >> 24; }));
	EXPECT_LT(Mask->Width, 300u);
	EXPECT_LT(Mask->Height, 80u);
	EXPECT_EQ(Paint->front().Bounds.Max - Paint->front().Bounds.Min, FVector2f(Mask->Width, Mask->Height));
	EXPECT_EQ(Label->GetCachedDesiredSize().x, Mask->Width + 2 * Style.Padding);
	auto Packet = Mona::PrepareSurfacePacket(*Paint, {500, 100}, {750, 150});
	ASSERT_EQ(Packet.Batches.size(), 1u);
	EXPECT_EQ(Packet.Batches.front().Text, Mask);
	Label->SetText("Display 显示");
	Label->SetStyle(Style);
	EXPECT_EQ(Root.Update(), Paint);
	Style.Foreground = 0xffabcdef;
	Label->SetStyle(Style);
	auto Repaint = Root.Update();
	ASSERT_EQ(Repaint->size(), 1u);
	EXPECT_EQ(Repaint->front().Text, Mask);
	EXPECT_EQ(Repaint->front().Color, Style.Foreground);
	Style.FontSize *= 2;
	Label->SetStyle(Style);
	ASSERT_EQ(Root.Update()->size(), 1u);
	EXPECT_GT(Root.GetSnapshot()->front().Text->Height, Mask->Height);
}
#endif

TEST(FMonaControls, NavigatesClippedStackAndActivatesOnce)
{
	using namespace Durin;
	int Clicks = 0;
	auto Stack = std::make_shared<MScrollBox>();
	auto First = std::make_shared<MButton>("First", [&] { ++Clicks; });
	auto Last = std::make_shared<MButton>("Last", [&] { ++Clicks; });
	Stack->AddChild(First);
	Stack->AddChild(std::make_shared<MBox>(FVector2f{20, 100}, 0));
	Stack->AddChild(Last);
	FMonaWidgetRoot Root;
	Root.SetSurface({200, 60}, 1);
	Root.SetContent(Stack);
	EXPECT_TRUE(Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab}));
	EXPECT_EQ(Root.GetFocus(), First);
	Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter});
	Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter, 0, false, true});
	Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab});
	EXPECT_EQ(Root.GetFocus(), Last);
	EXPECT_GT(Stack->GetOffset(), 0);
	EXPECT_EQ(Root.Pick({5, 59}), Last);
	Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Tab, 0, true});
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
	auto Drag = std::make_shared<MNumericDrag>(-1.125, FMonaNumber{.Maximum = 1, .Step = 0.1, .Precision = 1},
		[&](EMonaEdit Phase, double Value) -> std::optional<double> {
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

TEST(FMonaControls, NumericChangesHaveOneTerminalEvent)
{
	using namespace Durin;
	std::vector<EMonaEdit> Events;
	auto Drag = std::make_shared<MNumericDrag>(5, 0, 10, [&](EMonaEdit Phase, int32) { Events.push_back(Phase); });
	FMonaWidgetRoot Root;
	Root.SetSurface({100, 40}, 1);
	Root.SetContent(Drag);
	Root.Dispatch({EMonaInput::Down, {8, 4}});
	Root.Dispatch({EMonaInput::Up, {8, 4}});
	EXPECT_TRUE(Events.empty());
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

TEST(FMonaWindowTests, ImmediateCallbackKeepsStateAndCanClearItself)
{
	auto Window = std::make_shared<Durin::MWindow>();
	auto Content = std::make_shared<Durin::MWidget>();
	int Calls = 0;
	ASSERT_TRUE(Window->SetImmediateDrawCallback([&, Count = 0]() mutable {
		if (++Count == 2) Window->SetImmediateDrawCallback({});
		Calls = Count;
	}));
	Durin::FMonaWidgetRoot Root;
	EXPECT_FALSE(Root.SetContent(Window));
	EXPECT_FALSE(Window->SetContent(Content));
	Window->DrawImmediate();
	Window->DrawImmediate();
	Window->DrawImmediate();
	EXPECT_EQ(Calls, 2);
	ASSERT_TRUE(Window->SetContent(Content));
	EXPECT_FALSE(Window->SetImmediateDrawCallback([] {}));
	EXPECT_EQ(Content->GetParent(), Window);
	ASSERT_TRUE(Window->SetContent(nullptr));
	ASSERT_TRUE(Root.SetContent(Window));
	EXPECT_FALSE(Window->SetImmediateDrawCallback([] {}));
	ASSERT_TRUE(Root.SetContent(nullptr));
	EXPECT_TRUE(Window->SetImmediateDrawCallback([] {}));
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
		auto OnDisplaySubmitted() -> void override { ++SubmittedCount; }
		uint32 SubmittedCount = 0;
		Durin::FVector2f LastDesiredSize = {};
		mutable std::vector<std::string> Events;
	};

	class FTestUIBackend final : public Durin::Mona::IMonaUIBackend
	{
	public:
		auto Initialize() -> void override {}
		auto Shutdown() -> void override {}
		auto NewFrame() -> void override { ++NewFrameCount; }
		auto Render() -> void override { ++RenderCount; }
		auto GetFramebufferScale() const -> Durin::FVector2f override { return FramebufferScale; }

		auto RegisterTexture(const Durin::FTextureRHIRef& Texture) -> void override
		{
			Registered.emplace_back(Texture.GetReference());
		}

		auto UnregisterTexture(const Durin::FTextureRHIRef& Texture) -> void override
		{
			Unregistered.emplace_back(Texture.GetReference());
		}

		auto IsTextureRegistered(const Durin::FRHITexture* Texture) -> bool override
		{
			return std::ranges::find(Registered, Texture) != Registered.end()
				&& std::ranges::find(Unregistered, Texture) == Unregistered.end();
		}

		auto DrawImage(const Durin::FRHITexture* Texture, const Durin::FVector2f& Size) -> bool override
		{
			Drawn.emplace_back(Texture);
			LastDrawSize = Size;
			return bDrawSucceeds;
		}

		std::vector<const Durin::FRHITexture*> Registered;
		std::vector<const Durin::FRHITexture*> Unregistered;
		std::vector<const Durin::FRHITexture*> Drawn;
		Durin::FVector2f LastDrawSize = {};
		Durin::FVector2f FramebufferScale = {1.0f, 1.0f};
		bool bDrawSucceeds = true;
		uint32 NewFrameCount = 0;
		uint32 RenderCount = 0;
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
	struct FNativeWindow final : FTestClientAreaWindow
	{
		auto IsVisible() const -> bool override { return !bMinimized; }
	};
	auto Host = std::make_shared<MWindow>();
	auto NativeHost = std::make_shared<FNativeWindow>();
	Host->SetNativeWindow(NativeHost);
	App.AddWindow(Host, false);
	auto OpenCompanion = [&] {
		auto Window = std::make_shared<MWindow>();
		Window->SetNativeWindow(std::make_shared<FNativeWindow>());
		EXPECT_TRUE(App.AddSurfaceWindow(Window, [](Mona::FSurfacePacket) {}));
		Host->AddChildWindow(Window);
		return Window;
	};
	auto Companion = OpenCompanion();
	NativeHost->bMinimized = true;
	EXPECT_FALSE(App.AreAllWindowsMinimized());
	Companion->RequestCloseWindow();
	App.FlushPendingWindowDestroys();
	EXPECT_TRUE(App.AreAllWindowsMinimized());
	EXPECT_TRUE(Host->GetChildWindows().empty());
	EXPECT_FALSE(GIsRequestingExit);

	NativeHost->bMinimized = false;
	Companion = OpenCompanion();
	bool bRequested = false;
	Host->SetCloseRequestHandler([&] { bRequested = true; });
	Host->RequestCloseWindow();
	App.FlushPendingWindowDestroys();
	EXPECT_TRUE(bRequested);
	EXPECT_EQ(App.GetWindows().size(), 2u);
	EXPECT_TRUE(Companion->IsRetainedSurface());
	Host->RequestDestroyWindow();
	App.FlushPendingWindowDestroys();
	EXPECT_TRUE(App.GetWindows().empty());
	EXPECT_FALSE(Companion->IsRetainedSurface());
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
	EXPECT_TRUE(Renderer.WindowToViewportInfoMap.empty());
}

TEST(FViewportPresentationTests, WindowPresentationQueryUsesOnlyTheCurrentWindowViewport)
{
	using namespace Durin;
	MWindow Window;
	MWindow OtherWindow;
	Mona::FMonaRHIRenderer Renderer;
	const Mona::FMonaRenderer& Query = Renderer;
	EXPECT_FALSE(Query.IsWindowPresented(Window));
	auto Primary = MakeRefCount<FTestPresentationViewport>();
	auto Auxiliary = MakeRefCount<FTestPresentationViewport>();
	auto Replacement = MakeRefCount<FTestPresentationViewport>();
	auto* Info = new Mona::FMonaViewportInfo();
	Info->ViewportRHI = Primary;
	Info->SubmittedExtent = {640, 480};
	Info->QueueResize({1280, 720});
	Renderer.WindowToViewportInfoMap.emplace(&Window, Info);
	Auxiliary->RecordSuccessfulPresentation();
	EXPECT_FALSE(Query.IsWindowPresented(Window));
	Primary->RecordSuccessfulPresentation();
	EXPECT_TRUE(Query.IsWindowPresented(Window));
	EXPECT_FALSE(Query.IsWindowPresented(OtherWindow));
	EXPECT_EQ(Primary->RequestCount, 0u);
	EXPECT_TRUE(Info->PendingExtent.has_value());
	EXPECT_EQ(Info->SubmittedExtent, FIntPoint(640, 480));
	Info->ViewportRHI = Replacement;
	EXPECT_FALSE(Query.IsWindowPresented(Window));
	Replacement->RecordSuccessfulPresentation();
	EXPECT_TRUE(Query.IsWindowPresented(Window));
	Renderer.WindowToViewportInfoMap.erase(&Window);
	delete Info;
	EXPECT_FALSE(Query.IsWindowPresented(Window));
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

TEST(FViewportDisplaySourceTests, BackendAbsentFramesAreNoOpsAndInstalledFramesForwardOnce)
{
	ASSERT_EQ(Durin::Mona::GetActiveUIBackend(), nullptr);
	Durin::Mona::NewFrame();
	Durin::Mona::Render();

	FTestUIBackend Backend;
	{
		Durin::Tests::FScopedActiveUIBackend BackendScope(Backend);
		Durin::Mona::NewFrame();
		Durin::Mona::Render();
	}

	EXPECT_EQ(Backend.NewFrameCount, 1u);
	EXPECT_EQ(Backend.RenderCount, 1u);
	EXPECT_EQ(Durin::Mona::GetActiveUIBackend(), nullptr);
}

TEST(FViewportDisplaySourceTests, AppliesGlobalPresentationOverrideWithoutReportingRequestedModeAsActual)
{
	Durin::MWindow Window;
	Window.SetViewportPresentationPolicy(Durin::EViewportPresentationPolicy::BestEffort);
	Durin::Mona::FMonaRHIRenderer Renderer;
	auto Viewport = Durin::MakeRefCount<FTestPresentationViewport>();
	auto* Info = new Durin::Mona::FMonaViewportInfo();
	Info->ViewportRHI = Viewport;
	Info->PresentationPolicy = Durin::EViewportPresentationPolicy::BestEffort;
	Renderer.WindowToViewportInfoMap.emplace(&Window, Info);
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

TEST(FViewportDisplaySourceTests, CoalescesWindowResizeRequestsUntilPrepared)
{
	Durin::Mona::FMonaViewportInfo ViewportInfo;
	ViewportInfo.SubmittedExtent = {640, 480};

	ViewportInfo.QueueResize({640, 480});
	EXPECT_FALSE(ViewportInfo.PendingExtent.has_value());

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

TEST(FMonaSurfaceTests, RoutesOnlyToOwnerAndDropsStaleAndClosedFrames)
{
	using namespace Durin;
	struct FProbe final : MBox
	{
		FProbe() : MBox({100, 100}, 1) {}
		int Begins = 0, Ends = 0, Losses = 0, Escapes = 0;
		auto OnInput(const FMonaInput& Event) -> FMonaReply override
		{
			if (Event.Type == EMonaInput::Down)
			{
				++Begins;
				return {.bHandled = true, .bFocus = true, .bCapture = true};
			}
			if (Event.Type == EMonaInput::KeyDown && Event.Key == EKey::Escape)
			{
				++Escapes;
				return {.bHandled = true, .bRelease = true};
			}
			if (Event.Type == EMonaInput::Up) ++Ends;
			if (Event.Type == EMonaInput::CaptureLost) ++Losses;
			return {.bHandled = true};
		}
	};
	struct FObserver final : Mona::FMonaEventHandler
	{
		int Down = 0, Up = 0;
		auto OnMouseDown(const std::shared_ptr<FGenericWindow>&, EMouseButton, FVector2d) -> bool override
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
	auto UI = std::make_unique<FObserver>();
	auto* Immediate = UI.get();
	App.SetMonaEventHandler(std::move(UI));

	auto Native = std::make_shared<FTestClientAreaWindow>();
	auto Window = std::make_shared<MWindow>();
	Window->SetNativeWindow(Native);
	auto Probe = std::make_shared<FProbe>();
	ASSERT_TRUE(Window->SetContent(Probe));
	int Submits = 0;
	FVector2f LastExtent{};
	ASSERT_TRUE(App.AddSurfaceWindow(Window, [&](Mona::FSurfacePacket Packet) {
		ASSERT_EQ(Packet.Batches.size(), 1u);
		LastExtent = Packet.Pixels;
		++Submits;
	}));
	EXPECT_FALSE(App.AddSurfaceWindow(Window, [](Mona::FSurfacePacket) {}));
	EXPECT_FALSE(Window->SetImmediateDrawCallback([] {}));
	EXPECT_FALSE(Mona::GetActiveUIBackend());
	int Draws = 0;
	auto Legacy = std::make_shared<MWindow>();
	Legacy->SetNativeWindow(std::make_shared<FTestClientAreaWindow>());
	ASSERT_TRUE(Legacy->SetImmediateDrawCallback([&] { ++Draws; }));
	App.AddWindow(Legacy, false);
	auto Direct = std::make_shared<MWindow>();
	Direct->SetNativeWindow(std::make_shared<FTestClientAreaWindow>());
	App.AddWindow(Direct, false);
	EXPECT_FALSE(App.AddSurfaceWindow(Direct, [](Mona::FSurfacePacket) {}));
	App.PrepareSurfaces();
	App.DrawWindows();
	EXPECT_EQ(Draws, 1);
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
	EXPECT_TRUE(Handler->OnMouseDown(Native, EMouseButton::Left, {10, 10}));
	EXPECT_TRUE(Handler->OnMouseUp(Native, EMouseButton::Left, {-10, -10}));
	Handler->OnMouseCaptureLost(Native);
	EXPECT_EQ(Probe->Begins, 1);
	EXPECT_EQ(Probe->Ends, 1);
	EXPECT_EQ(Probe->Losses, 0);
	EXPECT_EQ(Gameplay->Down, 0);
	EXPECT_EQ(Gameplay->Up, 1);
	EXPECT_EQ(Immediate->Down + Immediate->Up, 0);
	Handler->OnMouseDown(Legacy->GetNativeWindow(), EMouseButton::Left, {10, 10});
	EXPECT_EQ(Immediate->Down, 1);
	EXPECT_EQ(Probe->Begins, 1);
	Handler->OnMouseDown(Native, EMouseButton::Left, {10, 10});
	Handler->OnKeyDown(Native, EKey::Escape, EKeyModFlags::None, false);
	Handler->OnKeyUp(Native, EKey::Escape, EKeyModFlags::None);
	Handler->OnMouseCaptureLost(Native);
	EXPECT_EQ(Probe->Escapes, 1);
	EXPECT_EQ(Probe->Losses, 0);
	Handler->OnMouseDown(Native, EMouseButton::Left, {10, 10});
	Handler->OnMouseCaptureLost(Native);
	Handler->OnWindowFocus(Native, false);
	EXPECT_EQ(Probe->Losses, 1);
	Handler->OnMouseDown(Native, EMouseButton::Left, {10, 10});
	App.PrepareSurfaces();
	App.RequestDestroyWindow(Window);
	App.SubmitSurfaces();
	EXPECT_EQ(Submits, 2);
	EXPECT_EQ(Probe->Losses, 2);
	EXPECT_FALSE(Window->IsRetainedSurface());
}

TEST(FMonaSurfaceTests, BatchesAdjacentQuadsWithoutLosingClipOrStacking)
{
	using namespace Durin;
	const FMonaRect Bounds{{0, 0}, {100, 50}};
	FMonaBox Box{Bounds, Bounds, 0xffeebb11};
	FMonaBox Inset{Bounds, {{2, 4}, {82, 44}}, 0x80665544};
	const auto Packet = Mona::PrepareSurfacePacket({Box, Box, Inset, Box}, {100, 50}, {125, 100});
	ASSERT_EQ(Packet.Batches.size(), 3u);
	EXPECT_EQ(Packet.Batches[0].Count, 12u);
	EXPECT_EQ(Packet.Batches[1].First, 12u);
	EXPECT_EQ(Packet.Batches[1].Scissor, (std::array<int32, 4>{3, 8, 100, 80}));
	EXPECT_EQ(Packet.Batches[2].First, 18u);
	ASSERT_EQ(Packet.Vertices.size(), 24u);
	EXPECT_EQ(Packet.Vertices[0].Position, FVector2f(-1, -1));
	EXPECT_EQ(Packet.Vertices[2].Position, FVector2f(1, 1));
	EXPECT_EQ(Packet.Vertices[12].Color, Inset.Color);
	EXPECT_EQ(Packet.Vertices[12].UV, FVector2f(0, 0));
	EXPECT_EQ(Packet.Vertices[14].UV, FVector2f(1, 1));
	EXPECT_TRUE(Mona::PrepareSurfacePacket({Box}, {100, 50}, {}).Batches.empty());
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
	auto Prepare = [&] { return Mona::PrepareSurfacePacket(*Root.Update(), {80, 40}, {120, 80}); };
	EXPECT_TRUE(Prepare().Batches.empty());
	EXPECT_EQ(Source->SubmittedCount, 0u);
	Source->Texture = new FTestTexture();
	auto First = Prepare();
	ASSERT_EQ(First.Batches.size(), 1u);
	EXPECT_EQ(First.Batches[0].Texture, Source->Texture);
	EXPECT_EQ(Source->LastDesiredSize, FVector2f(120, 120));
	EXPECT_EQ(First.Batches[0].Scissor, (std::array<int32, 4>{0, 0, 120, 80}));
	for (int Frame = 0; Frame < 120; ++Frame)
	{
		Source->Texture = new FTestTexture();
		auto Packet = Prepare();
		ASSERT_EQ(Packet.Batches.size(), 1u);
		EXPECT_EQ(Packet.Batches[0].Texture, Source->Texture);
		EXPECT_NE(First.Batches[0].Texture, Source->Texture);
		EXPECT_EQ(Root.GetSnapshot(), Paint);
	}
	EXPECT_EQ(Source->SubmittedCount, 121u);
	auto Clipped = Paint->front();
	Clipped.Clip.Max = Clipped.Clip.Min;
	EXPECT_TRUE(Mona::PrepareSurfacePacket({Clipped}, {80, 40}, {120, 80}).Batches.empty());
	EXPECT_EQ(Source->SubmittedCount, 121u);
	ASSERT_TRUE(View->SetCollapsed(true));
	EXPECT_TRUE(Prepare().Batches.empty());
	EXPECT_EQ(Source->SubmittedCount, 121u);
	ASSERT_TRUE(View->SetCollapsed(false));
	Source.reset();
	EXPECT_TRUE(Prepare().Batches.empty());
}

TEST(FViewportDisplaySourceTests, PublishesSizeBeforeReadingTextureAndDoesNotRetainSource)
{
	Durin::MViewport Widget;
	Widget.SetDesiredSize({123.25f, 456.5f});
	Widget.DrawImmediate();
	EXPECT_FALSE(Widget.WasTextureDrawn());

	auto Source = std::make_shared<FTestDisplaySource>();
	Widget.SetDisplaySource(Source);
	EXPECT_EQ(Widget.GetDisplaySource(), Source);
	Widget.DrawImmediate();
	EXPECT_EQ(Source->Events, (std::vector<std::string>{"prepare", "get"}));
	EXPECT_EQ(Source->LastDesiredSize, Durin::FVector2f(123.25f, 456.5f));
	EXPECT_FALSE(Widget.WasTextureDrawn());

	Source.reset();
	EXPECT_EQ(Widget.GetDisplaySource(), nullptr);
	Widget.DrawImmediate();
	EXPECT_FALSE(Widget.WasTextureDrawn());
}

TEST(FViewportDisplaySourceTests, UsesCurrentWindowPixelDensityWithoutChangingLayoutSize)
{
	FTestUIBackend Backend;
	Durin::Tests::FScopedActiveUIBackend BackendScope(Backend);
	auto Source = std::make_shared<FTestDisplaySource>();
	Source->Texture = new FTestTexture();
	Durin::MViewport Widget;
	Widget.SetDesiredSize({320.25f, 180.5f});
	Widget.SetDisplaySource(Source);

	Backend.FramebufferScale = {2.0f, 2.0f};
	Widget.DrawImmediate();
	EXPECT_EQ(Source->LastDesiredSize, Durin::FVector2f(640.5f, 361.0f));
	EXPECT_EQ(Backend.LastDrawSize, Durin::FVector2f(320.25f, 180.5f));
	EXPECT_EQ(Widget.GetDesiredSize(), Backend.LastDrawSize);

	// Moving the panel to another window must update the producer without a layout resize.
	Backend.FramebufferScale = {1.0f, 1.0f};
	Widget.DrawImmediate();
	EXPECT_EQ(Source->LastDesiredSize, Durin::FVector2f(320.25f, 180.5f));
	EXPECT_EQ(Backend.LastDrawSize, Widget.GetDesiredSize());

	Backend.FramebufferScale = {1.5f, 2.0f};
	Widget.DrawImmediate();
	EXPECT_EQ(Source->LastDesiredSize, Durin::FVector2f(480.375f, 361.0f));
	EXPECT_EQ(Backend.LastDrawSize, Widget.GetDesiredSize());
	EXPECT_EQ(Backend.Registered.size(), 1u);
}

TEST(FViewportDisplaySourceTests, OnlyVisibleImageSubmissionRequestsSceneWork)
{
	FTestUIBackend Backend;
	Durin::Tests::FScopedActiveUIBackend BackendScope(Backend);
	auto Source = std::make_shared<FTestDisplaySource>();
	Source->Texture = new FTestTexture();
	Durin::MViewport Widget;
	Widget.SetDisplaySource(Source);
	Widget.DrawImmediate();
	EXPECT_EQ(Source->SubmittedCount, 1u);
	Backend.bDrawSucceeds = false;
	Widget.DrawImmediate();
	EXPECT_EQ(Source->SubmittedCount, 1u);
	Source->Texture = nullptr;
	Backend.bDrawSucceeds = true;
	Widget.DrawImmediate();
	EXPECT_EQ(Source->SubmittedCount, 1u);
}

TEST(FViewportDisplaySourceTests, RegistersStableTextureOnceAndReplacesItExactly)
{
	FTestUIBackend Backend;
	Durin::Tests::FScopedActiveUIBackend BackendScope(Backend);
	auto FirstSource = std::make_shared<FTestDisplaySource>();
	FirstSource->Texture = new FTestTexture();
	auto SecondSource = std::make_shared<FTestDisplaySource>();
	SecondSource->Texture = new FTestTexture();

	{
		Durin::MViewport Widget;
		Widget.SetDesiredSize({320.0f, 180.0f});
		Widget.SetDisplaySource(FirstSource);
		Widget.DrawImmediate();
		Widget.DrawImmediate();
		ASSERT_EQ(Backend.Registered.size(), 1u);
		EXPECT_EQ(Backend.Unregistered.size(), 0u);
		EXPECT_EQ(Backend.Drawn.size(), 2u);
		EXPECT_TRUE(Widget.WasTextureDrawn());

		const Durin::FTextureRHIRef FirstTexture = FirstSource->Texture;
		FirstSource->Texture = new FTestTexture();
		Widget.DrawImmediate();
		ASSERT_EQ(Backend.Registered.size(), 2u);
		ASSERT_EQ(Backend.Unregistered.size(), 1u);
		EXPECT_EQ(Backend.Unregistered[0], FirstTexture.GetReference());
		EXPECT_EQ(Backend.Registered[1], FirstSource->Texture.GetReference());

		Widget.SetDisplaySource(SecondSource);
		ASSERT_EQ(Backend.Unregistered.size(), 2u);
		EXPECT_EQ(Backend.Unregistered[1], FirstSource->Texture.GetReference());
		Widget.DrawImmediate();
		ASSERT_EQ(Backend.Registered.size(), 3u);
		EXPECT_EQ(Backend.Registered[2], SecondSource->Texture.GetReference());

		SecondSource->Texture = nullptr;
		Widget.DrawImmediate();
		ASSERT_EQ(Backend.Unregistered.size(), 3u);
	}
	EXPECT_EQ(Backend.Unregistered.size(), 3u);
}

TEST(FViewportDisplaySourceTests, HandlesExpirationDestructionAndUnavailableBackend)
{
	FTestUIBackend Backend;
	Durin::Tests::FScopedActiveUIBackend BackendScope(Backend);
	auto Source = std::make_shared<FTestDisplaySource>();
	Source->Texture = new FTestTexture();

	{
		Durin::MViewport Widget;
		Widget.SetDisplaySource(Source);
		Widget.DrawImmediate();
		Source.reset();
		Widget.SetDisplaySource(nullptr);
		EXPECT_EQ(Backend.Unregistered.size(), 1u);
		Widget.DrawImmediate();
	}

	auto ShutdownSource = std::make_shared<FTestDisplaySource>();
	ShutdownSource->Texture = new FTestTexture();
	{
		Durin::MViewport Widget;
		Widget.SetDisplaySource(ShutdownSource);
		Widget.DrawImmediate();
		ASSERT_TRUE(Durin::Mona::UnregisterUIBackend(Backend));
		Widget.DrawImmediate();
		EXPECT_EQ(Backend.Unregistered.size(), 1u);
		ASSERT_TRUE(Durin::Mona::RegisterUIBackend(Backend));
		Widget.DrawImmediate();
		EXPECT_EQ(Backend.Registered.size(), 3u);
	}
	EXPECT_EQ(Backend.Unregistered.size(), 2u);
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
	auto* Info = new Mona::FMonaViewportInfo();
	Info->ViewportRHI = Primary;
	Info->SubmittedExtent = {640, 480};
	Info->QueueResize({1280, 720});
	Renderer.WindowToViewportInfoMap.emplace(Window.get(), Info);
	Renderer.SetPresentationPolicyOverride(EViewportPresentationPolicy::Unsynchronized);
	EXPECT_FALSE(Query.IsOutputPresented(*Window, Receipt, 17));
	Receipt.RecordPresented(17, Auxiliary);
	EXPECT_FALSE(Query.IsOutputPresented(*Window, Receipt, 17));
	Receipt.RecordPresented(16, Primary);
	EXPECT_FALSE(Query.IsOutputPresented(*Window, Receipt, 17));
	Receipt.RecordPresented(17, Primary);
	for (int Poll = 0; Poll < 3; ++Poll)
		EXPECT_TRUE(Query.IsOutputPresented(*Window, Receipt, 17));
	EXPECT_TRUE(Info->PendingExtent.has_value());
	EXPECT_EQ(Info->SubmittedExtent, FIntPoint(640, 480));
	EXPECT_EQ(Primary->RequestCount, 0u);
	EXPECT_EQ(Primary->GetPresentationSerial(), 0u);
	EXPECT_FALSE(Query.IsOutputPresented(OtherWindow, Receipt, 17));
	EXPECT_FALSE(Query.IsOutputPresented(*Window, Receipt, 0));
	EXPECT_FALSE(Query.IsOutputPresented(*Window, Receipt, 18));
	Info->ViewportRHI = Replacement;
	EXPECT_FALSE(Query.IsOutputPresented(*Window, Receipt, 17));
	Receipt.RecordPresented(17, Replacement);
	EXPECT_TRUE(Query.IsOutputPresented(*Window, Receipt, 17));
	Renderer.OnWindowDestroyed(Window);
	EXPECT_FALSE(Query.IsOutputPresented(*Window, Receipt, 17));
}
