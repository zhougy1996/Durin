#include "DirectionalShadowTestSupport.h"

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, FTaskEnvironment> Environments;
}

namespace Durin::Tests
{
	DURIN_IMPLEMENT_GLOBAL_SHADER(FDepthCaptureVertexShader);
	DURIN_IMPLEMENT_GLOBAL_SHADER(FDepthCaptureFragmentShader);
}

namespace
{
	[[maybe_unused]] testing::Environment*
		GDirectionalShadowAssetCompilingEnvironment =
			testing::AddGlobalTestEnvironment(
				new FDirectionalShadowAssetCompilingEnvironment);

	struct FTimingSummary
	{
		uint64 MedianNanoseconds = 0;
		uint64 P95Nanoseconds = 0;
	};

	auto SummarizeTimings(std::vector<uint64> Samples)
		-> FTimingSummary
	{
		if (Samples.empty()) return {};
		std::ranges::sort(Samples);
		return {
			.MedianNanoseconds = Samples[Samples.size() / 2u],
			.P95Nanoseconds = Samples[std::min(
				Samples.size() - 1u,
				static_cast<size_t>(std::ceil(
					static_cast<double>(Samples.size()) * 0.95)) - 1u)]};
	}

	std::vector<Durin::FGPUTimingQueryRHIRef>* GPreparationTimingQueries = nullptr;
	auto CapturePreparationTiming(const Durin::FGPUTimingQueryRHIRef& Query) -> void
	{
		if (!Durin::Tests::GQualificationWarmup && GPreparationTimingQueries) GPreparationTimingQueries->push_back(Query);
	}
}

