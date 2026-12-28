#include "MaterialExpressionRecipeTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "MaterialCompileTestEnvironment.h"
#include "MaterialShaderInventoryTestSupport.h"
#include "Asset/AssetCompilingManager.h"
#include <gtest/gtest.h>
#include "MaterialGraph.h"
#include "DObject/Package.h"
#include "DObject/ObjectKey.h"
#include "DObject/ObjectLifecycle.h"
#include "Asset/PackageSerialization.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialProgramTypes.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionVector4Parameter.h"
#include "Misc/UnifiedError.h"
#include "NativePackageUnloadTestSupport.h"
#include "DObject/OverridableManager.h"
#include "Asset/Load.h"
#include "TypedMaterialGraphTestFixture.h"
#include "Misc/MountPathTestSupport.h"
#include "Materials/ObjectCacheContext.h"
#include "NativeQualificationSupport.h"
#include "RenderingThread.h"
#include "Misc/FileHelper.h"
#include "TexturedSurfaceTestFixture.h"

static Durin::Testing::TMaterialCompileTestEnvironments<Durin::Testing::FProductionTaskEnvironment> Environments;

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

TEST(FMaterialQualificationTests, MaximumGraphLayoutLatency)
{
	DMaterial* Material = NewObject<DMaterial>();
	ASSERT_NE(Material, nullptr);
	Testing::FTestMaterialExpressionGraph Graph;
	while (Graph.Expressions.size() < MaterialProgramMaxNodeCount)
		Graph.Expressions.emplace_back(Testing::MakeGraphExpression<DMaterialExpressionScalarConstant>().Get());
	ASSERT_TRUE(Graph.Apply(*Material));

	TStrongObjectPtr<DMaterialGraph> EditorGraph(DMaterialGraph::Create(*Material));
	const auto Begin = std::chrono::steady_clock::now();
	const bool First = EditorGraph->Layout({}, false);
	const auto Duration = std::chrono::steady_clock::now() - Begin;
	ASSERT_TRUE(First);
	EXPECT_LT(Duration, std::chrono::seconds(1));
	EXPECT_EQ(Material->GetMaterialGraphPresentation().Nodes.size(),
		MaterialProgramMaxNodeCount);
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

TEST(FMaterialQualificationTests, DynamicInstanceUpdateWorkloads)
{
	using namespace Durin;
	Testing::FTexturedSurfaceFixture Fixture;
	ASSERT_NO_FATAL_FAILURE(Fixture.Initialize());
	// Each instance-count workload collects its transient instances before the next one.
	TStrongObjectPtr<DMaterial> Base(Fixture.LoadBase());
	ASSERT_TRUE(Base);
	FAssetCompilingManager::Get().FinishCompilationForObject(*Base);
	ASSERT_TRUE(Base->GetMaterialResourceStatus().IsReady())
		<< FormatMaterialProgramDiagnostics(Base->GetMaterialResourceDiagnostics());
	std::vector<const FMaterialParameterDefinition*> Numeric;
	// Authored parameters can be inactive in the selected material configuration.
	auto* Probe = DMaterialInstanceDynamic::Create(Base.Get());
	ASSERT_TRUE(Probe);
	for (const auto& Definition : Base->GetParameterDefinitions())
	{
		if (Definition.Type != EMaterialParameterType::Scalar && Definition.Type != EMaterialParameterType::Vector4) continue;
		if (Probe->SetParameterValueByInfo(Definition.GetParameterInfo(), MakeMeasuredValue(Definition, 0.5f)))
			Numeric.push_back(&Definition);
		if (Numeric.size() == 16) break;
	}
	MarkAsGarbage(Probe);
	ASSERT_EQ(Numeric.size(), 16u);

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
