#include "Application/ModalLoopTick.h"
#include "Application/GenericApplication.h"
#include "Application/GenericApplicationMessageHandler.h"
#include "ApplicationCoreGlobals.h"
#include "Runtime/ApplicationCore/Private/Misc/GlfwVulkanInitialization.h"
#include "Runtime/Launch/Private/EngineFramePhases.h"
#include "Window/GenericWindow.h"

#include <gtest/gtest.h>

TEST(FGlfwVulkanInitializationTests, RejectsMissingRequiredExtensionStorage)
{
	const Durin::FGlfwVulkanExtensionQueryResult Result =
		Durin::QueryRequiredGlfwVulkanInstanceExtensions(
			[](uint32_t* Count) -> const char** {
				*Count = 0;
				return nullptr;
			},
			[](const char** Description) {
				*Description = "Vulkan is unavailable";
				return 65542;
			});

	EXPECT_FALSE(Result.Succeeded());
	EXPECT_TRUE(Result.Extensions.empty());
	EXPECT_EQ(Result.Diagnostic,
		"GLFW Vulkan instance-extension discovery failed (65542): Vulkan is unavailable.");
}

TEST(FGlfwVulkanInitializationTests, RejectsInvalidRequiredExtensionName)
{
	const char* Extensions[] = {"VK_KHR_surface", nullptr};
	const Durin::FGlfwVulkanExtensionQueryResult Result =
		Durin::QueryRequiredGlfwVulkanInstanceExtensions(
			[&Extensions](uint32_t* Count) {
				*Count = 2;
				return Extensions;
			},
			[](const char**) { return 0; });

	EXPECT_FALSE(Result.Succeeded());
	EXPECT_TRUE(Result.Extensions.empty());
	EXPECT_EQ(Result.Diagnostic,
		"GLFW Vulkan instance-extension discovery returned an invalid name at index 1.");
}

TEST(FGlfwVulkanInitializationTests, CopiesValidatedExtensionsIntoOwnedStorage)
{
	char SurfaceExtension[] = "VK_KHR_surface";
	char PlatformExtension[] = "VK_KHR_win32_surface";
	const char* Extensions[] = {SurfaceExtension, PlatformExtension};
	const Durin::FGlfwVulkanExtensionQueryResult Result =
		Durin::QueryRequiredGlfwVulkanInstanceExtensions(
			[&Extensions](uint32_t* Count) {
				*Count = 2;
				return Extensions;
			},
			[](const char**) { return 0; });

	ASSERT_TRUE(Result.Succeeded());
	ASSERT_EQ(Result.Extensions.size(), 2u);
	SurfaceExtension[0] = 'X';
	PlatformExtension[0] = 'X';
	EXPECT_EQ(Result.Extensions[0], "VK_KHR_surface");
	EXPECT_EQ(Result.Extensions[1], "VK_KHR_win32_surface");
}

#if defined(_WIN32)
#include <Windows.h>

namespace
{
	constexpr WPARAM ModalLoopTimerIdentity = 0x44555249;
	constexpr UINT BeginTestResizeMessage = WM_APP + 2;
	int LaterHookMessageCount = 0;
	WNDPROC LaterHookPreviousWindowProc = nullptr;

	auto LaterWindowProc(HWND WindowHandle, UINT Message, WPARAM WParam, LPARAM LParam) -> LRESULT
	{
		if (Message == BeginTestResizeMessage)
		{
			// Run the sizing messages synchronously inside GLFW's timed event dispatch.
			RECT ProposedBounds{0, 0, 352, 200};
			::SendMessageW(WindowHandle, WM_ENTERSIZEMOVE, 0, 0);
			::SendMessageW(WindowHandle, WM_SIZING, WMSZ_RIGHT, reinterpret_cast<LPARAM>(&ProposedBounds));
			::SendMessageW(WindowHandle, WM_TIMER, ModalLoopTimerIdentity, 0);
			::SendMessageW(WindowHandle, WM_EXITSIZEMOVE, 0, 0);
			return 0;
		}
		if (Message == WM_APP + 1)
		{
			++LaterHookMessageCount;
		}
		return ::CallWindowProcW(LaterHookPreviousWindowProc, WindowHandle, Message, WParam, LParam);
	}