static void ProfileShadowPreparation(size_t PrimitiveCount, bool bBoxes)
{
	ASSERT_EQ(Durin::GDynamicRHI, nullptr);
	Durin::FModuleManager::Get().LoadModule("RenderCore");
	Durin::Testing::FScopedRenderingEnvironment Rendering(Durin::ERHIBackend::Vulkan);
	auto& Renderer = Rendering.GetRenderer();
	Durin::SetViewRenderTelemetrySink(CaptureTelemetry);

	auto Quad = bBoxes ? MakeBoxRenderData() : MakeQuadRenderData();
	Durin::EnqueueRenderCommand("ShadowBaselineCapture",
		[&](Durin::FRHICommandListImmediate& CommandList) {
			ASSERT_TRUE(Quad->InitResources(CommandList));
		});
	Durin::FlushRenderingCommands();
	auto Opaque = MakeMaterial(
		Durin::EMaterialBlendMode::Opaque, {0.72, 0.72, 0.72});

	constexpr size_t WarmupFrames = 30u;
	constexpr size_t MeasuredFrames = 120u;
	Durin::FSceneTestOwner SceneOwner;
	Durin::FScene& Scene = *SceneOwner;
	for (size_t Index = 0; Index < PrimitiveCount; ++Index)
	{
		const double Offset = static_cast<double>(Index % 8u) * 0.0001;
		Durin::FSceneInterfaceTestAccess::ReplacePrimitiveProxy(Scene,
			Durin::FPrimitiveComponentId(Index + 1u),
			std::make_unique<Durin::FStaticMeshSceneProxy>(
				Quad.get(),
				std::vector<Durin::FMaterialRenderProxy*>{Opaque}),
			MakeTransform({.Translation = bBoxes ? Durin::FVector3{24.0 + Index * 3.0, -4.0 + Index * 2.0, 0.0} : Durin::FVector3{100.0, Offset, 0.0},
				.Scale = bBoxes ? Durin::FVector3{1.0} : Durin::FVector3{100.0, 100.0, 1.0}}));
	}
	Durin::FDirectionalLightSceneData Directional;
	Directional.Direction = {-1.0, 0.2, -0.25};
	Directional.Color = {1.0f, 1.0f, 1.0f};
	Directional.Intensity = 3.0f;
	Directional.bCastShadows = true;
	PublishLightForTest<Durin::FDirectionalLightSceneProxy>(
		Scene, Durin::FLightComponentId(100), Directional);
	Durin::FlushRenderingCommands();

	struct FProfile
	{
		std::vector<uint64> Logical;
		std::vector<uint64> Resources;
		std::vector<uint64> Submission;
		std::vector<uint64> GPU;
		std::vector<Durin::FGPUTimingQueryRHIRef> Queries;
		std::vector<uint64> Discovery;
		std::vector<uint64> StaticSpline;
		Durin::FViewRenderTelemetry LastTelemetry;
	};
	auto ProfileCandidate = [&](Durin::EDirectionalShadowCandidate Candidate) {
		auto Profile = std::make_shared<FProfile>();
		GPreparationTimingQueries = &Profile->Queries;
		auto ShadowDepthSampling = Durin::RendererSamples::ShadowDepth.Observe(CapturePreparationTiming);
		Durin::EnqueueRenderCommand("ShadowBaselineCapture",
			[&Renderer, &Scene, Candidate, Profile, PrimitiveCount](
				Durin::FRHICommandListImmediate& CommandList) {
				const auto Desc = Durin::FRHITextureCreateDesc::Create2D(
					"DirectionalShadowPreparationQualificationTarget",
					1920, 1080, Durin::EPixelFormat::SRGBA8_UNORM)
					.SetFlags(Durin::ETextureCreateFlags::RenderTargetable
						| Durin::ETextureCreateFlags::ShaderResource);
				Durin::FTextureRHIRef Target =
					Durin::GDynamicRHI->RHICreateTexture(CommandList, Desc);
				ASSERT_NE(Target, nullptr);
				for (size_t Frame = 0;
					 Frame < WarmupFrames + MeasuredFrames; ++Frame)
				{
					Durin::FSceneViewInitOptions View;
					constexpr double NearClip = 1.0;
					constexpr double FarClip = 300.0;
					const double YScale = 1.0 / std::tan(
						Durin::Math::DegreesToRadians(60.0) * 0.5);
					View.ProjectionMatrix = Durin::FMatrix(0.0);
					View.ProjectionMatrix[1][0] = YScale;
					View.ProjectionMatrix[2][1] = -YScale;
					View.ProjectionMatrix[0][2] =
						-NearClip / (FarClip - NearClip);
					View.ProjectionMatrix[3][2] =
						NearClip * FarClip / (FarClip - NearClip);
					View.ProjectionMatrix[0][3] = 1.0;
					View.UnconstrainedViewRect.Width = 1920;
					View.UnconstrainedViewRect.Height = 1080;
					View.Settings.Mode.VisibilityMode =
						Durin::EViewVisibilityMode::FrustumCullingDisabled;
					View.Settings.DirectionalShadow.Candidate = Candidate;
					View.Settings.DirectionalShadow.FilterQuality =
						Durin::EDirectionalShadowFilterQuality::Medium;
					View.Settings.DirectionalShadow.bEnableContactShadows = false;
					if (Frame == 0) ASSERT_TRUE(Durin::Tests::PrepareQualificationView(Renderer, CommandList, Durin::FSceneViewFamily(&Scene, View), Target));
					++Durin::GRenderFrameCounterRenderThread;
					CommandList.GetExecutor().SubmitBeginFrame();
					Renderer.BeginFrame_RenderThread(CommandList);
					const auto SubmissionStart = std::chrono::steady_clock::now();
					ASSERT_EQ(Renderer.RenderViewFamily_RenderThread(CommandList, Durin::FSceneViewFamily(&Scene, View), Target).Result,
						Durin::ERenderViewResult::Success);
					CommandList.GetExecutor().SubmitEndFrame();
					if (Frame >= WarmupFrames)
					{
						Profile->Submission.push_back(static_cast<uint64>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - SubmissionStart).count()));
						if (const auto* Work = Durin::RendererPrivate::GetLastMeshWorkSample())
						{
							EXPECT_EQ(Work->Frame, Durin::GRenderFrameCounterRenderThread);
							EXPECT_GE(Work->StaticHits, PrimitiveCount);
							EXPECT_LE(Work->FactHits, PrimitiveCount);
							EXPECT_GT(Work->MaterialChecks, 0u);
							EXPECT_LT(Work->MaterialChecks, PrimitiveCount);
							EXPECT_EQ(Work->ReceiverCaptures, 0u);
							EXPECT_EQ(Work->ReceiverSectionArrays, 0u);
							EXPECT_EQ(Work->ReceiverMaterialSelections, 0u);
							EXPECT_EQ(Work->Pipelines, 0u);
							EXPECT_EQ(Work->ShaderSelections, 0u);
							EXPECT_EQ(Work->Bindings, 0u);
							EXPECT_EQ(Work->DynamicBuilds, 0u);
						}
						Profile->Resources.push_back(GLastTelemetry.DirectionalShadow.ShadowResourcePreparationNanoseconds);
						Profile->Logical.push_back(
							GLastTelemetry.DirectionalShadow.ShadowLogicalPreparationNanoseconds);
						Profile->Discovery.push_back(
							GLastTelemetry.DirectionalShadow.ShadowDiscoveryMembershipNanoseconds);
						Profile->StaticSpline.push_back(
							GLastTelemetry.DirectionalShadow.ShadowStaticSplinePreparationNanoseconds);
					}
				}
				Profile->LastTelemetry = GLastTelemetry;
			});
		Durin::FlushRenderingCommands();
		ShadowDepthSampling.Stop();
		GPreparationTimingQueries = nullptr;
		for (uint32 Attempt = 0; Attempt < 100; ++Attempt)
		{
			if (std::ranges::all_of(Profile->Queries, [](const auto& Query) {
				return Query->GetResult().State == Durin::ERHIGPUTimingResultState::Ready;
			})) break;
			Durin::EnqueueRenderCommand("ShadowBaselineCapture", [](Durin::FRHICommandListImmediate& Commands) {
				++Durin::GRenderFrameCounterRenderThread;
				Commands.GetExecutor().SubmitBeginFrame();
				Commands.GetExecutor().SubmitEndFrame();
			});
			Durin::FlushRenderingCommands();
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		EXPECT_EQ(Profile->Queries.size(), WarmupFrames + MeasuredFrames);
		for (size_t Index = WarmupFrames; Index < Profile->Queries.size(); ++Index)
		{
			const auto Result = Profile->Queries[Index]->GetResult();
			EXPECT_EQ(Result.State, Durin::ERHIGPUTimingResultState::Ready);
			if (Result.State == Durin::ERHIGPUTimingResultState::Ready) Profile->GPU.push_back(Result.DurationNanoseconds);
		}
		Profile->Queries.clear();
		return *Profile;
	};

	const FProfile SingleMap = ProfileCandidate(
		Durin::EDirectionalShadowCandidate::SingleMap);
	const FProfile ThreeCascades = ProfileCandidate(
		Durin::EDirectionalShadowCandidate::ThreeCascades);
	const FTimingSummary SingleLogical = SummarizeTimings(SingleMap.Logical);
	const FTimingSummary CascadeLogical = SummarizeTimings(ThreeCascades.Logical);
	const FTimingSummary CascadeDiscovery =
		SummarizeTimings(ThreeCascades.Discovery);
	const FTimingSummary CascadeStatic =
		SummarizeTimings(ThreeCascades.StaticSpline);

	ASSERT_EQ(SingleMap.Logical.size(), MeasuredFrames);
	ASSERT_EQ(ThreeCascades.Logical.size(), MeasuredFrames);
	const size_t UniqueEligible =
		ThreeCascades.LastTelemetry.DirectionalShadow.ShadowUniqueEligibleStaticMeshCasters
		+ ThreeCascades.LastTelemetry.DirectionalShadow.ShadowUniqueEligibleSplineMeshCasters;
	EXPECT_EQ(UniqueEligible, PrimitiveCount);
	if (!bBoxes) EXPECT_GE(ThreeCascades.LastTelemetry.DirectionalShadow.ShadowMembershipPopcount * 2u, UniqueEligible * 3u);
	EXPECT_EQ(
		ThreeCascades.LastTelemetry.DirectionalShadow.ShadowStaticSplinePrimitiveFactBuilds,
		ThreeCascades.LastTelemetry.DirectionalShadow.ShadowMembershipPopcount);
	EXPECT_EQ(
		ThreeCascades.LastTelemetry.DirectionalShadow.ShadowSelectedLODFactBuilds,
		ThreeCascades.LastTelemetry.DirectionalShadow.ShadowMembershipPopcount);
	EXPECT_EQ(
		ThreeCascades.LastTelemetry.DirectionalShadow.ShadowStaticSplineSectionFactBuilds,
		ThreeCascades.LastTelemetry.DirectionalShadow.ShadowMembershipPopcount);
	EXPECT_GT(SingleLogical.MedianNanoseconds, 0u);
	EXPECT_GT(CascadeLogical.MedianNanoseconds, 0u);
	EXPECT_GT(CascadeDiscovery.MedianNanoseconds, 0u);
	EXPECT_GT(CascadeStatic.MedianNanoseconds, 0u);
	for (const auto* Profile : {&SingleMap, &ThreeCascades})
	{
		const auto& Shadow = Profile->LastTelemetry.DirectionalShadow;
		EXPECT_EQ(Shadow.ShadowSceneTraversals, 1u);
		EXPECT_EQ(Shadow.ShadowUniqueSubmittedCasters, PrimitiveCount);
		EXPECT_EQ(Shadow.ShadowCascadeClassificationTests,
			PrimitiveCount * (Profile == &SingleMap ? 1u : Durin::DirectionalShadowCascadeCount));
		EXPECT_GT(Shadow.ShadowMembershipPopcount, 0u);
		EXPECT_EQ(Shadow.ShadowPersistentCommandHits, Shadow.ShadowMembershipPopcount);
		EXPECT_EQ(Shadow.ShadowPersistentCommandMisses, 0u);
	}
	if (bBoxes) EXPECT_GT(ThreeCascades.LastTelemetry.DirectionalShadow.ShadowSuccessfulDraws, 0u);
	std::cout
		<< "Directional shadow preparation qualification: primitives=" << PrimitiveCount << ",boxes=" << bBoxes << ",single_median_ns="
		<< SingleLogical.MedianNanoseconds
		<< ",single_p95_ns=" << SingleLogical.P95Nanoseconds
		<< ",cascade_median_ns=" << CascadeLogical.MedianNanoseconds
		<< ",cascade_p95_ns=" << CascadeLogical.P95Nanoseconds
		<< ",discovery_median_ns=" << CascadeDiscovery.MedianNanoseconds
		<< ",discovery_p95_ns=" << CascadeDiscovery.P95Nanoseconds
		<< ",static_median_ns=" << CascadeStatic.MedianNanoseconds
		<< ",static_p95_ns=" << CascadeStatic.P95Nanoseconds
		<< ",resource_median_ns=" << SummarizeTimings(ThreeCascades.Resources).MedianNanoseconds
		<< ",resource_p95_ns=" << SummarizeTimings(ThreeCascades.Resources).P95Nanoseconds
		<< ",submission_median_ns=" << SummarizeTimings(ThreeCascades.Submission).MedianNanoseconds
		<< ",shadow_gpu_median_ns=" << SummarizeTimings(ThreeCascades.GPU).MedianNanoseconds
		<< ",command_hits=" << ThreeCascades.LastTelemetry.DirectionalShadow.ShadowPersistentCommandHits
		<< ",command_misses=" << ThreeCascades.LastTelemetry.DirectionalShadow.ShadowPersistentCommandMisses
		<< ",unique=" << UniqueEligible
		<< ",membership="
		<< ThreeCascades.LastTelemetry.DirectionalShadow.ShadowMembershipPopcount << '\n';

	Durin::SetViewRenderTelemetrySink(nullptr);
	SceneOwner.Reset();
	Rendering.ReleaseRenderer();
	Durin::EnqueueRenderCommand("ShadowBaselineCapture",
		[&](Durin::FRHICommandListImmediate&) { Quad->ReleaseResources(); });
	Durin::FlushRenderingCommands();

	// Export after both runs so file I/O cannot affect the measured frames.
	if (testing::Test::HasFailure()) return;
	std::string Csv = "cascades,sample,logical_ns,discovery_ns,static_ns,resource_ns,submission_ns,shadow_gpu_ns\n";
	for (const auto* Profile : {&SingleMap, &ThreeCascades})
	{
		const int Cascades = Profile == &SingleMap ? 1 : 3;
		for (size_t Index = 0; Index < MeasuredFrames; ++Index)
			Csv += std::format("{},{},{},{},{},{},{},{}\n", Cascades, Index,
				Profile->Logical[Index], Profile->Discovery[Index], Profile->StaticSpline[Index],
				Profile->Resources[Index], Profile->Submission[Index], Profile->GPU[Index]);
	}
	const auto Path = Durin::Testing::CreateTestFixtureDirectory(bBoxes ? "ShadowBoxes" : "ShadowOverlap")
		/ (bBoxes ? "boxes.csv" : "overlap.csv");
	ASSERT_TRUE(Durin::FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Csv)), Path));
	std::cout << "[ShadowPreparationBaseline] csv=" << Path.generic_string() << '\n';
}

