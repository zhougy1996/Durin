#include <gtest/gtest.h>

#include "Application/GenericApplication.h"
#include "Application/GenericApplicationMessageHandler.h"
#include "MonaImGui.h"
#include "NativeRenderingThreadEnvironment.h"
#include "RHICommandList.h"
#include "Backend/ImGuiModifierRecovery.h"
#include "Backend/ImGuiMonaImpl.h"
#include "Backend/ImGuiRHIViewportData.h"
#include "ThirdParty/ImGui/imgui_internal.h"
#include "Window/GenericWindow.h"

namespace
{
	class FTestImGuiCursorWindow final : public Durin::FGenericWindow
	{
	public:
		auto SetCursor(Durin::EMouseCursor Cursor) -> void override
		{
			FGenericWindow::SetCursor(Cursor);
			Operations.emplace_back("cursor");
		}

		auto GetOperations() const -> const std::vector<std::string>& { return Operations; }

	protected:
		auto ApplyCursorMode(Durin::ECursorMode Mode) -> void override
		{
			Operations.emplace_back(Mode == Durin::ECursorMode::Hidden ? "hidden" : "free");
		}

	private:
		std::vector<std::string> Operations;
	};
}

TEST(FMonaImGuiLifecycleTests, ShutdownBeforeInitializationPreservesIndependentContext)
{
	auto* Context = ImGui::CreateContext();
	ASSERT_EQ(ImGui::GetCurrentContext(), Context);
	Durin::MonaImGui::Shutdown();
	Durin::MonaImGui::Shutdown();
	ASSERT_EQ(ImGui::GetCurrentContext(), Context);
	ImGui::DestroyContext(Context);
}

TEST(FMonaImGuiInputTests, RoutesOnlyBoundWindowsAndRestoresThePlatformHandler)
{
	using namespace Durin;
	struct FRecorder final : FGenericApplicationMessageHandler
	{
		int Keys = 0;
		auto OnKeyChar(const std::shared_ptr<FGenericWindow>&, uint32) -> bool override
		{
			++Keys;
			return true;
		}
	} Next, Replacement;
	FGenericApplication App;
	App.SetMessageHandler(&Next);
	auto* Context = ImGui::CreateContext();
	std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> Guard(Context, &ImGui::DestroyContext);
	const auto Debug = std::make_shared<FTestImGuiCursorWindow>();
	const auto Other = std::make_shared<FTestImGuiCursorWindow>();
	ImGui::GetMainViewport()->PlatformHandle = Debug.get();
	{
		auto Input = MonaImGui::ImGuiMonaImpl_InstallInput(App);
		EXPECT_TRUE(App.GetMessageHandler()->OnKeyChar(Other, 'a'));
		EXPECT_EQ(Next.Keys, 1);
		EXPECT_TRUE(Context->InputEventsQueue.empty());
		App.GetMessageHandler()->OnKeyChar(Debug, 'b');
		EXPECT_EQ(Next.Keys, 1);
		ASSERT_EQ(Context->InputEventsQueue.Size, 1);
		EXPECT_EQ(Context->InputEventsQueue[0].Text.Char, 'b');
	}
	EXPECT_EQ(App.GetMessageHandler(), &Next);
	{
		auto Input = MonaImGui::ImGuiMonaImpl_InstallInput(App);
		App.SetMessageHandler(&Replacement);
	}
	EXPECT_EQ(App.GetMessageHandler(), &Replacement);
	ImGui::GetMainViewport()->PlatformHandle = nullptr;
}

TEST(FMonaImGuiCursorTests, AppliesCursorChangesOncePerPlatformWindow)
{
	using namespace Durin;
	FTestImGuiCursorWindow Window;
	MonaImGui::FMonaImGuiCursorState State;

	State.Apply(Window, EMouseCursor::Arrow, false);
	State.Apply(Window, EMouseCursor::Arrow, false);
	EXPECT_EQ(Window.GetOperations(), (std::vector<std::string>{"cursor"}));

	State.Apply(Window, EMouseCursor::TextInput, false);
	EXPECT_EQ(Window.GetOperations(), (std::vector<std::string>{"cursor", "cursor"}));

	State.Apply(Window, EMouseCursor::TextInput, true);
	State.Apply(Window, EMouseCursor::TextInput, true);
	EXPECT_EQ(Window.GetCursorMode(), ECursorMode::Hidden);
	EXPECT_EQ(Window.GetOperations(), (std::vector<std::string>{"cursor", "cursor", "hidden"}));

	State.Apply(Window, EMouseCursor::TextInput, false);
	EXPECT_EQ(Window.GetCursorMode(), ECursorMode::Free);
	EXPECT_EQ(Window.GetOperations(), (std::vector<std::string>{"cursor", "cursor", "hidden", "cursor", "free"}));
}

