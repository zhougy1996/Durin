#include "RenderingThreadTest.h"
#include "../../RDGBarrierTestSupport.h"
#include "BufferVisualizationData.h"
#include "Client/SceneViewport.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/StrongObjectPtr.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Math/Operations.h"
#include "Modules/ModuleTestSupport.h"
#include "RenderingThread.h"
#include "Rendering/PrimitiveSceneProxy.h"
#include "SceneInfo.h"
#include "SceneView.h"
#include "SceneViewExtension.h"
#include "SceneViewStateReference.h"
#include "RendererModule.h"
#include "Renderers/MeshPassProcessor.h"
#include "Renderers/MeshDrawCommandSubmission.h"
#include "Tasks/TaskScheduler.h"
#include "Renderers/SceneOcclusion.h"
#include "RDG/RDG.h"
#include "RDG/RDGParameterStruct.h"
#include "Tasks/Task.h"
#include "RDG/RDGDiagnostics.h"
#include "Renderers/MeshDrawCommandPassSet.h"
#include "Renderers/GPUSceneRendering.h"
#include "RHICommandList.h"
#include "RHIResources.h"
#include <gtest/gtest.h>

using FRendererSceneContractTests = Durin::Testing::FRenderingThreadTest;

TEST(FPrimitiveSceneInfoTests, NewProxyCombinesLevelSnapshotWithPrimitiveIntent)
{
	using namespace Durin;
	struct FProxy final : FPrimitiveSceneProxy
	{
		auto GetLocalBounds() const -> FBox override { return {}; }
	};
	TStrongObjectPtr<DWorld> Source(NewObject<DWorld>());
	const FObjectKey Key(Source->InitializePersistentLevel());
	const auto Visible = [](bool PrimitiveVisible, FPrimitiveLevelVisibility Level) {
		FPrimitiveSceneInfo Info(FPrimitiveComponentId(1), std::make_unique<FProxy>(), PrimitiveVisible, Level);
		return Info.IsVisible();
	};
	EXPECT_TRUE(Visible(true, {}));
	EXPECT_TRUE(Visible(true, {Key, true}));
	EXPECT_FALSE(Visible(false, {Key, true}));
	EXPECT_FALSE(Visible(true, {Key, false}));
}

TEST_F(FRendererSceneContractTests, BufferVisualizationPreservesSelectionAndOverviewGaps)
{
	using namespace Durin;
	FBufferVisualizationData Data;
	FSceneViewSettings Settings;
	Settings.CurrentBufferVisualizationMode = "Previous";
	EXPECT_FALSE(Data.SetVisualizationTarget(Settings, "Missing"));
	EXPECT_FALSE(Settings.bVisualizeBuffer);
	EXPECT_EQ(Settings.CurrentBufferVisualizationMode, FName("Previous"));
	for (const auto* Name : {"", "  None ", "Overview"})
	{
		EXPECT_TRUE(Data.SetVisualizationTarget(Settings, Name));
		EXPECT_TRUE(Settings.bVisualizeBuffer);
		EXPECT_TRUE(Settings.CurrentBufferVisualizationMode.IsNone());
	}
	Data.SetCurrentOverviewMaterialNames(" , Missing, ,");
	EXPECT_FALSE(Data.IsDifferentToCurrentOverviewMaterialNames(" , Missing, ,"));
	ASSERT_EQ(Data.GetOverviewMaterials().size(), 4u);
	for (auto Slot : Data.GetOverviewMaterials()) EXPECT_TRUE(Slot.IsNone());
	Data.SetCurrentOverviewMaterialNames(",,,,,,,,,,,,,,,,,");
	EXPECT_EQ(Data.GetOverviewMaterials().size(), 16u);
	Data.Shutdown();
	EXPECT_TRUE(Data.GetOverviewMaterials().empty());
}

TEST(FMeshRecordingTests, CompactedRangesCoverEveryDrawOnceAndKeepTranslucencyTogether)
{
	using namespace Durin;
	using namespace RendererPrivate;
	for (const auto Policy : {EMeshRecordingPolicy::Auto, EMeshRecordingPolicy::Serial, EMeshRecordingPolicy::Parallel})
	{
		const uint32 Width = MeshRecordingWidth(Policy, 512);
		if (Policy != EMeshRecordingPolicy::Serial && GetTaskSchedulerWorkerCount() > 1)
			EXPECT_GT(Width, 1u);
		for (const uint32 Count : {0u, 1u, 3u, 129u, 512u})
			for (const uint32 Tail : {0u, Count / 2, Count})
			{
				const FMeshDrawRanges Plan{Count, Width, Tail};
				uint32 Cursor = 0;
				for (uint32 I = 0; I < Plan.NumRanges(); ++I)
				{
					const auto Run = Plan[I];
					ASSERT_EQ(Run.FirstCommand, Cursor);
					ASSERT_GT(Run.NumCommands, 0u);
					Cursor += Run.NumCommands;
					if (Cursor < Count) EXPECT_LE(Cursor, Count - Tail);
				}
				EXPECT_EQ(Cursor, Count);
				if (Policy == EMeshRecordingPolicy::Serial || Tail == Count)
					EXPECT_LE(Plan.NumRanges(), 1u);
			}
	}
}