	auto MakeHiddenWindow(
		Durin::EWindowDecorationMode DecorationMode =
			Durin::EWindowDecorationMode::System,
		bool bScaleToMonitor = false, Durin::FVector2f Minimum = {})
		-> std::shared_ptr<Durin::FGenericWindow>
	{
		auto Window = Durin::MakePlatformWindow();
		auto Definition = std::make_shared<Durin::FGenericWindowDefinition>();
		Definition->XDesiredPositionOnScreen = 0.0f;
		Definition->YDesiredPositionOnScreen = 0.0f;
		Definition->WidthDesiredOnScreen = 320.0f;
		Definition->HeightDesiredOnScreen = 200.0f;
		Definition->Title = "Native modal-loop test";
		Definition->DecorationMode = DecorationMode;
		Definition->bScaleToMonitor = bScaleToMonitor;
		Definition->MinimumClientSize = Minimum;
		Window->Initialize(Definition);
		return Window;
	}

	class FNativeWindowModalLoopTests : public testing::Test
	{
	protected:
		int ModalTickCount = 0;

		static auto SetUpTestSuite() -> void
		{
			Durin::InitializeApplicationCore();
		}

		static auto TearDownTestSuite() -> void
		{
			Durin::SetModalLoopTickCallback(nullptr);
			Durin::ShutdownApplicationCore();
		}

		auto SetUp() -> void override
		{
			LaterHookMessageCount = 0;
			LaterHookPreviousWindowProc = nullptr;
			Durin::SetModalLoopTickCallback([this] { ++ModalTickCount; });
		}

		auto TearDown() -> void override
		{
			Durin::SetModalLoopTickCallback(nullptr);
		}
	};
}

TEST_F(FNativeWindowModalLoopTests, ExtendedArrowMessagesReachTheApplicationAsNavigationKeys)
{
	using namespace Durin;
	struct FProbe final : FGenericApplication, FGenericApplicationMessageHandler
	{
		std::shared_ptr<FGenericWindow> Native;
		std::vector<EKey> Presses;
		auto FindWindowByNativeWindowHandle(void* Handle) -> std::shared_ptr<FGenericWindow> override
		{
			return Native && Native->GetOSNativeWindowHandle() == Handle ? Native : nullptr;
		}
		auto OnKeyDown(const std::shared_ptr<FGenericWindow>&, EKey Key, EKeyModFlags, bool) -> bool override
		{
			Presses.push_back(Key);
			return true;
		}
	};
	auto Probe = std::make_shared<FProbe>();
	Probe->Native = MakeHiddenWindow();
	auto Handle = static_cast<HWND>(Probe->Native->GetOSNativeWindowHandle());
	ASSERT_NE(Handle, nullptr);
	Probe->SetMessageHandler(Probe.get());
	auto Previous = std::exchange(GApp, Probe);
	for (UINT Key : {VK_LEFT, VK_UP, VK_RIGHT, VK_DOWN})
	{
		const LPARAM Scan = ::MapVirtualKeyW(Key, MAPVK_VK_TO_VSC);
		const LPARAM Flags = 1 | (Scan << 16) | (1 << 24);
		::SendMessageW(Handle, WM_KEYDOWN, Key, Flags);
		::SendMessageW(Handle, WM_KEYUP, Key, Flags | 0xc0000000u);
	}
	GApp = std::move(Previous);
	EXPECT_EQ(Probe->Presses, (std::vector<EKey>{EKey::Left, EKey::Up, EKey::Right, EKey::Down}));
}

