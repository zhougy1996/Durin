#include "MaterialExpressionRecipeTestSupport.h"
#include "../../../../../Source/Runtime/Engine/Private/Materials/MaterialPreshaderValidation.h"
#include "../../../../../Source/Runtime/Engine/Private/Materials/MaterialUniformExpressionTrace.h"
#include "AssetForge/Builtins/PBRSurfaceMaterial.h"
#include "NativeDObjectTestSupport.h"
#include "MaterialCompileTestEnvironment.h"
#include "ShaderBuildTrace.h"
#include <gtest/gtest.h>
#include "../../../MaterialTestCompilation.h"
#include "MaterialGraph.h"
#include "MaterialFunctionTestSupport.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialExpressionTextureParameter.h"
#include "Texture/Texture2D.h"
#include "Materials/MaterialRenderProxy.h"
#include "DObject/Package.h"
#include "Graph/MaterialGraphCatalog.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionVector4Parameter.h"
#include "Misc/UnifiedError.h"
#include "NativePackageUnloadTestSupport.h"
#include "DObject/OverridableManager.h"
#include "Shader/ShaderDiagnostics.h"
#include "Asset/AssetCompilingManager.h"
#include "Asset/Load.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialTranslatedProgram.h"

#ifdef _WIN32
#include "Windows/WindowsPlatform.h"
#include <Psapi.h>
#endif
#include "MaterialTestSupport.h"
#include "TypedMaterialGraphTestFixture.h"
#include "MaterialGraphOperations.h"
#include "Misc/MountPathTestSupport.h"
#include "Materials/MaterialExpressionBuild.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Hash/XxHash.h"
#include "Materials/ObjectCacheContext.h"
#include "NativeQualificationSupport.h"
#include "RenderingThread.h"
#include "Asset/OfflinePreparation.h"
#include "Shader/IShaderBuildModule.h"
#include "Misc/FileHelper.h"
#include "TexturedSurfaceTestFixture.h"

static Durin::Testing::FMaterialCompileTestEnvironments Environments;

namespace
{
	using namespace Durin;
	using namespace Durin::MaterialEditor;

	auto MakeMeasuredValue(const Durin::FMaterialParameterDefinition& Definition,
		float Seed) -> Durin::FMaterialParameterValue
	{
		using namespace Durin;
		if (Definition.Type == EMaterialParameterType::Scalar)
			return FMaterialParameterValue::MakeScalar(Seed);
		return FMaterialParameterValue::MakeVector4(
			{Seed, Seed + 0.01f, Seed + 0.02f, Seed + 0.03f});
	}

}

TEST(FMaterialQualificationTests, ProxyPublicationAndResolveBaseline)
{
	using namespace Durin;
	const auto Root = Testing::CreateTestFixtureDirectory("MaterialProxyBaseline");
	std::string Csv = "parameters,proxies,run,sample,publication_resolve_ns,cached_resolve_ns\n";
	for (const uint32 Count : {8u, 32u, 128u})
	{
		MIR::FCompilerInput Input;
		ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Input.Environment));
		Testing::FDetachedGraph Graph;
		std::vector<uint32> Values;
		for (uint32 Index = 0; Index < Count; ++Index)
		{
			const auto Name = std::format("Input{}", Index);
			Input.Parameters.push_back({Name, EMaterialParameterType::Scalar});
			Values.push_back(Graph.Add(MIR::FParameter{EMaterialProgramValueType::Float, MIR::EParameter::Parameter, Name}));
		}
		while (Values.size() > 1)
		{
			for (size_t I = 0; I < Values.size(); I += 2)
				Values[I / 2] = Graph.Add(MIR::FOperator{EMaterialProgramValueType::Float, MIR::EOperator::Add, {Values[I], Values[I + 1]}});
			Values.resize(Values.size() / 2);
		}
		auto& RootInput = Graph.Roots.Attribute(EMaterialProperty::MP_Roughness);
		RootInput.bExpression = true;
		RootInput.ExpressionIndex = Values.front();
		Input.IR = Graph.Freeze();
		const auto Program = Testing::CompileMaterial(Input);
		ASSERT_TRUE(Program);
		const auto& Uniforms = Program->GetUniformExpressionSet();
		ASSERT_EQ(Uniforms.InputCount(), Count);
		FMaterialUniformInputs Parameters(Program->GetUniformProgram());
		Uniforms.VisitInputs([&](const FMaterialInputIndex& Key) { Parameters.SetParameter(Key, float(Key.Index)); });
		const auto First = Uniforms.FindInput(std::string("Input0")).value();
		std::array<FMaterialRenderProxyOwner, 32> Proxies;
		for (auto& Proxy : Proxies) Proxy = FMaterialRenderProxy::Create();
		EnqueueRenderCommand("MaterialProxyBaseline", [&](FRHICommandListImmediate&) {
			uint64 Version = 0;
			for (uint32 Run = 0; Run < 3; ++Run)
			{
				std::vector<int64> Samples;
				for (int32 Sample = -30; Sample < 120; ++Sample)
				{
					Parameters.SetParameter(First, static_cast<float>(++Version));
					const auto Begin = std::chrono::steady_clock::now();
					for (auto& Proxy : Proxies)
					{
						auto Resource = std::make_shared<FMaterialResource>(FMaterialCompilationConfiguration{});
						Resource->SetRenderingThreadShaderMap(Program, {}, false);
						Proxy->SetMaterial_RenderThread(std::move(Resource), Parameters);
						EXPECT_TRUE(Proxy->EvaluateUniformExpressions_RenderThread());
					}
					const auto Resolved = std::chrono::steady_clock::now();
					for (auto& Proxy : Proxies) (void)Proxy->EvaluateUniformExpressions_RenderThread();
					const auto End = std::chrono::steady_clock::now();
					if (Sample < 0) continue;
					const auto Ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Resolved - Begin).count();
					Samples.push_back(Ns);
					Csv += std::format("{},{},{},{},{},{}\n", Count, Proxies.size(), Run, Sample, Ns,
						std::chrono::duration_cast<std::chrono::nanoseconds>(End - Resolved).count());
				}
				std::ranges::sort(Samples);
				std::cout << "[MaterialProxyBaseline] parameters=" << Count << " proxies=" << Proxies.size()
					<< " run=" << Run << " median_ns=" << Samples[59] << " p95_ns=" << Samples[113] << '\n';
			}
		});
		FlushRenderingCommands();
	}
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Csv)), Root / "samples.csv"));
	RecordProperty("authority", "diagnostic-host-build");
	RecordProperty("warmup_count", 30);
	RecordProperty("sample_count", 120);
	RecordProperty("run_count", 3);
	std::cout << "[MaterialProxyBaseline] csv=" << (Root / "samples.csv").generic_string() << '\n';
}