TEST(FMeshSortDepthTests, UsesSectionCenterOrFallsBackToWorldBounds)
{
	using namespace Durin;
	FSceneView View;
	View.Settings.Mode.TranslucentSortPolicy = ETranslucentSortPolicy::ViewDepth;
	View.ViewMatrix = FMatrix(1.0);
	const auto Transform = Math::TranslationMatrix(FVector3{5.0, 0.0, 0.0});
	const FVector3 Center{10.0, 0.0, 0.0};
	EXPECT_DOUBLE_EQ(RendererPrivate::GetMeshSortDepth(View, Center, Transform, FVector3{2.0, 0.0, 0.0}), 7.0);
	EXPECT_DOUBLE_EQ(RendererPrivate::GetMeshSortDepth(View, Center, Transform, std::nullopt), 10.0);
	const FVector3 Invalid{std::numeric_limits<double>::quiet_NaN(), 0.0, 0.0};
	EXPECT_DOUBLE_EQ(RendererPrivate::GetMeshSortDepth(View, Center, Transform, Invalid), 10.0);
	EXPECT_FALSE(std::isfinite(RendererPrivate::GetMeshSortDepth(View, Invalid, Transform, std::nullopt)));
}

TEST_F(FRendererSceneContractTests, OcclusionRequiresStrictDepthOnEveryCoveredTile)
{
	using namespace Durin;
	FSceneView View;
	View.ViewRect.Width = View.ViewRect.Height = 64;
	const FBox Bounds({-0.25, -0.25, 0.6}, {0.25, 0.25, 0.7});
	std::array<float, 16> Tiles;
	Tiles.fill(0.7f);
	EXPECT_FALSE(IsOccludedByDepthTiles(View, Bounds, 64, 64, Tiles));
	Tiles.fill(0.8f);
	EXPECT_TRUE(IsOccludedByDepthTiles(View, Bounds, 64, 64, Tiles));
	Tiles[10] = 0.f;
	EXPECT_FALSE(IsOccludedByDepthTiles(View, Bounds, 64, 64, Tiles));
	Tiles.fill(0.8f);
	EXPECT_FALSE(IsOccludedByDepthTiles(View, FBox({0.0, 0.0, -0.1}, {0.2, 0.2, 0.1}), 64, 64, Tiles));
	EXPECT_FALSE(IsOccludedByDepthTiles(View, Bounds, 64, 64, {}));
}

TEST_F(FRendererSceneContractTests, PerspectiveOcclusionKeepsThinExposedAndNearClippedBounds)
{
	using namespace Durin;
	FSceneView View;
	View.ViewRect.Width = View.ViewRect.Height = 64;
	// Positive-Z perspective with near=1, far=10. The thin box straddles a tile edge.
	{
		View.ProjectionMatrix = FMatrix(1.0);
		View.ProjectionMatrix[2][2] = -1.0 / 9;
		View.ProjectionMatrix[3][2] = 10.0 / 9;
		View.ProjectionMatrix[2][3] = 1;
		View.ProjectionMatrix[3][3] = 0;
		View.ViewProjectionMatrix = View.ProjectionMatrix;
		std::array<float, 16> Tiles;
		Tiles.fill(0.5f);
		const FBox Thin({-0.001, -0.2, 4.0}, {0.001, 0.2, 4.0});
		EXPECT_TRUE(IsOccludedByDepthTiles(View, Thin, 64, 64, Tiles));
		EXPECT_FALSE(IsOccludedByDepthTiles(View, FBox({-0.2, -0.2, 0.9}, {0.2, 0.2, 4}), 64, 64, Tiles));
		EXPECT_FALSE(IsOccludedByDepthTiles(View, FBox({-0.2, -0.2, -1}, {0.2, 0.2, 4}), 64, 64, Tiles));
		Tiles[5] = 0.f;
		EXPECT_FALSE(IsOccludedByDepthTiles(View, Thin, 64, 64, Tiles));
	}
}

