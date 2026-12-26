#include "EngineTestEnvironment.h"
#include "MeshShaderEnvironment.h"
#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "VulkanRenderingTest.h"
#include "AssetRegistry/Scan.h"
#include "DynamicRHI.h"
#include "Materials/Material.h"
#include "Misc/MountPaths.h"
#include "RHICommandList.h"
#include "RHIGlobals.h"
#include "RHIPipelineCreation.h"
#include "PSOPrecache.h"
#include "Tasks/Task.h"
#include "RendererModule.h"
#include "PSOPrecacheMaterial.h"
#include "Renderers/MeshVertexFactory.h"
#include "Rendering/SceneInterface.h"
#include "Rendering/StaticMeshBatchBinding.h"

#ifdef _WIN32
#include <Windows.h>
#endif

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, Tests::FMeshShaderEnvironment> Environments;

	class FMeshPSOPrecacheVulkanTests : public FVulkanRenderingTest {};

#ifdef _WIN32
	struct FSystemTimes
	{
		uint64 Idle, Total;

		static auto Read() -> FSystemTimes
		{
			FILETIME IdleTime{}, Kernel{}, User{};
			const auto Ticks = [](FILETIME Value) {
				return (uint64(Value.dwHighDateTime) << 32) | Value.dwLowDateTime;
			};
			EXPECT_TRUE(GetSystemTimes(&IdleTime, &Kernel, &User));
			return {Ticks(IdleTime), Ticks(Kernel) + Ticks(User)};
		}

		auto UsageSince(FSystemTimes Before) const -> double
		{
			return Total > Before.Total ? 100.0 * (1.0 - double(Idle - Before.Idle) / (Total - Before.Total)) : -1;
		}
	};

	static auto WaitForQuietCPU(bool Diagnostic) -> void
	{
		std::array<double, 10> Window{};
		auto Previous = FSystemTimes::Read();
		const size_t MaxSamples = Diagnostic ? Window.size() : 90;
		for (size_t Sample = 0; Sample < MaxSamples; ++Sample)
		{
			std::this_thread::sleep_for(std::chrono::seconds(1));
			const auto Now = FSystemTimes::Read();
			const double Usage = Now.UsageSince(Previous);
			ASSERT_GE(Usage, 0);
			std::printf("[ChainCPU] %.2f\n", Usage);
			Window[Sample % Window.size()] = Usage;
			Previous = Now;
			if (Sample + 1 < Window.size()) continue;
			double Sum = 0;
			for (const double Value : Window) Sum += Value;
			const double Mean = Sum / Window.size();
			const double Peak = std::ranges::max(Window);
			const bool Quiet = Mean <= 15 && Peak <= 25;
			if (Quiet || Diagnostic)
			{
				std::printf("[ChainWindow] diagnostic=%d quietCPU=%d mean=%.2f peak=%.2f\n", Diagnostic, Quiet, Mean, Peak);
				return;
			}
		}
		FAIL() << "No quiet CPU window for ChainScale";
	}