static void MeasurePublicationWorkloads(bool Async)
{
	using namespace Durin;
	ASSERT_NE(IShaderBuildModule::Get(), nullptr);
	const char* Label = Async ? "MaterialAsyncPublication" : "MaterialPublicationBaseline";
	const auto Root = Testing::GetTestWorkDirectory() / Label;
	std::filesystem::create_directories(Root);
	std::string Csv = Async ? "workload,sample,consumer,publication_us,submission_us\n" : "workload,sample,consumer,publication_us\n";
	for (uint32 Workload = 0; Workload < 3; ++Workload)
		for (uint32 Sample = 0; Sample < 5; ++Sample)
		{
			auto* Material = NewObject<DMaterial>();
			Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
			auto Recipe = Workload ? AssetForge::Builtins::MakePBRSurfaceMaterialMRExpressions()
				: AssetForge::Builtins::FMaterialExpressionRecipe{};
			Recipe.Outputs.Get(EMaterialProperty::MP_Roughness).SetConstant({0.527f + Sample * 0.013f});
			ASSERT_TRUE(Recipe.Apply(*Material));
			std::vector<DMaterialInterface*> Owners{Material};
			if (Workload == 2)
			{
				Owners.clear();
				for (uint32 Index = 0; Index < 2; ++Index) { auto* Instance = NewObject<DMaterialInstanceConstant>(); ASSERT_TRUE(Instance->SetParentEditorOnly(Material)); Owners.push_back(Instance); }
			}
			for (uint32 Consumer = 0; Consumer < Owners.size(); ++Consumer)
			{
				const auto Begin = std::chrono::steady_clock::now();
				const auto Resource = Owners[Consumer]->RequestPreviewProgramCompile(EMaterialQualityLevel::High, ERHIFeatureLevel::SM5);
				ASSERT_TRUE(Resource);
				const auto Submission = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - Begin).count();
				if (Async)
				{
					// A blocking finish can execute queued translation on the waiting game thread.
					const auto Deadline = Begin + std::chrono::seconds(30);
					while (Resource->GetResourceStatus().State == EMaterialResourceState::Preparing)
					{
						ASSERT_LT(std::chrono::steady_clock::now(), Deadline);
						FAssetCompilingManager::Get().ProcessAsyncTasks();
						std::this_thread::yield();
					}
				}
				ASSERT_TRUE(Resource->GetResourceStatus().IsReady());
				const auto Duration = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - Begin).count();
				const auto Row = Async ? std::format("{},{},{},{},{}\n", Workload, Sample, Consumer, Duration, Submission)
					: std::format("{},{},{},{}\n", Workload, Sample, Consumer, Duration);
				Csv += Row; std::printf("[%s] %s", Label, Row.c_str());
			}
			for (auto* Owner : Owners) if (Owner != Material) MarkAsGarbage(Owner);
			MarkAsGarbage(Material); CollectGarbage(Durin::EObjectFlags::Standalone);
		}
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Csv)), Root / "publication.csv"));
	#ifdef _WIN32
	PROCESS_MEMORY_COUNTERS Memory{}; if (K32GetProcessMemoryInfo(GetCurrentProcess(), &Memory, sizeof(Memory))) { testing::Test::RecordProperty("PeakProcessWorkingSetBytes", Memory.PeakWorkingSetSize); std::cout << "[MaterialWorkingSet] peak_bytes=" << Memory.PeakWorkingSetSize << "\n"; }
	#endif
	std::cout << "[" << Label << "] csv=" << (Root / "publication.csv").generic_string() << '\n';
}

TEST(FMaterialQualificationTests, RequestToPublicationWorkloads)
{
	Durin::FScopedOfflinePreparation Offline;
	MeasurePublicationWorkloads(false);
}

TEST(FMaterialQualificationTests, AsyncCaptureToPublicationWorkloads)
{
	MeasurePublicationWorkloads(true);
}