TEST_F(FRendererSceneContractTests, ViewStateOwnerCanBeReleasedAfterRendererShutdown)
{
	using namespace Durin;
	FSceneViewStateReference Late;
	for (int Cycle = 0; Cycle < 2; ++Cycle)
	{
		FRendererModule Renderer;
		FModuleTestHarness Lifecycle("ViewStateRestart");
		Lifecycle.Start(Renderer);
		Late.Allocate(Renderer);
		ASSERT_TRUE(Late.GetReference());
		Lifecycle.Shutdown();
		EXPECT_FALSE(Late.GetReference());
	}
	Late.Destroy();
}

TEST_F(FRendererSceneContractTests, ViewExtensionsSelectOnceAndRetainOnlySubmittedFamilies)
{
	using namespace Durin;
	auto Viewport = FSceneViewport::CreateOffscreen(nullptr);
	struct FProbe final : ISceneViewExtension
	{
		int32 Priority = 0;
		const FSceneViewport* Target = nullptr;
		mutable int32 Checks = 0;
		int32 Families = 0;
		int32 Views = 0;
		auto GetPriority() const -> int32 override { return Priority; }
		auto IsActiveThisFrame(const FSceneViewExtensionContext& Context) const -> bool override
		{
			++Checks;
			return Context.Viewport == Target;
		}
		void SetupViewFamily(FSceneViewRenderOptions& Options) override
		{
			++Families;
			Options.bEnableGPUCulling = true;
		}
		void SetupView(const FSceneViewFamily& Family, FSceneView&) override
		{
			EXPECT_TRUE(Family.Options.bEnableGPUCulling);
			++Views;
		}
	};

	auto First = FSceneViewExtensions::NewExtension<FProbe>();
	auto Second = FSceneViewExtensions::NewExtension<FProbe>();
	auto High = FSceneViewExtensions::NewExtension<FProbe>();
	High->Priority = 5;
	First->Target = Second->Target = High->Target = Viewport.get();
	FSceneViewExtensions::RegisterExtension(First);
	std::weak_ptr<FProbe> Expired = FSceneViewExtensions::NewExtension<FProbe>();
	EXPECT_TRUE(Expired.expired());
	std::weak_ptr<FProbe> Pending = First;
	{
		FSceneViewFamily Family;
		AddSceneView(FSceneViewInitOptions(Family));
		AddSceneView(FSceneViewInitOptions(Family));
		Family.AddViewExtension(First);
		FSceneViewExtensions::SetupViewExtensions(Family, Viewport.get());
		const auto& Active = Family.GetViewExtensions();
		ASSERT_EQ(Active.size(), 3u);
		EXPECT_EQ(Active[0], High);
		EXPECT_EQ(Active[1], First);
		EXPECT_EQ(Active[2], Second);
		EXPECT_EQ(First->Checks, 1);
		EXPECT_EQ(First->Families, 1);
		EXPECT_EQ(First->Views, 2);
		FSceneViewExtensions::UnregisterExtension(First);
		First.reset();
		EXPECT_FALSE(Pending.expired());
		FSceneViewFamily Next;
		FSceneViewExtensions::SetupViewExtensions(Next, Viewport.get());
		EXPECT_EQ(Next.GetViewExtensions().size(), 2u);
		FSceneViewFamily Capture;
		FSceneViewExtensions::SetupViewExtensions(Capture);
		EXPECT_TRUE(Capture.GetViewExtensions().empty());
		EXPECT_FALSE(Capture.Options.bEnableGPUCulling);
	}
	EXPECT_TRUE(Pending.expired());
}

TEST_F(FRendererSceneContractTests, SceneViewportsOwnIsolatedOptInStateAndConsumeCutsOnce)
{
	Durin::FRendererModule Renderer;
	Durin::FModuleTestHarness Lifecycle("ViewportState");
	Lifecycle.Start(Renderer);
	{
		auto Main = Durin::FSceneViewport::CreateOffscreen(nullptr);
		auto Auxiliary = Durin::FSceneViewport::CreateOffscreen(nullptr);
		Main->InitializeViewState(&Renderer);
		const auto MainState = Main->GetViewState();
		Main->InitializeViewState(&Renderer);
		EXPECT_EQ(Main->GetViewState(), MainState);
		Auxiliary->InitializeViewState(&Renderer);
		EXPECT_TRUE(Main->GetViewState());
		EXPECT_TRUE(Auxiliary->GetViewState());
		EXPECT_NE(Main->GetViewState(), Auxiliary->GetViewState());
		EXPECT_TRUE(Main->ConsumeHistoryReset());
		EXPECT_FALSE(Main->ConsumeHistoryReset());
		EXPECT_TRUE(Auxiliary->ConsumeHistoryReset());
		Main->RequestHistoryReset();
		EXPECT_TRUE(Main->ConsumeHistoryReset());
		EXPECT_FALSE(Auxiliary->ConsumeHistoryReset());
	}
	Lifecycle.Shutdown();
}

