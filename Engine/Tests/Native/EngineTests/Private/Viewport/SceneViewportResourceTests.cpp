#include "../MonaTestDrag.h"
#include "SceneViewportResourceFixture.h"
#include "AssetRegistry/Scan.h"
#include "BufferVisualizationData.h"
#include <gtest/gtest.h>
#include "Backend/RHIValidation.h"

#include "Client/SceneViewport.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Editor/EditorActorSubsystemTestSupport.h"
#include "Editor/PlayWorldCommands.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/WeakObjectPtr.h"
#include "Widgets/MViewport.h"
#include "Widgets/MWindow.h"
#include "Widgets/MonaWidgetRoot.h"
#include "Viewport/MLevelViewport.h"
#include "Viewport/ViewportContextMenu.h"
#include "Viewport/MLevelViewportPane.h"
#include "Panels/MRenderingDiagnostics.h"
#include "Panels/MPassDiagram.h"
#include "Engine/EngineGlobals.h"
#include "EditorStyle.h"
#include "Misc/Paths.h"
#include "Misc/MountPathTestSupport.h"
#include "Rendering/MonaElementBatcher.h"
#include "Viewport/LevelEditorViewportClient.h"
#include "Framework/Application/SlateApplication.h"
#include "Rendering/MonaNullRenderer.h"
#include "MonaTestRenderer.h"
#include "ApplicationCoreGlobals.h"
#include "CoreGlobals.h"
#include "RDG/RDGDiagnostics.h"
#include "RHI.h"
#include "RHIContext.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "IRendererModule.h"
#include "RendererModule.h"
#include "Rendering/SceneInterface.h"
#include "Rendering/MonaRHIRenderer.h"
#include "Rendering/MonaRHIResource.h"
#include "MonaViewportTestAccess.h"
#include "Rendering/MonaSurfaceSubmission.h"
#include "Window/GenericWindow.h"
#include "Rendering/ViewportPresentation.h"

namespace Durin
{
	namespace
	{
		class FViewportTestBuffer final : public FRHIBuffer
		{
		public:
			FViewportTestBuffer() : FRHIBuffer(FRHIBufferCreateDesc::CreateVertex("ViewportTestUpload", 4)) {}
		};
	}

	TEST_F(FSceneViewportResourceTests, StopKeepsPlayWorldReachableUntilRenderFenceCompletes)
	{
		Tests::FActorEditorFixture Fixture;
		auto* Editor = Fixture.GetEditor();
		auto* EditorWorld = Fixture.GetWorld();
		const FPlayRequest Request{.SourceLevel = EditorWorld->GetPersistentLevel(), .GameMode = nullptr};
		ASSERT_TRUE(Editor->StartPlaySession(Request));
		TWeakObjectPtr<DWorld> Play(Editor->GetPlayWorld());
		ASSERT_TRUE(Play.Get());

		std::promise<void> Release;
		ENQUEUE_RENDER_COMMAND(HoldPlayFrame)([Ready = Release.get_future().share()](FRHICommandListImmediate&) {
			EXPECT_EQ(Ready.wait_for(std::chrono::seconds(10)), std::future_status::ready);
		});
		Editor->RequestStopPlaySession();
		Editor->Tick(0.f, false);
		EXPECT_EQ(Editor->GetWorld(), EditorWorld);
		EXPECT_FALSE(Editor->IsPlaying());
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_NE(Play.Get(), nullptr);

		Release.set_value();
		FlushRenderingCommands();
		Editor->Tick(0.f, false);
		CollectGarbage(EObjectFlags::Standalone);
		EXPECT_EQ(Play.Get(), nullptr);
	}

	namespace
	{
		class FInputRecorder final : public Mona::FMonaGameEventHandler
		{
		public:
			std::vector<EKey> Down, Up;
			std::vector<uint32> Text;
			std::vector<EMouseButton> Released;
			int Wheels = 0;
			int Losses = 0;

			auto OnWindowFocused(const std::shared_ptr<FGenericWindow>&, bool bFocused) -> void override
			{
				if (!bFocused) ++Losses;
			}
			auto OnMouseUp(const std::shared_ptr<FGenericWindow>&, EMouseButton Button, FVector2d) -> bool override
			{
				Released.push_back(Button);
				return true;
			}
			auto OnMouseWheel(const std::shared_ptr<FGenericWindow>&, double, double) -> bool override
			{
				++Wheels;
				return true;
			}

			auto OnKeyDown(const std::shared_ptr<FGenericWindow>&, EKey Key, EKeyModFlags, bool) -> bool override
			{
				Down.push_back(Key);
				return true;
			}
			auto OnKeyUp(const std::shared_ptr<FGenericWindow>&, EKey Key, EKeyModFlags) -> bool override
			{
				Up.push_back(Key);
				return true;
			}
			auto OnKeyChar(const std::shared_ptr<FGenericWindow>&, uint32 Codepoint) -> bool override
			{
				Text.push_back(Codepoint);
				return true;
			}
		};
	}

	TEST_F(FSceneViewportResourceTests, CleanPaneRenewsCameraPreviewWithoutRebindingTheMainSceneGeneration)
	{
		using namespace LevelEditor;
		FLevelEditorContext Context;
		auto Commands = std::make_shared<FLevelEditorCommands>(Context, nullptr);
		FLevelEditorViewportClient Client;
		Client.BindCommands(Commands);
		auto Scene = std::make_shared<MLevelViewport>();
		auto Preview = std::make_shared<MCameraPreview>();
		auto Main = FSceneViewport::CreateOffscreen(nullptr, Scene);
		auto Camera = FSceneViewport::CreateOffscreen(nullptr, Preview);
		Main->SetSceneGeneration(5);
		Camera->SetSceneGeneration(7);
		auto Pane = std::make_shared<MLevelViewportPane>();
		auto Options = std::make_shared<FViewportRenderOptions>([&] { return FViewportRenderTarget{&Client, &Client}; });
		Pane->Build(Scene, Preview, Commands, Client.GetGizmoActions(), Options);
		Pane->Refresh(true, "Ready", 60);
		Pane->SetCamera("Camera", 16.f / 9);
		FMonaWidgetRoot Root;
		const FVector2f Size{640, 360};
		ASSERT_TRUE(Root.SetContent(Pane));
		ASSERT_TRUE(Root.SetSurface(Size, 1.5f));
		Mona::FMonaElementBatcher Batcher;
		auto Submit = [&] {
			return Batcher.AddCachedElements(Root.Update(0), Size, Size * 1.5f, &Root);
		};
		const auto First = Submit();
		ASSERT_EQ(First.Receipts.size(), 2u);
		EXPECT_TRUE(Main->ConsumeDisplayRequest());
		EXPECT_TRUE(Camera->ConsumeDisplayRequest());
		const auto Elements = Root.GetSnapshot();
		auto PreviewImage = [](const auto& Submission) {
			return std::ranges::any_of(Submission.BatchData.GetQuads(), [](const auto& Quad) {
				return Quad.Source == Mona::FMonaQuadInstance::Image && !Quad.Shape.IsPlain();
			});
		};
		EXPECT_TRUE(PreviewImage(First));
		const auto Texture = Camera->GetDisplayTexture();
		Camera->SetSceneGeneration(8);
		const auto Second = Submit();
		EXPECT_EQ(Root.GetSnapshot(), Elements);
		EXPECT_EQ(Camera->GetDisplayTexture(), Texture);
		EXPECT_TRUE(PreviewImage(Second));
		EXPECT_TRUE(Main->ConsumeDisplayRequest());
		EXPECT_TRUE(Camera->ConsumeDisplayRequest());
		ASSERT_EQ(Second.Receipts.size(), 2u);
		EXPECT_EQ(First.Receipts[0], Main->GetOutputReceipt());
		EXPECT_EQ(Second.Receipts[0], First.Receipts[0]);
		EXPECT_NE(First.Receipts[1], Second.Receipts[1]);
		EXPECT_EQ(Second.Receipts[1], Camera->GetOutputReceipt());
		Pane->Refresh(true, "Ready", 120);
		const auto Updated = Root.Update(0);
		ASSERT_NE(Updated, Elements);
		const auto Partial = Submit();
		EXPECT_TRUE(PreviewImage(Partial));
		EXPECT_EQ(Partial.Receipts, Second.Receipts);
		EXPECT_TRUE(Main->ConsumeDisplayRequest());
		EXPECT_TRUE(Camera->ConsumeDisplayRequest());
		EXPECT_EQ(Root.Update(0), Updated);
		Root.RequestFullRebuild();
		const auto Rebuilt = Root.Update(0);
		ASSERT_EQ(Updated->size(), Rebuilt->size());
		for (size_t I = 0; I < Updated->size(); ++I)
		{
			EXPECT_EQ((*Updated)[I].Bounds.Min, (*Rebuilt)[I].Bounds.Min);
			EXPECT_EQ((*Updated)[I].Bounds.Max, (*Rebuilt)[I].Bounds.Max);
			const auto& Text = (*Updated)[I].GetText();
			const auto& Reference = (*Rebuilt)[I].GetText();
			ASSERT_EQ(bool(Text), bool(Reference));
			if (Text) EXPECT_EQ(Text->Size, Reference->Size);
		}
		Pane->SetCamera({}, 0);
		const auto Hidden = Submit();
		EXPECT_TRUE(Main->ConsumeDisplayRequest());
		EXPECT_FALSE(Camera->ConsumeDisplayRequest());
		ASSERT_EQ(Hidden.Receipts.size(), 1u);
		EXPECT_EQ(Hidden.Receipts.front(), Main->GetOutputReceipt());
	}