TEST(FMaterialQualificationTests, RetainedShaderMapRequestToPublication)
{
	using namespace Durin;
	Testing::FTexturedSurfaceFixture Fixture;
	ASSERT_NO_FATAL_FAILURE(Fixture.Initialize());
	auto* Material = Fixture.LoadBase();
	ASSERT_TRUE(Material);
	FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
	// Attaching a consumer must not submit its compile before the timer starts.
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	const auto InitialProgram = Material->GetGameThreadShaderMap();
	ASSERT_TRUE(InitialProgram);

	ShaderBuildPrivate::FScopedStageTrace Trace;
	for (uint32 Sample = 0; Sample < 25; ++Sample)
	{
		// A fresh consumer must acquire the resident map. The original owner already has it.
		auto* Consumer = NewObject<DMaterialInstanceConstant>();
		ASSERT_TRUE(Consumer->SetParentEditorOnly(Material));
		const auto Begin = std::chrono::steady_clock::now();
		const auto& Config = Material->GetMaterialResource()->Configuration;
		const auto Resource = Consumer->RequestPreviewProgramCompile(Config.Quality, Config.FeatureLevel);
		ASSERT_TRUE(Resource);
		Resource->FinishCompilation();
		const auto Elapsed = std::chrono::steady_clock::now() - Begin;
		ASSERT_TRUE(Resource->GetResourceStatus().IsReady());
		ASSERT_EQ(Resource->GetGameThreadShaderMap(), InitialProgram);
		EXPECT_TRUE(Trace.Drain().empty());
		MarkAsGarbage(Consumer);
		std::cout << "[RetainedShaderMap] sample=" << Sample << " publication_us="
			<< std::chrono::duration_cast<std::chrono::microseconds>(Elapsed).count() << '\n';
	}
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FMaterialQualificationTests, MaximumGraphLayoutLatency)
{
	DMaterial* Material = NewObject<DMaterial>();
	ASSERT_NE(Material, nullptr);
	Testing::FTestMaterialExpressionGraph Graph;
	while (Graph.Expressions.size() < MaterialProgramMaxNodeCount)
		Graph.Expressions.emplace_back(Testing::MakeGraphExpression<DMaterialExpressionScalarConstant>().Get());
	ASSERT_TRUE(Graph.Apply(*Material));
	const uint64 SemanticRevision =
		Material->GetMaterialContentRevision();

	TStrongObjectPtr<DMaterialGraph> EditorGraph(DMaterialGraph::Create(*Material));
	const auto Begin = std::chrono::steady_clock::now();
	const bool First = EditorGraph->Layout({}, false);
	const auto Duration = std::chrono::steady_clock::now() - Begin;
	ASSERT_TRUE(First);
	EXPECT_LT(Duration, std::chrono::seconds(1));
	EXPECT_EQ(Material->GetMaterialGraphPresentation().Nodes.size(),
		MaterialProgramMaxNodeCount);
	EXPECT_EQ(Material->GetMaterialContentRevision(),
		SemanticRevision);
	const FMaterialGraphPresentation FirstLayout =
		Material->GetMaterialGraphPresentation();
	EXPECT_TRUE(EditorGraph->Layout({}, false));
	EXPECT_EQ(Material->GetMaterialGraphPresentation(), FirstLayout);
	std::vector<std::chrono::microseconds> Samples;
	Samples.reserve(100);
	for (uint32 Sample = 0; Sample < 100; ++Sample)
	{
		const auto SampleBegin = std::chrono::steady_clock::now();
		EXPECT_TRUE(EditorGraph->Layout({}, false));
		Samples.push_back(std::chrono::duration_cast<std::chrono::microseconds>(
			std::chrono::steady_clock::now() - SampleBegin));
	}
	if (const char* Destination = std::getenv("DURIN_MATERIAL_CONTRACT_BASELINE"))
	{
		std::string Csv = "sample,layout_us\n";
		for (size_t Index = 0; Index < Samples.size(); ++Index)
			Csv += std::format("{},{}\n", Index, Samples[Index].count());
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Csv)), std::string(Destination) + ".layout.csv"));
	}
	std::ranges::sort(Samples);
	RecordProperty("LayoutMedianMicroseconds", Samples[50].count());
	RecordProperty("LayoutP95Microseconds", Samples[95].count());
	std::cout << "MATERIAL_LAYOUT_BASELINE median_us=" << Samples[50].count()
		<< " p95_us=" << Samples[95].count() << '\n';
	EXPECT_LT(Samples[50], std::chrono::milliseconds(25));
	EXPECT_LT(Samples[95], std::chrono::milliseconds(50));

	MarkAsGarbage(Material);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialQualificationTests, LargeGraphLoadBaseline)
{
	Testing::FScopedMountRegistryFixture MountRegistry;
	const auto Root = Testing::GetTestWorkDirectory() / "GraphWithoutLedger";
	Testing::RemoveTestWorkDirectory(Root);
	Testing::RegisterMountPointForTests("/GraphWithoutLedger/", Root.generic_string() + "/");
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/GraphWithoutLedger/Base", Path));
	DMaterial* Material = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Material));
	Testing::FTestMaterialExpressionGraph Graph;
	constexpr size_t ParameterCount = 65;
	for (size_t Index = 0; Index < ParameterCount; ++Index)
	{
		FMaterialParameterDefinition Definition;
		Definition.Id = FGuid::NewGuid();
		Definition.Name = std::format("Tint{}", Index);
		Definition.Type = EMaterialParameterType::Vector4;
		Definition.Value = FMaterialParameterValue::MakeVector4({0.1, 0.0, 0.3, 1.0});
		auto Parameter = Testing::MakeGraphExpression<DMaterialExpressionVector4Parameter>();
		Parameter->Metadata.Id = Definition.Id; Parameter->Metadata.Name = Definition.Name;
		Parameter->DefaultValue = Definition.Value.GetVector4();
		Graph.Expressions.emplace_back(Parameter.Get());
	}
	ASSERT_TRUE(Graph.Apply(*Material));
	ASSERT_EQ(Material->GetExpressionCollection().Expressions.size(), ParameterCount);
	ASSERT_TRUE(SavePackage(Material->GetPackage(), {.Mode = EPackageSaveMode::Complete}));
	const auto CompleteBytes = std::filesystem::file_size(Root / "Base.dasset");
	for (int Round = 0; Round < 2; ++Round)
	{
		std::optional<Durin::UnifiedError::FError> LoadResultError;
		ASSERT_TRUE(SavePackage(Material->GetPackage()));
		const auto DeltaBytes = std::filesystem::file_size(Root / "Base.dasset");
		EXPECT_LE(DeltaBytes, CompleteBytes);
		ASSERT_TRUE(UnloadPackage(Path));
		const auto Begin = std::chrono::steady_clock::now();
		const auto LoadResult = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path), &LoadResultError);
		Material = LoadResult;
		ASSERT_TRUE(LoadResult) << (LoadResultError ? LoadResultError->ToString() : "");
		const auto LoadMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - Begin).count();
		std::cout << "[ MATERIAL BASELINE ] nodes=" << ParameterCount << " round=" << Round
			<< " complete_bytes=" << CompleteBytes << " delta_bytes=" << DeltaBytes
			<< " load_ms=" << LoadMs << " ledger_allocated=" << Durin::FOverridableManager::HasOverriddenProperties(*Material) << '\n';
		ASSERT_NE(Material, nullptr);
		EXPECT_FALSE(Durin::FOverridableManager::HasOverriddenProperties(*Material));
		EXPECT_EQ(Material->GetExpressionCollection().Expressions.size(), ParameterCount);
		auto* Copy = Cast<DMaterial>(DuplicateObject(Material, Durin::GetTransientPackage(), "GraphWithoutLedgerCopy").value());
		ASSERT_NE(Copy, nullptr);
		EXPECT_FALSE(Durin::FOverridableManager::HasOverriddenProperties(*Copy));
		EXPECT_EQ(Copy->GetExpressionCollection().Expressions.size(), ParameterCount);
		MarkObjectHierarchyAsGarbage(Copy);
	}
	ASSERT_TRUE(UnloadPackage(Path));
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialQualificationTests, BoundedStaticSelectorVariantGrowth)
{
	using namespace Durin;
	using Type = EMaterialProgramValueType;
	for (const uint32 DeclarationCount : {1u, 4u, 8u})
	{
		Testing::FTestMaterialExpressionGraph Graph;
		auto& Base = Graph.Add(MIR::EValueKind::Constant, Type::Float,
			{}, {}, {.X = .05f});
		DMaterialExpression* Chain = &Base;
		std::vector<FMaterialStaticBoolValue> StaticBools;
		for (uint32 Index = 0; Index < DeclarationCount; ++Index)
		{
			auto& DeclarationNode = Graph.Add(Durin::Testing::EAuthoring::StaticBool,
				Type::StaticBool, {}, {}, {});
			auto* Declaration = Cast<DMaterialExpressionStaticBool>(&DeclarationNode);
			ASSERT_NE(Declaration, nullptr);
			Declaration->Name = FName(std::format("QualificationStatic{}", Index));
			Declaration->DefaultValue = false;
			StaticBools.push_back({Declaration->DeclarationId, false});
			auto& Enabled = Graph.Add(MIR::EValueKind::Constant, Type::Float,
				{}, {}, {.X = .1f + .01f * static_cast<float>(Index)});
			auto& SwitchNode = Graph.Add(Durin::Testing::EAuthoring::StaticSwitch,
				Type::Float, {}, {}, {});
			auto* Switch = Cast<DMaterialExpressionStaticSwitch>(&SwitchNode);
			ASSERT_NE(Switch, nullptr);
			Switch->Condition = Testing::MakeLink(DeclarationNode);
			Switch->FalseValue.Connection = Testing::MakeLink(*Chain);
			Switch->TrueValue.Connection = Testing::MakeLink(Enabled);
			Chain = &SwitchNode;
		}
		std::ranges::sort(StaticBools, {},
			&FMaterialStaticBoolValue::DeclarationId);
		auto& Low = Graph.Add(MIR::EValueKind::Constant, Type::Float,
			{}, {}, {.X = .2f});
		auto& High = Graph.Add(MIR::EValueKind::Constant, Type::Float,
			{}, {}, {.X = .3f});
		auto& QualityNode = Graph.Add(Durin::Testing::EAuthoring::QualitySwitch,
			Type::Float, {}, {}, {});
		auto* Quality = Cast<DMaterialExpressionQualitySwitch>(&QualityNode);
		ASSERT_NE(Quality, nullptr);
		Quality->DefaultValue.Connection = Testing::MakeLink(Low);
		Quality->Low = Testing::MakeLink(Low);
		Quality->High = Testing::MakeLink(High);
		auto& ES31 = Graph.Add(MIR::EValueKind::Constant, Type::Float,
			{}, {}, {.X = .4f});
		auto& SM5 = Graph.Add(MIR::EValueKind::Constant, Type::Float,
			{}, {}, {.X = .5f});
		auto& SM6 = Graph.Add(MIR::EValueKind::Constant, Type::Float,
			{}, {}, {.X = .6f});
		auto& FeatureNode = Graph.Add(Durin::Testing::EAuthoring::FeatureLevelSwitch,
			Type::Float, {}, {}, {});
		auto* Feature = Cast<DMaterialExpressionFeatureLevelSwitch>(&FeatureNode);
		ASSERT_NE(Feature, nullptr);
		Feature->DefaultValue.Connection = Testing::MakeLink(ES31);
		Feature->ES3_1 = Testing::MakeLink(ES31);
		Feature->SM5 = Testing::MakeLink(SM5);
		Feature->SM6 = Testing::MakeLink(SM6);
		auto& QualityFeature = Graph.Add(MIR::EOperator::Add, Type::Float,
			{Testing::MakeLink(QualityNode), Testing::MakeLink(FeatureNode)}, {}, {});
		auto& Result = Graph.Add(MIR::EOperator::Add, Type::Float,
			{Testing::MakeLink(*Chain), Testing::MakeLink(QualityFeature)}, {}, {});
		Graph.Outputs.Get(EMaterialProperty::MP_Roughness).Connection = Testing::MakeLink(Result);
		FMaterialCompilerEnvironment BaseEnvironment;
		ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(BaseEnvironment));
		BaseEnvironment.BaseMaterialId = FGuid::NewGuid();
		std::vector<std::shared_ptr<const FMaterialShaderMap>> Programs;
		uint64 MaximumGeneratedBytes = 0;
		for (const auto QualityLevel : {EMaterialQualityLevel::Low,
			EMaterialQualityLevel::High})
			for (const auto FeatureLevel : {ERHIFeatureLevel::ES3_1,
				ERHIFeatureLevel::SM5, ERHIFeatureLevel::SM6})
			{
				auto Built = MIR::BuildSurface(Graph.Outputs, {.Quality = QualityLevel,
					.FeatureLevel = FeatureLevel, .StaticBools = StaticBools});
				ASSERT_TRUE(Built);
				MIR::FCompilerInput Input{{.IR = std::move(Built.IR)}};
				Input.Environment = BaseEnvironment;
				Input.Environment.Quality = QualityLevel;
				Input.Environment.FeatureLevel = FeatureLevel;
				Input.Environment.StaticBools = StaticBools;
				auto Program = Testing::CompileMaterial(Input);
				ASSERT_TRUE(Program);
				MaximumGeneratedBytes = std::max<uint64>(MaximumGeneratedBytes,
					Testing::InspectMaterialSource(Testing::TranslateMaterial(Input)).Source.size());
				Programs.push_back(std::move(Program));
			}
		std::unordered_set<FMaterialShaderMapId> Identities;
		for (const auto& Program : Programs)
		{
			Identities.insert(Program->ShaderMapId);
		}
		EXPECT_EQ(Programs.size(), MaterialSupportedConfigurationCount);
		EXPECT_EQ(Identities.size(), MaterialSupportedConfigurationCount);
		EXPECT_LE(MaximumGeneratedBytes, 256ull * 1024ull);
		std::cout << "[MaterialSelectorGrowth] declarations=" << DeclarationCount
			<< " requested_variants=" << Programs.size()
			<< " distinct_programs=" << Identities.size()
			<< " max_generated_bytes=" << MaximumGeneratedBytes << '\n';
	}
}