TEST_F(FRendererSceneContractTests, ViewportDiagnosticsAreRequestedIndependentlyAndClearOnFailure)
{
	using namespace Durin;
	auto Main = FSceneViewport::CreateOffscreen(nullptr);
	auto Auxiliary = FSceneViewport::CreateOffscreen(nullptr);
	Main->RequestRenderStatisticsSnapshot();
	Main->RequestRenderStatisticsSnapshot();
	EXPECT_FALSE(Main->ConsumeRenderGraphCaptureRequest());
	EXPECT_FALSE(Auxiliary->ConsumePrimaryViewStatisticsRequest());
	EXPECT_TRUE(Main->ConsumePrimaryViewStatisticsRequest());
	EXPECT_FALSE(Main->ConsumePrimaryViewStatisticsRequest());

	Main->RequestRenderGraphCapture();
	EXPECT_FALSE(Main->ConsumePrimaryViewStatisticsRequest());
	EXPECT_FALSE(Auxiliary->ConsumeRenderGraphCaptureRequest());
	EXPECT_TRUE(Main->ConsumeRenderGraphCaptureRequest());
	EXPECT_FALSE(Main->ConsumeRenderGraphCaptureRequest());

	EnqueueRenderCommand("PublishViewportDiagnostics", [Main](FRHICommandListImmediate&) {
		Main->PublishRenderStatistics_RenderThread({}, true);
		Main->PublishRenderGraphCapture_RenderThread(std::make_shared<FRDGCapture>(), true);
	});
	FlushRenderingCommands();
	const auto Statistics = Main->GetRenderStatisticsSnapshot();
	const auto Graph = Main->GetRenderGraphSnapshot();
	EXPECT_TRUE(Statistics.bAvailable);
	EXPECT_TRUE(Graph.bAvailable);
	ASSERT_TRUE(Graph.Capture);
	EXPECT_FALSE(Auxiliary->GetRenderStatisticsSnapshot().bAvailable);
	EXPECT_FALSE(Auxiliary->GetRenderGraphSnapshot().bAvailable);

	EnqueueRenderCommand("ClearViewportDiagnostics", [Main](FRHICommandListImmediate&) {
		Main->PublishRenderStatistics_RenderThread({}, false);
		Main->PublishRenderGraphCapture_RenderThread(nullptr, false);
	});
	FlushRenderingCommands();
	const auto FailedStatistics = Main->GetRenderStatisticsSnapshot();
	const auto FailedGraph = Main->GetRenderGraphSnapshot();
	EXPECT_FALSE(FailedStatistics.bAvailable);
	EXPECT_GT(FailedStatistics.Revision, Statistics.Revision);
	EXPECT_FALSE(FailedGraph.bAvailable);
	EXPECT_GT(FailedGraph.Revision, Graph.Revision);
	EXPECT_FALSE(FailedGraph.Capture);
}

namespace Durin
{

	TEST_F(FRendererSceneContractTests, UnusedMeshSetupBelongsToThePassSetThroughExecutionAndAbandonment)
	{
		EnqueueRenderCommand("UnusedMeshSetup", [](FRHICommandListImmediate&) {
			FBarrierRecordingContext Backend;
			FRHICommandListExecutor Executor(Backend);
			FGPUSceneDynamicContext Submission;
			for (bool Execute : {true, false})
			{
				Tasks::FTaskEvent Gate("Generate");
				std::atomic<bool> Generated = false;
				FRDGBuilder Graph;
				{
					FMeshDrawCommandPassSet Passes;
					auto& Pass = Passes.Get(RendererPrivate::EMeshPipelinePass::Forward);
					Pass.DispatchPassSetup(2, [&] {
						EXPECT_TRUE(Gate.Wait(2.0));
						Generated = true;
					});
					EXPECT_TRUE(Pass.DispatchInstanceSetup(Graph, Submission, false, 0));
					EXPECT_FALSE(Pass.DispatchInstanceSetup(Graph, Submission, false, 0));
					if (Execute)
					{
						Graph.AddPass("Independent", Graph.AllocParameters<FRenderTargetBindingSlots>(),
							ERDGPassFlags::Copy | ERDGPassFlags::NeverCull, [&](FRHICommandListImmediate&) {
								EXPECT_TRUE(Pass.HasPendingSetup());
								EXPECT_EQ(Pass.GetMaxNumDraws(), 2u);
								Gate.Trigger();
							});
						Graph.Execute(Executor.GetImmediateCommandList());
						Passes.WaitForPendingSetupTasks();
						EXPECT_FALSE(Pass.HasPendingSetup());
						EXPECT_EQ(Pass.GetMaxNumDraws(), 0u);
					}
					else Gate.Trigger();
				}
				EXPECT_TRUE(Generated.load());
			}
		});
		FlushRenderingCommands();
	}