TEST_F(FNativeWindowModalLoopTests, OwnedPopupDoesNotActivateOrLeakHintsToOtherWindows)
{
	using namespace Durin;
	auto Owner = MakeHiddenWindow();
	const auto Parent = static_cast<HWND>(Owner->GetOSNativeWindowHandle());
	ASSERT_NE(Parent, nullptr);
	auto Popup = MakePlatformWindow();
	auto Definition = std::make_shared<FGenericWindowDefinition>();
	Definition->WidthDesiredOnScreen = 160;
	Definition->HeightDesiredOnScreen = 48;
	Definition->DecorationMode = EWindowDecorationMode::None;
	Definition->PopupOwner = Owner;
	Definition->bMousePassthrough = true;
	Popup->Initialize(Definition);
	const auto Child = static_cast<HWND>(Popup->GetOSNativeWindowHandle());
	ASSERT_NE(Child, nullptr);
	std::weak_ptr<FGenericWindow> WeakOwner = Owner;
	Definition.reset();
	Owner.reset();
	ASSERT_FALSE(WeakOwner.expired());
	EXPECT_FALSE(Popup->IsVisible());
	EXPECT_EQ(::GetWindow(Child, GW_OWNER), Parent);
	EXPECT_EQ(::SendMessageW(Child, WM_MOUSEACTIVATE, reinterpret_cast<WPARAM>(Parent), 0), MA_NOACTIVATE);
	auto Style = [&] { return ::GetWindowLongPtrW(Child, GWL_EXSTYLE); };
	EXPECT_TRUE(Style() & WS_EX_TOOLWINDOW);
	EXPECT_TRUE(Style() & WS_EX_NOACTIVATE);
	EXPECT_TRUE(Style() & WS_EX_TRANSPARENT);
	Popup->SetMousePassthrough(false);
	EXPECT_FALSE(Style() & WS_EX_TRANSPARENT);
	EXPECT_TRUE(Style() & WS_EX_NOACTIVATE);
	Popup.reset();
	EXPECT_TRUE(WeakOwner.expired());
	auto Other = MakeHiddenWindow();
	const auto OtherHandle = static_cast<HWND>(Other->GetOSNativeWindowHandle());
	ASSERT_NE(OtherHandle, nullptr);
	EXPECT_FALSE(::GetWindowLongPtrW(OtherHandle, GWL_EXSTYLE) & (WS_EX_TRANSPARENT | WS_EX_NOACTIVATE));
	for (const auto& Monitor : EnumerateMonitors())
	{
		FIntPoint Min, Max;
		ASSERT_TRUE(GetPopupWorkArea(Monitor.WorkPosition + Monitor.WorkSize / 2, Min, Max));
		EXPECT_EQ(Min, Monitor.WorkPosition);
		EXPECT_EQ(Max, Monitor.WorkPosition + Monitor.WorkSize);
	}
}

TEST_F(FNativeWindowModalLoopTests, LogicalMinimumTracksWorkAreaAndNativeFrame)
{
	using namespace Durin;
	auto Window = MakeHiddenWindow(EWindowDecorationMode::System, true, {300, 180});
	const HWND Handle = static_cast<HWND>(Window->GetOSNativeWindowHandle());
	ASSERT_NE(Handle, nullptr);
	for (const auto& Monitor : EnumerateMonitors())
	{
		Window->MoveWindowTo(Monitor.WorkPosition.x + 40, Monitor.WorkPosition.y + 60);
		Window->PollEvents();
		MINMAXINFO Limits{};
		::SendMessageW(Handle, WM_GETMINMAXINFO, 0, reinterpret_cast<LPARAM>(&Limits));
		RECT Frame{}, Client{};
		ASSERT_TRUE(::GetWindowRect(Handle, &Frame));
		ASSERT_TRUE(::GetClientRect(Handle, &Client));
		EXPECT_NEAR(Limits.ptMinTrackSize.x, 300 * Monitor.DpiScale + Frame.right - Frame.left - Client.right, 1);
		EXPECT_NEAR(Limits.ptMinTrackSize.y, 180 * Monitor.DpiScale + Frame.bottom - Frame.top - Client.bottom, 1);
	}
}

TEST_F(FNativeWindowModalLoopTests, ScaledClientFollowsMonitorWithoutChangingOtherWindows)
{
	using namespace Durin;
	auto Window = MakeHiddenWindow(EWindowDecorationMode::System, true);
	auto Fixed = MakeHiddenWindow();
	auto CheckSize = [&] {
		const float Scale = Window->GetDpiScale();
		const auto Size = Window->GetWindowSize();
		EXPECT_NEAR(Size.x, 320 * Scale, 1);
		EXPECT_NEAR(Size.y, 200 * Scale, 1);
		EXPECT_EQ(Window->GetViewportSize(), Size);
		EXPECT_EQ(Fixed->GetWindowSize(), FIntPoint(320, 200));
	};
	CheckSize();
	auto Monitors = EnumerateMonitors();
	ASSERT_FALSE(Monitors.empty());
	for (const auto& Monitor : Monitors) EXPECT_FALSE(Monitor.DisplayId.empty());
	Monitors.push_back(Monitors.front());
	for (const auto& Monitor : Monitors)
	{
		const auto P = Monitor.WorkPosition;
		Window->MoveWindowTo(P.x + 40, P.y + 60);
		Fixed->MoveWindowTo(P.x + 40, P.y + 60);
		Window->PollEvents();
		EXPECT_FLOAT_EQ(Window->GetDpiScale(), Monitor.DpiScale);
		CheckSize();
	}
}