TEST(FMonaImGuiCursorTests, DoesNotOverrideCapturedCursorState)
{
	using namespace Durin;
	FTestImGuiCursorWindow Window;
	MonaImGui::FMonaImGuiCursorState State;
	Window.SetCursorMode(ECursorMode::Captured);
	const size_t OperationsBeforeUpdate = Window.GetOperations().size();

	State.Apply(Window, EMouseCursor::Arrow, false);

	EXPECT_EQ(Window.GetCursorMode(), ECursorMode::Captured);
	EXPECT_EQ(Window.GetOperations().size(), OperationsBeforeUpdate);
}

TEST(FMonaImGuiInputTests, FindsDockDestinationWhenDragEventsStillBelongToSource)
{
	class FHoverWindow final : public Durin::FGenericWindow
	{
	public:
		bool bHovered = false;
		bool bVisible = true;
		auto IsVisible() const -> bool override { return bVisible; }
		mutable int HoverQueries = 0;
		auto IsHovered() const -> bool override { ++HoverQueries; return bHovered; }
	};
	auto* Context = ImGui::CreateContext();
	std::unique_ptr<ImGuiContext, decltype(&ImGui::DestroyContext)> Guard(Context, &ImGui::DestroyContext);
	auto& IO = ImGui::GetIO();
	IO.IniFilename = nullptr;
	IO.DisplaySize = ImVec2(800, 600);
	IO.DeltaTime = 1.0f / 60;
	IO.BackendFlags |= ImGuiBackendFlags_HasMouseHoveredViewport;
	IO.Fonts->Build();
	Durin::FGenericApplication App;
	Durin::FGenericApplicationMessageHandler Next;
	App.SetMessageHandler(&Next);
	const auto Handler = Durin::MonaImGui::ImGuiMonaImpl_InstallInput(App);
	const auto Source = std::make_shared<FHoverWindow>();
	const auto Destination = std::make_shared<FHoverWindow>();
	ImGuiViewportP SourceViewport;
	SourceViewport.ID = 123;
	SourceViewport.PlatformHandle = Source.get();
	SourceViewport.Flags |= ImGuiViewportFlags_NoInputs;
	auto* DestinationViewport = ImGui::GetMainViewport();
	DestinationViewport->PlatformHandle = Destination.get();
	auto FromSource = [&](auto Deliver) {
		Context->Viewports.push_back(&SourceViewport);
		Deliver();
		Context->Viewports.pop_back();
	};
	auto UpdateHover = [&](bool bDragging) {
		Context->DragDropActive = bDragging;
		ImGui::GetPlatformIO().Viewports.push_back(&SourceViewport);
		Durin::MonaImGui::ImGuiMonaImpl_UpdateMouseData();
		ImGui::GetPlatformIO().Viewports.pop_back();
		Context->DragDropActive = false;
		ImGui::NewFrame();
		ImGui::EndFrame();
		return IO.MouseHoveredViewport;
	};
	Destination->bHovered = true;
	// Native capture still directs move/release events to the dragged source.
	FromSource([&] { Handler->OnMouseMove(Source, {64, 48}); });
	EXPECT_EQ(UpdateHover(true), DestinationViewport->ID);
	EXPECT_EQ(Source->HoverQueries, 0);
	EXPECT_EQ(Destination->HoverQueries, 1);
	// Missing enter events and leaving every application window must also work.
	FromSource([&] { Handler->OnMouseLeave(Source); });
	EXPECT_EQ(UpdateHover(true), DestinationViewport->ID);
	Handler->OnMouseMove(Destination, {64, 48});
	Destination->bHovered = false;
	EXPECT_EQ(UpdateHover(true), 0u);
	// Ordinary hovering retains the event-only fast path.
	const int Queries = Destination->HoverQueries;
	EXPECT_EQ(UpdateHover(false), DestinationViewport->ID);
	Destination->bVisible = false;
	EXPECT_EQ(UpdateHover(false), 0u);
	Destination->bVisible = true;
	FromSource([&] { Handler->OnMouseMove(Source, {64, 48}); });
	EXPECT_EQ(UpdateHover(false), 0u);
	EXPECT_EQ(Destination->HoverQueries, Queries);
	// Viewport camera capture must remain isolated from UI input.
	Destination->SetCursorMode(Durin::ECursorMode::Captured);
	Destination->bHovered = true;
	EXPECT_EQ(UpdateHover(true), 0u);
	EXPECT_EQ(Destination->HoverQueries, Queries);
	FromSource([&] { Handler->OnMouseLeave(Source); });
	DestinationViewport->PlatformHandle = nullptr;
}