TEST(FMaterialQualificationTests, NumericUniformRefresh)
{
	using namespace Durin;
	using Clock = std::chrono::steady_clock;
	const auto Elapsed = [](Clock::time_point Start) {
		return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - Start).count();
	};
	std::string Csv = "workload,sample,update_ns,refresh_ns,clean_ns,translate_ns\n";
	// Isolate storage costs at both extremes, independent of compiler scheduling.
	for (const bool Spill : {false, true})
	{
		FUniformExpressionBuilder Builder;
		if (Spill)
		{
			constexpr uint16 Slots = FMaterialPreshader::MaxScratchSlots;
			constexpr uint16 Last = Slots * 4 + 3;
			Builder.SetScratchSlots(Slots);
			const auto Output = Builder.AllocateOutput(1).value();
			Builder.AddConstant({Last, 1, {1.f}});
			Builder.AddInstruction({EPreshaderOpcode::Negate, 1, Output, {{{Last, 1}}}, 1});
		}
		const auto Map = std::make_shared<FMaterialShaderMap>(std::move(Builder).Finalize().value());
		const FMaterialUniformInputs Inputs(Map->GetUniformProgram());
		EnqueueRenderCommand("StorageExtremes", [&](FRHICommandListImmediate&) {
			FUniformExpressionCache Cache;
			for (int Sample = -8; Sample < 100; ++Sample)
			{
				Cache.InvalidateUniformExpressionCache();
				const auto Start = Clock::now();
				const bool Valid = Cache.Evaluate(Map, Inputs);
				const auto Refresh = Elapsed(Start);
				ASSERT_TRUE(Valid);
				const auto CleanStart = Clock::now();
				const bool Cached = Cache.Evaluate(Map, Inputs);
				const auto Clean = Elapsed(CleanStart);
				ASSERT_TRUE(Cached);
				const auto Bytes = Cache.GetRepresentation().GetUniformPayload();
				ASSERT_EQ(Bytes.size(), MaterialUniformHeaderBytes + (Spill ? 16 : 0));
				if (Spill)
				{
					float Result;
					std::memcpy(&Result, Bytes.data() + MaterialUniformHeaderBytes, sizeof(Result));
					EXPECT_FLOAT_EQ(Result, -1.f);
				}
				if (Sample >= 0)
					Csv += std::format("{},{},0,{},{},0\n", Spill ? "spill" : "empty", Sample, Refresh, Clean);
			}
		});
		FlushRenderingCommands();
	}
	for (const std::string_view Workload : {"direct", "chain", "batch", "instances", "texture"})
	{
		SCOPED_TRACE(Workload);
		TStrongObjectPtr<DMaterial> Base(NewObject<DMaterial>());
		Base->SetEditCompileMode(EMaterialEditCompileMode::Manual);
		std::vector<DMaterialExpression*> Nodes;
		FMaterialRootInputs Roots;
		if (Workload == "texture")
		{
			auto* Sample = NewObject<DMaterialExpressionTextureSampleParameter2D>();
			Sample->Id = {1, 1, 1, 1};
			Sample->Metadata = {.Id = {2, 1, 1, 1}, .Name = "Image"};
			Nodes.push_back(Sample);
			Roots.Get(EMaterialProperty::MP_BaseColor) = {Sample, 1};
		}
		else
		{
			const auto Scalar = [&](FName Name) {
				auto* P = NewObject<DMaterialExpressionScalarParameter>();
				const auto Id = static_cast<uint32>(Nodes.size() + 1);
				P->Id = {1, 1, 1, Id};
				P->Metadata = {.Id = {2, 1, 1, Id}, .Name = Name};
				P->DefaultValue = .01f;
				Nodes.push_back(P);
				return P;
			};
			DMaterialExpression* Value = Scalar("Amount");
			if (Workload != "direct")
			{
				auto* Bias = Scalar("Bias");
				for (uint32 Index = 0; Index < 32; ++Index)
				{
					auto* Sum = NewObject<DMaterialExpressionAdd>();
					Sum->Id = {1, 1, 2, Index + 1};
					Sum->A = {Value};
					Sum->B = {Bias};
					Nodes.push_back(Sum);
					Value = Sum;
				}
				Roots.Get(EMaterialProperty::MP_Metallic) = {Value};
			}
			Roots.Get(EMaterialProperty::MP_Roughness) = {Value};
		}
		ASSERT_TRUE(Base->SetMaterialExpressions(Nodes, Roots));
		ASSERT_TRUE(RequestMaterialRecompile(*Base));
		FAssetCompilingManager::Get().FinishAllCompilation();
		const auto Map = Base->GetGameThreadShaderMap();
		ASSERT_TRUE(Map);
		const auto& Uniforms = Map->GetUniformExpressionSet();
		if (Workload != "texture")
		{
			EXPECT_EQ(Uniforms.Layout.OutputSlotCount(), 1u);
			EXPECT_EQ(Uniforms.Preshader.Instructions.size(), Workload == "direct" ? 0u : 32u);
			EXPECT_EQ(Uniforms.Preshader.ScratchSlots, Workload == "direct" ? 0u : 1u);
		}
		const auto Source = GenerateMaterialProgramSlang(*Base, Map->ShaderMapId);
		ASSERT_TRUE(Source);
		std::vector<DMaterialInstanceDynamic*> Instances;
		std::vector<FMaterialRenderProxy*> Proxies;
		for (uint32 Index = 0; Index < (Workload == "instances" ? 32u : 1u); ++Index)
		{
			auto* Instance = DMaterialInstanceDynamic::Create(Base.Get());
			ASSERT_TRUE(Instance);
			Instances.push_back(Instance);
			Proxies.push_back(Instance->GetRenderProxy());
			ASSERT_TRUE(Proxies.back());
		}
		TStrongObjectPtr<DTexture2D> A(NewObject<DTexture2D>()), B(NewObject<DTexture2D>());
		FAssetCompilingManager::Get().FinishAllCompilation();
		FlushRenderingCommands();
		std::cout << "[NumericGraph] " << Workload << ',' << Instances.size() << ','
			<< Map->GetUniformExpressionSet().InputCount() << ','
			<< Map->GetUniformExpressionSet().Layout.UniformPayloadSize << ','
			<< Map->GetRetainedBytes() << ',' << Source.Source.size() << ','
			<< Uniforms.Preshader.Instructions.size() << ',' << Uniforms.Preshader.ScratchSlots * 16 << ','
			<< Uniforms.Preshader.Loads.size() << ',' << Uniforms.Layout.OutputSlotCount() << ','
			<< sizeof(FMaterialRenderProxy) + sizeof(FMaterialUniformInputs::FLanes) * Uniforms.NumericParameters.size()
				+ sizeof(std::optional<FMaterialTextureValue>) * Uniforms.TextureParameters.size()
				+ Uniforms.Layout.UniformPayloadSize + sizeof(FMaterialRenderTexture) * Uniforms.Layout.Resources.size() << '\n';
		FMaterialCompilerEnvironment Environment;
		ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Environment));
		const auto Snapshot = SnapshotMaterialCompilerInput(*Base, std::move(Environment));
		ASSERT_TRUE(Snapshot);
		ShaderBuildPrivate::FScopedStageTrace Trace;
		for (int Sample = -8; Sample < 100; ++Sample)
		{
			const float Amount = (Sample & 1) ? .25f : .5f;
			const std::array Updates{
				FMaterialDynamicParameterUpdate::SetByInfo({.Name = "Amount"}, Amount),
				FMaterialDynamicParameterUpdate::SetByInfo({.Name = "Bias"}, Amount * .02f)};
			const auto Start = Clock::now();
			for (auto* Instance : Instances)
			{
				if (Workload == "texture")
				{
					ASSERT_TRUE(Instance->SetTextureParameterValue("Image", (Sample & 1) ? A.Get() : B.Get()));
				}
				else if (Workload == "batch")
				{
					ASSERT_TRUE(Instance->ApplyDynamicParameterUpdates(Updates));
				}
				else
				{
					ASSERT_TRUE(Instance->SetScalarParameterValue("Amount", Amount));
				}
			}
			const auto Publish = Elapsed(Start);
			int64 Refresh = 0, Clean = 0;
			EnqueueRenderCommand("NumericUniformRefresh", [&](FRHICommandListImmediate&) {
				const auto Evaluate = [&] {
					return std::ranges::all_of(Proxies, [](auto* Proxy) {
						return Proxy->EvaluateUniformExpressions_RenderThread();
					});
				};
				const auto DirtyStart = Clock::now();
				const bool Valid = Evaluate();
				Refresh = Elapsed(DirtyStart);
				ASSERT_TRUE(Valid);
				if (Workload != "texture")
				{
					const auto Bytes = Proxies.front()->GetUniformExpressionCache().GetRepresentation().GetUniformPayload();
					float Actual;
					std::memcpy(&Actual, Bytes.data() + MaterialUniformHeaderBytes, sizeof(Actual));
					float Expected = Amount;
					if (Workload != "direct")
						for (uint32 I = 0; I < 32; ++I) Expected += Workload == "batch" ? Amount * .02f : .01f;
					EXPECT_FLOAT_EQ(Actual, Expected);
				}
				const auto CleanStart = Clock::now();
				const bool Cached = Evaluate();
				Clean = Elapsed(CleanStart);
				ASSERT_TRUE(Cached);
			});
			FlushRenderingCommands();
			const auto TranslateStart = Clock::now();
			const auto Translation = Testing::TranslateMaterial(*Snapshot.Snapshot);
			const auto Translate = Elapsed(TranslateStart);
			ASSERT_TRUE(Translation);
			EXPECT_EQ(Translation.UniformProgram->Preshader, Uniforms.Preshader);
			if (Sample >= 0)
				Csv += std::format("{},{},{},{},{},{}\n", Workload, Sample, Publish, Refresh, Clean, Translate);
		}
		// Keep component timings and correctness counters out of the end-to-end samples.
		if (Workload == "direct" || Workload == "texture")
		{
			const bool Texture = Workload == "texture";
			auto Inputs = Instances.front()->GetMaterialRenderParameters();
			if (Texture)
			{
				EnqueueRenderCommand("MeasureResourceRebind", [&](FRHICommandListImmediate&) {
					FUniformExpressionCache Cache;
					ASSERT_TRUE(Cache.Evaluate(Map, Inputs));
					for (int Sample = -8; Sample < 100; ++Sample)
					{
						Cache.InvalidateResources();
						const auto Start = Clock::now();
						const bool Valid = Cache.Evaluate(Map, Inputs);
						const auto Duration = Elapsed(Start);
						ASSERT_TRUE(Valid);
						if (Sample >= 0) Csv += std::format("rebind,{},0,{},0,0\n", Sample, Duration);
					}
				});
				FlushRenderingCommands();
			}
			else
			{
				const auto Input = Map->FindParameterInput({.Name = "Amount"}).value();
				const std::array<FMaterialParameterValue, 2> Values{.25f, .5f};
				for (int Sample = -8; Sample < 100; ++Sample)
				{
					bool Valid = true;
					constexpr int Writes = 64;
					const auto Start = Clock::now();
					for (int I = 0; I < Writes; ++I) Valid &= Inputs.SetParameter(Input, Values[I & 1]);
					const auto Duration = Elapsed(Start);
					ASSERT_TRUE(Valid);
					if (Sample >= 0) Csv += std::format("pack,{},{},0,0,0\n", Sample, Duration / Writes);
				}
			}
		}

		MaterialBuildPrivate::FScopedPreshaderAdmissions Admissions;
		if (Workload == "texture")
			ASSERT_TRUE(Instances.front()->SetTextureParameterValue("Image", B.Get()));
		else
			ASSERT_TRUE(Instances.front()->SetScalarParameterValue("Amount", .875f));
		EnqueueRenderCommand("ObserveUniformRefresh", [&](FRHICommandListImmediate&) {
			const auto* Proxy = Proxies.front();
			FScopedUniformExpressionTrace Observation(Proxy->GetUniformExpressionCache());
			ASSERT_TRUE(Proxy->EvaluateUniformExpressions_RenderThread());
			ASSERT_TRUE(Proxy->EvaluateUniformExpressions_RenderThread());
			EXPECT_EQ(Observation.Demands, 2u);
			EXPECT_EQ(Observation.Executions, Workload == "texture" ? 0u : 1u);
			EXPECT_EQ(Observation.Rebindings, Workload == "texture" ? 1u : 0u);
			EXPECT_EQ(Observation.Publications, 0u);
		});
		FlushRenderingCommands();
		EXPECT_EQ(Admissions.Count(), 0);
		EXPECT_TRUE(Trace.Drain().empty());
		for (auto* Instance : Instances) EXPECT_EQ(Instance->GetGameThreadShaderMap(), Map);
	}
	const auto* Destination = std::getenv("DURIN_MATERIAL_REFRESH_CSV");
	const auto Path = Destination ? std::filesystem::path(Destination)
		: Testing::CreateTestFixtureDirectory("NumericUniformRefresh") / "updates.csv";
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Csv)), Path));
	std::cout << "[NumericUpdate] csv=" << Path.generic_string() << std::endl;
}