TEST_F(FNativeWindowModalLoopTests, BoundsTimerRequestsToModalLifetimeAndIdentity)
{
	auto Window = MakeHiddenWindow();
	const HWND WindowHandle = static_cast<HWND>(Window->GetOSNativeWindowHandle());
	RECT ProposedBounds{0, 0, 320, 200};

	::SendMessageW(WindowHandle, WM_TIMER, ModalLoopTimerIdentity, 0);
	EXPECT_EQ(ModalTickCount, 0);
	::SendMessageW(WindowHandle, WM_ENTERSIZEMOVE, 0, 0);
	::SendMessageW(WindowHandle, WM_ENTERSIZEMOVE, 0, 0);
	::SendMessageW(WindowHandle, WM_SIZING, WMSZ_RIGHT,
		reinterpret_cast<LPARAM>(&ProposedBounds));
	::SendMessageW(WindowHandle, WM_TIMER, ModalLoopTimerIdentity + 1, 0);
	EXPECT_EQ(ModalTickCount, 0);
	::SendMessageW(WindowHandle, WM_TIMER, ModalLoopTimerIdentity, 0);
	EXPECT_EQ(ModalTickCount, 1);

	::SendMessageW(WindowHandle, WM_EXITSIZEMOVE, 0, 0);
	EXPECT_EQ(ModalTickCount, 2);
	::SendMessageW(WindowHandle, WM_EXITSIZEMOVE, 0, 0);
	::SendMessageW(WindowHandle, WM_TIMER, ModalLoopTimerIdentity, 0);
	EXPECT_EQ(ModalTickCount, 2);
}

TEST_F(FNativeWindowModalLoopTests, ThrottledEventWaitAdmitsWindowSizingContinuation)
{
	using namespace Durin;
	auto Window = MakeHiddenWindow();
	const HWND WindowHandle = static_cast<HWND>(Window->GetOSNativeWindowHandle());
	LaterHookPreviousWindowProc = reinterpret_cast<WNDPROC>(::SetWindowLongPtrW(
		WindowHandle, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(LaterWindowProc)));
	ASSERT_NE(LaterHookPreviousWindowProc, nullptr);
	bool bAllowModalContinuation = false;
	SetModalLoopTickCallback([this, &bAllowModalContinuation] {
		EXPECT_TRUE(TryRunModalContinuationFrame(bAllowModalContinuation, false, [this, &bAllowModalContinuation] {
			EXPECT_FALSE(bAllowModalContinuation);
			++ModalTickCount;
		}));
	});
	EXPECT_TRUE(::PostMessageW(WindowHandle, BeginTestResizeMessage, 0, 0));

	const double WaitTimeout = GetHostFrameWaitTimeout({.FrameRateLimit = 20}, 10.0, 10.01);
	EXPECT_TRUE(RunInteractiveFramePhases(
		bAllowModalContinuation,
		WaitTimeout,
		[&](double PlatformWaitTimeout) {
			EXPECT_GT(PlatformWaitTimeout, 0.0);
			Window->WaitEventsTimeout(PlatformWaitTimeout);
			EXPECT_TRUE(bAllowModalContinuation);
			EXPECT_EQ(ModalTickCount, 2);
		},
		[&bAllowModalContinuation] { EXPECT_FALSE(bAllowModalContinuation); },
		[] { return false; }));
	EXPECT_FALSE(bAllowModalContinuation);
	SetModalLoopTickCallback(nullptr);

	::SetWindowLongPtrW(WindowHandle, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(LaterHookPreviousWindowProc));
	LaterHookPreviousWindowProc = nullptr;
}

TEST_F(FNativeWindowModalLoopTests, PrioritizesNativeMovementButContinuesSizingFrames)
{
	auto Window = MakeHiddenWindow();
	const HWND WindowHandle = static_cast<HWND>(Window->GetOSNativeWindowHandle());
	RECT ProposedBounds{0, 0, 320, 200};

	::SendMessageW(WindowHandle, WM_ENTERSIZEMOVE, 0, 0);
	::SendMessageW(WindowHandle, WM_TIMER, ModalLoopTimerIdentity, 0);
	EXPECT_EQ(ModalTickCount, 0);
	::SendMessageW(WindowHandle, WM_MOVING, 0,
		reinterpret_cast<LPARAM>(&ProposedBounds));
	::SendMessageW(WindowHandle, WM_TIMER, ModalLoopTimerIdentity, 0);
	EXPECT_EQ(ModalTickCount, 0);
	::SendMessageW(WindowHandle, WM_EXITSIZEMOVE, 0, 0);
	EXPECT_EQ(ModalTickCount, 1);

	::SendMessageW(WindowHandle, WM_ENTERSIZEMOVE, 0, 0);
	::SendMessageW(WindowHandle, WM_SIZING, WMSZ_RIGHT,
		reinterpret_cast<LPARAM>(&ProposedBounds));
	::SendMessageW(WindowHandle, WM_TIMER, ModalLoopTimerIdentity, 0);
	EXPECT_EQ(ModalTickCount, 2);
	::SendMessageW(WindowHandle, WM_EXITSIZEMOVE, 0, 0);
	EXPECT_EQ(ModalTickCount, 3);
}