	TEST_F(FRendererSceneContractTests, RejectsIncompatibleViewFamiliesBeforeScenePreparation)
	{
		FRendererModule Renderer;
		FModuleTestHarness Lifecycle("FamilyAdmission");
		Lifecycle.Start(Renderer);
		EnqueueRenderCommand("FamilyAdmission", [&Renderer](FRHICommandListImmediate& Commands) {
			auto Output = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D(
				"FamilyOutput", 32, 32, EPixelFormat::RGBA16_FLOAT));
			const auto Submit = [&](FSceneViewRect Right, ERenderMode Mode) {
				FSceneViewFamily Family;
				FSceneViewInitOptions LeftView(Family);
				LeftView.UnconstrainedViewRect = {0, 0, 16, 32};
				LeftView.Settings.Mode.RenderMode = ERenderMode::Lit;
				AddSceneView(std::move(LeftView));
				FSceneViewInitOptions RightView(Family);
				RightView.UnconstrainedViewRect = Right;
				RightView.Settings.Mode.RenderMode = Mode;
				AddSceneView(std::move(RightView));
				return Renderer.RenderViewFamily_RenderThread(Commands, Family, Output.GetReference()).Result;
			};
			// A valid layout reaches scene preparation. This fixture has no scene.
			EXPECT_EQ(Submit({16, 0, 16, 32}, ERenderMode::Lit), ERenderViewResult::RendererResourcesUnavailable);
			EXPECT_EQ(Submit({16, 0, 16, 32}, ERenderMode::Unlit), ERenderViewResult::InvalidOutput);
			EXPECT_EQ(Submit({15, 0, 16, 32}, ERenderMode::Lit), ERenderViewResult::InvalidOutput);
			EXPECT_EQ(Submit({17, 0, 16, 32}, ERenderMode::Lit), ERenderViewResult::InvalidOutput);
		});
		FlushRenderingCommands();
		Lifecycle.Shutdown();
	}

	TEST_F(FRendererSceneContractTests, ViewFamiliesPreserveSubmittedCameraAndProjectionOverride)
	{
		FSceneViewFamily Left, Right;
		FSceneViewInitOptions Options(Right);
		Options.UnconstrainedViewRect = {17, 0, 17, 17};
		Options.AspectRatioConstraint = 0.5f;
		Options.ViewLocation = {4.0, 7.0, 2.0};
		Options.ViewMatrix = Math::TranslationMatrix(-Options.ViewLocation);
		Options.ProjectionMatrix[0][0] = 2.0;
		AddSceneView(Options);
		AddSceneView(FSceneViewInitOptions(Left));
		const auto Moved = std::move(Right);
		ASSERT_EQ(Left.GetViews().size(), 1u);
		ASSERT_EQ(Moved.GetViews().size(), 1u);
		const auto& Submitted = Moved.GetViews().front();
		EXPECT_EQ(Submitted.ViewLocation, Options.ViewLocation);
		EXPECT_EQ(Submitted.ViewMatrix, Options.ViewMatrix);
		EXPECT_EQ(Submitted.ProjectionMatrix, Options.ProjectionMatrix);
		EXPECT_EQ(Submitted.ViewProjectionMatrix, Options.ProjectionMatrix * Options.ViewMatrix);
		EXPECT_EQ(Submitted.UnconstrainedViewRect, Options.UnconstrainedViewRect);
		EXPECT_EQ(Submitted.AspectRatioConstraint, Options.AspectRatioConstraint);
		EXPECT_EQ(Left.GetViews().front().UnconstrainedViewRect, FSceneViewRect{});
		Options.ViewProjectionMatrixOverride = Options.ViewMatrix;
		const FSceneView Capture(Options);
		EXPECT_EQ(Capture.ViewProjectionMatrix, Options.ViewMatrix);
	}
}