	TEST_F(FSceneViewportResourceTests, RetainedPaneRoutesCommandsAndPicksOnlyTheDockedImage)
	{
		using namespace LevelEditor;
		FLevelEditorContext Context;
		auto Commands = std::make_shared<FLevelEditorCommands>(Context, nullptr);
		FLevelEditorViewportClient Client;
		Client.BindCommands(Commands);
		ASSERT_TRUE(Commands->Bindings.SetActiveChord(Commands->Rotate, {}));
		ASSERT_TRUE(Commands->Bindings.SetActiveChord(Commands->Scale, {EKey::R, EKeyModFlags::Control}));
		int Frames = 0;
		ASSERT_TRUE(Commands->Viewport.TryMapAction(Commands->FocusSelection, {[&] { ++Frames; }}));
		auto Pane = std::make_shared<MLevelViewportPane>();
		auto Scene = std::make_shared<MLevelViewport>();
		auto Preview = std::make_shared<MCameraPreview>();
		auto Options = std::make_shared<FViewportRenderOptions>([&] { return FViewportRenderTarget{&Client, &Client}; });
		Pane->Build(Scene, Preview, Commands, Client.GetGizmoActions(), Options);
		FMonaWidgetRoot Root;
		FEditorStyle Publisher;
		FEditorTheme Theme;
		ASSERT_TRUE(Publisher.Publish(Theme));
		Root.SetStyleSource(Publisher.GetSource());
		auto Click = [&](FVector2f Point) {
			Root.Dispatch({EMonaInput::Down, Point});
			Root.Dispatch({EMonaInput::Up, Point});
		};
		auto Tool = [&](FName Name, float Scale) {
			const float Y = Scene->GetArrangedGeometry().Bounds.Min.y - 14;
			for (float X = 1; X < 640; X += 4)
				for (auto Hit = Root.Pick({X * Scale, Y * Scale}); Hit; Hit = Hit->GetParent())
					if (Hit->GetName() == Name)
					{
						Click({X * Scale, Y * Scale});
						const auto Input = Scene->Sample();
						EXPECT_FALSE(Input.bLeftMousePressed);
						EXPECT_TRUE(Input.PressedKeys.empty());
						return;
					}
			FAIL() << Name.ToString();
		};
		for (const auto [Scale, Left] : {std::pair{2.f, 12.f}, std::pair{1.5f, 256.f}})
		{
			auto Host = std::make_shared<MSizeBox>();
			ASSERT_TRUE(Root.SetContent(Host));
			ASSERT_TRUE(Root.SetSurface({640, 360}, Scale));
			ASSERT_TRUE(Host->SetContent(Pane, {.Padding = {Left, 22, 8, 8}}));
			Pane->Refresh(true, "Ready", 59.9f);
			Pane->SetCamera("Camera", 16.f / 9);
			Root.Update();
			// The dock width determines the compact toolbar attributes on the next frame.
			Root.Update();
			const auto SceneBounds = Scene->GetArrangedGeometry().Bounds;
			auto Rate = std::dynamic_pointer_cast<MLabel>(Root.Pick(
				FVector2f{SceneBounds.Max.x - 20, SceneBounds.Min.y - 14} * Scale));
			ASSERT_TRUE(Rate);
			EXPECT_EQ(Rate->GetText(), "60 FPS");
			EXPECT_EQ(Rate->GetArrangedGeometry().Bounds, Rate->GetArrangedGeometry().Clip);
			Tool("Rotate", Scale);
			EXPECT_EQ(Client.GetTransformGizmo().GetMode(), ETransformGizmoMode::Rotate);
			Tool("Scale", Scale);
			EXPECT_EQ(Client.GetTransformGizmo().GetMode(), ETransformGizmoMode::Scale);
			Tool("Frame", Scale);
			EXPECT_TRUE(Scene->HasFocus());
			const auto Card = Preview->GetArrangedGeometry();
			ASSERT_TRUE(Card.IsArranged());
			EXPECT_NEAR(Card.GetLocalSize().x / Card.GetLocalSize().y, 16.f / 9, .001f);
			const auto Center = (Card.Bounds.Min + Card.Bounds.Max) * .5f;
			EXPECT_EQ(Root.Pick(Center * Scale), Preview);
			Click(Center * Scale);
			Click(FVector2f{Center.x, Card.Bounds.Min.y - 8} * Scale);
			EXPECT_FALSE(Scene->Sample().bLeftMousePressed);
			const auto Bounds = Scene->GetArrangedGeometry().Bounds;
			EXPECT_EQ(Bounds.Min.x, Left);
			const auto Point = Bounds.Min + FVector2f{40, 32};
			ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, Point * Scale}));
			const auto Input = Scene->Sample();
			EXPECT_TRUE(Input.bLeftMousePressed);
			EXPECT_EQ(Input.MousePosition, FVector2f(40, 32) * Scale);
			EXPECT_EQ(Input.ViewportSize, (Bounds.Max - Bounds.Min) * Scale);
			Root.Dispatch({EMonaInput::Up, Point * Scale});
			for (auto State : {MLevelViewport::EPlayState::Running, MLevelViewport::EPlayState::Paused})
			{
				Scene->SetPlayState(State);
				const auto Paint = Root.Update();
				const auto Tint = State == MLevelViewport::EPlayState::Running ? Theme.Running : Theme.Warning;
				EXPECT_EQ(std::ranges::count_if(*Paint, [&](const FMonaDrawElement& Box) {
					return Box.Bounds == Bounds && Box.Shape.OutlineColor == Tint && Box.Shape.OutlineWidth == 2;
				}), 1);
				EXPECT_EQ(Root.Pick(Point * Scale), Scene);
			}
			Scene->SetPlayState(MLevelViewport::EPlayState::Editing);
			Pane->SetCamera({}, 0);
			Root.Update();
			EXPECT_EQ(Root.Pick(Center * Scale), Scene);
			Pane->Refresh(false, "Playing", 120);
			Root.Update();
			EXPECT_EQ(Rate->GetText(), "120 FPS");
			EXPECT_EQ(Scene->GetArrangedGeometry().Bounds, SceneBounds);
			Pane->Refresh(false, "Paused", 30);
			Root.Update();
			EXPECT_EQ(Rate->GetText(), "30 FPS");
			const auto Mode = Client.GetTransformGizmo().GetMode();
			Tool("Rotate", Scale);
			EXPECT_EQ(Client.GetTransformGizmo().GetMode(), Mode);
			Tool("Frame", Scale);
			ASSERT_TRUE(Root.SetSurface({Left + 128, 360}, Scale));
			Root.Update();
			Root.Update();
			Tool("ViewportOverflow", Scale);
			ASSERT_TRUE(Root.GetPopupAnchor());
			Root.Dispatch({EMonaInput::KeyDown, {}, EKey::Enter});
			EXPECT_TRUE(Pane->TakeStatisticsToggle());
			ASSERT_TRUE(Host->SetContent(nullptr));
			Root.Update();
			EXPECT_FALSE(Scene->IsMounted());
		}
		EXPECT_EQ(Frames, 2);
	}

	TEST(FLevelViewportTests, FrameSummaryTogglesWithoutForwardingInputOrResizingTheScene)
	{
		using namespace LevelEditor;
		auto Options = std::make_shared<FViewportRenderOptions>([] { return FViewportRenderTarget{}; });
		auto Pane = std::make_shared<MLevelViewportPane>();
		auto Scene = std::make_shared<MLevelViewport>();
		Pane->Build(Scene, std::make_shared<MCameraPreview>(), {}, {}, Options);
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetContent(Pane));
		ASSERT_TRUE(Root.SetSurface({620, 450}, 1.5f));
		Pane->Refresh(false, "Playing", 60);
		Root.Update();
		const auto Before = Scene->GetArrangedGeometry().Bounds;
		auto Click = [&](FName Name, float X) {
			for (float Y = 2; Y < 450; Y += 4)
				for (auto Hit = Root.Pick(FVector2f{X, Y} * 1.5f); Hit; Hit = Hit->GetParent())
					if (Hit->GetName() == Name)
					{
						auto Point = FVector2f{X, Y} * 1.5f;
						Root.Dispatch({EMonaInput::Down, Point});
						Root.Dispatch({EMonaInput::Up, Point});
						return true;
					}
			return false;
		};
		ASSERT_TRUE(Click("ViewportStatistics", 590));
		EXPECT_TRUE(Pane->TakeStatisticsToggle());
		EXPECT_FALSE(Pane->TakeStatisticsToggle());
		ASSERT_TRUE(Pane->ShowStatistics(true));
		FSceneViewStatistics Sample;
		Sample.StaticMesh.Triangles = 2300;
		Pane->UpdateStatistics(&Sample, 16.7f);
		Root.Update();
		EXPECT_EQ(Scene->GetArrangedGeometry().Bounds, Before);
		EXPECT_NE(Root.Pick(FVector2f{520, 70} * 1.5f), Scene);
		ASSERT_TRUE(Click("OpenRenderingDiagnostics", 520));
		EXPECT_TRUE(Pane->TakeDetailsRequest());
		EXPECT_FALSE(Scene->Sample().bLeftMousePressed);
		ASSERT_TRUE(Root.SetSurface({620, 150}, 1.5f));
		Root.Update();
		EXPECT_FALSE(Pane->ShowStatistics(true));
		Root.Update();
		EXPECT_EQ(Root.Pick(FVector2f{520, 70} * 1.5f), Scene);
	}

	TEST(FLevelViewportTests, DiagnosticsWaitForPublicationAndDoNotRetryFailedCaptures)
	{
		LevelEditor::Diagnostics::FCaptureState State;
		EXPECT_TRUE(State.Update(0, false, false));
		EXPECT_FALSE(State.Update(0, false, true));
		EXPECT_FALSE(State.Update(1, false, false));
		EXPECT_FALSE(State.Pending);
		EXPECT_FALSE(State.Update(1, false, false));
		EXPECT_TRUE(State.Update(1, false, true));
		EXPECT_FALSE(State.Update(2, true, false));
		EXPECT_FALSE(State.Pending);
		EXPECT_FALSE(State.Update(2, true, false));
		EXPECT_TRUE(State.Update(2, true, true));
	}

	TEST(FLevelViewportTests, DiagnosticsFilterKeepsOnlyDirectNeighborsByDeclaration)
	{
		FRDGCapture Graph;
		Graph.Passes = {{.Name = "Setup", .DeclarationIndex = 8}, {.Name = "Sky", .DeclarationIndex = 2},
			{.Name = "Bloom", .DeclarationIndex = 19}, {.Name = "Copy", .DeclarationIndex = 3}};
		Graph.Dependencies = {{8, 2}, {2, 19, "Color"}, {19, 3}, {99, 3}};
		const LevelEditor::Diagnostics::FPassFilter Filter(Graph, "BLOom");
		EXPECT_EQ(Filter.Passes, (std::vector<size_t>{1, 2, 3}));
		EXPECT_FALSE(Filter.Matches[1]);
		EXPECT_TRUE(Filter.Matches[2]);
		EXPECT_EQ(Filter.Rows[Filter.Find(19)], 1u);
		EXPECT_EQ(Filter.Find(99), Graph.Passes.size());
		EXPECT_TRUE(LevelEditor::Diagnostics::FPassFilter(Graph, "missing").Passes.empty());
	}

	TEST(FLevelViewportTests, DiagnosticsLayerPassesByDependencyAndGroupParallelLinks)
	{
		FRDGCapture Graph;
		Graph.Passes = {{.Name = "Composite", .DeclarationIndex = 7}, {.Name = "Shadow", .DeclarationIndex = 9},
			{.Name = "Depth", .DeclarationIndex = 2}, {.Name = "Color", .DeclarationIndex = 5}};
		Graph.Dependencies = {{9, 7}, {2, 5, "Depth"}, {5, 7, "Color"}, {5, 7, "Normals"}, {2, 9}};
		const LevelEditor::Diagnostics::FPassFilter Layout(Graph, "");
		EXPECT_EQ(Layout.Columns, (std::vector<size_t>{2, 1, 0, 1}));
		EXPECT_NE(Layout.Lanes[1], Layout.Lanes[3]);
		ASSERT_EQ(Layout.Links.size(), 4u);
		EXPECT_EQ(Layout.Links.back().Reasons, "Color\nNormals");
	}

	TEST(FLevelViewportTests, DiagnosticsAlignParallelPassChainsAcrossColumns)
	{
		FRDGCapture Graph;
		Graph.Passes = {{.Name = "Depth"}, {.Name = "Color", .DeclarationIndex = 1},
			{.Name = "ResolveColor", .DeclarationIndex = 2}, {.Name = "ResolveDepth", .DeclarationIndex = 3}};
		Graph.Dependencies = {{1, 2}, {0, 3}};
		const LevelEditor::Diagnostics::FPassFilter Layout(Graph, "");
		EXPECT_EQ(Layout.Lanes[0], Layout.Lanes[3]);
		EXPECT_EQ(Layout.Lanes[1], Layout.Lanes[2]);
	}

	TEST(FLevelViewportTests, DiagnosticsDistinguishAtlasLoadsFromReadsAndMixedLinks)
	{
		using namespace LevelEditor::Diagnostics;
		FRDGCapture Graph;
		Graph.Passes = {{.Name = "First"}, {.Name = "Second", .DeclarationIndex = 1},
			{.Name = "Lighting", .DeclarationIndex = 2}};
		Graph.Resources = {{.Name = "Atlas"}, {.ResourceId = 1, .Name = "Color"}};
		Graph.Parameters = {
			{.bPresent = true, .ResourceId = 0, .Use = ERDGUse::Write},
			{.PassDeclarationIndex = 1, .bPresent = true, .ResourceId = 0,
				.Use = ERDGUse::ReadWrite, .Access = ERHIAccess::DepthStencilReadWrite},
			{.PassDeclarationIndex = 1, .bPresent = true, .ResourceId = 1, .Use = ERDGUse::Write},
			{.PassDeclarationIndex = 2, .bPresent = true, .ResourceId = 0, .Use = ERDGUse::Read},
			{.PassDeclarationIndex = 2, .bPresent = true, .ResourceId = 1, .Use = ERDGUse::Write}};
		Graph.Dependencies = {{0, 1, "Atlas"}, {0, 2}, {1, 2, "Atlas"}, {1, 2, "Color"}};
		const FPassFilter Layout(Graph, "");
		ASSERT_EQ(Layout.Links.size(), 3u);
		EXPECT_EQ(Layout.Links[0].Kind, ELinkKind::WriteOrder);
		EXPECT_TRUE(Layout.Links[0].Reasons.contains("Load"));
		EXPECT_EQ(Layout.Links[1].Kind, ELinkKind::Other);
		EXPECT_EQ(Layout.Links[2].Kind, ELinkKind::Data);
		EXPECT_TRUE(Layout.Links[2].Reasons.contains("Write order"));

		const FPassFilter Data(Graph, "", true);
		EXPECT_EQ(Data.Passes, Layout.Passes);
		EXPECT_EQ(Data.Columns, (std::vector<size_t>{0, 0, 1}));
		ASSERT_EQ(Data.Links.size(), 1u);
		EXPECT_EQ(Data.Links.front().Reasons, "Data · Atlas");
		EXPECT_EQ(Data.Links.front().Resources, (std::vector<uint32>{0}));
		EXPECT_EQ(Data.ResourceUsers, Layout.ResourceUsers);
		EXPECT_EQ(Data.ResourceUsers[0].at(0), ERDGUse::Write);
		EXPECT_EQ(Data.ResourceUsers[0].at(1), ERDGUse::ReadWrite);
		EXPECT_EQ(Data.ResourceUsers[0].at(2), ERDGUse::Read);
	}

	TEST(FLevelViewportTests, DiagnosticsCanvasNavigatesPassesAndWires)
	{
		auto Graph = std::make_shared<FRDGCapture>();
		Graph->Passes = {{.Name = "Depth"}, {.Name = "Lighting", .DeclarationIndex = 1}};
		Graph->Dependencies = {{0, 1, "SceneDepth"}};
		Graph->Resources = {{.Name = "SceneDepth"}};
		Graph->Parameters = {{.bPresent = true, .ResourceId = 0, .Use = ERDGUse::Write},
			{.PassDeclarationIndex = 1, .bPresent = true, .ResourceId = 0, .Use = ERDGUse::Read}};
		auto Canvas = std::make_shared<LevelEditor::MPassDiagram>(Graph, "");
		FMonaWidgetRoot Root;
		FEditorStyle Publisher;
		ASSERT_TRUE(Publisher.Publish(FEditorTheme{}));
		Root.SetStyleSource(Publisher.GetSource());
		ASSERT_TRUE(Root.SetSurface({600, 240}, 1));
		ASSERT_TRUE(Root.SetContent(Canvas));
		auto ExpectLabels = [&] {
			auto Paint = Root.Update();
			EXPECT_GE(std::ranges::count_if(*Paint, [](const auto& Element) {
				return Element.GetText() && Element.GetText()->Mask;
			}), 4);
		};
		ExpectLabels();
		auto Hover = [&](float X, std::string_view Name) {
			for (float Y = 8; Y < 240; Y += 4)
			{
				Root.Dispatch({EMonaInput::Move, {X, Y}});
				if (auto Tip = Canvas->GetToolTip(); Tip && Tip->Text.contains(Name)) return Y;
			}
			return -1.f;
		};
		EXPECT_GT(Hover(300, "Data · SceneDepth"), 0);
		Canvas->SetResource(0, true);
		EXPECT_GT(Hover(465, "Reads  SceneDepth"), 0);
		EXPECT_GT(Hover(135, "Writes  SceneDepth"), 0);
		EXPECT_EQ(Canvas->Selection(), 0u);
		int Restored = 0;
		Canvas->OnPassSelected = [&] { ++Restored; };
		Root.Dispatch({EMonaInput::Down, {8, 8}});
		Root.Dispatch({EMonaInput::Move, {28, 8}});
		Root.Dispatch({EMonaInput::Up, {28, 8}});
		EXPECT_EQ(Restored, 0);
		Root.Dispatch({EMonaInput::Down, {8, 8}});
		Root.Dispatch({EMonaInput::Up, {8, 8}});
		EXPECT_EQ(Restored, 1);
		Canvas->OnPassSelected = {};
		Canvas->SetResource({}, false);
		Canvas->Fit();
		const float Y = Hover(465, "Lighting");
		ASSERT_GT(Y, 0);
		ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Down, .Position = {465, Y}, .bDoubleClick = true}));
		Root.Dispatch({EMonaInput::Up, {465, Y}});
		EXPECT_EQ(Canvas->Selection(), 1u);
		ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Wheel, .Position = {465, Y}, .WheelDelta = 2}));
		EXPECT_GT(Hover(465, "Lighting"), 0);
		ASSERT_TRUE(Root.Dispatch({EMonaInput::MiddleDown, {465, Y}}));
		Root.Dispatch({EMonaInput::Move, {70, Y}});
		Root.Dispatch({EMonaInput::MiddleUp, {70, Y}});
		EXPECT_LT(Hover(465, "Lighting"), 0);
		Canvas->Fit();
		ExpectLabels();
		EXPECT_GT(Hover(465, "Lighting"), 0);
		Canvas = std::make_shared<LevelEditor::MPassDiagram>(Graph, "light");
		ASSERT_TRUE(Root.SetContent(Canvas));
		Root.Update();
		Root.Dispatch({EMonaInput::Move, {300, 120}});
		ASSERT_TRUE(Canvas->GetToolTip());
		EXPECT_TRUE(Canvas->GetToolTip()->Text.starts_with("Lighting"));
	}

	TEST(FLevelViewportTests, DiagnosticsFitKeepsMultiwordPassLabelsReadable)
	{
		auto Graph = std::make_shared<FRDGCapture>();
		for (uint32 I = 0; I < 8; ++I)
		{
			Graph->Passes.push_back({.Name = I % 2 ? "Scene.FilterHorizontal" : "Scene.FilterVertical", .DeclarationIndex = I});
			if (I) Graph->Dependencies.push_back({I - 1, I});
		}
		auto Canvas = std::make_shared<LevelEditor::MPassDiagram>(Graph, "");
		FMonaWidgetRoot Root;
		FEditorStyle Publisher;
		ASSERT_TRUE(Publisher.Publish(FEditorTheme{}));
		Root.SetStyleSource(Publisher.GetSource());
		ASSERT_TRUE(Root.SetSurface({900, 600}, 1));
		ASSERT_TRUE(Root.SetContent(Canvas));
		Canvas->Fit();
		auto Paint = Root.Update();
		EXPECT_GE(std::ranges::count_if(*Paint, [](const auto& Element) {
			return Element.GetText() && Element.GetText()->Mask;
		}), 16);
		Root.Dispatch({EMonaInput::Move, {833, 258}});
		ASSERT_TRUE(Canvas->GetToolTip());
		EXPECT_TRUE(Canvas->GetToolTip()->Text.starts_with("Scene.FilterHorizontal"));
	}

	TEST(FLevelViewportTests, DiagnosticsMapNavigatesLongGraphsWithoutChangingSelection)
	{
		auto Graph = std::make_shared<FRDGCapture>();
		for (uint32 I = 0; I < 16; ++I)
		{
			Graph->Passes.push_back({.Name = std::format("Pass {}", I), .DeclarationIndex = I});
			if (I) Graph->Dependencies.push_back({I - 1, I});
		}
		auto Canvas = std::make_shared<LevelEditor::MPassDiagram>(Graph, "");
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({900, 600}, 1));
		ASSERT_TRUE(Root.SetContent(Canvas));
		Root.Update();
		const auto Selected = Canvas->Selection();
		ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {16, 558}}));
		Root.Dispatch({EMonaInput::Move, {882, 558}});
		Root.Dispatch({EMonaInput::Up, {882, 558}});
		Root.Update();
		EXPECT_EQ(Canvas->Selection(), Selected);
		Root.Dispatch({EMonaInput::Move, {800, 258}});
		ASSERT_TRUE(Canvas->GetToolTip());
		EXPECT_TRUE(Canvas->GetToolTip()->Text.starts_with("Pass 15"));
	}

	TEST(FLevelViewportTests, DiagnosticsShowUncappedTimingsWithoutSceneStatistics)
	{
		using namespace LevelEditor::Diagnostics;
		FEngineFrameTiming Timing{.FrameIntervalMilliseconds = 10, .EngineTickMilliseconds = 2.5f,
			.RenderSyncWaitMilliseconds = 12};
		auto Rows = Overview({}, Timing, 100, nullptr);
		auto Tick = std::ranges::find(Rows, "Engine tick", &FMetric::Label);
		auto Wait = std::ranges::find(Rows, "Render sync wait", &FMetric::Label);
		ASSERT_NE(Tick, Rows.end());
		ASSERT_NE(Wait, Rows.end());
		EXPECT_EQ(Tick->Value, "2.50 ms");
		EXPECT_EQ(Wait->Value, "12.00 ms");
	}

	TEST(FLevelViewportTests, DiagnosticsSwitchPagesAndRemoveStaleCapture)
	{
		using namespace LevelEditor;
		auto Panel = std::make_shared<FMonaRenderingDiagnostics>();
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetSurface({360, 620}, 1));
		auto Body = std::make_shared<MVerticalBox>();
		Panel->Build(*Body);
		ASSERT_TRUE(Root.SetContent(Body));
		Root.Update();
		FSceneViewportStatisticsSnapshot Stats{.bAvailable = true};
		auto Capture = std::make_shared<FRDGCapture>();
		Capture->Passes = {{.Name = "GBuffer"}, {.Name = "Lighting", .DeclarationIndex = 1}};
		Capture->Dependencies = {{0, 1, "SceneColor"}};
		Capture->Resources = {{.Name = "LightGrid"}};
		Capture->Parameters = {{.PassDeclarationIndex = 1, .bPresent = true, .ResourceId = 0}};
		FSceneViewportRenderGraphSnapshot Graph{.Capture = Capture, .Revision = 1, .bAvailable = true};
		auto Update = [&] {
			Panel->RefreshCapture(Graph, false, true);
			if (Panel->NeedsMetrics(1))
				Panel->RefreshMetrics(1, Stats, {}, 60, Graph.Capture.get());
			Root.Update();
		};
		auto Click = [&](FName Name) {
			const auto Bounds = Body->GetArrangedGeometry().Bounds;
			for (float Y = 4; Y < Bounds.Max.y; Y += 6)
				for (float X = 6; X < Bounds.Max.x; X += 16)
					for (auto Hit = Root.Pick({X, Y}); Hit; Hit = Hit->GetParent())
						if (Hit->GetName() == Name)
						{
							Root.Dispatch({EMonaInput::Down, {X, Y}});
							Root.Dispatch({EMonaInput::Up, {X, Y}});
							Update();
							return true;
						}
			return false;
		};
		auto FindTip = [&](std::string_view Name, float X = 100) -> std::weak_ptr<MWidget> {
			for (float Y = 4; Y < Body->GetArrangedGeometry().Bounds.Max.y; Y += 4)
				for (auto Hit = Root.Pick({X, Y}); Hit; Hit = Hit->GetParent())
					if (auto Tip = Hit->GetToolTip(); Tip && Tip->Text.starts_with(Name)) return Hit;
			return {};
		};
		Update();
		EXPECT_FALSE(Panel->NeedsMetrics(1.01));
		EXPECT_TRUE(Panel->NeedsMetrics(1.01, true));
		EXPECT_TRUE(Panel->NeedsMetrics(1.25));
		auto TimingVisible = [&] { return !FindTip("Main-thread elapsed time inside", 42).expired(); };
		ASSERT_TRUE(TimingVisible());
		ASSERT_TRUE(Click("Frame timing"));
		EXPECT_FALSE(TimingVisible());
		ASSERT_TRUE(Click("Scene"));
		ASSERT_TRUE(Click("Visibility"));
		ASSERT_TRUE(Root.SetSurface({1280, 800}, 1));
		Update();
		ASSERT_TRUE(Click("Render Graph"));
		EXPECT_FALSE(Panel->NeedsMetrics(10));
		ASSERT_TRUE(Click("FitGraph"));
		ASSERT_TRUE(Click("Downstream"));
		EXPECT_TRUE(FindTip("To  Lighting", 990).expired());
		ASSERT_TRUE(Click("Downstream"));
		auto Follow = [&](std::string_view Tip, float X = 990) {
			auto Jump = FindTip(Tip, X).lock();
			if (!Jump) return false;
			const auto Bounds = Jump->GetArrangedGeometry().Bounds;
			const auto Point = (Bounds.Min + Bounds.Max) * .5f;
			Root.Dispatch({EMonaInput::Down, Point});
			Root.Dispatch({EMonaInput::Up, Point});
			Update();
			return true;
		};
		ASSERT_TRUE(Click("Resources"));
		ASSERT_TRUE(Follow("LightGrid", 100));
		EXPECT_FALSE(FindTip("Go to Lighting", 990).expired());
		ASSERT_TRUE(Click("PassGraph"));
		EXPECT_FALSE(FindTip("Go to Lighting", 990).expired());
		ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::KeyDown, .Key = EKey::Escape}));
		Update();
		EXPECT_TRUE(FindTip("Go to Lighting", 990).expired());
		ASSERT_TRUE(Click("Resources"));
		ASSERT_TRUE(Follow("LightGrid", 100));
		ASSERT_TRUE(Click("PassGraph"));
		ASSERT_TRUE(Click("PassDataOnly"));
		EXPECT_FALSE(FindTip("Go to Lighting", 990).expired());
		ASSERT_TRUE(Click("PassDataOnly"));
		ASSERT_TRUE(Click("PassList"));
		EXPECT_FALSE(FindTip("Go to Lighting", 990).expired());
		ASSERT_TRUE(Click("BackToPass"));
		EXPECT_FALSE(FindTip("To  Lighting", 990).expired());
		auto Pass = FindTip("GBuffer");
		ASSERT_FALSE(Pass.expired());
		Update();
		EXPECT_EQ(Pass.lock(), FindTip("GBuffer").lock());
		ASSERT_TRUE(Follow("To  Lighting"));
		ASSERT_TRUE(Follow("Show passes using LightGrid"));
		ASSERT_TRUE(Click("BackToPass"));
		EXPECT_FALSE(FindTip("From  GBuffer", 990).expired());
		ASSERT_TRUE(Follow("Show passes using LightGrid"));
		ASSERT_TRUE(Follow("Go to Lighting"));
		EXPECT_FALSE(FindTip("From  GBuffer", 990).expired());
		EXPECT_EQ(Pass.lock(), FindTip("GBuffer").lock());
		ASSERT_TRUE(Click("PassGraph"));
		EXPECT_FALSE(FindTip("From  GBuffer", 990).expired());
		ASSERT_TRUE(Click("PassDataOnly"));
		EXPECT_TRUE(FindTip("From  GBuffer", 990).expired());
		ASSERT_TRUE(Click("PassNeighbors"));
		EXPECT_FALSE(FindTip("From  GBuffer", 990).expired());
		ASSERT_TRUE(Click("PassGraph"));
		EXPECT_TRUE(FindTip("From  GBuffer", 990).expired());
		ASSERT_TRUE(Click("PassDataOnly"));
		EXPECT_FALSE(FindTip("From  GBuffer", 990).expired());
		ASSERT_TRUE(Click("PassList"));
		Pass = FindTip("GBuffer");
		ASSERT_FALSE(Pass.expired());
		ASSERT_TRUE(Click("PassFilter"));
		ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = 'z'}));
		Root.Update();
		EXPECT_TRUE(Pass.expired());
		EXPECT_TRUE(FindTip("GBuffer").expired());
		ASSERT_TRUE(Click("Resources"));
		ASSERT_TRUE(Click("ResourceFilter"));
		ASSERT_TRUE(Root.Dispatch({.Type = EMonaInput::Character, .Codepoint = 'g'}));
		Update();
		ASSERT_TRUE(Follow("LightGrid", 100));
		ASSERT_TRUE(Follow("Go to Lighting"));
		EXPECT_FALSE(FindTip("From  GBuffer", 990).expired());
		ASSERT_TRUE(Click("CaptureNextFrame"));
		EXPECT_TRUE(Panel->TakeCaptureRequest());
		EXPECT_FALSE(Panel->TakeCaptureRequest());
		std::weak_ptr<const FRDGCapture> Previous = Capture;
		Capture.reset();
		Graph = {.Revision = 2};
		Update();
		EXPECT_TRUE(Previous.expired());
		EXPECT_FALSE(Click("PassFilter"));
		ASSERT_TRUE(Root.SetSurface({360, 620}, 1));
		Update();
		ASSERT_TRUE(Click("Overview"));
		EXPECT_FALSE(TimingVisible());
		ASSERT_TRUE(Click("Frame timing"));
		EXPECT_TRUE(TimingVisible());
	}

	TEST(FLevelViewportTests, RenderOptionsFollowViewportAndRejectRetiredPlayActions)
	{
		using namespace LevelEditor;
		Testing::RegisterMountPointForTests("/Engine/", FPaths::EngineContentDir());
		ASSERT_TRUE(RefreshAssetRegistry());
		struct FCleanup { ~FCleanup() { GetBufferVisualizationData().Shutdown(); } } Cleanup;
		FLevelEditorViewportClient Editor, Play;
		FViewportRenderTarget Target{&Editor, &Editor, nullptr, nullptr, ResolveViewportToolbarCapabilities(false, false, false)};
		auto Options = std::make_shared<FViewportRenderOptions>([&] { return Target; });
		auto Pane = std::make_shared<MLevelViewportPane>();
		auto Scene = std::make_shared<MLevelViewport>();
		Pane->Build(Scene, std::make_shared<MCameraPreview>(), {}, {}, Options);
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetContent(Pane));
		ASSERT_TRUE(Root.SetSurface({720, 620}, 1.5f));
		auto Update = [&] {
			Pane->Refresh(Target.Access.bCanEditScene, "Ready");
			Root.Update();
		};
		Update();
		auto Key = [&](EKey Code) {
			Root.Dispatch({EMonaInput::KeyDown, {}, Code});
			Root.Dispatch({EMonaInput::KeyUp, {}, Code});
			Root.Update();
		};
		auto Click = [&](FName Name) {
			for (float Y = 3; Y < 620; Y += 5)
				for (auto Hit = Root.Pick(FVector2f{42, Y} * 1.5f); Hit; Hit = Hit->GetParent())
					if (Hit->GetName() == Name)
					{
						const auto Bounds = Hit->GetArrangedGeometry().Clip;
						const auto Point = (Bounds.Min + Bounds.Max) * .75f;
						Root.Dispatch({EMonaInput::Down, Point});
						Root.Dispatch({EMonaInput::Up, Point});
						Root.Update();
						return true;
					}
			return false;
		};
		ASSERT_TRUE(Click("RenderOptions"));
		ASSERT_TRUE(Root.GetFocus());
		EXPECT_EQ(Root.GetFocus()->GetName(), FName("Shading"));
		ASSERT_TRUE(Click("Shading"));
		ASSERT_EQ(Root.GetMenuCount(), 2u);
		Key(EKey::Down);
		Key(EKey::Enter);
		Update();
		EXPECT_EQ(Root.GetMenuCount(), 1u);
		EXPECT_EQ(Editor.GetViewSettings().Mode.RenderMode, ERenderMode::Unlit);
		ASSERT_TRUE(Click("Rasterization"));
		Key(EKey::Down);
		Key(EKey::Enter);
		Update();
		EXPECT_EQ(Editor.GetViewSettings().Mode.RasterMode, ERasterMode::Wireframe);
		const bool Bloom = Editor.GetViewSettings().PostProcess.bEnableBloom;
		ASSERT_TRUE(Click("Bloom"));
		Update();
		EXPECT_NE(Editor.GetViewSettings().PostProcess.bEnableBloom, Bloom);
		ASSERT_TRUE(Click("ShowBuffers"));
		Update();
		ASSERT_TRUE(Click("Buffer Visualization"));
		Key(EKey::Enter);
		Update();
		EXPECT_TRUE(Editor.IsBufferVisualizationModeSelected({}));
		const auto& Slots = GetBufferVisualizationData().GetOverviewMaterials();
		auto& Overlay = Pane->GetBuffers();
		for (size_t I = 0; I < Slots.size(); ++I)
		{
			const auto Tile = GetBufferVisualizationTileRect({0, 0, 641, 321}, I);
			EXPECT_EQ(Overlay.Update(Editor, {0, 0, 641, 321}, {Tile.X + 5.f, Tile.Y + 5.f}, true), Slots[I]);
		}
		Update();
		ASSERT_TRUE(Click("Export display PNG"));
		Update();
		EXPECT_TRUE(Editor.IsCapturingBuffers());
		ASSERT_TRUE(Click("Cancel capture"));
		Update();
		EXPECT_FALSE(Editor.IsCapturingBuffers());
		ASSERT_TRUE(Click("Return to Scene"));
		Update();
		EXPECT_FALSE(Editor.GetViewSettings().bVisualizeBuffer);
		ASSERT_EQ(Root.GetMenuCount(), 1u);
		auto ScrollToAndClick = [&](FName Name) {
			for (int Step = 0; Step < 40; ++Step)
			{
				if (Click(Name)) return true;
				if (!Root.Dispatch({.Type = EMonaInput::Wheel, .Position = {96, 235}, .WheelDelta = -1})) break;
				Update();
			}
			return false;
		};
		const auto Near = Editor.GetNearClip();
		Editor.SetClipDistances(Near * 2.f, Editor.GetFarClip());
		ASSERT_NE(Editor.GetNearClip(), Near);
		ASSERT_TRUE(ScrollToAndClick("Restore View Defaults"));
		Update();
		EXPECT_EQ(Editor.GetNearClip(), Near);
		const bool Snapping = Editor.GetTransformGizmo().GetSnapSettings().bEnabled;
		ASSERT_TRUE(ScrollToAndClick("Snapping"));
		Update();
		EXPECT_NE(Editor.GetTransformGizmo().GetSnapSettings().bEnabled, Snapping);
		ASSERT_TRUE(ScrollToAndClick("Transform Space"));
		Key(EKey::Down);
		Key(EKey::Enter);
		Update();
		EXPECT_EQ(Editor.GetTransformGizmo().GetSpace(), ETransformGizmoSpace::Local);
		const bool Grid = Editor.IsGridVisible();
		ASSERT_TRUE(ScrollToAndClick("World Grid"));
		Update();
		EXPECT_NE(Editor.IsGridVisible(), Grid);
		EXPECT_FALSE(Editor.IsFullCameraFrustumVisible());
		ASSERT_TRUE(ScrollToAndClick("Full Camera Frustum"));
		Update();
		EXPECT_TRUE(Editor.IsFullCameraFrustumVisible());
		ASSERT_TRUE(ScrollToAndClick("Shadow"));
		Key(EKey::Down);
		Key(EKey::Enter);
		Update();
		EXPECT_EQ(Editor.GetViewSettings().DirectionalShadow.DiagnosticMode, EDirectionalShadowDiagnosticMode::ContactShadowContribution);
		ASSERT_TRUE(ScrollToAndClick("Reset Debug Views"));
		Update();
		EXPECT_EQ(Editor.GetViewSettings().DirectionalShadow.DiagnosticMode, EDirectionalShadowDiagnosticMode::Lit);
		Key(EKey::Escape);
		EXPECT_TRUE(Scene->HasFocus());
		EXPECT_FALSE(Scene->Sample().bLeftMousePressed);

		Target.Client = &Play;
		Target.Access = ResolveViewportToolbarCapabilities(true, true, true);
		Update();
		ASSERT_TRUE(Click("RenderOptions"));
		EXPECT_FALSE(Click("GPU Instance Culling"));
		EXPECT_FALSE(Click("ShowBuffers"));
		const bool FXAA = Play.GetViewSettings().PostProcess.bEnableFXAA;
		const bool EditorFXAA = Editor.GetViewSettings().PostProcess.bEnableFXAA;
		ASSERT_TRUE(Click("FXAA"));
		Update();
		EXPECT_NE(Play.GetViewSettings().PostProcess.bEnableFXAA, FXAA);
		EXPECT_EQ(Editor.GetViewSettings().PostProcess.bEnableFXAA, EditorFXAA);
		ASSERT_TRUE(Click("Shading"));
		Key(EKey::Down);
		Target.Client = &Editor;
		Target.Access = ResolveViewportToolbarCapabilities(false, false, false);
		Key(EKey::Enter);
		Update();
		EXPECT_EQ(Play.GetViewSettings().Mode.RenderMode, ERenderMode::Lit);
		EXPECT_EQ(Editor.GetViewSettings().Mode.RenderMode, ERenderMode::Unlit);
		EXPECT_TRUE(Scene->IsEnabled());
		EXPECT_TRUE(Scene->HasFocus());
	}

	TEST_F(FSceneViewportResourceTests, RetainedViewportExcludesToolbarAndConvertsPointersToPixels)
	{
		FMonaWidgetRoot Root;
		auto Host = std::make_shared<MSizeBox>();
		auto Image = std::make_shared<LevelEditor::MLevelViewport>();
		ASSERT_TRUE(Host->SetContent(Image, {.Padding = {10, 40, 10, 0}}));
		ASSERT_TRUE(Root.SetSurface({640, 360}, 1.5f) && Root.SetContent(Host));
		Root.Update();
		Root.Dispatch({EMonaInput::Down, {60, 30}});
		EXPECT_FALSE(Image->Sample().bLeftMousePressed);
		Root.Dispatch({EMonaInput::Up, {60, 30}});
		ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {60, 120}}, 1.));
		EXPECT_FALSE(Image->Sample().bLeftMouseDoubleClicked);
		ASSERT_TRUE(Root.Dispatch({EMonaInput::Up, {60, 120}}, 1.));
		ASSERT_TRUE(Root.Dispatch({EMonaInput::Down, {60, 120}}, 1.1));
		auto Press = Image->Sample();
		EXPECT_TRUE(Press.bLeftMouseDoubleClicked);
		EXPECT_FALSE(Image->Sample().bLeftMouseDoubleClicked);
		EXPECT_TRUE(Press.bLeftMousePressed && Press.bFocused && Press.bHovered);
		EXPECT_EQ(Press.MousePosition, FVector2f(45, 60));
		EXPECT_EQ(Press.ViewportSize, FVector2f(930, 480));
		EXPECT_EQ(Root.GetCapture(), Image);
		Root.Dispatch({EMonaInput::Move, {90, 135}});
		auto Move = Image->Sample();
		EXPECT_EQ(Move.MouseDelta, FVector2f(30, 15));
		EXPECT_FALSE(Move.bLeftMousePressed);
		Root.LoseCapture();
		EXPECT_TRUE(Image->Sample().bCancel);
		Root.Dispatch({EMonaInput::RightDown, {60, 120}});
		Root.Dispatch({EMonaInput::KeyDown, {}, EKey::W});
		auto Navigation = Image->Sample();
		EXPECT_TRUE(Navigation.bRightMouseDown && Navigation.bMoveForward);
		Root.Dispatch({EMonaInput::RightUp, {60, 120}});
		EXPECT_FALSE(Root.GetCapture());
		Root.CancelInteraction();
		EXPECT_FALSE(Image->Sample().bMoveForward);
	}

	TEST_F(FSceneViewportResourceTests, RightClickRequiresReleaseWithoutNavigation)
	{
		FMonaWidgetRoot Root;
		auto View = std::make_shared<LevelEditor::MLevelViewport>();
		ASSERT_TRUE(Root.SetSurface({640, 360}, 2) && Root.SetContent(View));
		Root.Update();
		auto Press = [&] { Root.Dispatch({EMonaInput::RightDown, {100, 80}}); };
		auto Release = [&] { Root.Dispatch({EMonaInput::RightUp, {100, 80}}); };
		Press();
		EXPECT_FALSE(View->TakeContextClick());
		Root.Dispatch({EMonaInput::Move, {102, 80}});
		EXPECT_EQ(View->Sample().MouseDelta, FVector2f(0));
		Release();
		EXPECT_EQ(View->TakeContextClick(), FVector2f(50, 40));
		EXPECT_FALSE(View->TakeContextClick());

		Press();
		Root.Dispatch({EMonaInput::Move, {102, 80}});
		Root.Dispatch({EMonaInput::Move, {108, 80}});
		EXPECT_EQ(View->Sample().MouseDelta, FVector2f(8, 0));
		Root.Dispatch({EMonaInput::Move, {100, 80}});
		Release();
		EXPECT_FALSE(View->TakeContextClick());
		Press();
		Root.Dispatch({EMonaInput::Wheel, {100, 80}, EKey::None, 1});
		Release();
		EXPECT_FALSE(View->TakeContextClick());
		Press();
		Root.Dispatch({EMonaInput::KeyDown, {}, EKey::W});
		Root.Dispatch({EMonaInput::KeyUp, {}, EKey::W});
		Release();
		EXPECT_FALSE(View->TakeContextClick());
		Root.Dispatch({EMonaInput::RightDown, {100, 80}, EKey::None, 0, EKeyModFlags::Alt});
		Release();
		EXPECT_FALSE(View->TakeContextClick());
		Press();
		Root.LoseCapture();
		Release();
		EXPECT_FALSE(View->TakeContextClick());
		Press();
		Release();
		View->TakePlacement(2);
		EXPECT_FALSE(View->TakeContextClick());
		View->SetPlayState(LevelEditor::MLevelViewport::EPlayState::Running);
		Press();
		Release();
		EXPECT_FALSE(View->TakeContextClick());
	}

	TEST_F(FSceneViewportResourceTests, ViewportMenuTargetsPickedActorsAndGuardsStaleCommands)
	{
		using namespace LevelEditor;
		Tests::FActorEditorFixture Fixture;
		FLevelEditorContext Context;
		Context.EditorHost = Fixture.GetEditor();
		Context.SynchronizeActiveWorld();
		auto* A = Fixture.GetWorld()->SpawnActor<AActor>("First");
		auto* B = Fixture.GetWorld()->SpawnActor<AActor>("Second");
		auto& Selection = Context.GetMutableSelectionSet();
		Selection.SelectActor(A);
		const AActor* Framed = nullptr;
		auto Commands = std::make_shared<FLevelEditorCommands>(Context, [&](const AActor* Actor) { Framed = Actor; });
		FViewportContextMenu Menu;
		auto View = std::make_shared<MLevelViewport>();
		auto Stack = std::make_shared<MOverlay>();
		Stack->AddChild(View);
		Stack->AddChild(Menu.Layer, 2);
		FEditorStyle Publisher;
		FEditorTheme Theme;
		ASSERT_TRUE(Publisher.Publish(Theme));
		FMonaWidgetRoot Root;
		Root.SetStyleSource(Publisher.GetSource());
		ASSERT_TRUE(Root.SetSurface({640, 360}, 1) && Root.SetContent(Stack));
		Root.Update();
		auto Open = [&](FViewportPickResult Pick) {
			Menu.Open(Context, Commands, View, {620, 350}, Pick);
			Root.Update();
		};
		auto Key = [&](EKey K) {
			Root.Dispatch({EMonaInput::KeyDown, {}, K});
			Root.Dispatch({EMonaInput::KeyUp, {}, K});
			Root.Update();
		};
		Open({EViewportPickStatus::Failed});
		EXPECT_EQ(Root.GetMenuCount(), 0u);
		EXPECT_TRUE(Menu.Layer->IsCollapsed());
		EXPECT_TRUE(Context.IsActorSelected(A));
		FViewportPickHit Hit;
		Hit.Actor = B;
		Open({EViewportPickStatus::Completed, Hit});
		ASSERT_EQ(Root.GetMenuCount(), 1u);
		EXPECT_EQ(Context.GetPrimarySelectedActor(), B);
		EXPECT_FALSE(Context.IsActorSelected(A));
		Key(EKey::Enter);
		EXPECT_EQ(Framed, B);
		EXPECT_EQ(Root.GetMenuCount(), 0u);
		EXPECT_TRUE(Menu.Layer->IsCollapsed());
		EXPECT_TRUE(View->HasFocus());

		Selection.ToggleActorSelection(A);
		Open({EViewportPickStatus::Completed, Hit});
		EXPECT_EQ(Context.GetSelectedActors().size(), 2u);
		Selection.SelectActor(A);
		Framed = nullptr;
		Key(EKey::Enter);
		EXPECT_EQ(Framed, nullptr);
		Open({EViewportPickStatus::Completed, Hit});
		auto ClickLabel = [&](std::string_view Text) {
			for (float Y = 4; Y < 360; Y += 6)
				for (float X = 4; X < 640; X += 12)
				{
					auto Label = std::dynamic_pointer_cast<MLabel>(Root.Pick({X, Y}));
					if (!Label || Label->GetText() != Text) continue;
					Root.Dispatch({EMonaInput::Move, {X, Y}});
					const auto Bounds = Label->GetParent()->GetArrangedGeometry().Bounds;
					auto Painted = [&](uint32 Tint) {
						return std::ranges::any_of(*Root.Update(), [&](const auto& Element) {
							return !Element.GetText() && Element.Bounds == Bounds && Element.Color == Tint;
						});
					};
					EXPECT_TRUE(Painted(Text == "Cancel" ? Theme.Hover : Theme.Selection));
					Root.Dispatch({EMonaInput::Down, {X, Y}});
					EXPECT_TRUE(Painted(Theme.Pressed));
					Root.Dispatch({EMonaInput::Up, {X, Y}});
					Root.Update();
					return true;
				}
			return false;
		};
		ASSERT_TRUE(ClickLabel("Delete..."));
		ASSERT_TRUE(ClickLabel("Cancel"));
		EXPECT_EQ(Root.GetMenuCount(), 0u);
		EXPECT_TRUE(Menu.Layer->IsCollapsed());
		EXPECT_TRUE(Context.IsActorSelected(B));
		Selection.SelectActor(A);
		Open({EViewportPickStatus::Completed});
		EXPECT_TRUE(Context.IsActorSelected(A));
		EXPECT_TRUE(std::dynamic_pointer_cast<MEditableText>(Root.GetFocus()));
		Key(EKey::Escape);
		EXPECT_EQ(Root.GetMenuCount(), 0u);
		EXPECT_TRUE(Menu.Layer->IsCollapsed());
	}

	TEST_F(FSceneViewportResourceTests, AssetDropIsScopedToTheImageSourceAndScene)
	{
		Durin::Tests::FMonaTestDrag Gesture;
		auto& Root = Gesture.Destination;
		auto Image = std::make_shared<LevelEditor::MLevelViewport>();
		auto Host = std::make_shared<MSizeBox>();
		ASSERT_TRUE(Host->SetContent(Image, {.Padding = {10, 40, 10, 0}}));
		ASSERT_TRUE(Root.SetSurface({640, 360}, 1.5f) && Root.SetContent(Host));
		Root.Update();
		Testing::RegisterMountPointForTests("/Engine/", FPaths::EngineContentDir());
		FTopLevelAssetPath Box, Sphere;
		ASSERT_TRUE(FTopLevelAssetPath::TryCreate("/Engine/Models/Box.Box", Box));
		ASSERT_TRUE(FTopLevelAssetPath::TryCreate("/Engine/Models/Sphere.Sphere", Sphere));
		bool Live = true;
		auto Offer = [&](bool Multiple, FVector2f Point) {
			auto Current = [&] { return Live; };
			std::shared_ptr<FMonaDragDropOperation> Drag;
			if (Multiple) Drag = std::make_shared<FAssetCollectionDragDropOp>(std::vector{Box, Sphere}, Current);
			else Drag = std::make_shared<FAssetDragDropOp>(Box, Current);
			ASSERT_TRUE(Gesture.Start(Drag));
			Root.Dispatch({EMonaInput::Move, Point});
			Root.Dispatch({EMonaInput::Up, Point});
		};
		Image->TakePlacement(7);
		Offer(false, {60, 30});
		EXPECT_FALSE(Image->TakePlacement(7));
		Offer(false, {60, 120});
		Offer(true, {60, 120});
		auto Single = Image->TakePlacement(7);
		ASSERT_TRUE(Single);
		EXPECT_EQ(Single->Position, FVector2f(45, 60));
		EXPECT_EQ(Single->Size, FVector2f(930, 480));
		EXPECT_EQ(Single->Paths, std::vector{Box});
		EXPECT_FALSE(Image->TakePlacement(7));
		Offer(true, {60, 120});
		auto Batch = Image->TakePlacement(7);
		ASSERT_TRUE(Batch);
		EXPECT_EQ(Batch->Paths, (std::vector{Box, Sphere}));
		Offer(true, {60, 120});
		EXPECT_FALSE(Image->TakePlacement(8));
		Image->SetPlayState(LevelEditor::MLevelViewport::EPlayState::Running);
		Offer(false, {60, 120});
		Image->SetPlayState(LevelEditor::MLevelViewport::EPlayState::Editing);
		EXPECT_FALSE(Image->TakePlacement(8));
		Offer(false, {60, 120});
		Image->SetPlayState(LevelEditor::MLevelViewport::EPlayState::Paused);
		EXPECT_FALSE(Image->TakePlacement(8));
		Image->SetPlayState(LevelEditor::MLevelViewport::EPlayState::Editing);
		Live = false;
		Offer(false, {60, 120});
		EXPECT_FALSE(Image->TakePlacement(8));
	}

	namespace
	{
		struct FViewportApplication
		{
			std::shared_ptr<FGenericApplication> Previous = GApp;
			bool Exit = GIsRequestingExit;
			FViewportApplication()
			{
				Mona::FSlateApplication::Create();
				Mona::FSlateApplication::Get().InitializeRenderer(std::make_unique<Mona::FMonaNullRenderer>());
			}
			~FViewportApplication()
			{
				Mona::FSlateApplication::Shutdown();
				GApp = std::move(Previous);
				GIsRequestingExit = Exit;
			}
		};

		struct FViewportHost final : FGenericWindow
		{
			FVector2d Cursor{30, 40};
			auto GetCursorPosition() const -> FVector2d override { return Cursor; }
			auto SetCursorPosition(FVector2d Point) -> void override { Cursor = Point; }
			auto IsFocused() const -> bool override { return true; }
			auto IsVisible() const -> bool override { return true; }
			auto GetWindowSize() const -> FIntPoint override { return {640, 360}; }
			auto GetViewportSize() const -> FIntPoint override { return {640, 360}; }
		};

		auto MountViewport(const std::shared_ptr<FViewportHost>& Native,
			const std::shared_ptr<LevelEditor::MLevelViewport>& View) -> bool
		{
			auto Window = std::make_shared<MWindow>();
			Window->SetNativeWindow(Native);
			return Window->SetContent(View) && Mona::FSlateApplication::Get().AddNativeWindow(Window, false);
		}
	}

	TEST_F(FSceneViewportResourceTests, RightDragCapturesBeyondTheWindowAndRestoresOnReleaseOrFocusLoss)
	{
		ASSERT_FALSE(Mona::FSlateApplication::IsInitialized());
		FViewportApplication Restore;
		auto& App = Mona::FSlateApplication::Get();
		auto Native = std::make_shared<FViewportHost>();
		auto View = std::make_shared<LevelEditor::MLevelViewport>();
		ASSERT_TRUE(MountViewport(Native, View));
		auto* Input = App.GetMessageHandler();
		Input->OnWindowFocus(Native, true);
		Input->OnMouseDown(Native, EMouseButton::Right, Native->Cursor);
		ASSERT_EQ(Native->GetCursorMode(), ECursorMode::Captured);
		EXPECT_FALSE(View->TakeContextClick());
		Input->OnMouseUp(Native, EMouseButton::Right, Native->Cursor);
		EXPECT_EQ(Native->GetCursorMode(), ECursorMode::Free);
		EXPECT_EQ(View->TakeContextClick(), FVector2f(30, 40));
		EXPECT_FALSE(View->TakeContextClick());
		View->Sample();
		Input->OnMouseDown(Native, EMouseButton::Right, Native->Cursor);
		Native->Cursor = {730, -60};
		Input->OnMouseMove(Native, Native->Cursor);
		Input->OnMouseWheel(Native, 0, 1);
		Input->OnMouseUp(Native, EMouseButton::Right, Native->Cursor);
		const auto Drag = View->Sample();
		EXPECT_FALSE(View->TakeContextClick());
		EXPECT_TRUE(Drag.bRightMousePressed && !Drag.bRightMouseDown);
		EXPECT_EQ(Drag.MousePosition, FVector2f(30, 40));
		EXPECT_EQ(Drag.MouseDelta, FVector2f(700, -100));
		EXPECT_EQ(Drag.MouseWheel, 1);
		EXPECT_EQ(Native->GetCursorMode(), ECursorMode::Free);
		EXPECT_EQ(Native->Cursor, FVector2d(30, 40));
		EXPECT_FALSE(App.GetPointerCaptureWindow());
		Input->OnMouseDown(Native, EMouseButton::Right, Native->Cursor);
		ASSERT_EQ(Native->GetCursorMode(), ECursorMode::Captured);
		Input->OnWindowFocus(Native, false);
		EXPECT_EQ(Native->GetCursorMode(), ECursorMode::Free);
		EXPECT_FALSE(View->Sample().bRightMouseDown);
	}

	TEST_F(FSceneViewportResourceTests, RetainedEmbeddedCaptureRoutesGameplayAndReturnsAfterPause)
	{
		ASSERT_FALSE(Mona::FSlateApplication::IsInitialized());
		FViewportApplication Restore;
		auto& App = Mona::FSlateApplication::Get();
		Tests::FActorEditorFixture Fixture;
		auto* Editor = Fixture.GetEditor();
		auto Native = std::make_shared<FViewportHost>();
		auto View = std::make_shared<LevelEditor::MLevelViewport>();
		ASSERT_TRUE(MountViewport(Native, View));
		auto* Input = App.GetMessageHandler();
		Input->OnWindowFocus(Native, true);
		ASSERT_TRUE(Editor->StartPlaySession({.SourceLevel = Fixture.GetWorld()->GetPersistentLevel(), .GameMode = nullptr}));
		auto Game = std::make_unique<FInputRecorder>();
		auto* Recorder = Game.get();
		App.SetGameEventHandler(std::move(Game));
		Editor->UpdateEmbeddedPlayMouseTarget(Native, true, true);
		ASSERT_TRUE(Editor->IsPlayMouseCaptured());
		EXPECT_FALSE(App.GetInputCapture(Native).bKeyboard);
		Input->OnKeyDown(Native, EKey::W, {}, false);
		Input->OnKeyUp(Native, EKey::W, {});
		Input->OnMouseWheel(Native, 0, 1);
		EXPECT_EQ(Recorder->Down, (std::vector{EKey::W}));
		EXPECT_EQ(Recorder->Up, Recorder->Down);
		EXPECT_EQ(Recorder->Wheels, 1);
		Input->OnKeyDown(Native, EKey::F6, {}, false);
		Input->OnKeyUp(Native, EKey::F6, {});
		EXPECT_TRUE(Editor->IsPlaySessionPaused());
		EXPECT_TRUE(App.GetInputCapture(Native).bKeyboard);
		EXPECT_EQ(Recorder->Up.size(), 1u);
		Editor->RequestStopPlaySession();
		Editor->Tick(.01f, false);
		EXPECT_FALSE(Editor->IsPlaying());
		View->RequestFocus();
		Input->OnKeyDown(Native, EKey::W, {}, false);
		EXPECT_TRUE(View->Sample().bMoveForward);
		EXPECT_EQ(Recorder->Down.size(), 1u);
	}

	TEST_F(FSceneViewportResourceTests, EmbeddedCaptureHandsBackOnlyFreshPressesToEditor)
	{
		ASSERT_FALSE(Mona::FSlateApplication::IsInitialized());
		struct FRestoreApplication
		{
			std::shared_ptr<FGenericApplication> Previous = GApp;
			~FRestoreApplication() { Mona::FSlateApplication::Shutdown(); GApp = std::move(Previous); }
		} Restore;
		class FHost final : public FGenericWindow
		{
		public:
			auto IsFocused() const -> bool override { return true; }
		};
		Mona::FSlateApplication::Create();
		auto& Application = Mona::FSlateApplication::Get();
		Tests::FActorEditorFixture Fixture;
		auto* Editor = Fixture.GetEditor();
		ASSERT_TRUE(Editor->StartPlaySession({.SourceLevel = Fixture.GetWorld()->GetPersistentLevel(), .GameMode = nullptr}));
		auto Game = std::make_unique<FInputRecorder>();
		auto* Gameplay = Game.get();
		Application.SetGameEventHandler(std::move(Game));
		auto* Input = Application.GetMessageHandler();
		const auto Host = std::make_shared<FHost>();
		const auto Other = std::make_shared<FHost>();
		const auto None = EKeyModFlags::None;
		Input->OnWindowFocus(Host, true);
		Editor->UpdateEmbeddedPlayMouseTarget(Host, true, false);
		EXPECT_TRUE(Application.GetInputCapture(Host).bKeyboard);
		Input->OnMouseWheel(Host, 0, 1);
		EXPECT_EQ(Gameplay->Wheels, 0);
		Input->OnMouseDown(Host, EMouseButton::Left, {}, None);
		Editor->UpdateEmbeddedPlayMouseTarget(Host, true, true);
		ASSERT_TRUE(Editor->IsPlayMouseCaptured());
		EXPECT_EQ(Application.GetPointerCaptureWindow(), Host);
		EXPECT_FALSE(Application.GetInputCapture(Host).bKeyboard);
		EXPECT_FALSE(Application.GetInputCapture(Host).bMouse);
		Input->OnMouseUp(Host, EMouseButton::Left, {});
		EXPECT_TRUE(Gameplay->Released.empty());
		Input->OnMouseWheel(Host, 0, 1);
		EXPECT_EQ(Gameplay->Wheels, 1);
		Input->OnKeyDown(Host, EKey::W, None, false);
		Input->OnKeyChar(Host, 'w');
		Input->OnMouseDown(Host, EMouseButton::Right, {}, None);
		Input->OnKeyDown(Host, EKey::F6, None, false);
		ASSERT_TRUE(Editor->IsPlaySessionPaused());
		EXPECT_EQ(Host->GetCursorMode(), ECursorMode::Free);
		EXPECT_FALSE(Editor->GetGameInputState().IsEnabled());
		EXPECT_TRUE(Application.GetInputCapture(Host).bMouse);
		for (auto Key : {EKey::W, EKey::F6})
		{
			Input->OnKeyDown(Host, Key, None, true);
			Input->OnKeyUp(Host, Key, None);
		}
		Input->OnMouseUp(Host, EMouseButton::Right, {});
		EXPECT_TRUE(Gameplay->Released.empty());
		EXPECT_EQ(Gameplay->Down, (std::vector{EKey::W}));
		EXPECT_EQ(Gameplay->Up, Gameplay->Down);
		EXPECT_EQ(Gameplay->Text, (std::vector<uint32>{'w'}));
		Input->OnKeyDown(Host, EKey::W, None, false);
		Input->OnKeyUp(Host, EKey::W, None);
		EXPECT_EQ(Gameplay->Down, (std::vector{EKey::W}));
		Editor->SetPlaySessionPaused(false);
		Editor->UpdateEmbeddedPlayMouseTarget(Host, true, false);
		EXPECT_FALSE(Editor->IsPlayMouseCaptured());
		Editor->UpdateEmbeddedPlayMouseTarget(Host, true, true);
		Input->OnWindowFocus(Other, true);
		EXPECT_EQ(Application.GetFocusedWindow(), Other);
		EXPECT_FALSE(Application.GetPointerCaptureWindow());
		EXPECT_FALSE(Application.CaptureGameInput(Host));
		Input->OnWindowFocus(Host, false);
		EXPECT_EQ(Gameplay->Losses, 1);
		Input->OnKeyDown(Host, EKey::F6, None, false);
		EXPECT_FALSE(Editor->IsPlaySessionPaused());
		Editor->UpdateEmbeddedPlayMouseTarget(Other, true, false);
		EXPECT_EQ(Host->GetCursorMode(), ECursorMode::Free);
		EXPECT_FALSE(Editor->IsPlayMouseCaptured());
		Editor->UpdateEmbeddedPlayMouseTarget(Other, true, true);
		Application.ReleaseGameInputCapture(Host);
		EXPECT_EQ(Application.GetPointerCaptureWindow(), Other);
		Editor->UpdateEmbeddedPlayMouseTarget(Other, false, false);
		EXPECT_EQ(Editor->GetMouseCaptureState(), EMouseCaptureState::Suspended);
		Editor->UpdateEmbeddedPlayMouseTarget(Other, true, false);
		EXPECT_EQ(Editor->GetMouseCaptureState(), EMouseCaptureState::Released);
		Editor->RequestStopPlaySession();
		Editor->Tick(0.01f, false);
		EXPECT_FALSE(Editor->IsPlaying());
		Input->OnMouseWheel(Other, 0, 1);
		EXPECT_EQ(Gameplay->Wheels, 2);
	}

	TEST_F(FSceneViewportResourceTests, MissingPlayRendererRestoresEditorWorldAndViewport)
	{
		ASSERT_FALSE(Mona::FSlateApplication::IsInitialized());
		Tests::FActorEditorFixture Fixture;
		auto* Editor = Fixture.GetEditor();
		auto* World = Fixture.GetWorld();
		auto Previous = FSceneViewport::CreateOffscreen(nullptr);
		FEditorEngineTestAccess::SetStartupViewport(*Editor, Previous);
		const FPlayRequest Request{.SourceLevel = World->GetPersistentLevel(),
			.Destination = EPlayDestination::NewWindow, .GameMode = nullptr};
		std::string Error;
		EXPECT_FALSE(Editor->StartPlaySession(Request, &Error));
		EXPECT_EQ(Error, "Play window requires a UI renderer.");
		EXPECT_EQ(Editor->GetWorld(), World);
		EXPECT_EQ(Editor->GetMainSceneViewport(), Previous);
		EXPECT_TRUE(World->GetCurrentLevel());
		EXPECT_FALSE(Editor->IsPlaying());
		EXPECT_EQ(Editor->GetPlayWorld(), nullptr);
	}

	TEST_F(FSceneViewportResourceTests, GameWindowRoutesReboundPlayCommandsOnlyWhileFocused)
	{
		ASSERT_FALSE(Mona::FSlateApplication::IsInitialized());
		FViewportApplication Restore;
		auto& Application = Mona::FSlateApplication::Get();
		Tests::FActorEditorFixture Fixture;
		auto* Editor = Fixture.GetEditor();
		FInputBindingManager Registry;
		FPlayWorldBindings Play(Registry);
		FPlayWorldCommands Commands(*Editor, Play, [&](FPlayRequest& Request) {
			Request.SourceLevel = Fixture.GetWorld()->GetPersistentLevel();
			Request.GameMode = nullptr;
			return true;
		}, [](std::string Message) { ADD_FAILURE() << Message; });
		auto Actions = std::make_shared<FUICommandList>();
		Commands.Bind(Actions);
		ASSERT_TRUE(Commands.Start());

		// Exercise the game-window route without asking the platform to create a window.
		auto AddHost = [&](const std::shared_ptr<FViewportHost>& Host) {
			auto Window = std::make_shared<MWindow>();
			Window->SetNativeWindow(Host);
			return Application.AddWindow(Window, false) && Application.BindGameWindowInput(Window, Actions);
		};
		auto First = std::make_shared<FViewportHost>();
		ASSERT_TRUE(AddHost(First));
		Application.RequestDestroyWindow(Application.GetWindows().front());
		Application.DestroyWindowsImmediately();
		auto Native = std::make_shared<FViewportHost>();
		ASSERT_TRUE(AddHost(Native));
		auto* Input = Application.GetMessageHandler();
		auto Game = std::make_unique<FInputRecorder>();
		auto* Gameplay = Game.get();
		Application.SetGameEventHandler(std::move(Game));
		Input->OnWindowFocus(Native, true);
		ASSERT_TRUE(Registry.SetActiveChord(Play.Pause, {EKey::F8, EKeyModFlags::Control}));
		EXPECT_EQ(Commands.GetBindings().Pause->ActiveChord, Play.Pause->ActiveChord);
		auto Press = [&](EKey Key, EKeyModFlags Mods = EKeyModFlags::None) {
			Input->OnKeyDown(Native, Key, Mods, false);
			Input->OnKeyUp(Native, Key, Mods);
		};
		EXPECT_FALSE(Application.GetInputCapture(Native).bKeyboard);
		Press(EKey::F6);
		Press(EKey::F8);
		Press(EKey::F7); // Disabled while running.
		Press(EKey::Escape);
		Press(EKey::W);
		Input->OnKeyChar(Native, 'w');
		EXPECT_EQ(Gameplay->Down, (std::vector{EKey::F6, EKey::F8, EKey::F7, EKey::Escape, EKey::W}));
		EXPECT_EQ(Gameplay->Text, (std::vector<uint32>{'w'}));
		EXPECT_FALSE(Editor->IsPlaySessionPaused());
		Input->OnWindowFocus(Native, false);
		Press(EKey::F8, EKeyModFlags::Control);
		EXPECT_FALSE(Editor->IsPlaySessionPaused());
		Input->OnWindowFocus(Native, true);
		Input->OnWindowFocus(First, true); // A late gain must not steal the new route.
		Input->OnKeyDown(First, EKey::F8, EKeyModFlags::Control, false);
		EXPECT_FALSE(Editor->IsPlaySessionPaused());
		Input->OnKeyDown(Native, EKey::F8, EKeyModFlags::Control, false);
		ASSERT_TRUE(Editor->IsPlaySessionPaused());
		Input->OnKeyDown(Native, EKey::F8, EKeyModFlags::None, true);
		Input->OnKeyUp(Native, EKey::F8, EKeyModFlags::None);
		Press(EKey::F7);
		EXPECT_TRUE(Editor->IsPlaySessionPaused());
		Commands.TogglePause();
		EXPECT_FALSE(Editor->IsPlaySessionPaused());
		Press(EKey::F5, EKeyModFlags::Control);
		EXPECT_TRUE(Editor->IsPlaying());
		EXPECT_EQ(Gameplay->Down.size(), 5u);
		EXPECT_EQ(Gameplay->Up.size(), 6u); // Physical release after focus loss.
		Editor->Tick(0.01f, false);
		EXPECT_FALSE(Editor->IsPlaying());
		Application.RequestDestroyWindow(Application.GetWindows().front());
		Application.DestroyWindowsImmediately();
	}

	TEST_F(FSceneViewportResourceTests, PresentationQuerySharesCurrentWindowReceiptsWithoutPreparingOrResizing)
	{
		ASSERT_FALSE(Mona::FSlateApplication::IsInitialized());
		auto Window = std::make_shared<MWindow>();
		auto Widget = std::make_shared<MViewport>();
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Window->SetContent(Widget));
		ASSERT_TRUE(Root.SetContent(Window));
		auto Direct = FSceneViewport::CreateWindowBacked(nullptr, Window);
		auto Offscreen = FSceneViewport::CreateOffscreen(nullptr, Widget);
		Direct->SetSceneGeneration(17);
		Offscreen->SetSceneGeneration(17);
		EXPECT_EQ(Direct->QueryPresentation(17), EScenePresentationState::Pending);
		const auto PreviousApplication = GApp;
		Mona::FSlateApplication::Create();
		struct FRestoreApplication
		{
			std::shared_ptr<FGenericApplication> Previous;
			~FRestoreApplication() { Mona::FSlateApplication::Shutdown(); GApp = std::move(Previous); }
		} Restore{PreviousApplication};
		EXPECT_EQ(Direct->QueryPresentation(17), EScenePresentationState::Pending);
		Mona::FSlateApplication::Get().InitializeRenderer(std::make_unique<Mona::FMonaRHIRenderer>());
		auto& Renderer = static_cast<Mona::FMonaRHIRenderer&>(*Mona::FSlateApplication::Get().GetRenderer());
		const auto Primary = MakeRefCount<FPresentationTestViewport>();
		const auto Auxiliary = MakeRefCount<FPresentationTestViewport>();
		const auto Replacement = MakeRefCount<FPresentationTestViewport>();
		Mona::FMonaViewportTestAccess::Register(Renderer, *Window, Primary);
		Renderer.RequestResize(Window, 1280, 720);
		Renderer.SetPresentationPolicyOverride(EViewportPresentationPolicy::Unsynchronized);
		const std::array Viewports{Direct, Offscreen};
		for (const auto& Viewport : Viewports)
		{
			const auto Receipt = Viewport->GetOutputReceipt();
			Receipt->RecordProduced(17);
			// A loading frame can present the native window without presenting this scene.
			Primary->RecordSuccessfulPresentation();
			EXPECT_EQ(Viewport->QueryPresentation(17), EScenePresentationState::Pending);
			Receipt->RecordPresented(17, Auxiliary->GetPresentationIdentity());
			EXPECT_EQ(Viewport->QueryPresentation(17), EScenePresentationState::Pending);
			Receipt->RecordPresented(16, Primary->GetPresentationIdentity());
			EXPECT_EQ(Viewport->QueryPresentation(17), EScenePresentationState::Pending);
			Receipt->RecordPresented(17, Primary->GetPresentationIdentity());
			for (int Poll = 0; Poll != 3; ++Poll)
				EXPECT_EQ(Viewport->QueryPresentation(17), EScenePresentationState::Presented);
			EXPECT_EQ(Viewport->QueryPresentation(0), EScenePresentationState::Pending);
			EXPECT_EQ(Viewport->QueryPresentation(18), EScenePresentationState::Pending);
		}
		EXPECT_FALSE(Renderer.IsOutputPresented(MWindow{}, *Direct->GetOutputReceipt(), 17));
		Widget->SetCollapsed(true);
		EXPECT_EQ(Offscreen->QueryPresentation(17), EScenePresentationState::Pending);
		Widget->SetCollapsed(false);
		Renderer.OnWindowDestroyed(Window);
		Mona::FMonaViewportTestAccess::Register(Renderer, *Window, Replacement);
		for (const auto& Viewport : Viewports)
		{
			EXPECT_EQ(Viewport->QueryPresentation(17), EScenePresentationState::Pending);
			Viewport->GetOutputReceipt()->RecordPresented(17, Replacement->GetPresentationIdentity());
			EXPECT_EQ(Viewport->QueryPresentation(17), EScenePresentationState::Presented);
		}
		const auto OldReceipt = Offscreen->GetOutputReceipt();
		Offscreen->SetSceneGeneration(18);
		OldReceipt->RecordPresented(18, Replacement->GetPresentationIdentity());
		EXPECT_EQ(Offscreen->QueryPresentation(18), EScenePresentationState::Pending);
		Offscreen->GetOutputReceipt()->RecordPresented(18, Replacement->GetPresentationIdentity());
		EXPECT_EQ(Offscreen->QueryPresentation(18), EScenePresentationState::Presented);
		EXPECT_EQ(Primary->PolicyRequests, 0u);
		EXPECT_EQ(Replacement->PolicyRequests, 0u);
		EXPECT_EQ(RHI.ResizeCount, 0u);
		EXPECT_EQ(RHI.GPUIdleCount, 0u);
		Renderer.OnWindowDestroyed(Window);
		EXPECT_EQ(Direct->QueryPresentation(17), EScenePresentationState::Pending);
		EXPECT_EQ(Offscreen->QueryPresentation(18), EScenePresentationState::Pending);
	}

	TEST(FSceneViewportReceiptTests, PresentationFailureIsScopedToTheRequestedCurrentGeneration)
	{
		ASSERT_EQ(GDynamicRHI, nullptr);
		auto Viewport = FSceneViewport::CreateOffscreen(nullptr);
		Viewport->SetSceneGeneration(17);
		auto OldReceipt = Viewport->GetOutputReceipt();
		OldReceipt->RecordProduced(0, true);
		EXPECT_EQ(Viewport->QueryPresentation(17), EScenePresentationState::Failed);
		EXPECT_EQ(Viewport->QueryPresentation(0), EScenePresentationState::Pending);
		EXPECT_EQ(Viewport->QueryPresentation(18), EScenePresentationState::Pending);
		Viewport->SetSceneGeneration(18);
		EXPECT_EQ(Viewport->QueryPresentation(18), EScenePresentationState::Pending);
		OldReceipt->RecordProduced(0, true);
		EXPECT_EQ(Viewport->QueryPresentation(18), EScenePresentationState::Pending);
		Viewport->GetOutputReceipt()->RecordProduced(0);
		EXPECT_EQ(Viewport->QueryPresentation(18), EScenePresentationState::Pending);
	}

	TEST_F(FSceneViewportResourceTests, ShutdownDrainsSubmittedSurfaceAndDropsUnsubmittedPacket)
	{
		ASSERT_FALSE(Mona::FSlateApplication::IsInitialized());
		struct FRestore
		{
			std::shared_ptr<FGenericApplication> Previous = GApp;
			bool PreviousExit = GIsRequestingExit;
			~FRestore()
			{
				Mona::FSlateApplication::Shutdown();
				GApp = std::move(Previous);
				GIsRequestingExit = PreviousExit;
			}
		} Restore;
		struct FWindow final : FGenericWindow
		{
			bool Visible = false;
			auto Show() -> void override { Visible = true; }
			auto IsVisible() const -> bool override { return Visible; }
			auto GetWindowSize() const -> FIntPoint override { return {640, 480}; }
			auto GetViewportSize() const -> FIntPoint override { return GetWindowSize(); }
		};
		Mona::FSlateApplication::Create();
		auto& App = Mona::FSlateApplication::Get();
		auto Window = std::make_shared<MWindow>();
		Window->SetNativeWindow(std::make_shared<FWindow>());
		ASSERT_TRUE(Window->SetContent(std::make_shared<MBox>(FVector2f{100, 100}, 1)));
		std::promise<void> Release;
		auto Ready = Release.get_future().share();
		auto Draws = std::make_shared<std::atomic<int>>(0);
		struct FQueuedRenderer final : Durin::Tests::FMonaTestRenderer
		{
			using FMonaTestRenderer::FMonaTestRenderer;
			auto FinishWindowDestruction(size_t) -> void override { FlushRenderingCommands(); }
		};
		App.InitializeRenderer(std::make_unique<FQueuedRenderer>([Ready, Draws](Mona::FMonaSurfaceSubmission Packet) {
			ENQUEUE_RENDER_COMMAND(ConsumeClosingSurface)([Ready, Draws, Packet = std::move(Packet)](FRHICommandListImmediate&) {
				Ready.wait();
				*Draws += static_cast<int>(Packet.BatchData.Batches.size());
			});
		}));
		ASSERT_TRUE(App.AddNativeWindow(Window));
		App.PrepareSurfaces();
		App.SubmitSurfaces();
		App.PrepareSurfaces();
		std::jthread Unblock([&Release] {
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
			Release.set_value();
		});
		Mona::FSlateApplication::Shutdown();
		EXPECT_EQ(Draws->load(), 1);
		EXPECT_FALSE(Window->IsRetainedSurface());
	}

	TEST_F(FSceneViewportResourceTests, LateSceneFailureCannotPoisonRecreatedViewport)
	{
		auto Window = std::make_shared<MWindow>();
		Mona::FMonaRHIRenderer Renderer;
		auto Register = [&] {
			auto Target = MakeRefCount<FPresentationTestViewport>();
			Mona::FMonaViewportTestAccess::Register(Renderer, *Window, Target);
			return Target;
		};
		const auto Original = Register();
		auto View = FSceneViewport::CreateWindowBacked(nullptr, Window);
		View->SetSceneGeneration(17);
		const auto Retired = View->GetOutputReceipt();
		std::promise<void> Release;
		ENQUEUE_RENDER_COMMAND(CompleteRetiredScene)([Original, Retired,
			Ready = Release.get_future().share()](FRHICommandListImmediate&) {
			Ready.wait();
			Retired->RecordPresented(17, Original->GetPresentationIdentity());
			Retired->RecordProduced(0, true);
		});
		Renderer.OnWindowDestroyed(Window);
		View.reset();
		auto Replacement = FSceneViewport::CreateWindowBacked(nullptr, Window);
		Replacement->SetSceneGeneration(17);
		const auto Current = Register();
		Release.set_value();
		Renderer.FinishWindowDestruction(1);
		EXPECT_TRUE(Retired->HasFailed());
		EXPECT_TRUE(Retired->IsPresented(17, Original->GetPresentationIdentity()));
		EXPECT_FALSE(Renderer.IsOutputPresented(*Window, *Retired, 17));
		EXPECT_FALSE(Replacement->GetOutputReceipt()->HasFailed());
		Replacement->GetOutputReceipt()->RecordPresented(17, Current->GetPresentationIdentity());
		EXPECT_TRUE(Renderer.IsOutputPresented(*Window, *Replacement->GetOutputReceipt(), 17));
		Renderer.OnWindowDestroyed(Window);
		EXPECT_FALSE(Renderer.IsOutputPresented(*Window, *Replacement->GetOutputReceipt(), 17));
	}

	TEST_F(FSceneViewportResourceTests, MonaViewportRegistrationFollowsCreationRetirementAndRendererShutdown)
	{
		struct FWindow final : FGenericWindow
		{
			FWindow() { OSNativeWindowHandle = this; }
			auto GetWindowSize() const -> FIntPoint override { return {640, 480}; }
			auto GetViewportSize() const -> FIntPoint override { return GetWindowSize(); }
		};
		auto Window = std::make_shared<MWindow>();
		Window->SetNativeWindow(std::make_shared<FWindow>());
		{
			Mona::FMonaRHIRenderer Renderer;
			EXPECT_FALSE(Renderer.CreateViewport(Window));
			EXPECT_FALSE(Renderer.HasViewport(*Window));
			RHI.bAllowWindow = true;
			ASSERT_TRUE(Renderer.CreateViewport(Window));
			EXPECT_TRUE(Renderer.CreateViewport(Window));
			EXPECT_EQ(RHI.ViewportsCreated, 1u);
			EXPECT_EQ(RHI.ViewportsReleased, 0u);
			Renderer.OnWindowDestroyed(Window);
			Renderer.OnWindowDestroyed(Window);
			EXPECT_FALSE(Renderer.HasViewport(*Window));
			Renderer.FinishWindowDestruction(1);
			EXPECT_EQ(RHI.ViewportsReleased, 1u);
			ASSERT_TRUE(Renderer.CreateViewport(Window));
		}
		FlushRenderingCommands();
		EXPECT_EQ(RHI.ViewportsCreated, 2u);
		EXPECT_EQ(RHI.ViewportsReleased, 2u);
		EXPECT_EQ(RHI.GPUIdleCount, 0u);
	}

	TEST_F(FSceneViewportResourceTests, WindowBatchReleasesQueuedViewportReferencesBeforeNativeTeardown)
	{
		Mona::FMonaRHIRenderer Renderer;
		const std::array Windows{std::make_shared<MWindow>(), std::make_shared<MWindow>()};
		struct FTrackedViewport final : FRHIViewport
		{
			std::shared_ptr<int> Lifetime;
			int ReleaseCount = 0;
			auto ReleasePresentationTarget() -> void override { ++ReleaseCount; }
			auto GetBackBuffer(FRHICommandListImmediate&) -> FTextureRHIRef override { return {}; }
			auto GetFormat() const -> EPixelFormat override { return EPixelFormat::SRGBA8_UNORM; }
		};
		// Both initializations are still pending when their window keys disappear.
		std::promise<void> Release;
		ENQUEUE_RENDER_COMMAND(HoldViewportRegistration)([Ready = Release.get_future().share()](FRHICommandListImmediate&) {
			Ready.wait();
		});
		TRefCountPtr<FTrackedViewport> ExternalOwner;
		std::weak_ptr<int> Lifetime;
		{
			auto Token = std::make_shared<int>();
			Lifetime = Token;
			for (const auto& Window : Windows)
			{
				auto Target = MakeRefCount<FTrackedViewport>();
				if (!ExternalOwner) ExternalOwner = Target;
				else Target->Lifetime = Token;
				Mona::FMonaViewportTestAccess::Register(Renderer, *Window, Target);
				Renderer.OnWindowDestroyed(Window);
				EXPECT_FALSE(Renderer.HasViewport(*Window));
			}
		}
		EXPECT_FALSE(Lifetime.expired());
		Release.set_value();
		Renderer.FinishWindowDestruction(Windows.size());
		EXPECT_EQ(ExternalOwner->ReleaseCount, 1);
		EXPECT_TRUE(Lifetime.expired());
		EXPECT_EQ(RHI.GPUIdleCount, 0u);
	}

	TEST_F(FSceneViewportResourceTests, CreationAndResizeRunAfterEarlierRenderUploads)
	{
		const FBufferRHIRef Buffer = new FViewportTestBuffer();
		ENQUEUE_RENDER_COMMAND(EarlierViewportUpload)([Buffer](FRHICommandListImmediate& CommandList) {
			auto* Bytes = static_cast<uint32*>(CommandList.LockBuffer(Buffer, 0, 4, EResourceLockMode::WriteOnly));
			*Bytes = 123;
			CommandList.UnlockBuffer(Buffer);
		});
		auto Viewport = FSceneViewport::CreateOffscreen(nullptr);
		Viewport->PrepareDisplay({63.5f, 0.0f});
		ASSERT_NE(Viewport->GetDisplayTexture(), nullptr);
		EXPECT_TRUE(RHI.bCreatedOnRenderThread);
		EXPECT_EQ(Viewport->GetDisplayTexture()->GetSizeX(), 64u);
		EXPECT_EQ(Viewport->GetDisplayTexture()->GetSizeY(), 8u);
		const auto First = Viewport->GetDisplayTexture();
		Viewport->PrepareDisplay({64.0f, 8.0f});
		EXPECT_EQ(Viewport->GetDisplayTexture(), First);
		EXPECT_EQ(RHI.CreationCount, 1u);
		Viewport->PrepareDisplay({128.0f, 96.0f});
		ASSERT_NE(Viewport->GetDisplayTexture(), nullptr);
		EXPECT_NE(Viewport->GetDisplayTexture(), First);
		EXPECT_EQ(Viewport->GetDisplayTexture()->GetSizeX(), 128u);
		EXPECT_EQ(RHI.CreationCount, 2u);
		FlushRenderingCommands();
		EXPECT_EQ(RHI.UploadCount, 1u);
		EXPECT_EQ(RHI.TransitionCount, 2u);
		EXPECT_EQ(RHI.GPUIdleCount, 0u);
	}

	TEST_F(FSceneViewportResourceTests, MainOffscreenRedrawUsesTheWidgetsTargetOncePerVisibleFrame)
	{
		class FRecordingRenderer final : public IRendererModule
		{
		public:
			auto CreateScene() -> FScenePtr override { return FRendererModule{}.CreateScene(); }
			auto AllocateViewState() -> FSceneViewStateReference override { return {}; }
			auto InvalidateViewState(FSceneViewStateInterface*) -> void override {}
			auto InvalidateAllViewStates() -> void override {}
			auto RenderViewFamily_RenderThread(FRHICommandListImmediate&, const FSceneViewFamily& Family, FRHITexture* Target)
				-> FSceneViewFamilyResult override
			{
				EXPECT_EQ(Family.RenderTarget.GetReference(), Target);
				EXPECT_FALSE(Family.bPresentOutput);
				EXPECT_EQ(Family.GetViews().size(), 1u);
				const auto& View = Family.GetViews().front();
				EXPECT_TRUE(View.SimpleElements.IsSealed());
				EXPECT_EQ(View.UnconstrainedViewRect, (FSceneViewRect{0, 0, Target->GetSizeX(), Target->GetSizeY()}));
				EXPECT_NEAR(std::abs(View.ProjectionMatrix[2][1] / View.ProjectionMatrix[1][0]),
					double(Target->GetSizeX()) / Target->GetSizeY(), 1.e-5);
				Targets.emplace_back(Target);
				Cuts.push_back(View.bDiscardHistory);
				FSceneViewFamilyResult Result{.Result = ERenderViewResult::Success};
				if (Family.bCollectPrimaryViewStatistics)
					Result.PrimaryViewStatistics.emplace().StaticMesh.Triangles = 37;
				if (Family.bCaptureGraph)
				{
					auto Capture = std::make_shared<FRDGCapture>();
					Capture->Passes.emplace_back().Name = "ViewportTestPass";
					Result.GraphCapture = std::move(Capture);
				}
				return Result;
			}
			std::vector<FTextureRHIRef> Targets;
			std::vector<bool> Cuts;
		} Renderer;
		class FViewportEngine final : public DEngine
		{
		public:
			explicit FViewportEngine(IRendererModule& Renderer) : DEngine(FObjectInitializer::Get()) { RendererModule = &Renderer; }
			~FViewportEngine() override
			{
				if (GetWorld()) GetWorld()->CleanupWorld();
				SetWorld(nullptr);
			}
			void InstallWorld(uint64 Generation)
			{
				auto* World = NewObject<DWorld>();
				ASSERT_TRUE(World->InitWorld({.Renderer = RendererModule}));
				PublishWorld(World, Generation);
			}
		};
		FViewportEngine Engine(Renderer);
		LevelEditor::FLevelEditorViewportClient Client;
		auto Widget = std::make_shared<MViewport>();
		auto Viewport = FSceneViewport::CreateOffscreen(&Client, Widget);
		Engine.SetMainSceneViewport(Viewport);
		Engine.InstallWorld(17);
		FMonaWidgetRoot Root;
		ASSERT_TRUE(Root.SetContent(Widget));
		Mona::FMonaElementBatcher Batcher;
		auto Draw = [&](FVector2f Size) {
			ASSERT_TRUE(Root.SetSurface(Size, 1));
			auto Packet = Batcher.AddCachedElements(Root.Update(0), Size, Size, &Root);
			ASSERT_EQ(Packet.BatchData.Batches.size(), 1u);
			const auto UITexture = Durin::ResolveMonaResource<Durin::FRHITexture>(Packet.ResourceFor(Packet.BatchData.Batches.front().Image).Texture);
			ASSERT_EQ(UITexture, Viewport->GetDisplayTexture());
			const auto Before = Renderer.Targets.size();
			Engine.RedrawViewports();
			Engine.RedrawViewports(); // The first redraw consumed this UI frame's demand.
			FlushRenderingCommands();
			ASSERT_EQ(Renderer.Targets.size(), Before + 1);
			EXPECT_EQ(Renderer.Targets.back(), UITexture);
			EXPECT_EQ(UITexture->GetSizeX(), static_cast<uint32>(Size.x));
			EXPECT_EQ(UITexture->GetSizeY(), static_cast<uint32>(Size.y));
			EXPECT_EQ(Viewport->GetOutputReceipt()->GetProduced(), Viewport->GetSceneGeneration());
		};
		Viewport->RequestRenderStatisticsSnapshot();
		Viewport->RequestRenderGraphCapture();
		ASSERT_NO_FATAL_FAILURE(Draw({64, 48}));
		const auto Stats = Viewport->GetRenderStatisticsSnapshot();
		const auto Graph = Viewport->GetRenderGraphSnapshot();
		ASSERT_TRUE(Stats.bAvailable);
		EXPECT_EQ(Stats.Statistics.GetMainPassTriangles(), 37u);
		ASSERT_TRUE(Graph.bAvailable);
		ASSERT_EQ(Graph.Capture->Passes.size(), 1u);
		EXPECT_EQ(Graph.Capture->Passes.front().Name, "ViewportTestPass");
		ASSERT_NO_FATAL_FAILURE(Draw({64, 48}));
		const auto OldReceipt = Viewport->GetOutputReceipt();
		Engine.InstallWorld(18);
		ASSERT_NO_FATAL_FAILURE(Draw({128, 72}));
		EXPECT_NE(Renderer.Targets.front(), Renderer.Targets.back());
		EXPECT_EQ(OldReceipt->GetProduced(), 17u);
		EXPECT_EQ(Viewport->GetOutputReceipt()->GetPresentation().first, 0u);
		const auto Window = MakeRefCount<FPresentationTestViewport>();
		const auto CurrentReceipt = Viewport->GetOutputReceipt();
		auto Present = [&](const std::shared_ptr<FViewportOutputReceipt>& SampledReceipt) {
			ENQUEUE_RENDER_COMMAND(PresentComposedViewport)([Window, SampledReceipt](FRHICommandListImmediate& Commands) {
				Commands.BeginDrawingViewport(Window, nullptr);
				EndDrawingViewportWithReceipts(Commands, Window, true, {.Receipts = {{SampledReceipt, SampledReceipt->GetProduced()}}});
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			});
			FlushRenderingCommands();
		};
		Present(OldReceipt);
		EXPECT_TRUE(OldReceipt->IsPresented(17, Window->GetPresentationIdentity()));
		EXPECT_FALSE(CurrentReceipt->IsPresented(18, Window->GetPresentationIdentity()));
		RHI.bPresentSucceeds = false;
		Present(CurrentReceipt);
		EXPECT_FALSE(CurrentReceipt->IsPresented(18, Window->GetPresentationIdentity()));
		RHI.bPresentSucceeds = true;
		Present(CurrentReceipt);
		EXPECT_TRUE(CurrentReceipt->IsPresented(18, Window->GetPresentationIdentity()));

		Viewport->RequestRenderStatisticsSnapshot();
		ASSERT_NO_FATAL_FAILURE(Draw({128, 72}));
		EXPECT_EQ(Viewport->GetRenderStatisticsSnapshot().Revision, Stats.Revision + 1);
		EXPECT_EQ(Viewport->GetRenderGraphSnapshot().Revision, Graph.Revision);
		Viewport->RequestRenderGraphCapture();
		ASSERT_NO_FATAL_FAILURE(Draw({128, 72}));
		EXPECT_EQ(Viewport->GetRenderStatisticsSnapshot().Revision, Stats.Revision + 1);
		EXPECT_EQ(Viewport->GetRenderGraphSnapshot().Revision, Graph.Revision + 1);
		EXPECT_EQ(Renderer.Cuts, (std::vector<bool>{true, false, true, false, false}));
	}

	TEST_F(FSceneViewportResourceTests, RenderThreadCallerDoesNotWaitOnItself)
	{
		auto Viewport = FSceneViewport::CreateOffscreen(nullptr);
		ENQUEUE_RENDER_COMMAND(PrepareViewportOnRenderThread)([Viewport](FRHICommandListImmediate&) {
			Viewport->PrepareDisplay({32.0f, 32.0f});
		});
		FlushRenderingCommands();
		EXPECT_NE(Viewport->GetDisplayTexture(), nullptr);
		EXPECT_TRUE(RHI.bCreatedOnRenderThread);
		EXPECT_EQ(RHI.CreationCount, 1u);
		EXPECT_EQ(RHI.TransitionCount, 1u);
		EXPECT_EQ(RHI.GPUIdleCount, 0u);
	}

	TEST_F(FSceneViewportResourceTests, MonaResizeDrainsEarlierFramesBeforeReplacingTheTarget)
	{
		Mona::FMonaRHIRenderer Renderer;
		auto Window = std::make_shared<MWindow>();
		Mona::FMonaViewportTestAccess::Register(Renderer, *Window, MakeRefCount<FPresentationTestViewport>(), {1000, 680});
		Renderer.RequestResize(Window, 800, 600);
		Renderer.RequestResize(Window, 1000, 680);
		EXPECT_TRUE(Renderer.GetViewportResource(*Window));
		EXPECT_EQ(RHI.ResizeCount, 0u);
		Renderer.RequestResize(Window, 800, 600);
		Renderer.RequestResize(Window, 900, 600);
		std::promise<void> Release;
		auto Ready = Release.get_future().share();
		std::atomic<bool> Consumed{false};
		bool bResizeAfterPriorFrame = false;
		bool bResizeOnRenderingThread = false;
		RHI.OnResize = [&] {
			bResizeAfterPriorFrame = Consumed.load();
			bResizeOnRenderingThread = IsInRenderingThread();
		};
		ENQUEUE_RENDER_COMMAND(ConsumePreResizeWindowFrame)([Ready, &Consumed](FRHICommandListImmediate&) {
			Ready.wait();
			Consumed = true;
		});
		std::jthread Unblock([&Release] {
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
			Release.set_value();
		});
		EXPECT_TRUE(Renderer.GetViewportResource(*Window));
		EXPECT_TRUE(bResizeAfterPriorFrame);
		EXPECT_TRUE(bResizeOnRenderingThread);
		EXPECT_EQ(RHI.LastResize, FIntPoint(900, 600));
		EXPECT_EQ(RHI.ResizeCount, 1u);
		Renderer.RequestResize(Window, 900, 600);
		EXPECT_TRUE(Renderer.GetViewportResource(*Window));
		EXPECT_EQ(RHI.ResizeCount, 1u);
		EXPECT_EQ(RHI.GPUIdleCount, 0u);
		Unblock.join();
		FlushRenderingCommands();
		RHI.OnResize = {};
	}
}