TEST_F(FNativeWindowModalLoopTests, CustomFrameMovementUsesNativeMinMaxFastPath)
{
	auto Window = MakeHiddenWindow(Durin::EWindowDecorationMode::CustomTitleBar);
	const HWND WindowHandle = static_cast<HWND>(Window->GetOSNativeWindowHandle());
	ASSERT_EQ(Window->GetEffectiveWindowDecorationMode(),
		Durin::EWindowDecorationMode::CustomTitleBar);

	MINMAXINFO CustomFrameInfo{};
	::SendMessageW(WindowHandle, WM_GETMINMAXINFO, 0,
		reinterpret_cast<LPARAM>(&CustomFrameInfo));
	EXPECT_GE(CustomFrameInfo.ptMinTrackSize.x,
		::MulDiv(640, static_cast<int>(::GetDpiForWindow(WindowHandle)),
			USER_DEFAULT_SCREEN_DPI));

	RECT ProposedBounds{0, 0, 320, 200};
	::SendMessageW(WindowHandle, WM_ENTERSIZEMOVE, 0, 0);
	::SendMessageW(WindowHandle, WM_MOVING, 0,
		reinterpret_cast<LPARAM>(&ProposedBounds));
	MINMAXINFO MovingInfo{};
	::SendMessageW(WindowHandle, WM_GETMINMAXINFO, 0,
		reinterpret_cast<LPARAM>(&MovingInfo));
	EXPECT_LT(MovingInfo.ptMinTrackSize.x, CustomFrameInfo.ptMinTrackSize.x);
	::SendMessageW(WindowHandle, WM_EXITSIZEMOVE, 0, 0);
}

TEST_F(FNativeWindowModalLoopTests, MissingCallbackAndWindowDestructionAreSafe)
{
	auto Window = MakeHiddenWindow();
	const HWND WindowHandle = static_cast<HWND>(Window->GetOSNativeWindowHandle());
	Durin::SetModalLoopTickCallback(nullptr);
	::SendMessageW(WindowHandle, WM_ENTERSIZEMOVE, 0, 0);
	::SendMessageW(WindowHandle, WM_TIMER, ModalLoopTimerIdentity, 0);
	Window.reset();

	EXPECT_EQ(ModalTickCount, 0);
	EXPECT_EQ(::IsWindow(WindowHandle), FALSE);
}

TEST_F(FNativeWindowModalLoopTests, PreservesAWindowProcedureInstalledAfterTheDurinHook)
{
	auto Window = MakeHiddenWindow();
	const HWND WindowHandle = static_cast<HWND>(Window->GetOSNativeWindowHandle());
	LaterHookPreviousWindowProc = reinterpret_cast<WNDPROC>(::SetWindowLongPtrW(
		WindowHandle,
		GWLP_WNDPROC,
		reinterpret_cast<LONG_PTR>(LaterWindowProc)));
	ASSERT_NE(LaterHookPreviousWindowProc, nullptr);

	::SendMessageW(WindowHandle, WM_APP + 1, 0, 0);
	::SendMessageW(WindowHandle, WM_ENTERSIZEMOVE, 0, 0);
	RECT ProposedBounds{0, 0, 320, 200};
	::SendMessageW(WindowHandle, WM_SIZING, WMSZ_RIGHT,
		reinterpret_cast<LPARAM>(&ProposedBounds));
	::SendMessageW(WindowHandle, WM_TIMER, ModalLoopTimerIdentity, 0);
	::SendMessageW(WindowHandle, WM_EXITSIZEMOVE, 0, 0);
	EXPECT_EQ(LaterHookMessageCount, 1);
	EXPECT_EQ(ModalTickCount, 2);

	::SetWindowLongPtrW(
		WindowHandle,
		GWLP_WNDPROC,
		reinterpret_cast<LONG_PTR>(LaterHookPreviousWindowProc));
	LaterHookPreviousWindowProc = nullptr;
}
#else
TEST(FNativeWindowModalLoopTests, NonWindowsBuildHasPlatformNeutralCallbackBoundary)
{
	Durin::SetModalLoopTickCallback(nullptr);
	Durin::RequestModalLoopTick();
	SUCCEED();
}
#endif