#endif

	static auto MeasureBatch(const FMaterialPSOPrecacheParams& Base, const FVertexDeclarationElementList& Layout,
		uint32& Counter, uint32 Round, uint32 Size) -> void
	{
		std::vector<FMaterialPSOPrecacheParams> Inputs(Size, Base);
		for (uint32 Index = 0; Index < Size; ++Index)
		{
			if (Index % 4 == 0) ++Counter;
			auto Elements = Layout;
			Elements[0].Stride += uint16(4 * (Counter % 128));
			Elements[1].Stride += uint16(4 * (Counter / 128));
			Elements[2].Stride = Elements[1].Stride;
			auto& Input = Inputs[Index];
			Input.VertexFactoryData = {Base.VertexFactoryData.GetVertexFactoryType(), Elements};
			Input.PrecachePSOParams.bWireframe = (Index & 1) && Base.PreparationConfig.bSupportsWireframe;
			Input.PrecachePSOParams.Participation.bCastShadow = (Index & 2) != 0;
		}

		auto& Manager = FMaterialPSORequestManager::Get();
		std::vector<FMaterialPSOPrecacheRequestID> Requests, Repeats;
		Requests.reserve(Size);
		Repeats.reserve(Size);
		std::vector<Tasks::FTask> RequiredEvents;
		const auto Initial = GDynamicRHI->RHIGetPipelineCreationStatistics();
		const auto Before = GDynamicRHI->RHIGetPipelineCacheStatistics().GraphicsPipelines;
#ifdef _WIN32
		const auto CPUStart = FSystemTimes::Read();
#endif
		using FClock = std::chrono::steady_clock;
		const auto Start = FClock::now();
		const auto Elapsed = [Start] { return std::chrono::duration<double, std::milli>(FClock::now() - Start).count(); };
		for (const auto& Input : Inputs)
			Requests.push_back(Manager.PrecachePSOs(Input, RequiredEvents));
		const double Admission = Elapsed();
		const auto Submitted = GDynamicRHI->RHIGetPipelineCreationStatistics();
		ASSERT_TRUE(Tasks::Wait(RequiredEvents, 120.0));
		const double Required = Elapsed();
		RequiredEvents.clear();
		const double RepeatStart = Elapsed();
		for (const auto& Input : Inputs) Repeats.push_back(Manager.PrecachePSOs(Input, RequiredEvents));
		const double Repeat = Elapsed() - RepeatStart;
		double CPU = -1;
#ifdef _WIN32
		CPU = FSystemTimes::Read().UsageSince(CPUStart);
#endif
		const auto After = GDynamicRHI->RHIGetPipelineCacheStatistics().GraphicsPipelines;
		EXPECT_TRUE(RequiredEvents.empty());
		EXPECT_GT(Submitted.GraphicsPrecacheRecords, Initial.GraphicsPrecacheRecords);
		const std::unordered_set<FMaterialPSOPrecacheRequestID> Unique(Requests.begin(), Requests.end());
		EXPECT_EQ(After.FailedCandidates, Before.FailedCandidates);
		std::printf("[ChainScale] round=%u size=%u unique=%zu admission=%.3f required=%.3f repeat=%.3f initialBacklog=%u backlog=%u hits=%llu misses=%llu creations=%llu evictions=%llu cpu=%.2f\n",
			Round, Size, Unique.size(), Admission, Required, Repeat, Initial.UnfinishedRequests, Submitted.UnfinishedRequests,
			After.Hits - Before.Hits, After.Misses - Before.Misses, After.NativeCreations - Before.NativeCreations,
			After.Evictions - Before.Evictions, CPU);
		std::fflush(stdout);
		EXPECT_EQ(Unique.size(), Base.PreparationConfig.bSupportsWireframe ? Size : Size / 2);
		for (uint32 Index = 0; Index < Size; ++Index)
		{
			EXPECT_TRUE(Requests[Index] != 0);
			EXPECT_EQ(Requests[Index], Repeats[Index]);
		}
		EnqueueRenderCommand("InvalidateChainScale", [&](FRHICommandListImmediate&) { Manager.Invalidate(); });
		FlushRenderingCommands();
	}

	TEST_F(FMeshPSOPrecacheVulkanTests, ChainScale)
	{
		using namespace RendererPrivate;
		ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
		ASSERT_TRUE(RefreshAssetRegistry());
		auto& Renderer = Rendering->GetRenderer();
		FEngineTestEnvironment Env;
		ASSERT_TRUE(Env.InitForRendering(Renderer));
		const auto Level = FSceneInterface::GetDefaultFeatureLevel();
		auto Base = FMaterialPSOPrecacheParams::FromMaterial(*DMaterial::GetDefaultMaterial(), Level);
		ASSERT_TRUE(Base);
		Base->PreparationConfig = Renderer.GetSceneRenderPreparationConfig(Level);
		const auto Factory = FindMeshVertexFactory(FStaticMeshBatchBinding{}.GetFactoryKey());
		ASSERT_TRUE(Factory);
		Base->VertexFactoryData = FPSOPrecacheVertexFactoryData(&Factory->GetType());
		const auto Layout = Base->VertexFactoryData.GetDefaultVertexElements();
		ASSERT_TRUE(Layout && Layout->size() >= 3);
		GCommandListExecutor.ExecuteSynchronousOperation(false, [] {
			const auto Diagnostics = GDynamicRHI->RHIGetDiagnosticSnapshot().Availability;
			std::printf("[ChainDiagnostics] requested=%d validation=%d tracy=%d\n",
				Diagnostics.bRequested, Diagnostics.bValidationLayerActive, DURIN_WITH_TRACY);
		});
		const auto Cache = GDynamicRHI->RHIGetPipelineCacheStatistics();
		std::printf("[ChainConfig] capacity=%llu loads=%llu rejects=%llu bytes=%llu wireframe=%d\n",
			Cache.GraphicsPipelines.Capacity, Cache.PersistentLoads, Cache.PersistentRejects,
			Cache.PersistentBytes, Base->PreparationConfig.bSupportsWireframe);
		uint32 Counter = 1;
		std::array Sizes{4096u, 1024u, 256u, 64u};
		for (uint32 Round = 0; Round <= 5; ++Round)
		{
#ifdef _WIN32
			const char* Mode = std::getenv("DURIN_PSO_CHAIN_DIAGNOSTIC");
			if (Round) ASSERT_NO_FATAL_FAILURE(WaitForQuietCPU(Mode && std::string_view(Mode) == "1"));
#endif
			for (const auto Size : Sizes)
				ASSERT_NO_FATAL_FAILURE(MeasureBatch(*Base, *Layout, Counter, Round, Size));
			std::ranges::reverse(Sizes);
		}
	}
}
