#pragma once

#include "SceneQualificationFrame.h"
#include "InspectionMaterialTestSupport.h"

namespace Durin::Tests::Inspection
{
	// Explicit evidence runs only. CPU measures recording, GPU covers the same view family.
	inline void Measure(FRendererModule& Renderer, FFixture& Fixture, const std::filesystem::path& Directory, bool Buffers = false)
	{
		auto& Data = GetBufferVisualizationData();
		std::string DefaultOverview;
		if (Buffers)
		{
			ASSERT_TRUE(Data.Initialize());
			const auto Prepare = [&](FName Name) {
				auto* Material = Data.GetMaterial(Name);
				ASSERT_TRUE(Material) << Name.ToString();
				Material->CacheResourceShadersForRendering(Fixture.Scene->GetFeatureLevel(),
					EMaterialQualityLevel::High, EMaterialShaderPrecompileMode::Synchronous);
			};
			const auto& Slots = Data.GetOverviewMaterials();
			for (size_t I = 0; I < Slots.size(); ++I)
			{
				if (I) DefaultOverview += ',';
				if (Slots[I].IsNone()) continue;
				DefaultOverview += Slots[I].ToString();
				ASSERT_NO_FATAL_FAILURE(Prepare(Slots[I]));
			}
			ASSERT_NO_FATAL_FAILURE(Prepare("FinalImage"));
		}
		std::string CSV = "mode,frame,cpu_ns,gpu_ns,draws,material_draws,copy_passes,peak_active_bytes,retained_bytes,retained_resources";
		CSV += Buffers ? ",passes,readbacks\n" : "\n";
		const int InspectionModes[] = {0, 1, 3, 6, 0};
		// Two initial baselines and two cycles expose changes after the pool warms up.
		const int BufferModes[] = {0, 0, 1, 11, 4, 0, 1, 11, 4, 0};
		for (const int Count : Buffers ? std::span<const int>(BufferModes) : std::span<const int>(InspectionModes))
		{
			SCOPED_TRACE(Count);
			auto View = MakeView(1920, 1080);
			if (Buffers)
			{
				View.FeatureLevel = Fixture.Scene->GetFeatureLevel();
				View.Settings.AmbientOcclusion.bEnabled = true;
				if (Count == 4) Data.SetCurrentOverviewMaterialNames("SceneColor,AmbientOcclusion,MaterialAO,FinalImage");
				if (Count == 11) Data.SetCurrentOverviewMaterialNames(DefaultOverview);
				if (Count) { ASSERT_TRUE(Data.SetVisualizationTarget(View.Settings, Count == 1 ? "FinalImage" : "Overview")); }
			}
			const auto Desc = TargetDesc(1920, 1080);
			FSceneViewFamily Family(&*Fixture.Scene, View, {});
			if (Buffers)
			{
				auto& Submitted = Family.GetViews().front();
				Submitted.MaterialQualityOverride = EMaterialQualityLevel::High;
				Submitted.ResolvePostProcessMaterials_GameThread();
				ASSERT_EQ(Submitted.GetBufferVisualizationSettings().Materials.size(), size_t(Count));
			}
			else if (Count == 1 || Count == 3)
			{
				auto& Submitted = Family.GetViews().front();
				for (int I = 0; I < Count; ++I)
					Fixture.Assets[I]->OverrideBlendableSettings(Submitted, 1.f);
				Submitted.ResolvePostProcessMaterials_GameThread();
				ASSERT_EQ(Submitted.GetPostProcessMaterials().size(), size_t(Count));
			}
			constexpr int Warm = 30, Samples = 120;
			EnqueueRenderCommand("MeasureInspectionMaterials", [&](FRHICommandListImmediate& Commands) {
				auto Target = GDynamicRHI->RHICreateTexture(Commands, Desc);
				if (Buffers) { ASSERT_TRUE(PrepareQualificationView(Renderer, Commands, Family, Target)); }
				std::array<FGPUTimingQueryRHIRef, Samples> Queries;
				std::array<int64, Samples> Times{};
				struct FStats
				{
					uint64 Draws, MaterialDraws, Copies;
					size_t Passes, Readbacks;
					FRDGAllocationStatistics Memory;
				};
				std::array<FStats, Samples> Stats{};
				for (int Frame = -Warm; Frame < Samples; ++Frame)
				{
					FSceneQualificationFrame Scope(Commands);
					auto Current = Family;
					if (!Buffers && Count == 6) AttachInspection(Current, Commands, Fixture, nullptr);
					Current.bCaptureGraph = true;
					Current.StatisticsScope = EViewStatisticsScope::PrimaryView;
					if (Frame >= 0)
					{
						Queries[Frame] = GDynamicRHI->RHICreateGPUTimingQuery();
						ASSERT_TRUE(Queries[Frame]);
						Commands.BeginGPUTimingQuery(Queries[Frame]);
					}
					const auto Start = std::chrono::steady_clock::now();
					const auto Outcome = Renderer.RenderViewFamily_RenderThread(Commands, Current, Target);
					const auto Elapsed = std::chrono::steady_clock::now() - Start;
					if (Frame >= 0) Commands.EndGPUTimingQuery(Queries[Frame]);
					ASSERT_EQ(Outcome.Result, ERenderViewResult::Success);
					ASSERT_TRUE(Outcome.GraphCapture);
					const auto& Capture = *Outcome.GraphCapture;
					const auto Draws = std::ranges::count(Capture.Passes, "Scene.PostProcessMaterial", &FRDGPassCapture::Name);
					ASSERT_EQ(Draws, Count);
					const auto Reads = std::ranges::count_if(Capture.Passes, [](const auto& Pass) {
						return Pass.Name.find("Readback") != std::string::npos;
					});
					if (Buffers)
					{
						ASSERT_EQ(std::ranges::count(Capture.Passes, "Scene.GBuffer", &FRDGPassCapture::Name), 1);
						ASSERT_EQ(std::ranges::count(Capture.Passes, "Scene.AmbientOcclusion.Evaluate", &FRDGPassCapture::Name), 1);
						ASSERT_EQ(Reads, 0);
					}
					if (Frame < 0) continue;
					ASSERT_EQ(Outcome.PerViewStatistics.size(), 1u);
					Times[Frame] = std::chrono::duration_cast<std::chrono::nanoseconds>(Elapsed).count();
					Stats[Frame] = {Outcome.PerViewStatistics.front().Summary.DrawCalls, uint64(Draws),
						uint64(std::ranges::count_if(Capture.Passes, [](const auto& Pass) {
							return Pass.Type == ERDGPassType::Copy && Pass.Name != "Test.ObserveMaterials";
						})), Capture.Passes.size(), size_t(Reads), Capture.AllocationStatistics};
				}
				for (int Attempt = 0; Attempt < 1000 && Queries.back()->GetResult().State != ERHIGPUTimingResultState::Ready; ++Attempt)
				{
					++GRenderFrameCounterRenderThread;
					Commands.GetExecutor().SubmitBeginFrame();
					Commands.GetExecutor().SubmitEndFrame();
					Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
					std::this_thread::sleep_for(std::chrono::milliseconds(1));
				}
				for (int I = 0; I < Samples; ++I)
				{
					const auto GPU = Queries[I]->GetResult();
					ASSERT_EQ(GPU.State, ERHIGPUTimingResultState::Ready);
					const auto& S = Stats[I];
					CSV += std::format("{},{},{},{},{},{},{},{},{},{}", Count, I, Times[I], GPU.DurationNanoseconds,
						S.Draws, S.MaterialDraws, S.Copies, S.Memory.ActiveBytes, S.Memory.RetainedBytes, S.Memory.RetainedResources);
					if (Buffers) CSV += std::format(",{},{}", S.Passes, S.Readbacks);
					CSV += '\n';
				}
			});
			FlushRenderingCommands();
			if (testing::Test::HasFatalFailure()) return;
		}
		std::filesystem::create_directories(Directory);
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(CSV)), Directory / (Buffers ? "buffers.csv" : "inspection.csv")));
	}
}