TEST(FMaterialQualificationTests, DynamicInstanceUpdateWorkloads)
{
	using namespace Durin;
	Testing::FTexturedSurfaceFixture Fixture;
	ASSERT_NO_FATAL_FAILURE(Fixture.Initialize());
	// Each instance-count workload collects its transient instances before the next one.
	TStrongObjectPtr<DMaterial> Base(Fixture.LoadBase());
	ASSERT_TRUE(Base);
	FAssetCompilingManager::Get().FinishCompilationForObject(*Base);
	ASSERT_TRUE(Base->GetGameThreadShaderMap());
	std::vector<const FMaterialParameterDefinition*> Numeric;
	for (const auto& Parameter : Base->GetGameThreadShaderMap()->GetUniformExpressionSet().NumericParameters)
		if (const auto* Definition = Parameter.Id.GetName() ? Base->FindParameterDefinitionByInfo({.Name = *Parameter.Id.GetName()}) : nullptr;
			Definition && (Definition->Type == EMaterialParameterType::Scalar
				|| Definition->Type == EMaterialParameterType::Vector4))
			Numeric.push_back(Definition);
	ASSERT_GE(Numeric.size(), 16u);

	using FClock = std::chrono::steady_clock;
	const auto Measure = [&](auto&& Work) {
		std::array<double, 3> Samples{};
		Work(0);
		for (uint32 Sample = 0; Sample < Samples.size(); ++Sample)
		{
			const auto Begin = FClock::now();
			Work(Sample + 1);
			Samples[Sample] = std::chrono::duration<double, std::micro>(
				FClock::now() - Begin).count();
		}
		std::ranges::sort(Samples);
		return std::pair{Samples[1], Samples[2]};
	};

	for (const uint32 InstanceCount : {1000u, 10000u})
	{
		std::vector<DMaterialInstanceDynamic*> Instances;
		Instances.reserve(InstanceCount);
		for (uint32 Index = 0; Index < InstanceCount; ++Index)
		{
			auto* Instance = DMaterialInstanceDynamic::Create(Base.Get(), nullptr,
				FName(std::format("MeasuredDynamic{}", Index).c_str()));
			ASSERT_TRUE(Instance);
			Instances.push_back(Instance);
		}
		FlushRenderingCommands();
		for (const uint32 ParameterCount : {1u, 4u, 16u})
		{
			Testing::FQualificationAllocationSampler IndividualAllocationSampler;
			const auto Individual = Measure([&](uint32 Sample) {
				const float Seed = (Sample & 1) ? 0.21f : 0.41f;
				for (auto* Instance : Instances)
					for (uint32 Parameter = 0; Parameter < ParameterCount; ++Parameter)
						ASSERT_TRUE(Instance->SetParameterValueByInfo(Numeric[Parameter]->GetParameterInfo(),
							MakeMeasuredValue(*Numeric[Parameter], Seed + Parameter * 0.001f)));
			});
			FlushRenderingCommands();
			const auto IndividualAllocation = IndividualAllocationSampler.Finish();

			Testing::FQualificationAllocationSampler BatchAllocationSampler;
			const auto Batched = Measure([&](uint32 Sample) {
				const float Seed = (Sample & 1) ? 0.61f : 0.81f;
				std::vector<FMaterialDynamicParameterUpdate> Updates;
				Updates.reserve(ParameterCount);
				for (uint32 Parameter = 0; Parameter < ParameterCount; ++Parameter)
					Updates.push_back(FMaterialDynamicParameterUpdate::SetByInfo(
						Numeric[Parameter]->GetParameterInfo(),
						MakeMeasuredValue(*Numeric[Parameter], Seed + Parameter * 0.001f)));
				for (auto* Instance : Instances)
					ASSERT_TRUE(Instance->ApplyDynamicParameterUpdates(Updates));
			});
			FlushRenderingCommands();
			const auto BatchAllocation = BatchAllocationSampler.Finish();
			const float FinalSeed = 0.61f;
			std::vector<FMaterialDynamicParameterUpdate> NoOpUpdates;
			for (uint32 Parameter = 0; Parameter < ParameterCount; ++Parameter)
				NoOpUpdates.push_back(FMaterialDynamicParameterUpdate::SetByInfo(
					Numeric[Parameter]->GetParameterInfo(),
					MakeMeasuredValue(*Numeric[Parameter], FinalSeed + Parameter * 0.001f)));
			const auto NoOp = Measure([&](uint32) {
				for (auto* Instance : Instances)
					ASSERT_TRUE(Instance->ApplyDynamicParameterUpdates(NoOpUpdates));
			});
			std::array RejectedUpdates{
				FMaterialDynamicParameterUpdate::SetByInfo(Numeric[0]->GetParameterInfo(),
					MakeMeasuredValue(*Numeric[0], 0.17f)),
				FMaterialDynamicParameterUpdate::ClearByInfo(Numeric[0]->GetParameterInfo()),
			};
			const auto Rejected = Measure([&](uint32) {
				for (auto* Instance : Instances)
					ASSERT_FALSE(Instance->ApplyDynamicParameterUpdates(RejectedUpdates));
			});
			std::cout << "MATERIAL_DYNAMIC_UPDATE_MEASUREMENT instances=" << InstanceCount
				<< " parameters=" << ParameterCount
				<< " individual_median_us=" << Individual.first
				<< " individual_p95_us=" << Individual.second
				<< " batch_median_us=" << Batched.first
				<< " batch_p95_us=" << Batched.second
				<< " noop_median_us=" << NoOp.first
				<< " noop_p95_us=" << NoOp.second
				<< " rejected_median_us=" << Rejected.first
				<< " rejected_p95_us=" << Rejected.second
				<< " individual_peak_allocation_increase="
				<< IndividualAllocation.GetPeakIncrease()
				<< " batch_peak_allocation_increase="
				<< BatchAllocation.GetPeakIncrease()
				<< " allocation_samples=" << BatchAllocation.SampleCount << '\n';
		}
		for (auto* Instance : Instances) MarkAsGarbage(Instance);
		CollectGarbage(Durin::EObjectFlags::Standalone);
	}
}

