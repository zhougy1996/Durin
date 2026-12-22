#pragma once

#include "InspectionMaterialTestSupport.h"

namespace Durin::Tests::Inspection
{
	// Explicit evidence runs only. CPU measures recording, GPU covers the same view family.
	inline void Measure(FRendererModule& Renderer, FFixture& Fixture, const std::filesystem::path& Directory)
	{
		std::string CSV = "mode,frame,cpu_ns,gpu_ns,draws,material_draws,copy_passes,peak_active_bytes,retained_bytes,retained_resources\n";
		for (const int Count : {0, 1, 3, 6, 0})
		{
			SCOPED_TRACE(Count);
			const auto View = MakeView(1920, 1080);
			const auto Desc = TargetDesc(1920, 1080);
			FSceneViewFamily Family(&*Fixture.Scene, View, {});
			if (Count == 1 || Count == 3)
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
				std::array<FGPUTimingQueryRHIRef, Samples> Queries;
				std::array<int64, Samples> Times{};
				struct FStats
				{
					uint64 Draws, MaterialDraws, Copies;
					FRDGAllocationStatistics Memory;
				};
				std::array<FStats, Samples> Stats{};
				for (int Frame = -Warm; Frame < Samples; ++Frame)
				{
					Water::FGeometryQualificationFrame Scope(Commands);
					auto Current = Family;
					if (Count == 6) AttachInspection(Current, Commands, Fixture, nullptr);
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
					if (Frame < 0) continue;
					ASSERT_EQ(Outcome.PerViewStatistics.size(), 1u);
					Times[Frame] = std::chrono::duration_cast<std::chrono::nanoseconds>(Elapsed).count();
					Stats[Frame] = {Outcome.PerViewStatistics.front().Summary.DrawCalls, uint64(Draws),
						uint64(std::ranges::count_if(Capture.Passes, [](const auto& Pass) {
							return Pass.Type == ERDGPassType::Copy && Pass.Name != "Test.ObserveMaterials";
						})), Capture.AllocationStatistics};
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
					CSV += std::format("{},{},{},{},{},{},{},{},{},{}\n", Count, I, Times[I], GPU.DurationNanoseconds,
						S.Draws, S.MaterialDraws, S.Copies, S.Memory.ActiveBytes, S.Memory.RetainedBytes, S.Memory.RetainedResources);
				}
			});
			FlushRenderingCommands();
			if (testing::Test::HasFatalFailure()) return;
		}
		std::filesystem::create_directories(Directory);
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(CSV)), Directory / "inspection.csv"));
	}
}