TEST(FMonaImGuiInputTests, KeepsCapturedVirtualMouseEventsOutOfTheUI)
{
	ImGuiContext* Context = ImGui::CreateContext();
	ASSERT_NE(Context, nullptr);
	ImGuiIO& IO = ImGui::GetIO();
	IO.IniFilename = nullptr;
	IO.DisplaySize = ImVec2(800.0f, 600.0f);
	IO.DeltaTime = 1.0f / 60.0f;
	IO.Fonts->Build();

	Durin::FGenericApplication App;
	Durin::FGenericApplicationMessageHandler Next;
	App.SetMessageHandler(&Next);
	const auto Handler = Durin::MonaImGui::ImGuiMonaImpl_InstallInput(App);
	const std::shared_ptr<FTestImGuiCursorWindow> Window = std::make_shared<FTestImGuiCursorWindow>();

	ImGui::GetMainViewport()->PlatformHandle = Window.get();
	auto DrawFrame = [&]() {
		ImGui::NewFrame();
		ImGui::EndFrame();
	};

	Handler->OnMouseMove(Window, {64.0, 48.0});
	Handler->OnMouseDown(Window, Durin::EMouseButton::Left, {64.0, 48.0});
	DrawFrame();
	EXPECT_FLOAT_EQ(IO.MousePos.x, 64.0f);
	EXPECT_FLOAT_EQ(IO.MousePos.y, 48.0f);
	EXPECT_TRUE(IO.MouseDown[ImGuiMouseButton_Left]);

	Window->SetCursorMode(Durin::ECursorMode::Captured);
	EXPECT_FALSE(Handler->OnMouseMove(Window, {100000.0, -100000.0}));
	EXPECT_FALSE(Handler->OnMouseDown(Window, Durin::EMouseButton::Right, {100000.0, -100000.0}));
	EXPECT_FALSE(Handler->OnMouseWheel(Window, 3.0, 7.0));
	Handler->OnMouseLeave(Window);
	Handler->OnMouseEnter(Window);
	EXPECT_FALSE(Handler->OnMouseUp(Window, Durin::EMouseButton::Left, {100000.0, -100000.0}));
	DrawFrame();

	EXPECT_FLOAT_EQ(IO.MousePos.x, 64.0f);
	EXPECT_FLOAT_EQ(IO.MousePos.y, 48.0f);
	EXPECT_FALSE(IO.MouseDown[ImGuiMouseButton_Left]);
	EXPECT_FALSE(IO.MouseDown[ImGuiMouseButton_Right]);
	EXPECT_FLOAT_EQ(IO.MouseWheel, 0.0f);

	Window->SetCursorMode(Durin::ECursorMode::Free);
	Handler->OnMouseMove(Window, {12.0, 24.0});
	DrawFrame();
	EXPECT_FLOAT_EQ(IO.MousePos.x, 12.0f);
	EXPECT_FLOAT_EQ(IO.MousePos.y, 24.0f);

	ImGui::GetMainViewport()->PlatformHandle = nullptr;
	ImGui::DestroyContext(Context);
}

