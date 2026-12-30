#include "DirectionalShadowTestSupport.h"
#include "GBufferGraphOutput.h"
#include "NativeTestEnvironmentVariable.h"
#include "RDG/RDGParameterStruct.h"
#include "RDG/RDGBufferTransfer.h"
#include "RDG/RDGDiagnostics.h"
#include "RHIGPUReadback.h"
#include "UnifiedBuffer.h"
#include "RDG/RDGTextureTransfer.h"
#include "Renderers/MeshDrawCommandSubmission.h"
#include "Renderers/SceneOcclusion.h"
#include "Renderers/SceneViewState.h"
#include "Renderers/ViewInfo.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Scene.h"
#include "SceneViewExtension.h"

static Durin::Testing::FSandboxSceneEnvironments Environments;

namespace Durin::Tests
{
	struct FGBufferSnapshots final : ISceneViewExtension
	{
		std::array<std::array<FByteBuffer, 5>, 2> Pixels;
		uint32 ViewIndex = 0;

		void PostRenderBasePass_RenderThread(FRDGBuilder& Graph, const FSceneView&, const FGBufferGraphOutput& Output) override
		{
			ASSERT_TRUE(Output.Textures);
			ASSERT_LT(ViewIndex, Pixels.size());
			const auto& G = *Output.Textures;
			const std::array Targets{G.Colors[0], G.Colors[1], G.Colors[2], Output.BasePassColor, G.ModelData};
			for (size_t I = 0; I < Targets.size(); ++I)
				AddReadbackTexturePass(Graph, "Snapshot", Targets[I], {}, {640, 360, 1},
					[&Bytes = Pixels[ViewIndex][I]](FByteBuffer Data) { Bytes = std::move(Data); });
			++ViewIndex;
		}
	};

	static void CompareAttachments(FBoxScene& Scene)
	{
		auto Run = [&](const char* Mode, const std::shared_ptr<FGBufferSnapshots>& Snapshots, bool Indirect = true) {
			Testing::FScopedEnvironmentVariable Policy("DURIN_MESH_DRAW_RECORDING", Mode);
			EnqueueRenderCommand("CompareGBuffer", [&](FRHICommandListImmediate& Commands) {
				FSceneQualificationFrame Frame(Commands);
				Scene.Renderer.BeginFrame_RenderThread(Commands);
				FSceneViewFamily Family;
				Family.Scene = Scene.Scene;
				Family.Options.bEnableDynamicInstancing = false;
				Family.Options.bEnableIndirectDraws = Indirect;
				Family.AddViewExtension(Snapshots);
				for (uint32 X : {0u, 320u})
				{
					auto View = Scene.View;
					View.ViewFamily = &Family;
					View.UnconstrainedViewRect = {X, 0, 320, 360};
					AddSceneView(std::move(View));
				}
				const auto Result = Scene.Renderer.RenderViewFamily_RenderThread(Commands, Family, Scene.Target);
				ASSERT_EQ(Result.Result, ERenderViewResult::Success);
				Commands.BlockUntilGPUIdle();
				Commands.PollReadbacks();
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
			});
			FlushRenderingCommands();
		};
		auto Direct = std::make_shared<FGBufferSnapshots>();
		auto Serial = std::make_shared<FGBufferSnapshots>();
		auto Auto = std::make_shared<FGBufferSnapshots>();
		auto Parallel = std::make_shared<FGBufferSnapshots>();
		Run("serial", Direct, false);
		Run("serial", Serial);
		Run("auto", Auto);
		Run("parallel", Parallel);
		for (size_t I = 0; I < 5; ++I)
		{
			const auto Stride = 640u * (I == 3 ? 8u : 4u);
			for (size_t View = 0; View < 2; ++View)
			{
				const auto& Bytes = Serial->Pixels[View][I];
				ASSERT_EQ(Bytes.size(), Stride * 360u);
				EXPECT_EQ(Bytes, Direct->Pixels[View][I]);
				EXPECT_EQ(Bytes, Auto->Pixels[View][I]);
				EXPECT_EQ(Bytes, Parallel->Pixels[View][I]);
			}
			for (size_t Y = 0; Y < 360; ++Y)
				ASSERT_TRUE(std::equal(Serial->Pixels[0][I].begin() + Y * Stride,
					Serial->Pixels[0][I].begin() + Y * Stride + Stride / 2, Serial->Pixels[1][I].begin() + Y * Stride));
		}
	}