TEST(FDirectionalShadowBaselineVulkanTests, ProfilesOccludedAndExposedMainViews)
{
	using namespace Durin;
	const char* Output = std::getenv("DURIN_OCCLUSION_CSV");
	if (!Output) GTEST_SKIP() << "Set DURIN_OCCLUSION_CSV in an exclusive timing lane.";
	std::ofstream Csv(Output);
	ASSERT_TRUE(Csv);
	Csv << "scene,block,enabled,frame,submitted,frustum_visible,culled,visible,draw_relevant,prepared,sections,prep_ns,gbuffer_gpu_ns,produced,ready_age_frames,history_hits\n";
	const bool Reverse = std::getenv("DURIN_OCCLUSION_REVERSE") != nullptr;
	FModuleManager::Get().LoadModule("RenderCore");
	Durin::Testing::FScopedRenderingEnvironment Rendering(Durin::ERHIBackend::Vulkan);
	auto& Renderer = Rendering.GetRenderer();
	SetViewRenderTelemetrySink(CaptureTelemetry);
	auto Quad = MakeQuadRenderData();
	EnqueueRenderCommand("ShadowBaselineCapture", [&](FRHICommandListImmediate& Commands) { ASSERT_TRUE(Quad->InitResources(Commands)); });
	FlushRenderingCommands();
	{
		const auto Material = MakeMaterial(EMaterialBlendMode::Opaque, {0.72, 0.72, 0.72});
		for (const bool High : { !Reverse, Reverse })
		{
			FSceneTestOwner Owner;
			FScene& Scene = *Owner;
			auto Place = [&](uint32 Id, FVector3 Position, FVector3 Scale) {
				FSceneInterfaceTestAccess::AddPrimitiveProxy(Scene, FPrimitiveComponentId(Id),
					std::make_unique<FStaticMeshSceneProxy>(Quad.get(), std::vector{Material}),
					MakeTransform({.Translation = Position, .Scale = Scale}));
			};
			Place(1, {0, 0, High ? 0.7 : 0.1}, {0.94, 0.94, 1});
			for (uint32 Index = 0; Index < 511; ++Index)
				Place(Index + 2, {-0.83 + 0.055 * (Index % 31), -0.8 + 0.1 * (Index / 31), 0.35}, {0.018, 0.027, 1});
			FDirectionalLightSceneData Light;
			Light.Intensity = 3;
			Light.bCastShadows = false;
			PublishLightForTest<FDirectionalLightSceneProxy>(Scene, FLightComponentId(1), Light);
			auto State = Renderer.AllocateViewState();
			FlushRenderingCommands();
			EnqueueRenderCommand("ShadowBaselineCapture", [&](FRHICommandListImmediate& Commands) {
				FSceneViewInitOptions View;
				View.State = State.GetReference();
				View.UnconstrainedViewRect.Width = 1920;
				View.UnconstrainedViewRect.Height = 1080;
				View.MaterialTimeSeconds = 0;
				const auto Target = GDynamicRHI->RHICreateTexture(Commands, FRHITextureCreateDesc::Create2D(
					"OcclusionTiming", 1920, 1080, EPixelFormat::SRGBA8_UNORM).SetFlags(
						ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::CPUReadback));
				ASSERT_TRUE(Target);
				FSceneViewRenderOptions Options;
				ASSERT_TRUE(Tests::PrepareQualificationView(Renderer, Commands, Durin::FSceneViewFamily(&Scene, View, Options), Target));
				auto BeginFrame = [&] {
					++GRenderFrameCounterRenderThread;
					Commands.GetExecutor().SubmitBeginFrame();
					Renderer.BeginFrame_RenderThread(Commands);
				};
				// Pixel readbacks are confined to a separate replay. They would serialize the timing lane.
				std::array<FByteBuffer, 8> Reference;
				for (const bool Enabled : {false, true})
				{
					Options.bEnableOcclusionHistory = Enabled;
					for (size_t Frame = 0; Frame < Reference.size(); ++Frame)
					{
						View.bDiscardHistory = Frame == 0 || Frame == 5;
						View.ViewMatrix = Frame == 5 || Frame == 6 ? MakeTransform({.RotationYDegrees = 65}) : FMatrix(1);
						BeginFrame();
						ASSERT_EQ(Renderer.RenderViewFamily_RenderThread(Commands, Durin::FSceneViewFamily(&Scene, View, Options), Target).Result, ERenderViewResult::Success);
						FByteBuffer Pixels;
						ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Target, 0, 0, Pixels));
						if (Enabled) EXPECT_TRUE(Pixels == Reference[Frame]) << Frame;
						else Reference[Frame] = std::move(Pixels);
						Commands.GetExecutor().SubmitEndFrame();
					}
				}
				View.bDiscardHistory = false;
				constexpr int Warm = 30, Count = 120;
				struct FSample
				{
					FGPUTimingQueryRHIRef Query;
					std::shared_ptr<FOcclusionFeedback> Feedback;
					bool Produced = false;
					uint32 HistoryHits = 0;
					int Age = -1;
					uint64 Prepare = 0;
					FSceneViewVisibilityStatistics Visibility;
					size_t Prepared = 0, Sections = 0;
				};
				for (int Block = 0; Block < 6; ++Block)
				{
					Options.bEnableOcclusionHistory = (Block == 1 || Block == 2 || Block == 5) != Reverse;
					std::array<FSample, Count> Rows;
					// A whole-view immediate query cannot span the graph's owned command lists.
					std::vector<FGPUTimingQueryRHIRef> Queries;
					Queries.reserve(1);
					std::vector<int> Pending;
					auto Poll = [&](int Frame) {
						std::erase_if(Pending, [&](int Index) {
							auto& Row = Rows[Index];
							if (Row.Feedback->Readback.IsReady()) Row.Age = Frame - Index;
							else if (Row.Feedback->Readback.IsInFlight() || Frame - Index <= 2) return false;
							Row.Feedback.reset();
							return true;
						});
					};
					for (int Frame = -Warm; Frame < Count; ++Frame)
					{
						BeginFrame();
						Poll(Frame);
						Durin::Tests::FPassCapture Capture;
						std::chrono::steady_clock::time_point Start;
						if (Frame >= 0) Capture.InspectPlan = [&](const FSceneRenderPlan& Plan) {
							auto& Row = Rows[Frame];
							Row.Prepare = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - Start).count();
							Row.Feedback = Plan.OcclusionFeedback;
							Row.HistoryHits = Plan.OcclusionHistoryHits;
							Row.Produced = Row.Feedback != nullptr;
							if (Row.Feedback) Pending.push_back(Frame);
						};
						Durin::FSceneViewFamily Family(&Scene, View, Options);
						Capture.AttachTo(Family);
						auto Sampling = RendererSamples::GBuffer.Observe(Frame >= 0 ? CapturePreparationTiming : nullptr);
						Queries.clear();
						GPreparationTimingQueries = &Queries;
						Start = std::chrono::steady_clock::now();
						const auto Result = Renderer.RenderViewFamily_RenderThread(Commands, Family, Target).Result;
						Sampling.Stop();
						GPreparationTimingQueries = nullptr;
						ASSERT_EQ(Result, ERenderViewResult::Success);
						if (Frame >= 0)
						{
							auto& Row = Rows[Frame];
							ASSERT_EQ(Queries.size(), 1u);
							Row.Query = std::move(Queries.front());
							Row.Visibility = GLastTelemetry.Visibility;
							EXPECT_LE(Row.Visibility.OcclusionCulledPrimitives, Row.HistoryHits);
							EXPECT_LE(Row.HistoryHits, Row.Visibility.FrustumVisiblePrimitives);
							EXPECT_EQ(Row.Visibility.FrustumVisiblePrimitives,
								Row.Visibility.OcclusionCulledPrimitives + Row.Visibility.VisiblePrimitives);
							EXPECT_EQ(Row.Visibility.VisiblePrimitives, Row.Visibility.DrawRelevantPrimitives);
							Row.Prepared = GLastTelemetry.StaticMesh.PreparedStaticMeshPrimitives;
							Row.Sections = GLastTelemetry.StaticMesh.PreparedStaticMeshSections;
						}
						Commands.GetExecutor().SubmitEndFrame();
					}
					for (int Frame = Count; Frame < Count + 120; ++Frame)
					{
						BeginFrame();
						Poll(Frame);
						Commands.GetExecutor().SubmitEndFrame();
						Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
						if (Pending.empty() && std::ranges::all_of(Rows, [](const FSample& Row) {
							return Row.Query->GetResult().State == ERHIGPUTimingResultState::Ready;
						})) break;
					}
					for (int Frame = 0; Frame < Count; ++Frame)
					{
						auto& Row = Rows[Frame];
						const auto GPU = Row.Query->GetResult();
						ASSERT_EQ(GPU.State, ERHIGPUTimingResultState::Ready);
						Csv << (High ? "high" : "low") << ',' << Block << ',' << Options.bEnableOcclusionHistory << ',' << Frame
							<< ',' << Row.Visibility.SubmittedPrimitives << ',' << Row.Visibility.FrustumVisiblePrimitives << ',' << Row.Visibility.OcclusionCulledPrimitives
							<< ',' << Row.Visibility.VisiblePrimitives << ',' << Row.Visibility.DrawRelevantPrimitives
							<< ',' << Row.Prepared << ',' << Row.Sections << ',' << Row.Prepare << ',' << GPU.DurationNanoseconds
							<< ',' << Row.Produced << ',' << Row.Age << ',' << Row.HistoryHits << '\n';
					}
					if (High && Options.bEnableOcclusionHistory)
						EXPECT_TRUE(std::ranges::any_of(Rows, [](const auto& Row) {
							return Row.HistoryHits && Row.Visibility.OcclusionCulledPrimitives;
						}));
					Csv.flush();
				}
			});
			FlushRenderingCommands();
		}
	}
	SetViewRenderTelemetrySink(nullptr);
	Rendering.ReleaseRenderer();
	EnqueueRenderCommand("ShadowBaselineCapture", [&](FRHICommandListImmediate&) { Quad->ReleaseResources(); });
	FlushRenderingCommands();
}

TEST(FDirectionalShadowBaselineVulkanTests, ProfilesFrozenHighOverlapPreparationFixture)
{
	const auto* Counts = std::getenv("DURIN_MESH_WORK_COUNTS");
	const auto* Overlap = std::getenv("DURIN_SHADOW_OVERLAP");
	const bool Large = (Counts && std::string_view(Counts) == "1") || (Overlap && std::string_view(Overlap) == "1");
	ProfileShadowPreparation(Large ? 512u : 128u, false);
}

TEST(FDirectionalShadowBaselineVulkanTests, ProfilesFiveBoxesWithPersistentDrawCommands)
{
	ProfileShadowPreparation(5u, true);
}