TEST(FMaterialQualificationTests, ObjectQueryCacheCandidateCost)
{
	CollectGarbage(Durin::EObjectFlags::Standalone);
	auto* Base = NewObject<DMaterial>();
	std::vector<DMaterialInterface*> Materials{Base};
	for (uint32 I = 1; I < 32; ++I)
	{
		auto* Child = NewObject<DMaterialInstanceConstant>(Durin::GetTransientPackage(), FName(std::format("MeasuredQuery{}", I).c_str()));
		ASSERT_TRUE(Child->SetParentEditorOnly(Materials.back()));
		Materials.push_back(Child);
	}
	std::vector<FObjectKey> Expected;
	for (auto* Material : Materials) Expected.emplace_back(Material);
	std::ranges::sort(Expected);
	std::vector<DObject*> Unrelated;
	using FClock = std::chrono::steady_clock;
	const auto Micros = [](auto Start) {
		return std::chrono::duration<double, std::micro>(FClock::now() - Start).count();
	};
	for (const uint32 Count : {0u, 2000u, 20000u})
	{
		while (Unrelated.size() < Count) Unrelated.push_back(NewObject<DObject>());
		std::vector<double> ColdTimes, WarmTimes;
		// Discard the first sample before measuring fresh and reused contexts.
		for (int32 Sample = -1; Sample < 16; ++Sample)
		{
			const auto Start = FClock::now();
			FObjectCacheContext Context;
			const auto Measure = [&](auto Begin, std::vector<double>& Times) {
				std::vector<FObjectKey> Actual;
				for (auto* Material : Context.GetMaterialsAffectedByMaterial(Base)) Actual.emplace_back(Material);
				const auto Elapsed = Micros(Begin);
				EXPECT_EQ(Actual, Expected);
				if (Sample >= 0) Times.push_back(Elapsed);
			};
			Measure(Start, ColdTimes);
			Measure(FClock::now(), WarmTimes);
		}
		std::ranges::sort(ColdTimes);
		std::ranges::sort(WarmTimes);
		std::cout << "OBJECT_CACHE_MEASUREMENT unrelated=" << Count
			<< " cold_median_us=" << ColdTimes[8]
			<< " warm_median_us=" << WarmTimes[8] << " cold_p95_us=" << ColdTimes[15] << '\n';
	}
	for (auto* Object : Unrelated) MarkAsGarbage(Object);
	for (auto* Material : Materials) MarkAsGarbage(Material);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialQualificationTests, WarmInputTiming)
{
	using namespace Durin;
	using Clock = std::chrono::steady_clock;
	TStrongObjectPtr<DMaterial> Large(NewObject<DMaterial>()), Nested(NewObject<DMaterial>());
	Large->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	Nested->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	std::vector<DMaterialExpression*> Nodes, Level;
	for (uint32 Index = 0; Index < 96; ++Index)
	{
		auto* Value = NewObject<DMaterialExpressionScalarConstant>();
		Value->Id = {1, 1, 1, Index + 1};
		Value->Value = float(Index + 1) / 1000.0f;
		Nodes.push_back(Value);
		Level.push_back(Value);
	}
	while (Level.size() > 1)
	{
		std::vector<DMaterialExpression*> Next;
		for (size_t Index = 0; Index < Level.size(); Index += 2)
		{
			if (Index + 1 == Level.size()) { Next.push_back(Level[Index]); continue; }
			auto* Add = NewObject<DMaterialExpressionAdd>();
			Add->Id = {1, 1, 2, static_cast<uint32>(Nodes.size())};
			Add->A = {Level[Index]};
			Add->B = {Level[Index + 1]};
			Nodes.push_back(Add);
			Next.push_back(Add);
		}
		Level = std::move(Next);
	}
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_Roughness).Connection.Connect(0, Level.front());
	ASSERT_TRUE(Large->SetMaterialExpressions(Nodes, Outputs));
	std::array<TStrongObjectPtr<DMaterialFunction>, 8> Functions;
	for (size_t Index = 0; Index < Functions.size(); ++Index)
	{
		Functions[Index] = TStrongObjectPtr<DMaterialFunction>(NewObject<DMaterialFunction>());
		if (Index) ASSERT_TRUE(Testing::SetSurfaceCall(*Functions[Index], Functions[Index - 1].Get()));
	}
	ASSERT_TRUE(PublishRootFunction(*Nested, *Functions.back(), {1, 2, 3, 4}));
	const std::array Materials{Large.Get(), Nested.Get()};
	for (auto* Material : Materials) ASSERT_TRUE(RequestMaterialRecompile(*Material));
	FAssetCompilingManager::Get().FinishAllCompilation();

	for (auto* Material : Materials)
	{
		const auto Program = Material->GetGameThreadShaderMap();
		ASSERT_TRUE(Program);
		const auto Source = GenerateMaterialProgramSlang(*Material, Program->ShaderMapId);
		ASSERT_TRUE(Source) << FormatMaterialProgramDiagnostics(Source.Diagnostics);
		FMaterialCompilerEnvironment Environment;
		ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Environment));
		const auto Snapshot = SnapshotMaterialCompilerInput(*Material, std::move(Environment));
		ASSERT_TRUE(Snapshot) << FormatMaterialProgramDiagnostics(Snapshot.Diagnostics);
		const auto& Module = Snapshot.Snapshot->IR;
		std::cout << "[WarmMaterialInput] workload=" << (Material == Large.Get() ? "large" : "nested")
			<< " live=" << Program->LiveValueCount.value() << " source_bytes=" << Source.Source.size()
			<< " map_bytes=" << Program->GetRetainedBytes()
			<< " stored=" << Module.GetValues().size() << " arena_blocks=" << Module.GetArenaBlockCount()
			<< " module_bytes=" << Module.GetRetainedBytes() << '\n';
	}
	ShaderBuildPrivate::FScopedStageTrace Trace;
	const auto Directory = Testing::CreateTestFixtureDirectory("WarmMaterialInput");
	std::string Csv = "workload,sample,current_request_to_completion_us\n";
	for (int Sample = -8; Sample < 100; ++Sample)
		for (int Order = 0; Order < 2; ++Order)
		{
			const int Index = (Sample + 8 + Order) % 2;
			auto* Material = Materials[Index];
			const auto Program = Material->GetGameThreadShaderMap();
			ASSERT_TRUE(Program);
			const auto Begin = Clock::now();
			ASSERT_TRUE(RequestMaterialRecompile(*Material));
			FAssetCompilingManager::Get().FinishAllCompilation();
			const auto End = Clock::now();
			ASSERT_EQ(Material->GetGameThreadShaderMap(), Program);
			if (Sample >= 0)
				Csv += std::format("{},{},{}\n", Index ? "nested" : "large", Sample,
					std::chrono::duration_cast<std::chrono::microseconds>(End - Begin).count());
		}
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Csv)), Directory / "samples.csv"));
	EXPECT_TRUE(Trace.Drain().empty());
	std::cout << "[WarmMaterialInput] csv=" << (Directory / "samples.csv").generic_string() << '\n';
}