	static void CheckScatterUpload()
	{
		EnqueueRenderCommand("ScatterReadback", [](FRHICommandListImmediate& Commands) {
			FSceneQualificationFrame Frame(Commands);
			FRendererRDGAllocator Allocator;
			// A pending compute pipeline initially selects the transfer fallback.
			const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
			do
			{
				FBufferRHIRef Storage;
				using FRow = std::array<uint32, 8>;
				const FRow First{1, 2, 3, 4, 5, 6, 7, 8};
				const FRow Last{8, 7, 6, 5, 4, 3, 2, 1};
				{
					FRDGBuilder Graph;
					const auto Buffer = ResizeStructuredBufferIfNeeded(Graph, Storage, 2 * sizeof(FRow), "Rows");
					FScatterUploadBuffer Upload(sizeof(FRow));
					Upload.Add(0, FRow{});
					Upload.Add(1, First);
					std::move(Upload).Upload(Graph, Buffer, "Initial");
					Graph.Execute(Commands, &Allocator);
				}
				FRHIGPUBufferReadback Readback;
				FRDGBuilder Graph;
				Graph.BeginCapture();
				constexpr uint32 Bytes = 3 * sizeof(FRow);
				const auto Buffer = ResizeStructuredBufferIfNeeded(Graph, Storage, Bytes, "Rows");
				FScatterUploadBuffer Upload(sizeof(FRow));
				Upload.Add(2, First);
				Upload.Add(0, Last);
				std::move(Upload).Upload(Graph, Buffer, "Sparse");
				AddEnqueueCopyPass(Graph, "ReadRows", Readback, Buffer, Bytes);
				Graph.Execute(Commands, &Allocator);
				Commands.BlockUntilGPUIdle();
				Commands.PollReadbacks();
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				ASSERT_TRUE(Readback.IsReady());
				const auto* Rows = static_cast<const FRow*>(Readback.Lock(Bytes));
				ASSERT_NE(Rows, nullptr);
				EXPECT_EQ(Rows[0], Last);
				EXPECT_EQ(Rows[1], First);
				EXPECT_EQ(Rows[2], First);
				Readback.Unlock();
				if (std::ranges::any_of(Graph.Capture().Passes, [](const auto& Pass) {
					return Pass.Type == ERDGAccessDomain::Compute;
				})) return;
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			} while (std::chrono::steady_clock::now() < Deadline);
			FAIL() << "ScatterUpload compute pipeline did not become ready";
		});
		FlushRenderingCommands();
	}

