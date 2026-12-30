#include "EngineTestEnvironment.h"
#include "MeshShaderEnvironment.h"
#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "RenderingTest.h"
#include "AssetRegistry/Scan.h"
#include "Materials/Material.h"
#include "Materials/MaterialShared.h"
#include "Materials/MaterialShaderMap.h"
#include "Misc/MountPaths.h"
#include "RHICommandList.h"
#include "RHIPipelineCreation.h"
#include "PSOPrecache.h"
#include "Tasks/Task.h"
#include "RendererModule.h"
#include "PSOPrecacheMaterial.h"
#include "Rendering/SceneInterface.h"
#include "Rendering/StaticMeshBatchBinding.h"

#ifdef _WIN32
#include <Windows.h>
#endif

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, FProductionTaskEnvironment, Tests::FMeshShaderEnvironment> Environments;

	class FMeshPSOPrecacheTests : public FRenderingTest {};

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
			Input.PrecachePSOParams.bReverseCulling = (Index & 1) != 0;
			Input.PrecachePSOParams.Participation.bCastShadow = (Index & 2) != 0;
		}

		auto& Manager = FMaterialPSORequestManager::Get();
		std::vector<Tasks::FTask> RequiredEvents;
#ifdef _WIN32
		const auto CPUStart = FSystemTimes::Read();
#endif
		using FClock = std::chrono::steady_clock;
		const auto Start = FClock::now();
		const auto Elapsed = [Start] { return std::chrono::duration<double, std::milli>(FClock::now() - Start).count(); };
		for (const auto& Input : Inputs)
			(void)Manager.PrecachePSOs(Input, RequiredEvents);
		const double Admission = Elapsed();
		ASSERT_TRUE(Tasks::Wait(RequiredEvents));
		const double Required = Elapsed();
		RequiredEvents.clear();
		const double RepeatStart = Elapsed();
		for (const auto& Input : Inputs) (void)Manager.PrecachePSOs(Input, RequiredEvents);
		const double Repeat = Elapsed() - RepeatStart;
		double CPU = -1;
#ifdef _WIN32
		CPU = FSystemTimes::Read().UsageSince(CPUStart);
#endif
		ASSERT_TRUE(Tasks::Wait(RequiredEvents));
		std::printf("[ChainScale] round=%u size=%u admission=%.3f required=%.3f repeat=%.3f cpu=%.2f\n",
			Round, Size, Admission, Required, Repeat, CPU);
		std::fflush(stdout);
		EnqueueRenderCommand("InvalidateChainScale", [&](FRHICommandListImmediate&) { Manager.Invalidate(); });
		FlushRenderingCommands();
	}

	TEST_F(FMeshPSOPrecacheTests, ForwardDepthPoliciesShareShadersButSelectDifferentPipelines)
	{
		ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
		ASSERT_TRUE(RefreshAssetRegistry());
		auto& Renderer = Rendering->GetRenderer();
		FEngineTestEnvironment Env;
		ASSERT_TRUE(Env.InitForRendering(Renderer));
		const auto Level = FSceneInterface::GetDefaultFeatureLevel();
		auto Params = FMaterialPSOPrecacheParams::FromMaterial(*DMaterial::GetDefaultMaterial(), Level);
		ASSERT_TRUE(Params);
		Params->PreparationConfig = Renderer.GetSceneRenderPreparationConfig(Level);
		Params->PreparationConfig.Settings.bHybrid = false;
		Params->PrecachePSOParams.Participation.bCastShadow = false;
		Params->VertexFactoryData = FPSOPrecacheVertexFactoryData(FStaticMeshBatchBinding::StaticType());
		const auto& Map = Params->Material->GetGameThreadShaderMap();
		auto& Manager = FMaterialPSORequestManager::Get();
		std::vector<Tasks::FTask> Events;
		for (const bool FirstWrites : {false, true})
		{
			// A second rasterizer key gives the opposite order a cold pair.
			Params->PrecachePSOParams.bReverseCulling = FirstWrites;
			FMaterialPSOPrecacheRequestID First = 0;
			for (const bool Write : {FirstWrites, !FirstWrites, FirstWrites})
			{
				Params->DrawPolicy.DepthWritePolicy = Write ? EMaterialDepthWritePolicy::Enabled : EMaterialDepthWritePolicy::Disabled;
				const auto Initializers = Map->CollectPSOPrecacheData(*Params);
				ASSERT_EQ(Initializers.size(), 1u);
				EXPECT_EQ(Initializers.front().GetGraphicsInitializer().DepthStencilState->GetInitializer().bEnableWrite, Write);
				const auto Request = Manager.PrecachePSOs(*Params, Events);
				ASSERT_NE(Request, 0u);
				if (!First) First = Request;
				EXPECT_EQ(Request == First, Write == FirstWrites);
			}
		}
		ASSERT_TRUE(Tasks::Wait(Events));
	}

	TEST_F(FMeshPSOPrecacheTests, ChainScale)
	{
		ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
		ASSERT_TRUE(RefreshAssetRegistry());
		auto& Renderer = Rendering->GetRenderer();
		FEngineTestEnvironment Env;
		ASSERT_TRUE(Env.InitForRendering(Renderer));
		const auto Level = FSceneInterface::GetDefaultFeatureLevel();
		auto Base = FMaterialPSOPrecacheParams::FromMaterial(*DMaterial::GetDefaultMaterial(), Level);
		ASSERT_TRUE(Base);
		Base->PreparationConfig = Renderer.GetSceneRenderPreparationConfig(Level);
		Base->VertexFactoryData = FPSOPrecacheVertexFactoryData(FStaticMeshBatchBinding::StaticType());
		const auto Layout = Base->VertexFactoryData.GetDefaultVertexElements();
		ASSERT_TRUE(Layout && Layout->size() >= 3);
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