TEST(FMonaImGuiInputTests, RecoversScreenshotModifiersWithoutFocusOrKeyUp)
{
	for (bool bMacOS : {false, true})
	{
		ImGuiContext* Context = ImGui::CreateContext();
		ASSERT_NE(Context, nullptr);
		ImGuiIO& IO = ImGui::GetIO();
		IO.ConfigMacOSXBehaviors = bMacOS;
		IO.IniFilename = nullptr;
		IO.DisplaySize = ImVec2(800.0f, 600.0f);
		IO.DeltaTime = 1.0f / 60.0f;
		IO.Fonts->Build();
		auto Frame = [&]() { ImGui::NewFrame(); ImGui::EndFrame(); };

		// Command+Shift screenshot: the system swallows both release events.
		IO.AddKeyEvent(ImGuiKey_LeftSuper, true);
		IO.AddKeyEvent(ImGuiMod_Super, true);
		IO.AddKeyEvent(ImGuiKey_RightShift, true);
		IO.AddKeyEvent(ImGuiMod_Shift, true);
		Frame();
		EXPECT_TRUE(IO.KeyShift);
		EXPECT_TRUE(bMacOS ? IO.KeyCtrl : IO.KeySuper);
		Durin::MonaImGui::RecoverReleasedModifiers(IO, Durin::EKeyModFlags::None);
		Frame();
		EXPECT_FALSE(IO.KeyShift);
		EXPECT_FALSE(IO.KeyCtrl);
		EXPECT_FALSE(IO.KeySuper);
		EXPECT_FALSE(ImGui::IsKeyDown(bMacOS ? ImGuiKey_LeftCtrl : ImGuiKey_LeftSuper));
		EXPECT_FALSE(ImGui::IsKeyDown(ImGuiKey_RightShift));

		// A modifier still held in the OS must retain its normal input state.
		IO.AddKeyEvent(ImGuiKey_RightCtrl, true);
		IO.AddKeyEvent(ImGuiMod_Ctrl, true);
		Frame();
		Durin::MonaImGui::RecoverReleasedModifiers(IO, Durin::EKeyModFlags::Control);
		Frame();
		EXPECT_TRUE(bMacOS ? IO.KeySuper : IO.KeyCtrl);
		EXPECT_TRUE(ImGui::IsKeyDown(bMacOS ? ImGuiKey_RightSuper : ImGuiKey_RightCtrl));
		Durin::MonaImGui::RecoverReleasedModifiers(IO, Durin::EKeyModFlags::None);
		Frame();
		EXPECT_FALSE(IO.KeyCtrl);
		EXPECT_FALSE(IO.KeySuper);

		// Global state alone must not inject a press from another application.
		Durin::MonaImGui::RecoverReleasedModifiers(IO, Durin::EKeyModFlags::Super);
		Frame();
		EXPECT_FALSE(IO.KeyCtrl);
		EXPECT_FALSE(IO.KeySuper);
		ImGui::DestroyContext(Context);
	}
}

TEST(FMonaImGuiWindowTests, DestructionDrainsBorrowedDrawSnapshots)
{
	using namespace Durin;
	Testing::FScopedRenderingThread RenderQueue;
	ImGuiContext* Context = ImGui::CreateContext();
	for (int Cycle = 0; Cycle < 8; ++Cycle)
	{
		ImGuiViewport Viewport;
		auto* Data = MonaImGui::CreateRendererViewportData(&Viewport);
		ImDrawData* Snapshot = &Data->DrawDataSnapshots[0].DrawData;
		Snapshot->DisplaySize = ImVec2(90.0f, 29.0f);
		std::promise<void> Release;
		auto Ready = Release.get_future().share();
		std::atomic<bool> OwnerAlive{true};
		std::atomic<bool> Consumed{false};
		ENQUEUE_RENDER_COMMAND(ConsumeClosingImGuiWindow)(
			[&OwnerAlive, &Consumed, Ready, Snapshot](FRHICommandListImmediate&) {
				Ready.wait();
				// Avoid dereferencing freed memory when exercising the regression.
				if (OwnerAlive.load())
					Consumed = Snapshot->DisplaySize.x == 90.0f
						&& Snapshot->DisplaySize.y == 29.0f;
			});
		std::thread Unblock([&Release] {
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
			Release.set_value();
		});
		MonaImGui::DestroyRendererViewportData(&Viewport);
		OwnerAlive = false;
		EXPECT_TRUE(Consumed.load());
		EXPECT_EQ(Viewport.RendererUserData, nullptr);
		Unblock.join();
		FlushRenderingCommands();
	}
	ImGui::DestroyContext(Context);
}