	static void CheckOcclusionReadback(FBoxScene& Boxes)
	{
		EnqueueRenderCommand("OcclusionReadback", [&](FRHICommandListImmediate& Commands) {
			FSceneQualificationFrame Frame(Commands);
			FRendererRDGAllocator Allocator;
			FSceneViewState State;
			auto& Tester = State.HZBOcclusionTester;
			FSceneView View(Boxes.View);
			View.SetViewRectangle({0, 0, 16, 16});
			uint64 Number = 0;
			auto Begin = [&] {
				++Number;
				return Tester.BeginView(View, *static_cast<FScene*>(Boxes.Scene), 16, 16, Number, Number / 60.0);
			};
			auto Snapshot = Begin();
			ASSERT_TRUE(Snapshot);
			auto Submit = [&](FRDGBuilder& Graph, FRDGTextureRef Depth) {
				auto Batch = std::make_shared<FHZBBoundsBatch>();
				Batch->Key = Snapshot->Key;
				Batch->Bounds.push_back({0, 0, 0, 0, 1, .5f});
				return Tester.Submit(Graph, Commands, {.bHasDrawCommands = true, .Textures = FGBufferTextures{}, .Depth = Depth},
					std::move(Batch));
			};
			// Only the HZB readback chain keeps this transient depth producer alive.
			auto MakeDepth = [](FRDGBuilder& Graph) {
				return Graph.CreateTexture({.Texture = FRHITextureCreateDesc::Create2D("Occluder", 16, 16, EPixelFormat::D32)
					.SetFlags(ETextureCreateFlags::DepthStencilTargetable | ETextureCreateFlags::ShaderResource)}, "Depth");
			};

			struct FCase { uint32 Count; bool ViewFailed = false; bool FamilyFailed = false; bool MoveCamera = false; bool Invalidate = false; };
			for (const auto [Count, ViewFailed, FamilyFailed, MoveCamera, Invalidate] :
				{FCase{3}, FCase{2}, FCase{0}, FCase{.Count = 3, .ViewFailed = true},
				 FCase{.Count = 3, .FamilyFailed = true}, FCase{3}, FCase{.Count = 3, .MoveCamera = true}, FCase{.Count = 3, .Invalidate = true}})
			{
				FRDGBuilder Graph;
				auto Depth = MakeDepth(Graph);
				auto P = Graph.AllocParameters<FRenderTargetBindingSlots>();
				P->DepthStencil = {Depth, {ERHITextureAspect::Depth, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::Clear};
				P->DepthStencil.ClearValue = FClearValueBinding(1.f, 0u);
				FViewInfo RenderView;
				RenderView.ViewState = &State;
				auto& Result = RenderView.MeshPasses.Get(RendererPrivate::EMeshPipelinePass::GBuffer);
				const auto Draw = Graph.AddDispatchPass("Draw", P, ERDGPassFlags::Raster,
					[&](FRDGDispatchPassBuilder& Builder, const FRenderTargetBindingSlots&) {
						Result.DispatchRanges(Builder, {Count, 2, 0},
							[Count](FRHICommandList&, uint32 First, uint32) { return Count != 2 || First != 0; });
					});
				const auto Unused = Graph.AddPass("Unused", Graph.AllocParameters<FRenderTargetBindingSlots>(),
					ERDGPassFlags::Copy, [](FRHICommandList&) { ADD_FAILURE(); });
				bool Submitted = Submit(Graph, Depth);
				// The optional HZB pipelines can still be compiling on the first view.
				const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
				while (!Submitted && Number == 1 && std::chrono::steady_clock::now() < Deadline)
				{
					std::this_thread::sleep_for(std::chrono::milliseconds(1));
					Submitted = Submit(Graph, Depth);
				}
				Graph.Execute(Commands, &Allocator);
				ASSERT_TRUE(Submitted);
				EXPECT_FALSE(Graph.IsPassCulled(Draw));
				EXPECT_TRUE(Graph.IsPassCulled(Unused));
				using EStatus = RendererPrivate::EMeshDrawStatus;
				EXPECT_EQ(Result.GetDrawStatus(), Count == 0 ? EStatus::Empty : Count == 2 ? EStatus::Incomplete : EStatus::Complete);
				if (Invalidate) Tester.Invalidate();
				if (ViewFailed) RenderView.SceneResult = ERenderViewResult::RendererResourcesUnavailable;
				RenderView.FinishOcclusion(FamilyFailed ? ERenderViewResult::RendererResourcesUnavailable : ERenderViewResult::Success);
				Commands.BlockUntilGPUIdle();
				Commands.PollReadbacks();
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
				// Move before consuming the completed submission, without a gap in history.
				if (MoveCamera) View.ViewLocation.x += 20000;
				Snapshot = Begin();
				ASSERT_TRUE(Snapshot);
				const bool Valid = Count == 3 && !ViewFailed && !FamilyFailed && !MoveCamera && !Invalidate;
				EXPECT_EQ(bool(Snapshot->Previous), Valid);
				if (Valid) EXPECT_EQ(Snapshot->Values, (std::vector<uint32>{1}));
				if (Number == 2)
				{
					Snapshot = Begin();
					ASSERT_TRUE(Snapshot);
					EXPECT_FALSE(Snapshot->Previous);
				}
			}
		});
		FlushRenderingCommands();
	}

	static void CheckLightingAndContactShadows(FBoxScene& Scene, const FByteBuffer& Lit)
	{
		FByteBuffer Hidden, Dim, Restored;
		Scene.CenterBox.SetActorHiddenInGame(true);
		ASSERT_NO_FATAL_FAILURE(Scene.Capture(Hidden));
		EXPECT_NE(Lit, Hidden);
		Scene.CenterBox.SetActorHiddenInGame(false);
		Scene.Light.SetIntensity(0.0f);
		ASSERT_NO_FATAL_FAILURE(Scene.Capture(Dim));
		EXPECT_GT(Tests::SumRGB(Lit), Tests::SumRGB(Dim));
		Scene.Light.SetIntensity(3.0f);
		ASSERT_NO_FATAL_FAILURE(Scene.Capture(Restored));
		EXPECT_EQ(Restored, Lit);

		Scene.Light.SetContactShadowLength(.35f);
		auto& Settings = Scene.View.Settings.DirectionalShadow;
		Settings.bAllowContactShadows = true;
		Settings.DiagnosticMode = EDirectionalShadowDiagnosticMode::ContactShadowContribution;
		FByteBuffer Compute, Fragment;
		auto Route = EContactShadowExecutionRoute::None;
		Settings.ContactRoutePreference = EContactShadowRoutePreference::Compute;
		ASSERT_NO_FATAL_FAILURE(Scene.Capture(Compute, &Route));
		EXPECT_EQ(Route, EContactShadowExecutionRoute::Compute);
		Settings.ContactRoutePreference = EContactShadowRoutePreference::Fragment;
		ASSERT_NO_FATAL_FAILURE(Scene.Capture(Fragment, &Route));
		EXPECT_EQ(Route, EContactShadowExecutionRoute::Fragment);
		EXPECT_EQ(Fragment, Compute);
		Settings.bAllowContactShadows = false;
		ASSERT_NO_FATAL_FAILURE(Scene.Capture(Restored, &Route));
		EXPECT_EQ(Route, EContactShadowExecutionRoute::None);
	}
}

TEST(FGBufferQualificationTests, GBufferRecordingAndLighting)
{
	using namespace Durin;
	// Asset compilation has a single lifetime in this process.
	Tests::WithBoxScene(640, 360, [](Tests::FBoxScene& Scene) {
		FByteBuffer Lit;
		ASSERT_NO_FATAL_FAILURE(Scene.Capture(Lit));
		{
			SCOPED_TRACE("Split-view attachments across recording modes");
			Tests::CompareAttachments(Scene);
		}
		{
			SCOPED_TRACE("Occlusion history and readback lifetime");
			Tests::CheckOcclusionReadback(Scene);
		}
		Tests::CheckScatterUpload();
		Tests::CheckLightingAndContactShadows(Scene, Lit);
	});
}
