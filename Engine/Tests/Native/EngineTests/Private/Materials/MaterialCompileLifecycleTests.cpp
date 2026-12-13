#include "MaterialRenderProxyUpdateTestSupport.h"
#include "DObject/Package.h"
#include "MaterialShaderRegistrationTestFixture.h"
#include "Materials/MaterialTranslation.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "MaterialCompileFailureTestSupport.h"
#include "CacheDispatchPrivate.h"
#include "MaterialResourceTestSupport.h"
#include "MaterialProxyTestAccess.h"
#include "MetalShaderFormat.h"
#include "Materials/MaterialShaderMap.h"
#include "ShaderBuildTestSupport.h"
#include "Shader/IShaderBuildModule.h"
#include "ShaderBuild/ShaderPaths.h"
#include "Materials/MaterialExpressionBuild.h"
#include "NativeRHIBackendTestSupport.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "FunctionPortTestFixture.h"
#include "ExplicitMaterialProgramTestFixture.h"
#include "MaterialResultFanoutTestSupport.h"
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"
#include "MaterialTestSupport.h"

#include "Asset/AssetCompilingManager.h"
#include "Asset/OfflinePreparation.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "Materials/MaterialPreparationQueue.h"
#include "Materials/MaterialCompileTestSupport.h"
#include "Shader/ShaderCompilingManager.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Materials/MaterialFunction.h"
#include "Modules/ModuleManager.h"
#include "Threading/ThreadEvent.h"
#include "Threading/Oversubscription.h"


auto QualifyMaterialEditingSessionAsync() -> void;
auto QualifyMaterialFunctionCompilationAsync() -> void;

namespace
{
	auto QualifyInstanceCompilationStates() -> void;

	auto WaitForMaterialCompile(
		Durin::DMaterialInterface& Material,
		std::chrono::milliseconds Timeout = std::chrono::seconds(10)) -> bool
	{
		const auto Deadline = std::chrono::steady_clock::now() + Timeout;
		while (std::chrono::steady_clock::now() < Deadline)
		{
			Durin::FAssetCompilingManager::Get().ProcessAsyncTasks();
			const Durin::EMaterialCompileState State =
				Material.GetMaterialCompileStatus().State;
			if (State != Durin::EMaterialCompileState::Running
				&& !Material.GetMaterialCompileStatus().HasScheduledEdits())
				return State == Durin::EMaterialCompileState::Ready;
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		return false;
	}

	auto EditRoughnessDefault(Durin::DMaterial& Material, float Delta) -> Durin::FMaterialProgramValidationResult
	{
		auto Outputs = Material.CaptureRootInputs();
		Outputs.Get(EMaterialProperty::MP_Roughness).SetConstant({ReadMaterialOutputDefault(Outputs, Durin::EMaterialProperty::MP_Roughness)[0] + Delta});
		std::vector<Durin::DMaterialExpression*> Expressions;
		for (const auto& Expression : Material.GetExpressionCollection().Expressions) Expressions.push_back(Expression.Get());
		return Material.SetMaterialExpressions(Expressions, Outputs);
	}

}

namespace
{
	auto QualifyDistinctTranslationsConvergingToOneProgram() -> void
	{
		using namespace Durin;
		struct FGate final : DerivedData::ICacheBackend
		{
			mutable FThreadEvent Entered, Release;
			mutable std::atomic_bool Blocked = false;
			auto Get(const DerivedData::FCacheGetBackendRequest&) const -> DerivedData::FCacheGetResult override
			{
				if (!Blocked.exchange(true))
				{
					Entered.Trigger();
					Release.WaitFor(10);
				}
				return std::optional<DerivedData::FCacheRecord>{};
			}
			auto Put(const DerivedData::FCachePutBackendRequest& Request) const -> DerivedData::FCachePutResult override
			{
				if (!Blocked.exchange(true))
				{
					Entered.Trigger();
					Release.WaitFor(10);
				}
				return DerivedData::GetCacheBackend().Put(Request);
			}
		};
		auto Cache = std::make_shared<FGate>(); ShaderBuildPrivate::ResetServiceForTests({.Cache = Cache});
		auto* A = NewObject<DMaterial>(); auto* B = NewObject<DMaterial>();
		struct FRestore { std::shared_ptr<FGate> Cache; DMaterial* A; DMaterial* B; ~FRestore() { Cache->Release.Trigger(); FAssetCompilingManager::Get().FinishAllCompilation(); ShaderBuildPrivate::ResetServiceForTests(); MarkAsGarbage(A); MarkAsGarbage(B); CollectGarbage(Durin::EObjectFlags::Standalone); } } Restore{Cache, A, B};
		A->SetEditCompileMode(EMaterialEditCompileMode::Manual); B->SetEditCompileMode(EMaterialEditCompileMode::Manual);
		ASSERT_TRUE(EditRoughnessDefault(*A, .141971f)); ASSERT_TRUE(EditRoughnessDefault(*B, .141971f));
		FMaterialCompilerEnvironment Environment; ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Environment));
		auto Capture = SnapshotMaterialCompilerInput(*A, Environment); ASSERT_TRUE(Capture);
		auto Input = Capture.Snapshot->Input;
		Input.Environment.BaseMaterialId.Invalidate(); // Exercise detached MIR content addressing.
		auto Other = Input;
		Other.IR.Nodes.push_back({.Instruction = MIR::FConstant{FMaterialProgramLiteral{.739f}}, .ResultType = EMaterialProgramValueType::Float});
		ASSERT_EQ(PrepareMaterialProgram(Input).Identity, PrepareMaterialProgram(Other).Identity);
		const auto Before = GetMaterialCompilationStatistics();
		const auto Joins = MaterialBuildPrivate::GetMaterialProgramCompileStatsForTests().Joins;
		ASSERT_TRUE(Private::FMaterialCompilationLifecycle::Submit(*A, Input)); ASSERT_TRUE(Cache->Entered.WaitFor(5));
		ASSERT_TRUE(Private::FMaterialCompilationLifecycle::Submit(*B, Other));
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		while (MaterialBuildPrivate::GetMaterialProgramCompileStatsForTests().Joins == Joins && std::chrono::steady_clock::now() < Deadline) std::this_thread::yield();
		ASSERT_GT(MaterialBuildPrivate::GetMaterialProgramCompileStatsForTests().Joins, Joins);
		Cache->Release.Trigger(); ASSERT_TRUE(WaitForMaterialCompile(*A)); ASSERT_TRUE(WaitForMaterialCompile(*B));
		EXPECT_GT(GetMaterialCompilationStatistics().SingleFlightConsumers, Before.SingleFlightConsumers);
		EXPECT_NE(A->GetMaterialResource(), B->GetMaterialResource());
		EXPECT_EQ(A->GetGameThreadShaderMap(), B->GetGameThreadShaderMap()); EXPECT_EQ(GetShaderBuildStats().Compilations, GetDefaultMaterialShaderEntries().size());
	}
}

namespace
{
auto QualifyCanceledFlightResubmission() -> void
{
	using namespace Durin;
	auto* Material = NewObject<DMaterial>();
	struct FObjectCleanup
	{
		DMaterial* Material;
		~FObjectCleanup() { MarkAsGarbage(Material); CollectGarbage(Durin::EObjectFlags::Standalone); }
	} Cleanup{Material};
	// Use a distinct graph for the cancellation and resubmission assertions.
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	for (const bool bExplicitCancel : {false, true})
	{
		ASSERT_TRUE(EditRoughnessDefault(*Material, bExplicitCancel ? 0.173125f : 0.31725f));
		SCOPED_TRACE(bExplicitCancel ? "cancel then compile" : "compile twice");
		{
			const auto WorkerCount = GetTaskSchedulerDiagnostics().WorkerCount;
			FThreadEvent Started, Release;
			std::atomic<uint32> StartedCount = 0;
			std::vector<Tasks::FTask> Blockers;
			struct FReleaseWorkers
			{
				FThreadEvent& Release;
				std::vector<Tasks::FTask>& Blockers;
				~FReleaseWorkers() { Release.Trigger(); for (const auto& Task : Blockers) Task.Wait(); }
			} ReleaseWorkers{Release, Blockers};
			for (uint32 Index = 0; Index < WorkerCount; ++Index)
				Blockers.push_back(Durin::Tasks::FTask(Tasks::Launch("HoldCanceledMaterialFlight", [&] {
					LowLevelTasks::Private::FOversubscriptionAllowedScope FixedCapacity(false);
					if (StartedCount.fetch_add(1) + 1 == WorkerCount) Started.Trigger();
					Release.WaitFor(10.0);
				})));
			ASSERT_TRUE(Started.WaitFor(2.0));
			ASSERT_TRUE(RequestMaterialRecompile(*Material));
			const auto Generation = Material->GetMaterialCompileDebugInfo().RequestId;
			const auto CanceledBefore = GetMaterialCompilationStatistics().CanceledRequests;
			if (bExplicitCancel)
				FAssetCompilingManager::Get().MarkCompilationAsCanceled(*Material);
			ASSERT_TRUE(RequestMaterialRecompile(*Material));
			EXPECT_GT(Material->GetMaterialCompileDebugInfo().RequestId, Generation);
			if (bExplicitCancel) EXPECT_GT(GetMaterialCompilationStatistics().CanceledRequests, CanceledBefore);
			else EXPECT_EQ(GetMaterialCompilationStatistics().CanceledRequests, CanceledBefore);
			EXPECT_EQ(Material->GetMaterialCompileStatus().State, EMaterialCompileState::Running);
		}
		ASSERT_TRUE(WaitForMaterialCompile(*Material));
		EXPECT_TRUE(Material->GetMaterialCompileStatus().IsCurrent());
	}
}

auto QualifyEditScheduling() -> void
{
	using namespace Durin;
	auto* Root = NewObject<DMaterial>();
	auto* Child = NewObject<DMaterialInstanceConstant>();
	struct FObjects
	{
		DMaterial* Root;
		DMaterialInstance* Child;
		~FObjects() { MarkAsGarbage(Child); MarkAsGarbage(Root); CollectGarbage(Durin::EObjectFlags::Standalone); }
	} Objects{Root, Child};
	ASSERT_TRUE(Child->SetParentEditorOnly(Root));
	ASSERT_TRUE(Root->CompileEdits());
	ASSERT_TRUE(WaitForMaterialCompile(*Root));
	ASSERT_TRUE(WaitForMaterialCompile(*Child));
	const auto Previous = Root->GetGameThreadShaderMap();
	const auto Generation = Root->GetMaterialCompileDebugInfo().RequestId;
	const auto ChildGeneration = Child->GetMaterialCompileDebugInfo().RequestId;

	Root->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	ASSERT_TRUE(EditRoughnessDefault(*Root, 0.1f));
	ASSERT_TRUE(EditRoughnessDefault(*Root, 0.1f));
	FAssetCompilingManager::Get().ProcessAsyncTasks();
	EXPECT_TRUE(Root->GetMaterialCompileStatus().HasUnsubmittedEdits());
	EXPECT_TRUE(Child->GetMaterialCompileStatus().HasUnsubmittedEdits());
	EXPECT_EQ(Root->GetMaterialCompileDebugInfo().RequestId, Generation);
	EXPECT_EQ(Child->GetMaterialCompileDebugInfo().RequestId, ChildGeneration);
	EXPECT_FALSE(Root->GetGameThreadShaderMap());
	EXPECT_FALSE(Root->GetMaterialCompileStatus().IsCurrent());
	FMaterialParameterDefinition Extra;
	Extra.Id = FGuid::NewGuid();
	Extra.Name = FName("PendingScalar");
	Extra.Type = EMaterialParameterType::Scalar;
	auto Parameter = TStrongObjectPtr<DMaterialExpressionScalarParameter>(NewObject<DMaterialExpressionScalarParameter>());
	Parameter->Id = FGuid::NewGuid(); Parameter->Metadata = {.Id = Extra.Id, .Name = Extra.Name};
	std::vector<DMaterialExpression*> Expressions;
	for (const auto& Expression : Root->GetExpressionCollection().Expressions) Expressions.push_back(Expression.Get());
	Expressions.push_back(Parameter.Get());
	ASSERT_TRUE(Root->SetMaterialExpressions(Expressions, Root->CaptureRootInputs()));
	const auto Revision = Root->GetMaterialCompileDebugInfo().AuthoredRevision;
	ASSERT_TRUE(Root->SetScalarParameterValue(Extra.Name, 0.25f));
	Root->PostEditChangeProperty({
		.MemberProperty = Root->GetEditorOnlyData()->GetClass()->FindPropertyByName("ExpressionCollection")});
	EXPECT_EQ(Root->GetMaterialCompileDebugInfo().AuthoredRevision, Revision);
	auto Invalid = Root->CaptureRootInputs();
	Invalid.Get(EMaterialProperty::MP_Roughness).Connection.Expression = NewObject<DMaterialExpressionScalarConstant>();
	Expressions.clear();
	for (const auto& Expression : Root->GetExpressionCollection().Expressions) Expressions.push_back(Expression.Get());
	EXPECT_FALSE(Root->SetMaterialExpressions(Expressions, Invalid));
	EXPECT_EQ(Root->GetMaterialCompileDebugInfo().AuthoredRevision, Revision);
	ASSERT_TRUE(Root->CompileEdits());
	ASSERT_TRUE(WaitForMaterialCompile(*Root));
	ASSERT_TRUE(WaitForMaterialCompile(*Child));
	EXPECT_TRUE(Root->GetMaterialCompileStatus().IsCurrent());
	EXPECT_TRUE(Child->GetMaterialCompileStatus().IsCurrent());
	EXPECT_EQ(Root->GetMaterialCompileDebugInfo().RequestId, Generation + 1);

	auto& Manager = FAssetCompilingManager::Get();
	const auto RemainingBeforeSchedule = Manager.GetNumRemainingAssets();
	Root->SetEditCompileMode(EMaterialEditCompileMode::Automatic);
	ASSERT_TRUE(EditRoughnessDefault(*Root, 0.05f));
	EXPECT_EQ(Manager.GetNumRemainingAssets(), RemainingBeforeSchedule + 2);
	std::this_thread::sleep_for(std::chrono::milliseconds(250));
	ASSERT_TRUE(EditRoughnessDefault(*Root, 0.05f));
	EXPECT_EQ(Manager.GetNumRemainingAssets(), RemainingBeforeSchedule + 2);
	std::this_thread::sleep_for(std::chrono::milliseconds(200));
	FAssetCompilingManager::Get().ProcessAsyncTasks();
	EXPECT_TRUE(Root->GetMaterialCompileStatus().HasScheduledEdits());
	EXPECT_FALSE(Root->IsCompiling());
	EXPECT_TRUE(Root->IsCompilationFinished());
	EXPECT_FALSE(Root->HasValidGameThreadShaderMap());
	EXPECT_FALSE(Root->IsComplete());
	// Structural edits use fallback until a replacement program is ready.
	EXPECT_FALSE(Durin::Testing::CaptureMaterialTestState(*Root).HasValidGameThreadShaderMap());
	EXPECT_EQ(Root->GetMaterialCompileDebugInfo().RequestId, Generation + 1);
	ASSERT_TRUE(WaitForMaterialCompile(*Root));
	ASSERT_TRUE(WaitForMaterialCompile(*Child));
	EXPECT_EQ(Root->GetMaterialCompileDebugInfo().RequestId, Generation + 2);
	EXPECT_FALSE(Root->IsCompiling());
	EXPECT_TRUE(Root->IsComplete());

	ASSERT_TRUE(EditRoughnessDefault(*Root, 0.01f));
	Root->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	std::this_thread::sleep_for(std::chrono::milliseconds(450));
	FAssetCompilingManager::Get().ProcessAsyncTasks();
	EXPECT_TRUE(Root->GetMaterialCompileStatus().HasUnsubmittedEdits());
	EXPECT_EQ(Root->GetMaterialCompileDebugInfo().RequestId, Generation + 2);
	Root->SetEditCompileMode(EMaterialEditCompileMode::Automatic);
	ASSERT_TRUE(WaitForMaterialCompile(*Root));
	ASSERT_TRUE(WaitForMaterialCompile(*Child));
	EXPECT_EQ(Root->GetMaterialCompileDebugInfo().RequestId, Generation + 3);
	ASSERT_TRUE(EditRoughnessDefault(*Root, 0.01f));
	const auto RemainingBeforeCancel = Manager.GetNumRemainingAssets();
	FAssetCompilingManager::Get().MarkCompilationAsCanceled(*Root);
	EXPECT_EQ(Manager.GetNumRemainingAssets(), RemainingBeforeCancel - 1);
	// No new request existed: canceling the edit deadline preserves the last outcome.
	EXPECT_EQ(Root->GetMaterialCompileStatus().State, EMaterialCompileState::Ready);
	EXPECT_EQ(Root->GetMaterialCompileDebugInfo().RequestId, Generation + 3);
}

}

TEST(FMaterialCompileLifecycleTests, ShaderBuildStartupIsVisibleToLinkedCalls)
{
	using namespace Durin;
	InitializeDObjectSystem();
	ASSERT_NE(FModuleManager::Get().LoadModule("ShaderBuild"), nullptr);
	// A second dylib image can start successfully while linked calls still see
	// an empty mount registry and an uninitialized compiler service.
	ASSERT_TRUE(std::filesystem::is_regular_file(FShaderPaths::SourcePath("/Engine/MaterialCompilerEnvironment")));
	FMaterialCompilerEnvironment Environment;
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Environment));
	FAssetCompilingManager::Get().FinishAllCompilation();
	ShaderBuildPrivate::ResetServiceForTests();
}

TEST(FMaterialCompileLifecycleTests, RetryQueueBoundsChecksAndRotatesWithoutDuplicates)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Private::FMaterialPreparationQueue Queue;
	constexpr uint32 Budget = Private::MaterialPreparationMaxChecks;
	std::vector<FWeakObjectPtr> Visited;
	std::vector<FWeakObjectPtr> Owners;
	for (uint32 I = 0; I < Budget + 3; ++I) Owners.emplace_back(NewObject<DObject>());
	const auto Keep = [&](FWeakObjectPtr Owner) { Visited.push_back(Owner); return true; };
	Queue.Process(Budget, Keep);
	EXPECT_TRUE(Visited.empty());
	for (uint32 Index = 0; Index < Budget + 3; ++Index)
	{
		Queue.Add(Owners[Index]);
		Queue.Add(Owners[Index]);
	}
	EXPECT_EQ(Queue.Num(), Budget + 3);
	Queue.Process(Budget, Keep);
	ASSERT_EQ(Visited.size(), Budget);
	EXPECT_EQ(Visited.front(), Owners[0]);
	EXPECT_EQ(Visited.back(), Owners[Budget - 1]);
	Visited.clear();
	Queue.Process(Budget, Keep);
	ASSERT_EQ(Visited.size(), Budget);
	EXPECT_EQ(Visited.front(), Owners[Budget]);
	EXPECT_EQ(Visited[3], Owners[0]);
	EXPECT_EQ(Queue.Num(), Budget + 3);

	// Discarded/stale entries consume the same budget as retries.
	Visited.clear();
	Queue.Process(Budget, [&](FWeakObjectPtr Owner) { Visited.push_back(Owner); return false; });
	EXPECT_EQ(Visited.size(), Budget);
	EXPECT_EQ(Queue.Num(), 3u);
	Visited.clear();
	Queue.Process(Budget, Keep);
	EXPECT_EQ(Visited.size(), 3u); // Requeued owners are not revisited this pump.
	for (const auto Owner : Owners) MarkAsGarbage(Owner.Get());
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialCompileLifecycleTests, RetryQueueRemovesOwnersAndDistinguishesSlotGenerations)
{
	using namespace Durin;
	InitializeDObjectSystem();
	Private::FMaterialPreparationQueue Queue;
	Queue.Add({});
	EXPECT_EQ(Queue.Num(), 0u);
	auto* Old = NewObject<DObject>();
	const FWeakObjectPtr First(Old);
	Queue.Add(First);
	MarkAsGarbage(Old);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	const FWeakObjectPtr Second(NewObject<DObject>());
	const FWeakObjectPtr Third(NewObject<DObject>());
	Queue.Add(Second);
	Queue.Add(Third);
	Queue.Remove(First);
	Queue.Remove(First);
	EXPECT_EQ(Queue.Num(), 2u);
	std::vector<FWeakObjectPtr> Visited;
	Queue.Process(256, [&](FWeakObjectPtr Owner) {
		Visited.push_back(Owner);
		// Submission may register the popped owner itself. Requeue must deduplicate.
		Queue.Add(Owner);
		return true;
	});
	ASSERT_EQ(Visited.size(), 2u);
	EXPECT_EQ(Visited[0], Second);
	EXPECT_EQ(Visited[1], Third);
	EXPECT_EQ(Queue.Num(), 2u);
	Queue.Remove(Second);
	Queue.Remove(Third);
	MarkAsGarbage(Second.Get());
	MarkAsGarbage(Third.Get());
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Queue.Num(), 0u);
}


namespace
{
	class FMaterialAsyncCompileTests : public testing::Test
	{
		std::vector<Durin::DObject*> Objects;
	protected:
		static auto SetUpTestSuite() -> void
		{
			InitializeDObjectSystem();
			Durin::FModuleManager::Get().LoadModule("RenderCore");
			Durin::InitializeAssetCompilingManager();
		}

		auto TearDown() -> void override
		{
			for (auto* Object : Objects) Durin::MarkAsGarbage(Object);
			Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
			Durin::FAssetCompilingManager::Get().FinishAllCompilation();
			const auto Drained = Durin::GetMaterialCompilationStatistics();
			EXPECT_EQ(Drained.InFlightCount, 0u);
			EXPECT_EQ(Drained.OutstandingConsumerCount, 0u);
			EXPECT_EQ(Drained.PendingPublicationCount, 0u);
		}

		template<class T> auto MakeObject(const char* Name) -> T*
		{
			auto* Object = Durin::NewObject<T>(Durin::GetTransientPackage(), Name);
			Objects.push_back(Object);
			return Object;
		}
	};
}

TEST_F(FMaterialAsyncCompileTests, FunctionPreviewRejectsResultsFromAnOlderSnapshot)
{
	using namespace Durin;
	auto* Function = MakeObject<DMaterialFunction>("FunctionPreviewSnapshotSource");
	auto* Preview = MakeObject<DMaterial>("FunctionPreviewSnapshotMaterial");
	Preview->SetFlags(EObjectFlags::Transient);
	auto* Constant = MakeObject<DMaterialExpressionScalarConstant>("FunctionPreviewSnapshotValue");
	Constant->Id = FGuid::NewGuid();
	Constant->Value = .165f;
	auto* Output = MakeObject<DMaterialExpressionFunctionOutput>("FunctionPreviewSnapshotOutput");
	Output->Id = FGuid::NewGuid();
	Output->Port = {.Id = FGuid::NewGuid(), .Type = EMaterialProgramValueType::Float, .Name = "Value"};
	Output->Source = {Constant};
	const std::array<DMaterialExpression*, 2> Expressions{Constant, Output};
	ASSERT_TRUE(Function->SetFunctionExpressions(Expressions));
	ASSERT_TRUE(Preview->SetFunctionPreview(*Function, Output->Port.Id));
	ASSERT_TRUE(Preview->CompileEdits());
	ASSERT_EQ(Preview->GetMaterialCompileStatus().State, EMaterialCompileState::Running);

	Constant->Value = .735f;
	ASSERT_TRUE(Function->SetFunctionExpressions(Expressions));
	FAssetCompilingManager::Get().FinishCompilationForObject(*Preview);
	EXPECT_EQ(Preview->GetMaterialCompileStatus().State, EMaterialCompileState::Canceled);
	EXPECT_FALSE(Preview->GetGameThreadShaderMap());

	ASSERT_TRUE(Preview->CompileEdits());
	ASSERT_TRUE(WaitForMaterialCompile(*Preview));
	EXPECT_TRUE(Preview->GetGameThreadShaderMap());
}

TEST_F(FMaterialAsyncCompileTests, RetainedRequestTracksShaderAndVertexFactoryRegistrations)
{
	using namespace Durin;
	auto* Material = MakeObject<DMaterial>("RetainedRegistrationChanges");
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	FMaterialCompilerEnvironment Environment;
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Environment, VulkanShaderTarget));
	Environment.Quality = EMaterialQualityLevel::Low;
	Environment.FeatureLevel = ERHIFeatureLevel::SM5;
	auto Properties = Material->GetStaticProperties();
	Properties.GeometryUsage = 8;
	Properties.PassUsage = 1;
	ASSERT_TRUE(Material->SetStaticProperties(Properties));
	auto Capture = SnapshotMaterialCompilerInput(*Material, Environment);
	ASSERT_TRUE(Capture);
	auto Input = Capture.Snapshot->Input;
	struct FRestore {
		~FRestore() { UseAlternateShaderMacro = false; UseAlternateFactory = false; UseAlternateShaderType = false; }
	} Restore;
	auto Compile = [&]() {
		EXPECT_TRUE(Private::FMaterialCompilationLifecycle::Submit(*Material, Input));
		FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
		return Material->GetGameThreadShaderMap(Environment.FeatureLevel, Environment.Quality);
	};
	auto Initial = Compile();
	ASSERT_TRUE(Initial);
	const auto Before = MaterialBuildPrivate::GetTranslationStats();
	auto Warm = Compile();
	ASSERT_TRUE(Warm);
	EXPECT_EQ(Warm, Initial);
	EXPECT_EQ(MaterialBuildPrivate::GetTranslationStats().Producers, Before.Producers);

	UseAlternateShaderMacro = true;
	auto ShaderChange = Compile();
	ASSERT_TRUE(ShaderChange);
	EXPECT_NE(ShaderChange->ShaderMapId, Initial->ShaderMapId);
	// Register a different shader under the same input, entry point and source path.
	static const auto Alternate = MakeMeshMaterialShaderType<FM15TestVertexShader>(
		"FM15AlternateVertexShader", FM15TestVertexShader::MeshMaterialShaderVirtualPath(),
		EShaderFrequency::Vertex, "VertexMain", FM15TestVertexShader::GetParametersMetadata());
	UseAlternateShaderType = true;
	auto RegistrationChange = Compile();
	ASSERT_TRUE(RegistrationChange);
	EXPECT_NE(RegistrationChange->ShaderMapId, ShaderChange->ShaderMapId);
	EXPECT_TRUE(std::ranges::contains(RegistrationChange->RequiredEntries, Alternate.GetName(), &FMaterialShaderVariant::ShaderType));

	UseAlternateFactory = true;
	auto FactoryChange = Compile();
	ASSERT_TRUE(FactoryChange);
	EXPECT_NE(FactoryChange->ShaderMapId, RegistrationChange->ShaderMapId);
	EXPECT_TRUE(std::ranges::any_of(FactoryChange->GetCompilationOutput().Entries, [](const auto& Entry) {
		return Entry.Mesh && Entry.Mesh->VertexFactoryType == "M15AlternateVertexFactory";
	}));

	++Input.Environment.BuilderVersion;
	EXPECT_FALSE(Compile());
	--Input.Environment.BuilderVersion;
	++Input.Environment.AdapterVersion;
	EXPECT_FALSE(Compile());
	--Input.Environment.AdapterVersion;
	FMaterialShaderMap::ClearCache();
	auto AfterClear = Compile();
	ASSERT_TRUE(AfterClear);
	EXPECT_NE(AfterClear, FactoryChange);
}

TEST_F(FMaterialAsyncCompileTests, ManualEditsAllocateFirstResourceOnExplicitCompile)
{
	using namespace Durin;
	auto* Material = MakeObject<DMaterial>("ManualEdits");
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	ASSERT_EQ(FMaterialProxyTestAccess::LocalResourceCount(*Material), 0u);
	for (const float Delta : {0.0625f, 0.125f})
	{
		const auto PreviousRevision = Material->GetMaterialContentRevision();
		ASSERT_TRUE(EditRoughnessDefault(*Material, Delta));
		EXPECT_GT(Material->GetMaterialContentRevision(), PreviousRevision);
		FAssetCompilingManager::Get().ProcessAsyncTasks();
		const auto Status = Material->GetMaterialCompileStatus();
		EXPECT_TRUE(Status.HasUnsubmittedEdits());
		EXPECT_FALSE(Status.HasScheduledEdits());
		EXPECT_FALSE(Material->GetGameThreadShaderMap());
		ASSERT_EQ(FMaterialProxyTestAccess::LocalResourceCount(*Material), 0u);
	}
	const auto Revision = Material->GetMaterialContentRevision();
	ASSERT_TRUE(Material->CompileEdits());
	ASSERT_EQ(FMaterialProxyTestAccess::LocalResourceCount(*Material), 1u);
	ASSERT_TRUE(WaitForMaterialCompile(*Material));
	ASSERT_TRUE(Material->GetGameThreadShaderMap());
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().CompiledRevision, Revision);
	EXPECT_TRUE(Material->GetMaterialCompileStatus().IsCurrent());
	EXPECT_FALSE(Material->GetMaterialCompileStatus().HasUnsubmittedEdits());
}

TEST_F(FMaterialAsyncCompileTests, ShaderPrecompileModesFinishAuthoredWorkAndReusePendingRequests)
{
	using namespace Durin;
	auto* Material = MakeObject<DMaterial>("PrecompileModes");
	FAssetCompilingManager::Get().FinishAllCompilation();
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	ASSERT_TRUE(EditRoughnessDefault(*Material, 0.03125f));
	const auto Generation = Material->GetMaterialCompileDebugInfo().RequestId;
	Material->CacheResourceShadersForRendering(EMaterialShaderPrecompileMode::None);
	EXPECT_TRUE(Material->GetMaterialCompileStatus().HasUnsubmittedEdits());
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().RequestId, Generation);
	Material->CacheResourceShadersForRendering(EMaterialShaderPrecompileMode::Synchronous);
	ASSERT_TRUE(Material->IsComplete());
	ASSERT_TRUE(EditRoughnessDefault(*Material, 0.03125f));
	Material->CacheResourceShadersForRendering(EMaterialShaderPrecompileMode::Background);
	const auto PendingGeneration = Material->GetMaterialCompileDebugInfo().RequestId;
	const auto* Resource = Material->GetMaterialResource();
	const auto ExpectedId = Resource->BuildShaderMapId();
	ASSERT_TRUE(ExpectedId.IsValid());
	Material->CacheResourceShadersForRendering(EMaterialShaderPrecompileMode::Background);
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().RequestId, PendingGeneration);
	Resource->FinishCompilation();
	ASSERT_TRUE(Material->GetGameThreadShaderMap());
	EXPECT_EQ(Material->GetGameThreadShaderMap()->ShaderMapId, ExpectedId);
	EXPECT_TRUE(Material->IsComplete());
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().RequestId, PendingGeneration);
	Material->CacheResourceShadersForRendering(EMaterialShaderPrecompileMode::Synchronous);
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().RequestId, PendingGeneration);
}

TEST_F(FMaterialAsyncCompileTests, InstalledShaderMapSurvivesResidentCacheEviction)
{
	using namespace Durin;
	auto* Material = MakeObject<DMaterial>("InstalledMapEviction");
	Material->CacheResourceShadersForRendering(EMaterialShaderPrecompileMode::Synchronous);
	ASSERT_TRUE(Material->IsComplete());
	const auto Program = Material->GetGameThreadShaderMap();
	ASSERT_TRUE(Program);
	const auto Id = Program->ShaderMapId;
	ASSERT_EQ(FMaterialShaderMap::FindId(Id), Program);

	struct FClearCache { ~FClearCache() { FMaterialShaderMap::ClearCache(); } } Cleanup;
	for (uint64 Index = 1; Index <= 128; ++Index)
	{
		auto Entry = std::make_shared<FMaterialShaderMap>();
		Entry->ShaderMapId.Digest.HashLow = Index;
		Entry->CompiledShaders.emplace_back();
		ASSERT_EQ(FMaterialShaderMap::Register(Entry), Entry);
	}
	EXPECT_EQ(FMaterialShaderMap::FindId(Id), nullptr);
	EXPECT_TRUE(Material->IsComplete());
	EXPECT_EQ(Material->GetGameThreadShaderMap(), Program);
	EXPECT_TRUE(Material->HasValidGameThreadShaderMap());
}

TEST_F(FMaterialAsyncCompileTests, InitialCompilationQueriesDoNotSelectAnInvalidMaterial)
{
	using namespace Durin;
	FAssetCompilingManager::Get().FinishAllCompilation();
	auto* Material = MakeObject<DMaterial>("InitialReadiness");
	struct FGate final : DerivedData::ICacheBackend
	{
		mutable FThreadEvent Entered, Release;
		auto Get(const DerivedData::FCacheGetBackendRequest&) const -> DerivedData::FCacheGetResult override { return std::optional<DerivedData::FCacheRecord>{}; }
		auto Put(const DerivedData::FCachePutBackendRequest& Request) const -> DerivedData::FCachePutResult override
		{
			Entered.Trigger();
			Release.WaitFor(10);
			return DerivedData::GetCacheBackend().Put(Request);
		}
	};
	FMaterialShaderMap::ClearCache();
	auto Cache = std::make_shared<FGate>();
	ShaderBuildPrivate::ResetServiceForTests({.Cache = Cache});
	FThreadEvent FanoutEntered, ReleaseFanout;
	struct FRestore
	{
		std::shared_ptr<FGate> Cache;
		FThreadEvent& ReleaseFanout;
		~FRestore()
		{
			Cache->Release.Trigger();
			ReleaseFanout.Trigger();
			MaterialBuildPrivate::SetResultFanoutHookForTests({});
			FAssetCompilingManager::Get().FinishAllCompilation();
			ShaderBuildPrivate::ResetServiceForTests();
		}
	} Restore{Cache, ReleaseFanout};
	MaterialBuildPrivate::SetResultFanoutHookForTests([&] {
		FanoutEntered.Trigger();
		EXPECT_TRUE(ReleaseFanout.WaitFor(10));
	});
	ASSERT_TRUE(RequestMaterialRecompile(*Material));
	ASSERT_TRUE(Cache->Entered.WaitFor(5));
	const auto CompilingId = Material->GetMaterialResource()->GetGameThreadCompilingShaderMapId();
	const auto ShaderMapId = Material->GetMaterialResource()->BuildShaderMapId();
	ASSERT_NE(CompilingId, 0u);
	ASSERT_TRUE(FMaterialShaderMap::FindCompilingShaderMap(CompilingId));
	const auto Before = GetMaterialFallbackDiagnosticsSnapshot();
	EXPECT_TRUE(Material->IsCompiling());
	EXPECT_FALSE(Material->IsComplete());
	const auto Resource = Durin::Testing::CaptureMaterialTestState(*Material);
	EXPECT_FALSE(Resource.HasValidGameThreadShaderMap());
	EXPECT_EQ(GetMaterialFallbackDiagnosticsSnapshot().Get(EMaterialFallbackReason::MaterialDataInvalid),
		Before.Get(EMaterialFallbackReason::MaterialDataInvalid));
	Cache->Release.Trigger();
	ASSERT_TRUE(FanoutEntered.WaitFor(5));
	EXPECT_TRUE(HasPendingMaterialCompilation(*Material));
	EXPECT_EQ(Material->GetMaterialResource()->GetGameThreadCompilingShaderMapId(), 0u);
	EXPECT_FALSE(FMaterialShaderMap::FindCompilingShaderMap(CompilingId));
	const auto Resident = FMaterialShaderMap::FindId(ShaderMapId);
	ASSERT_TRUE(Resident);

	const auto Compilations = GetShaderBuildStats().Compilations;
	const auto Hits = GetMaterialCompilationStatistics().RetainedHits;
	ASSERT_TRUE(RequestMaterialRecompile(*Material));
	EXPECT_FALSE(HasPendingMaterialCompilation(*Material));
	EXPECT_TRUE(Material->GetMaterialCompileStatus().IsCurrent());
	ASSERT_TRUE(Material->GetGameThreadShaderMap());
	EXPECT_EQ(Material->GetGameThreadShaderMap(), Resident);
	EXPECT_EQ(Material->GetMaterialResource()->GetGameThreadCompilingShaderMapId(), 0u);
	ReleaseFanout.Trigger();
	FAssetCompilingManager::Get().FinishAllCompilation();
	ASSERT_TRUE(Material->GetMaterialCompileStatus().IsCurrent());
	EXPECT_EQ(Material->GetGameThreadShaderMap(), Resident);
	EXPECT_EQ(GetMaterialCompilationStatistics().RetainedHits, Hits + 1);
	EXPECT_EQ(GetShaderBuildStats().Compilations, Compilations);
	EXPECT_EQ(GetMaterialCompilationStatistics().OutstandingConsumerCount, 0u);
	EXPECT_FALSE(Material->IsCompiling());
	EXPECT_TRUE(Material->IsComplete());
	EXPECT_TRUE(Durin::Testing::CaptureMaterialTestState(*Material).HasValidGameThreadShaderMap());
}

TEST_F(FMaterialAsyncCompileTests, SynchronousAndAsynchronousResultsAgreeOnSharedCompilation)
{
	using namespace Durin;
	FAssetCompilingManager::Get().FinishAllCompilation();
	auto* A = MakeObject<DMaterial>("SharedAsync"); auto* B = MakeObject<DMaterial>("SharedSync");
	A->SetEditCompileMode(EMaterialEditCompileMode::Manual); B->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	FAssetCompilingManager::Get().FinishAllCompilation();
	struct FGate final : DerivedData::ICacheBackend
	{
		mutable FThreadEvent Entered, Release;
		auto Get(const DerivedData::FCacheGetBackendRequest&) const -> DerivedData::FCacheGetResult override { return std::optional<DerivedData::FCacheRecord>{}; }
		auto Put(const DerivedData::FCachePutBackendRequest& Request) const -> DerivedData::FCachePutResult override
		{
			Entered.Trigger();
			Release.WaitFor(10);
			return DerivedData::GetCacheBackend().Put(Request);
		}
	};
	FMaterialShaderMap::ClearCache();
	auto Cache = std::make_shared<FGate>();
	ShaderBuildPrivate::ResetServiceForTests({.Cache = Cache});
	struct FRestore { std::shared_ptr<FGate> Cache; ~FRestore() { Cache->Release.Trigger(); FAssetCompilingManager::Get().FinishAllCompilation(); ShaderBuildPrivate::ResetServiceForTests(); } } Restore{Cache};
	FMaterialCompilerEnvironment Environment; ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Environment));
	auto Snapshot = SnapshotMaterialCompilerInput(*A, Environment); ASSERT_TRUE(Snapshot);
	ASSERT_TRUE(Private::FMaterialCompilationLifecycle::Submit(*A, Snapshot.Snapshot->Input));
	ASSERT_TRUE(Cache->Entered.WaitFor(5));
	const auto Joins = MaterialBuildPrivate::GetMaterialProgramCompileStatsForTests().Joins;
	std::jthread Releaser([&] {
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		while (MaterialBuildPrivate::GetMaterialProgramCompileStatsForTests().Joins == Joins && std::chrono::steady_clock::now() < Deadline) std::this_thread::yield();
		Cache->Release.Trigger();
	});
	{
		FScopedOfflinePreparation Offline;
		EXPECT_TRUE(Private::FMaterialCompilationLifecycle::Submit(*B, Snapshot.Snapshot->Input));
	}
	Releaser.join();
	EXPECT_GT(MaterialBuildPrivate::GetMaterialProgramCompileStatsForTests().Joins, Joins);
	EXPECT_TRUE(B->GetMaterialCompileDebugInfo().CacheInfo.bSharedCompilation);
	FAssetCompilingManager::Get().FinishAllCompilation();
	EXPECT_EQ(A->GetGameThreadShaderMap()->ShaderMapId, B->GetGameThreadShaderMap()->ShaderMapId);
}

TEST_F(FMaterialAsyncCompileTests, ResidentMapGainsAuthoredTranslationWithoutChangingIdentity)
{
	using namespace Durin;
	auto* Material = MakeObject<DMaterial>("ResidentMapTranslation");
	ASSERT_TRUE(RequestMaterialRecompile(*Material));
	ASSERT_TRUE(WaitForMaterialCompile(*Material));
	const auto Authored = Material->GetGameThreadShaderMap();
	ASSERT_TRUE(Authored->HasAuthoredTranslation());
	auto Cooked = std::make_shared<FMaterialShaderMap>(*Authored);
	Cooked->TranslationData.reset();
	Cooked->SourceMap.reset();
	ASSERT_EQ(FMaterialShaderMap::Register(Cooked), Cooked);
	EXPECT_EQ(FMaterialShaderMap::FindId(Authored->ShaderMapId), Cooked);
	EXPECT_EQ(FMaterialShaderMap::Register(std::make_shared<FMaterialShaderMap>(*Cooked)), Cooked);

	ASSERT_TRUE(RequestMaterialRecompile(*Material));
	ASSERT_TRUE(WaitForMaterialCompile(*Material));
	const auto Recompiled = Material->GetGameThreadShaderMap();
	EXPECT_EQ(Recompiled->ShaderMapId, Cooked->ShaderMapId);
	EXPECT_TRUE(Recompiled->HasAuthoredTranslation());
	EXPECT_EQ(FMaterialShaderMap::FindId(Cooked->ShaderMapId), Recompiled);
	EXPECT_FALSE(Cooked->HasAuthoredTranslation());
}

TEST_F(FMaterialAsyncCompileTests, CollectionBindingFailureRetiresOnlyTheRequestingResource)
{
	using namespace Durin;
	auto* First = MakeObject<DMaterial>("CollectionBindingFirst");
	auto* Second = MakeObject<DMaterialInstanceConstant>("CollectionBindingSecond");
	ASSERT_TRUE(Second->SetParentEditorOnly(First));
	ASSERT_TRUE(RequestMaterialRecompile(*First));
	ASSERT_TRUE(WaitForMaterialCompile(*First));
	ASSERT_TRUE(RequestMaterialRecompile(*Second));
	ASSERT_TRUE(WaitForMaterialCompile(*Second));
	const auto Peer = Second->GetGameThreadShaderMap();
	ASSERT_TRUE(Peer);
	ASSERT_EQ(First->GetGameThreadShaderMap(), Peer);
	auto InvalidMap = std::make_shared<FMaterialShaderMap>(*Peer);
	const auto Missing = FGuid::NewGuid();
	InvalidMap->CompilationOutput.UniformExpressionSet.CollectionLayouts.push_back({.CollectionId = Missing});
	struct FRestore {
		std::shared_ptr<const FMaterialShaderMap> Map;
		~FRestore() { FMaterialShaderMap::Register(Map, true); }
	} Restore{Peer};
	ASSERT_EQ(FMaterialShaderMap::Register(InvalidMap, true), InvalidMap);
	EXPECT_FALSE(RequestMaterialRecompile(*First));
	EXPECT_FALSE(WaitForMaterialCompile(*First));
	EXPECT_EQ(First->GetMaterialCompileStatus().State, EMaterialCompileState::Failed);
	EXPECT_FALSE(First->GetGameThreadShaderMap());
	const auto& Diagnostics = First->GetMaterialCompileDiagnostics();
	ASSERT_FALSE(Diagnostics.empty());
	EXPECT_NE(Diagnostics.back().Message.find(Missing.ToString()), std::string::npos);
	EXPECT_NE(Diagnostics.back().Message.find("live collection is missing"), std::string::npos);
	EXPECT_FALSE(Second->GetGameThreadShaderMap());
	EXPECT_EQ(Second->GetMaterialCompileDebugInfo().CompiledIdentity, Peer->ShaderMapId);
	EXPECT_TRUE(Second->GetMaterialCompileStatus().IsCurrent());
}

TEST_F(FMaterialAsyncCompileTests, PublicationDeadlineLeavesQueuedResultsForTheNextPump)
{
	using namespace Durin;
	auto* A = MakeObject<DMaterial>("BudgetA"); auto* B = MakeObject<DMaterial>("BudgetB");
	A->SetEditCompileMode(EMaterialEditCompileMode::Manual); B->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	FAssetCompilingManager::Get().FinishAllCompilation();
	FMaterialShaderMap::ClearCache();
	ASSERT_TRUE(RequestMaterialRecompile(*A)); ASSERT_TRUE(RequestMaterialRecompile(*B));
	const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
	while (GetMaterialCompilationStatistics().PendingPublicationCount < 2 && std::chrono::steady_clock::now() < Deadline) std::this_thread::yield();
	ASSERT_EQ(GetMaterialCompilationStatistics().PendingPublicationCount, 2u);
	auto& Manager = FShaderCompilingManager::Get();
	Manager.ProcessAsyncTasks({.Deadline = std::chrono::steady_clock::now() - std::chrono::seconds(1)});
	EXPECT_EQ(GetMaterialCompilationStatistics().PendingPublicationCount, 2u);
	Manager.ProcessAsyncTasks({});
	EXPECT_EQ(GetMaterialCompilationStatistics().PendingPublicationCount, 0u);
	FAssetCompilingManager::Get().FinishAllCompilation();
	EXPECT_TRUE(A->GetMaterialCompileStatus().IsCurrent()); EXPECT_TRUE(B->GetMaterialCompileStatus().IsCurrent());
}


TEST_F(FMaterialAsyncCompileTests, SynchronousCacheNotifiesAfterPublicationAndPreservesListenerRequests)
{
	using namespace Durin;
	auto* Material = MakeObject<DMaterial>("SynchronousCacheNotification");
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	FAssetCompilingManager::Get().FinishAllCompilation();
	uint32 Notifications = 0;
	bool bQueueReplacement = true;
	struct FNotificationScope
	{
		FDelegateHandle Handle;
		~FNotificationScope() { FAssetCompilingManager::Get().OnAssetPostCompile().Remove(Handle); }
	} Scope{FAssetCompilingManager::Get().OnAssetPostCompile().AddLambda([&](const FAssetPostCompileData& Data) {
		for (const auto& Asset : Data.Assets)
		{
			if (Asset.Get() != Material) continue;
			++Notifications;
			EXPECT_TRUE(Material->GetMaterialCompileStatus().IsCurrent());
			EXPECT_FALSE(Material->IsCompiling());
			if (std::exchange(bQueueReplacement, false))
			{
				FMaterialShaderMap::ClearCache();
				EXPECT_TRUE(RequestMaterialRecompile(*Material));
			}
		}
	})};
	FMaterialShaderMap::ClearCache();
	ASSERT_TRUE(RequestMaterialRecompile(*Material));
	Material->CacheResourceShadersForRendering(EMaterialShaderPrecompileMode::Synchronous);
	EXPECT_EQ(Notifications, 1u);
	EXPECT_TRUE(Material->IsCompiling());
	EXPECT_EQ(GetMaterialCompilationStatistics().OutstandingConsumerCount, 1u);
	FAssetCompilingManager::Get().FinishAllCompilation();
	EXPECT_EQ(Notifications, 2u);
	EXPECT_FALSE(Material->IsCompiling());
	Material->CacheResourceShadersForRendering(EMaterialShaderPrecompileMode::Synchronous);
	EXPECT_EQ(Notifications, 2u);
}

TEST_F(FMaterialAsyncCompileTests, DistinctTranslationsShareOneProgram)
{
	ASSERT_NO_FATAL_FAILURE(QualifyDistinctTranslationsConvergingToOneProgram());
}

TEST_F(FMaterialAsyncCompileTests, CanceledFlightsCanBeResubmitted)
{
	ASSERT_NO_FATAL_FAILURE(QualifyCanceledFlightResubmission());
}

TEST_F(FMaterialAsyncCompileTests, ReplacingCanceledSharedFlightCompletesItsOtherConsumers)
{
	using namespace Durin;
	auto* First = MakeObject<DMaterial>("ReplacedCanceledFirst");
	auto* Second = MakeObject<DMaterialInstanceConstant>("ReplacedCanceledSecond");
	auto* Third = MakeObject<DMaterialInstanceConstant>("CancelOneConsumer");
	ASSERT_TRUE(Second->SetParentEditorOnly(First));
	ASSERT_TRUE(Third->SetParentEditorOnly(First));
	FAssetCompilingManager::Get().FinishAllCompilation();
	// Exercise joining an active producer after the previously installed map leaves the resident cache.
	FMaterialShaderMap::ClearCache();
	uint64 OldId = 0, ReplacementId = 0;
	{
		const auto WorkerCount = GetTaskSchedulerDiagnostics().WorkerCount;
		FThreadEvent Started, Release;
		std::atomic_uint32_t StartedCount = 0;
		std::atomic_bool TimedOut = false;
		std::vector<Tasks::FTask> Blockers;
		struct FReleaseWorkers
		{
			FThreadEvent& Release;
			std::vector<Tasks::FTask>& Blockers;
			~FReleaseWorkers() { Release.Trigger(); for (const auto& Task : Blockers) Task.Wait(); }
		} ReleaseWorkers{Release, Blockers};
		for (uint32 Index = 0; Index < WorkerCount; ++Index)
			Blockers.push_back(Tasks::FTask(Tasks::Launch("HoldReplacedSharedFlight", [&] {
				// The replacement must stay in flight until we inspect its ID.
				LowLevelTasks::Private::FOversubscriptionAllowedScope FixedCapacity(false);
				if (StartedCount.fetch_add(1) + 1 == WorkerCount) Started.Trigger();
				if (!Release.WaitFor(5.0)) TimedOut = true;
			})));
		ASSERT_TRUE(Started.WaitFor(2.0));
		const auto JoinsBefore = GetMaterialCompilationStatistics().SingleFlightConsumers;
		ASSERT_TRUE(RequestMaterialRecompile(*First));
		ASSERT_TRUE(RequestMaterialRecompile(*Second));
		EXPECT_EQ(GetMaterialCompilationStatistics().SingleFlightConsumers, JoinsBefore + 1);
		EXPECT_EQ(GetMaterialCompilationStatistics().OutstandingConsumerCount, 2u);
		OldId = Durin::FMaterialProxyTestAccess::LocalCompilingShaderMapId(*First);
		ASSERT_NE(OldId, 0u);
		EXPECT_EQ(Durin::FMaterialProxyTestAccess::LocalCompilingShaderMapId(*Second), OldId);
		const auto WorkingMap = FMaterialShaderMap::FindCompilingShaderMap(OldId);
		ASSERT_TRUE(WorkingMap);
		EXPECT_EQ(WorkingMap->GetCompilingId(), OldId);
		EXPECT_EQ(WorkingMap->GetShaderMapId(), First->GetMaterialResource()->BuildShaderMapId());
		FShaderCompilingManager::Get().CancelAllCompilation();
		EXPECT_FALSE(TimedOut.load()) << "Cancellation waited for blocked workers";
		ASSERT_TRUE(RequestMaterialRecompile(*First));
		ReplacementId = Durin::FMaterialProxyTestAccess::LocalCompilingShaderMapId(*First);
		ASSERT_NE(ReplacementId, 0u);
		EXPECT_NE(ReplacementId, OldId);
		ASSERT_TRUE(RequestMaterialRecompile(*Third));
		EXPECT_EQ(Durin::FMaterialProxyTestAccess::LocalCompilingShaderMapId(*Third), ReplacementId);
		FAssetCompilingManager::Get().MarkCompilationAsCanceled(*Third);
		EXPECT_EQ(Durin::FMaterialProxyTestAccess::LocalCompilingShaderMapId(*Third), 0u);
		EXPECT_EQ(Durin::FMaterialProxyTestAccess::LocalCompilingShaderMapId(*First), ReplacementId);
	}
	FAssetCompilingManager::Get().FinishAllCompilation();
	EXPECT_TRUE(First->GetMaterialCompileStatus().IsCurrent());
	EXPECT_EQ(Durin::FMaterialProxyTestAccess::LocalCompilingShaderMapId(*First), 0u);
	EXPECT_EQ(First->GetGameThreadShaderMap()->GetCompilingId(), 0u);
	EXPECT_FALSE(FMaterialShaderMap::FindCompilingShaderMap(OldId));
	EXPECT_FALSE(FMaterialShaderMap::FindCompilingShaderMap(ReplacementId));
	EXPECT_EQ(Third->GetMaterialCompileStatus().State, EMaterialCompileState::Canceled);
	EXPECT_EQ(Second->GetMaterialCompileStatus().State, EMaterialCompileState::Canceled);
	EXPECT_EQ(GetMaterialCompilationStatistics().OutstandingConsumerCount, 0u);
}

TEST_F(FMaterialAsyncCompileTests, InstanceVariantsShareOnlyCompatiblePrograms)
{
	struct FFixtureScope
	{
		std::vector<Durin::DObject*> Objects;
		~FFixtureScope()
		{
			for (auto* Object : Objects) Durin::MarkAsGarbage(Object);
			Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
		}
	} Scope;
	auto* Root = Durin::NewObject<Durin::DMaterial>();
	Scope.Objects.push_back(Root);
	ASSERT_TRUE(Durin::Testing::MakePBRMaterialExpressionsForTest().Apply(*Root));
	Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Root);
	ASSERT_TRUE(Root->GetMaterialCompileStatus().IsCurrent());
	Durin::FMaterialCompilerEnvironment Environment;
	const auto CompilerEnvironmentResult = Durin::BuildDefaultMaterialCompilerEnvironment(Environment);
	ASSERT_TRUE(CompilerEnvironmentResult) << CompilerEnvironmentResult.error();
	auto InputCapture = Durin::SnapshotMaterialCompilerInput(*Root, Environment);
	ASSERT_TRUE(InputCapture);
	auto& Input = InputCapture.Snapshot->Input;

	const auto Before = Durin::GetMaterialCompilationStatistics();
	std::array<Durin::DMaterialInstanceConstant*, 8> Instances{};
	std::vector<Durin::FMaterialShaderMapId> Identities;
	uint32 CompatibleOwners = 0;
	for (size_t Index = 0; Index < Instances.size(); ++Index)
	{
		auto* Instance = Durin::NewObject<Durin::DMaterialInstanceConstant>(
			Durin::GetTransientPackage(), Durin::FName(std::format("VariantFixture{}", Index)));
		Scope.Objects.push_back(Instance);
		Instances[Index] = Instance;
		ASSERT_TRUE(Instance->SetParentEditorOnly(Index == 7 ? Instances[6]
			: static_cast<Durin::DMaterialInterface*>(Root)));
		auto Properties = Root->GetStaticProperties();
		if (Index == 1) Properties.OpacityMaskThreshold = 0.25f;
		if (Index == 2 || Index == 3)
		{
			Properties.BlendMode = Durin::EMaterialBlendMode::Masked;
			Properties.OpacityMaskThreshold = Index == 2 ? 0.25f : 0.75f;
		}
		if (Index == 4) Properties.BlendMode = Durin::EMaterialBlendMode::Translucent;
		if (Index == 5)
		{
			Properties.DepthWritePolicy = Durin::EMaterialDepthWritePolicy::Disabled;
		}
		if (Index != 0 && Index != 7)
			ASSERT_TRUE(Instance->SetPropertyOverrides({true, true, true, true, true, Properties}));
		Input.StaticProperties = Instance->GetStaticProperties();
		const auto Normalized = Durin::PrepareMaterialProgram(Input);
		ASSERT_TRUE(Normalized);
		if (std::ranges::find(Identities, Normalized.Identity) == Identities.end())
			Identities.push_back(Normalized.Identity);
		// Count complete accepted owners only after aggregate finish below.
	}
	ASSERT_TRUE(Instances[7]->SetParentEditorOnly(Instances[2]));
	EXPECT_EQ(Instances[7]->GetStaticProperties().BlendMode, Durin::EMaterialBlendMode::Masked);
	ASSERT_TRUE(Instances[7]->SetParentEditorOnly(Instances[6]));
	const auto BeforeParameterEdit = Instances[0]->GetMaterialResource()->BuildShaderMapId();
	ASSERT_TRUE(BeforeParameterEdit.IsValid());
	EXPECT_EQ(BeforeParameterEdit, Root->GetMaterialResource()->BuildShaderMapId());
	Root->SetRootPosition(25, 35);
	ASSERT_TRUE(Instances[0]->SetScalarParameterValue(Durin::AssetForge::Builtins::MaterialParameters::MetallicName(), 0.7f));
	EXPECT_EQ(BeforeParameterEdit, Instances[0]->GetMaterialResource()->BuildShaderMapId());
	Durin::FAssetCompilingManager::Get().FinishAllCompilation();
	const auto After = Durin::GetMaterialCompilationStatistics();
	for (auto* Instance : Instances)
		if (Instance->GetGameThreadShaderMap()) ++CompatibleOwners;
	auto* Peer = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	Scope.Objects.push_back(Peer);
	ASSERT_TRUE(Peer->SetParentEditorOnly(Root));
	const auto Metallic = Durin::AssetForge::Builtins::MaterialParameters::MetallicName();
	ASSERT_TRUE(Peer->SetScalarParameterValue(Metallic, 0.2f));
	ASSERT_TRUE(Durin::RequestMaterialRecompile(*Peer));
	ASSERT_TRUE(Peer->GetMaterialCompileStatus().IsCurrent());
	ASSERT_TRUE(Instances[0]->GetGameThreadShaderMap());
	EXPECT_EQ(Peer->GetGameThreadShaderMap(), Instances[0]->GetGameThreadShaderMap());
	Durin::FResolvedMaterialParameter Resolved;
	ASSERT_TRUE(Peer->ResolveParameterValueByInfo({.Name = Metallic}, Resolved));
	EXPECT_FLOAT_EQ(Resolved.Value.GetScalar(), 0.2f);
	ASSERT_TRUE(Instances[0]->ResolveParameterValueByInfo({.Name = Metallic}, Resolved));
	EXPECT_FLOAT_EQ(Resolved.Value.GetScalar(), 0.7f);
	EXPECT_EQ(Identities.size(), 4u);
	EXPECT_EQ(CompatibleOwners, 8u);
	EXPECT_GT(After.AcceptedRequests - Before.AcceptedRequests, 0u);
	EXPECT_EQ(After.InFlightCount, 0u);
	EXPECT_EQ(After.OutstandingConsumerCount, 0u);
	EXPECT_EQ(After.PendingPublicationCount, 0u);
}

TEST_F(FMaterialAsyncCompileTests, InstanceOwnersQueueWithoutCapacityRetries)
{
	ASSERT_NO_FATAL_FAILURE(QualifyInstanceCompilationStates());
}

TEST_F(FMaterialAsyncCompileTests, UnchangedReloadKeepsInstalledMapsCurrentForDemandedAndIdleOwners)
{
	using namespace Durin;
	auto* First = MakeObject<DMaterial>("DemandedReload");
	auto* Second = MakeObject<DMaterialInstanceConstant>("IdleReload");
	ASSERT_TRUE(Second->SetParentEditorOnly(First));
	ASSERT_TRUE(Durin::RequestMaterialRecompile(*First));
	ASSERT_TRUE(WaitForMaterialCompile(*First));
	const auto Initial = First->GetGameThreadShaderMap();
	ASSERT_TRUE(Initial);
	ASSERT_TRUE(Durin::RequestMaterialRecompile(*Second));
	ASSERT_TRUE(WaitForMaterialCompile(*Second));
	ASSERT_TRUE(Second->GetGameThreadShaderMap());
	EXPECT_EQ(Second->GetGameThreadShaderMap(), Initial);
	EXPECT_TRUE(Second->GetMaterialCompileDebugInfo().CacheInfo.bRetainedHit);
	const FMaterialRenderProxyRef DemandedProxy = First->GetRenderProxy();
	const auto DemandedGeneration = First->GetMaterialCompileDebugInfo().RequestId;
	const auto IdleGeneration = Second->GetMaterialCompileDebugInfo().RequestId;
	AdvanceShaderReloadGeneration();
	NotifyMaterialShaderReload(EMaterialShaderReloadScope::Changed);
	EXPECT_TRUE(Second->GetMaterialCompileStatus().IsCurrent());
	EXPECT_TRUE(Second->HasValidGameThreadShaderMap());
	FAssetCompilingManager::Get().ProcessAsyncTasks();
	EXPECT_EQ(First->GetMaterialCompileDebugInfo().RequestId, DemandedGeneration);
	EXPECT_EQ(Second->GetMaterialCompileDebugInfo().RequestId, IdleGeneration);
	EXPECT_EQ(First->GetGameThreadShaderMap(), Initial);
	EXPECT_EQ(Second->GetGameThreadShaderMap(), Initial);
	Second->CacheResourceShadersForRendering(EMaterialShaderPrecompileMode::Synchronous);
	EXPECT_EQ(Second->GetMaterialCompileDebugInfo().RequestId, IdleGeneration);
	EXPECT_TRUE(Second->GetMaterialCompileStatus().IsCurrent());
	EXPECT_EQ(Second->GetGameThreadShaderMap(), Initial);
}

TEST_F(FMaterialAsyncCompileTests, ManualEditsDetachOldRequestsAndDoNotLeaveRunningStatus)
{
	using namespace Durin;
	auto* Material = MakeObject<DMaterial>("ManualEditDuringCompilation");
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	ASSERT_TRUE(Material->CompileEdits());
	ASSERT_TRUE(WaitForMaterialCompile(*Material));
	const auto Accepted = Material->GetGameThreadShaderMap();
	ASSERT_TRUE(RequestMaterialRecompile(*Material));
	const auto Submitted = Material->GetMaterialCompileDebugInfo();
	const auto CanceledBefore = GetMaterialCompilationStatistics().CanceledRequests;
	ASSERT_TRUE(EditRoughnessDefault(*Material, 0.1f));
	EXPECT_EQ(GetMaterialCompilationStatistics().CanceledRequests, CanceledBefore);
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().RequestId, Submitted.RequestId);
	EXPECT_TRUE(Material->GetMaterialCompileStatus().HasUnsubmittedEdits());
	EXPECT_FALSE(Material->GetMaterialCompileStatus().HasScheduledEdits());
	EXPECT_FALSE(Material->GetMaterialCompileStatus().IsCurrent());
	EXPECT_TRUE(Material->IsCompilationFinished());
	EXPECT_NE(Material->GetMaterialCompileStatus().State, EMaterialCompileState::Running);
	FAssetCompilingManager::Get().FinishAllCompilation();
	EXPECT_FALSE(Material->GetGameThreadShaderMap());
	EXPECT_TRUE(Material->GetMaterialCompileDiagnostics().empty());

	FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
	EXPECT_FALSE(Material->IsCompiling());
	EXPECT_FALSE(Material->IsComplete());
	EXPECT_TRUE(Material->GetMaterialCompileStatus().HasUnsubmittedEdits());
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().RequestId, Submitted.RequestId);
	ASSERT_TRUE(Material->CompileEdits());
	ASSERT_TRUE(WaitForMaterialCompile(*Material));
	EXPECT_TRUE(Material->GetMaterialCompileStatus().IsCurrent());
}

TEST_F(FMaterialAsyncCompileTests, ManualEditSchedulingDoesNotRemoveFeaturePreparation)
{
	using namespace Durin;
	auto* Material = MakeObject<DMaterial>("IndependentPreparation");
	Material->CacheResourceShadersForRendering(EMaterialShaderPrecompileMode::Synchronous);
	ASSERT_TRUE(Material->HasValidGameThreadShaderMap());
	const auto Request = Material->GetMaterialCompileDebugInfo().RequestId;
	Material->SetEditCompileMode(EMaterialEditCompileMode::Automatic);
	ASSERT_TRUE(EditRoughnessDefault(*Material, 0.139f));
	ASSERT_TRUE(Material->GetMaterialCompileStatus().HasScheduledEdits());
	Material->CacheResourceShadersForRendering(ERHIFeatureLevel::ES3_1);
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	ASSERT_FALSE(Material->GetMaterialCompileStatus().HasScheduledEdits());
	const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
	while (std::chrono::steady_clock::now() < Deadline)
	{
		FAssetCompilingManager::Get().ProcessAsyncTasks();
		if (Material->GetMaterialCompileStatus(ERHIFeatureLevel::ES3_1).State == EMaterialCompileState::Ready) break;
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	EXPECT_EQ(Material->GetMaterialCompileStatus(ERHIFeatureLevel::ES3_1).State, EMaterialCompileState::Ready);
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().RequestId, Request);
	EXPECT_TRUE(Material->GetMaterialCompileStatus().HasUnsubmittedEdits());
}

TEST_F(FMaterialAsyncCompileTests, InstalledFreshnessDoesNotDependOnLatestRequestOutcome)
{
	using namespace Durin;
	auto* Material = MakeObject<DMaterial>("IndependentFreshness");
	Material->CacheResourceShadersForRendering(EMaterialShaderPrecompileMode::Synchronous);
	ASSERT_TRUE(Material->GetMaterialCompileStatus().IsCurrent());
	FMaterialShaderMap::ClearCache();
	ASSERT_TRUE(RequestMaterialRecompile(*Material));
	EXPECT_TRUE(Material->GetMaterialCompileStatus().IsCurrent());
	EXPECT_TRUE(Material->HasValidGameThreadShaderMap());
	EXPECT_FALSE(Material->IsCompilationFinished());
	FAssetCompilingManager::Get().MarkCompilationAsCanceled(*Material);
	EXPECT_TRUE(Material->IsCompilationFinished());
	EXPECT_TRUE(Material->GetMaterialCompileStatus().IsCurrent());
	EXPECT_TRUE(Material->HasValidGameThreadShaderMap());
	FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
}

TEST_F(FMaterialAsyncCompileTests, LatestGenerationReplacesTheAcceptedProgram)
{
	auto* First = MakeObject<Durin::DMaterial>("LatestGeneration");
	ASSERT_TRUE(Durin::RequestMaterialRecompile(*First));
	ASSERT_TRUE(WaitForMaterialCompile(*First));
	const auto InitialProgram = First->GetGameThreadShaderMap();
	ASSERT_TRUE(InitialProgram);
	auto Validation = EditRoughnessDefault(*First, 0.03125f);
	ASSERT_TRUE(Validation);
	EXPECT_FALSE(First->GetGameThreadShaderMap());
	EXPECT_FALSE(First->GetMaterialCompileStatus().IsCurrent());
	ASSERT_TRUE((Validation = EditRoughnessDefault(*First, 0.0625f)));
	EXPECT_FALSE(First->GetGameThreadShaderMap());
	Durin::FMaterialCompilerEnvironment Environment;
	ASSERT_TRUE(Durin::BuildDefaultMaterialCompilerEnvironment(Environment));
	auto Latest = Durin::SnapshotMaterialCompilerInput(*First, std::move(Environment));
	ASSERT_TRUE(Latest);
	const auto Expected = Durin::PrepareMaterialProgram(Latest.Snapshot->Input);
	ASSERT_TRUE(Expected);
	Durin::FAssetCompilingManager::Get().FinishAllCompilation();
	ASSERT_TRUE(First->GetGameThreadShaderMap());
	EXPECT_EQ(First->GetGameThreadShaderMap()->ShaderMapId, Expected.Identity);
	EXPECT_NE(Expected.Identity, InitialProgram->ShaderMapId);
	EXPECT_TRUE(First->GetMaterialCompileStatus().IsCurrent());
}

TEST_F(FMaterialAsyncCompileTests, FailedCompilationRetiresOutputAndCanRecover)
{
	auto* First = MakeObject<Durin::DMaterial>("FailedGeneration");
	ASSERT_TRUE(Durin::RequestMaterialRecompile(*First));
	ASSERT_TRUE(WaitForMaterialCompile(*First));
	const auto InitialProgram = First->GetGameThreadShaderMap();
	ASSERT_TRUE(InitialProgram);
	auto ParameterValidation = Durin::Testing::MakePBRMaterialExpressionsForTest().Apply(*First);

	ASSERT_TRUE(ParameterValidation);
	auto* PendingInstance = MakeObject<Durin::DMaterialInstanceConstant>("PendingParameterEdit");
	ASSERT_TRUE(PendingInstance->SetParentEditorOnly(First));
	EXPECT_FALSE(First->GetGameThreadShaderMap());
	ASSERT_TRUE(PendingInstance->SetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(), Durin::FVector3(0.7, 0.2, 0.4)));
	ASSERT_TRUE(WaitForMaterialCompile(*First));
	ASSERT_TRUE(First->SetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(), Durin::FVector3(0.2, 0.6, 0.8)));
	const auto LastKnownGood = First->GetGameThreadShaderMap();
	Durin::FMaterialStaticProperties FailedProperties =
		First->GetStaticProperties();
	FailedProperties.BlendMode = Durin::EMaterialBlendMode::Translucent;
	FailedProperties.bTwoSided = !FailedProperties.bTwoSided;
	ASSERT_TRUE(First->SetStaticProperties(FailedProperties));
	ASSERT_TRUE((ParameterValidation = First->SetMaterialExpressions({}, {})));
	ASSERT_TRUE(Durin::Testing::FailMaterialCompilation(*First));
	EXPECT_FALSE(First->GetGameThreadShaderMap());
	EXPECT_EQ(First->GetMaterialCompileStatus().State, Durin::EMaterialCompileState::Failed);
	EXPECT_FALSE(First->GetMaterialCompileStatus().IsCurrent());
	EXPECT_FALSE(First->GetMaterialCompileDiagnostics().empty());
	ExpectColorNear(GetMaterialBinding(Durin::Testing::CaptureMaterialRenderData(*First)).BaseColor,
		GetMaterialBinding(Durin::GetErrorMaterialRenderData()).BaseColor);

	// Recovery replaces the error terminal, including after stale results were rejected.
	ASSERT_TRUE(Durin::RequestMaterialRecompile(*First));
	EXPECT_TRUE(First->GetMaterialCompileDiagnostics().empty());
	ASSERT_TRUE(WaitForMaterialCompile(*First));
	EXPECT_TRUE(First->GetGameThreadShaderMap());
	EXPECT_TRUE(First->GetMaterialCompileStatus().IsCurrent());
}

TEST_F(FMaterialAsyncCompileTests, PendingSchemaReplacementUsesFallbackUntilCompletion)
{
	// Pending replacements retain deleted declarations; failed owners retire them.
	auto* Root = MakeObject<Durin::DMaterial>("RetainedDeclarationRoot");
	ASSERT_TRUE(Durin::Testing::MakePBRMaterialExpressionsForTest().Apply(*Root));
	ASSERT_TRUE(WaitForMaterialCompile(*Root));
	ASSERT_NE(Root, nullptr);
	ASSERT_NE(Root->GetGameThreadShaderMap(), nullptr);
	auto* Instance = MakeObject<Durin::DMaterialInstanceConstant>("RetainedDeclarationInstance");
	ASSERT_TRUE(Instance->SetParentEditorOnly(Root));
	ASSERT_TRUE(WaitForMaterialCompile(*Instance));
	ASSERT_TRUE(Root->SetScalarParameterValue(Durin::AssetForge::Builtins::MaterialParameters::MetallicName(), 0.65f));
	ASSERT_TRUE(Instance->SetScalarParameterValue(Durin::AssetForge::Builtins::MaterialParameters::MetallicName(), 0.9f));
	Durin::FMaterialParameterDefinition Definition;
	Definition.Id = Durin::FGuid::NewGuid();
	Definition.Name = "IndependentAmount";
	Durin::Testing::FTestMaterialExpressionGraph Graph;
	const std::array Definitions{Definition};
	auto& Node = Graph.Add(Durin::MIR::FInstruction{Durin::MIR::FParameter{Durin::MIR::EParameter::Parameter, {}}}, Durin::EMaterialProgramValueType::Float,
		{}, Definition.Id, {}, Definitions);
	Graph.Outputs.Get(EMaterialProperty::MP_Roughness) = {&Node};
	Durin::FThreadEvent Started, Release;
	std::atomic<uint32> StartedCount = 0;
	std::vector<Durin::Tasks::FTask> Blockers;
	const auto WorkerCount = Durin::GetTaskSchedulerDiagnostics().WorkerCount;
	struct FReleaseWorkers
	{
		Durin::FThreadEvent& Release;
		std::vector<Durin::Tasks::FTask>& Tasks;
		~FReleaseWorkers() { Release.Trigger(); for (const auto& Task : Tasks) Task.Wait(); }
	};
	{
		FReleaseWorkers ReleaseWorkers{Release, Blockers};
		for (uint32 Index = 0; Index < WorkerCount; ++Index)
			Blockers.push_back(Durin::Tasks::FTask(Durin::Tasks::Launch("HoldRetainedSchemaCompile", [&] {
				if (StartedCount.fetch_add(1) + 1 == WorkerCount) Started.Trigger();
				Release.WaitFor(10.0);
			})));
		ASSERT_TRUE(Started.WaitFor(2.0));
		ASSERT_TRUE(Graph.Apply(*Root));
		EXPECT_FALSE(Root->GetGameThreadShaderMap());
		EXPECT_FALSE(Instance->GetGameThreadShaderMap());
		ASSERT_TRUE(Durin::Testing::FailMaterialCompilation(*Root));
	}
	EXPECT_FALSE(Root->GetGameThreadShaderMap());
	ExpectColorNear(GetMaterialBinding(Durin::Testing::CaptureMaterialRenderData(*Root)).BaseColor,
		GetMaterialBinding(Durin::GetErrorMaterialRenderData()).BaseColor);
	// The child request succeeds while its render resource follows the failed root.
	ASSERT_TRUE(WaitForMaterialCompile(*Instance));
	EXPECT_FALSE(Instance->GetGameThreadShaderMap());
	ASSERT_TRUE(Durin::RequestMaterialRecompile(*Root));
	ASSERT_TRUE(WaitForMaterialCompile(*Root));
	EXPECT_EQ(Root->GetGameThreadShaderMap()->ShaderMapId,
		Instance->GetGameThreadShaderMap()->ShaderMapId);
}

TEST_F(FMaterialAsyncCompileTests, DetachedFanoutRetiresCanceledAndFailedConsumers)
{
	ASSERT_NO_FATAL_FAILURE(Durin::Testing::CheckDetachedMaterialResultFanout(false));
}

TEST_F(FMaterialAsyncCompileTests, EditSchedulingHonorsManualAndAutomaticModes)
{
	ASSERT_NO_FATAL_FAILURE(QualifyEditScheduling());
}

TEST_F(FMaterialAsyncCompileTests, EditingSessionAppliesOnlyAcceptedResults)
{
	ASSERT_NO_FATAL_FAILURE(QualifyMaterialEditingSessionAsync());
}

TEST_F(FMaterialAsyncCompileTests, FunctionEditsInvalidateOwnersAndRejectStaleResults)
{
	ASSERT_NO_FATAL_FAILURE(QualifyMaterialFunctionCompilationAsync());
}


namespace
{
auto QualifyInstanceCompilationStates() -> void
{
	struct FFixtureScope
	{
		std::vector<Durin::DObject*> Objects;
		~FFixtureScope()
		{
			for (auto* Object : Objects) Durin::MarkAsGarbage(Object);
			Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
			Durin::FAssetCompilingManager::Get().FinishAllCompilation();
		}
	} Scope;
	auto* Root = Durin::NewObject<Durin::DMaterial>();
	Scope.Objects.push_back(Root);
	ASSERT_TRUE(Durin::Testing::MakePBRMaterialExpressionsForTest().Apply(*Root));
	ASSERT_TRUE(WaitForMaterialCompile(*Root));
	auto* Child = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	auto* Grandchild = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	Scope.Objects.push_back(Child);
	Scope.Objects.push_back(Grandchild);
	ASSERT_TRUE(Child->SetParentEditorOnly(Root));
	ASSERT_TRUE(Grandchild->SetParentEditorOnly(Child));
	Durin::FAssetCompilingManager::Get().FinishCompilationForObject(*Grandchild);
	ASSERT_TRUE(Grandchild->GetMaterialCompileStatus().IsCurrent());
	EXPECT_EQ(Grandchild->GetMaterialCompileDebugInfo().CompiledIdentity,
		Root->GetMaterialCompileDebugInfo().CompiledIdentity);
	EXPECT_TRUE(Grandchild->GetMaterialCompileDebugInfo().CacheInfo.bRetainedHit);
	Durin::FMaterialPropertyOverrides Overrides;
	Overrides.bOverrideBlendMode = true;
	Overrides.Values.BlendMode = Durin::EMaterialBlendMode::Masked;
	ASSERT_TRUE(Child->SetPropertyOverrides(Overrides));
	ASSERT_TRUE(WaitForMaterialCompile(*Grandchild));
	ASSERT_TRUE(WaitForMaterialCompile(*Child));
	EXPECT_EQ(Child->GetMaterialCompileDebugInfo().CompiledIdentity,
		Grandchild->GetMaterialCompileDebugInfo().CompiledIdentity);
	EXPECT_NE(Child->GetMaterialCompileDebugInfo().CompiledIdentity,
		Root->GetMaterialCompileDebugInfo().CompiledIdentity);
	// An inactive root cutoff remains active in a masked descendant.
	const auto FirstMaskedIdentity = Child->GetMaterialCompileDebugInfo().CompiledIdentity;
	auto Properties = Root->GetStaticProperties();
	Properties.OpacityMaskThreshold = 0.75f;
	ASSERT_TRUE(Root->SetStaticProperties(Properties));
	ASSERT_TRUE(WaitForMaterialCompile(*Grandchild));
	EXPECT_NE(Grandchild->GetMaterialCompileDebugInfo().CompiledIdentity, FirstMaskedIdentity);
	const auto BeforeDynamic = Durin::GetMaterialCompilationStatistics().AcceptedRequests;
	ASSERT_TRUE(Child->SetScalarParameterValue(Durin::AssetForge::Builtins::MaterialParameters::MetallicName(), 0.42f));
	Overrides.bOverrideDepthWritePolicy = true;
	Overrides.Values.DepthWritePolicy = Durin::EMaterialDepthWritePolicy::Disabled;
	ASSERT_TRUE(Child->SetPropertyOverrides(Overrides));
	EXPECT_EQ(Durin::GetMaterialCompilationStatistics().AcceptedRequests, BeforeDynamic);
	const auto ChainRevision = Grandchild->GetMaterialCompileDebugInfo().AuthoredRevision;
	ASSERT_TRUE(Grandchild->SetParentEditorOnly(Root));
	ASSERT_TRUE(WaitForMaterialCompile(*Grandchild));
	EXPECT_GT(Grandchild->GetMaterialCompileDebugInfo().AuthoredRevision, ChainRevision);
	EXPECT_EQ(Grandchild->GetMaterialCompileDebugInfo().CompiledIdentity,
		Root->GetMaterialCompileDebugInfo().CompiledIdentity);
	ASSERT_TRUE(Grandchild->SetParentEditorOnly(nullptr));
	EXPECT_EQ(Grandchild->GetMaterialCompileStatus().State, Durin::EMaterialCompileState::Failed);
	EXPECT_FALSE(Grandchild->GetMaterialCompileDiagnostics().empty());
	// Start cold so the fanout exercises pending consumers and cancellation.
	Durin::FAssetCompilingManager::Get().FinishAllCompilation();
	Durin::FMaterialShaderMap::ClearCache();
	// Keep the producer active while all 264 consumers subscribe.
	auto ReleaseJobs = std::make_shared<Durin::FThreadEvent>();
	struct FResumeJobs
	{
		std::shared_ptr<Durin::FThreadEvent> Event;
		~FResumeJobs() { Event->Trigger(); Durin::MaterialBuildPrivate::SetMaterialJobSubmitHookForTests({}); }
	} ResumeJobs{ReleaseJobs};
	Durin::MaterialBuildPrivate::SetMaterialJobSubmitHookForTests([ReleaseJobs](std::string_view) {
		EXPECT_TRUE(ReleaseJobs->WaitFor(30));
	});
	std::vector<Durin::DMaterialInstance*> Fanout;
	for (uint32 Index = 0; Index < 264; ++Index)
	{
		auto* Instance = Durin::NewObject<Durin::DMaterialInstanceConstant>(Durin::GetTransientPackage(),
			Durin::FName(std::format("InstanceFanout{}", Index)));
		Scope.Objects.push_back(Instance);
		Fanout.push_back(Instance);
		ASSERT_TRUE(Instance->SetParentEditorOnly(Root));
	}
	EXPECT_EQ(Fanout.back()->GetMaterialCompileStatus().State, Durin::EMaterialCompileState::Running);
	Durin::FAssetCompilingManager::Get().MarkCompilationAsCanceled(*Fanout.back());
	EXPECT_EQ(Fanout.back()->GetMaterialCompileStatus().State, Durin::EMaterialCompileState::Canceled);
	ReleaseJobs->Trigger();
	Durin::FAssetCompilingManager::Get().FinishAllCompilation();
	for (size_t Index = 0; Index + 1 < Fanout.size(); ++Index)
	{
		EXPECT_TRUE(Fanout[Index]->GetMaterialCompileStatus().IsCurrent());
		EXPECT_EQ(Fanout[Index]->GetMaterialCompileDebugInfo().CompiledIdentity,
			Root->GetMaterialCompileDebugInfo().CompiledIdentity);
	}
	EXPECT_EQ(Durin::GetMaterialCompilationStatistics().OutstandingConsumerCount, 0u);
}


}

auto QualifyMaterialFunctionCompilationAsync() -> void
{
	using namespace Durin;
	struct FFixture
	{
		std::vector<DObject*> Objects;
		~FFixture()
		{
			for (auto* Object : Objects) MarkAsGarbage(Object);
			CollectGarbage(Durin::EObjectFlags::Standalone);
		}
	} Fixture;
	struct FHoldWorkers
	{
		FThreadEvent Started, Release;
		std::atomic<uint32> StartedCount = 0;
		std::vector<Tasks::FTask> Tasks;
		auto Hold() -> bool
		{
			const auto Count = GetTaskSchedulerDiagnostics().WorkerCount;
			for (uint32 Index = 0; Index < Count; ++Index)
				Tasks.push_back(Durin::Tasks::FTask(Durin::Tasks::Launch("HoldFunctionCompile", [this, Count] {
					if (StartedCount.fetch_add(1) + 1 == Count) Started.Trigger();
					Release.WaitFor(10.0);
				})));
			return Started.WaitFor(2.0);
		}
		~FHoldWorkers() { Release.Trigger(); for (const auto& Task : Tasks) Task.Wait(); }
	};
	auto* Leaf = NewObject<DMaterialFunction>();
	auto* Wrapper = NewObject<DMaterialFunction>();
	auto* First = NewObject<DMaterial>();
	auto* Second = NewObject<DMaterial>();
	Fixture.Objects = {First, Second, Wrapper, Leaf};
	const auto LeafOutput = Leaf->GetFunctionSignature().Outputs[0];
	std::vector<TStrongObjectPtr<DMaterialExpression>> Body;
	for (const auto& Expression : Wrapper->GetExpressionCollection().Expressions)
		Body.emplace_back(DuplicateObject(Expression.Get(), Durin::GetTransientPackage(), NAME_None).value());
	const FGuid NestedCall{71, 2, 3, 1};
	TStrongObjectPtr<DMaterialExpressionFunctionCall> Nested(NewObject<DMaterialExpressionFunctionCall>());
	Nested->Id = NestedCall; Nested->Function = Leaf; Nested->FunctionOutputs = {{LeafOutput.Id, LeafOutput.Type}};
	for (const auto& Expression : Body)
		if (auto* Terminal = Cast<DMaterialExpressionFunctionOutput>(Expression.Get()))
			Terminal->Source = {Nested.Get(), 0, LeafOutput.Id};
	std::vector<DMaterialExpression*> BodyValues;
	for (const auto& Expression : Body) BodyValues.push_back(Expression.Get());
	BodyValues.push_back(Nested.Get());
	ASSERT_TRUE(Wrapper->SetFunctionExpressions(Durin::Testing::WithFunctionPorts(Wrapper->GetFunctionSignature(), BodyValues)));
	const auto Output = Wrapper->GetFunctionSignature().Outputs[0];
	for (auto* Material : {First, Second})
	{
		Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
		const FGuid Call{71, 2, 3, Material == First ? 2u : 3u};
		TStrongObjectPtr<DMaterialExpressionFunctionCall> Expression(NewObject<DMaterialExpressionFunctionCall>());
		Expression->Id = Call; Expression->Function = Wrapper; Expression->FunctionOutputs = {{Output.Id, Output.Type}};
		const std::array<DMaterialExpression*, 1> Expressions{Expression.Get()};
		FMaterialRootInputs Outputs;
		Outputs.Attributes = {Expression.Get(), 0, Output.Id}; Outputs.bUseMaterialAttributes = true;
		ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
	}
	{
		FHoldWorkers Hold;
		ASSERT_TRUE(Hold.Hold());
		ASSERT_TRUE(RequestMaterialRecompile(*First));
		ASSERT_TRUE(RequestMaterialRecompile(*Second));
		EXPECT_EQ(Second->GetMaterialCompileStatus().State, EMaterialCompileState::Running);
		FAssetCompilingManager::Get().MarkCompilationAsCanceled(*First);
		EXPECT_EQ(First->GetMaterialCompileStatus().State, EMaterialCompileState::Canceled);
	}
	ASSERT_TRUE(WaitForMaterialCompile(*Second));
	EXPECT_FALSE(Second->GetMaterialCompileDebugInfo().CacheInfo.bSharedCompilation);
	EXPECT_EQ(First->GetMaterialCompileStatus().State, EMaterialCompileState::Canceled);
	ASSERT_TRUE(First->CompileEdits());
	ASSERT_TRUE(WaitForMaterialCompile(*First));
	const auto Accepted = First->GetGameThreadShaderMap();
	const auto SecondAccepted = Second->GetGameThreadShaderMap();
	ASSERT_TRUE(Accepted);
	ASSERT_TRUE(SecondAccepted);
	EXPECT_NE(Accepted->ShaderMapId, SecondAccepted->ShaderMapId);
	auto LeafSignature = Leaf->GetFunctionSignature();
	const auto ApplyLeafSignature = [&] {
		std::vector<DMaterialExpression*> Expressions;
		for (const auto& Expression : Leaf->GetExpressionCollection().Expressions) Expressions.push_back(Expression.Get());
		return Leaf->SetFunctionExpressions(Durin::Testing::WithFunctionPorts(LeafSignature, Expressions));
	};
	{
		FHoldWorkers Hold;
		ASSERT_TRUE(Hold.Hold());
		LeafSignature.Inputs[0].Default.Surface.Get(EMaterialProperty::MP_Roughness).Literal.X = 0.381f;
		ASSERT_TRUE(ApplyLeafSignature());
		ASSERT_TRUE(First->CompileEdits());
		ASSERT_TRUE(Second->CompileEdits());
		LeafSignature.Inputs[0].Default.Surface.Get(EMaterialProperty::MP_Roughness).Literal.X = 0.482f;
		ASSERT_TRUE(ApplyLeafSignature());
		EXPECT_FALSE(First->GetGameThreadShaderMap());
	}
	FAssetCompilingManager::Get().FinishAllCompilation();
	for (auto* Material : {First, Second})
	{
		EXPECT_TRUE(Material->GetMaterialCompileStatus().HasUnsubmittedEdits());
		EXPECT_FALSE(Material->GetGameThreadShaderMap());
		ASSERT_TRUE(Material->CompileEdits());
		ASSERT_TRUE(WaitForMaterialCompile(*Material));
		EXPECT_NE(Material->GetGameThreadShaderMap()->ShaderMapId, Accepted->ShaderMapId);
	}
	EXPECT_NE(First->GetGameThreadShaderMap()->ShaderMapId, Second->GetGameThreadShaderMap()->ShaderMapId);
}

TEST(FMaterialCompileLifecycleTests,
	AcceptedProgramStatisticsAndLoadedFamilyQueryAreDetachedAndSideEffectFree)
{
	using namespace Durin;
	InitializeDObjectSystem();
	FModuleManager::Get().LoadModule("RenderCore");
	auto* AbsentOwner = NewObject<DMaterialInstanceConstant>();
	EXPECT_EQ(GetMaterialProgramStatistics(*AbsentOwner).State,
		EMaterialProgramStatisticsState::Absent);
	auto* Root = NewObject<DMaterial>();
	ASSERT_TRUE(Testing::MakePBRMaterialExpressionsForTest().Apply(*Root));
	ASSERT_TRUE(WaitForMaterialCompile(*Root));
	ASSERT_TRUE(Root->GetGameThreadShaderMap());
	const auto Program = Root->GetGameThreadShaderMap();
	const uint64 CompileGeneration = Root->GetMaterialCompileDebugInfo().RequestId;
	const FMaterialProgramStatistics Current = GetMaterialProgramStatistics(*Root);
	EXPECT_EQ(Current.State, EMaterialProgramStatisticsState::Current);
	EXPECT_EQ(Current.ProgramIdentity, Program->ShaderMapId);
	EXPECT_EQ(Current.NormalizedIRNodeCount, Program->TranslationData->IR.Nodes.size());
	EXPECT_EQ(Current.ActiveParameterCount, Program->CompilationOutput.UniformExpressionSet.ActiveParameters.size());
	EXPECT_EQ(Current.UniformPayloadBytes, Program->CompilationOutput.UniformExpressionSet.Layout.UniformPayloadSize);
	EXPECT_EQ(Current.CompiledShaderCount, Program->CompiledShaders.size());
	EXPECT_EQ(Current.DependencyCount, Program->Dependencies.size());
	uint64 ExpectedCodeBytes = 0;
	for (const auto& Shader : Program->CompiledShaders)
		ExpectedCodeBytes += !Shader.Code.IsEmpty() ? Shader.Code.size() : 0;
	EXPECT_EQ(Current.CompiledCodeBytes, ExpectedCodeBytes);
	EXPECT_FALSE(Current.bSizeOverflow);

	auto* Same = NewObject<DMaterialInstanceConstant>();
	ASSERT_TRUE(Same->SetParentEditorOnly(Root));
	auto* Variant = NewObject<DMaterialInstanceConstant>();
	ASSERT_TRUE(Variant->SetParentEditorOnly(Root));
	FMaterialPropertyOverrides Overrides;
	Overrides.bOverrideBlendMode = true;
	Overrides.Values.BlendMode = EMaterialBlendMode::Masked;
	ASSERT_TRUE(Variant->SetPropertyOverrides(Overrides));
	ASSERT_TRUE(WaitForMaterialCompile(*Same));
	ASSERT_TRUE(WaitForMaterialCompile(*Variant));
	auto* Dynamic = DMaterialInstanceDynamic::Create(Root, nullptr, "StatisticsDynamic");
	ASSERT_TRUE(Dynamic);
	EXPECT_EQ(GetMaterialProgramStatistics(*Dynamic).State,
		EMaterialProgramStatisticsState::Current);
	const FLoadedMaterialFamilyStatistics Family =
		GetLoadedMaterialFamilyStatistics(*Same);
	EXPECT_EQ(Family.LoadedOwnerCount, 3u);
	EXPECT_EQ(Family.AcceptedOwnerCount, 3u);
	EXPECT_EQ(Family.DistinctProgramCount, 2u);
	EXPECT_EQ(Family.DistinctStaticConfigurationCount, 2u);
	EXPECT_EQ(Family.PendingOwnerCount, 0u);
	EXPECT_EQ(Family.FailedOwnerCount, 0u);
	EXPECT_EQ(Root->GetMaterialCompileDebugInfo().RequestId, CompileGeneration);

	Root->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	ASSERT_TRUE(EditRoughnessDefault(*Root, 0.03125f));
	const FMaterialProgramStatistics Stale = GetMaterialProgramStatistics(*Root);
	EXPECT_EQ(Stale.State, EMaterialProgramStatisticsState::Absent);
	EXPECT_FALSE(Stale.ProgramIdentity.IsValid());
	EXPECT_TRUE(Root->GetMaterialCompileStatus().HasUnsubmittedEdits());

	MarkAsGarbage(Dynamic);
	MarkAsGarbage(Variant);
	MarkAsGarbage(Same);
	MarkAsGarbage(Root);
	MarkAsGarbage(AbsentOwner);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST_F(FMaterialAsyncCompileTests, ShutdownDrainsAcceptedMaterialWithoutCountingItsStagesTwice)
{
	using namespace Durin;
	auto& Compiler = FShaderCompilingManager::Get();
	auto* Material = MakeObject<DMaterial>("ShutdownMaterial");
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	FThreadEvent Started, Release;
	std::atomic_uint32_t Entered = 0;
	std::vector<Tasks::FTask> Blockers;
	struct FResume {
		FThreadEvent& Release;
		std::vector<Tasks::FTask>& Blockers;
		~FResume() {
			Release.Trigger();
			for (const auto& Task : Blockers) Task.Wait();
			FShaderCompilingManager::Get().Start();
		}
	} Resume{Release, Blockers};
	const auto Workers = GetTaskSchedulerDiagnostics().WorkerCount;
	for (uint32 Index = 0; Index < Workers; ++Index)
		Blockers.push_back(Tasks::Launch("HoldAcceptedMaterialTranslation", [&] {
			if (Entered.fetch_add(1) + 1 == Workers) Started.Trigger();
			Release.WaitFor(10);
		}));
	ASSERT_TRUE(Started.WaitFor(5));
	ASSERT_TRUE(RequestMaterialRecompile(*Material));
	EXPECT_EQ(Compiler.GetNumRemainingAssets(), 1u);
	Release.Trigger();
	Compiler.Shutdown();
	EXPECT_EQ(Material->GetMaterialCompileStatus().State, EMaterialCompileState::Ready);
	EXPECT_EQ(Compiler.GetNumRemainingAssets(), 0u);
}

TEST_F(FMaterialAsyncCompileTests, ShaderCompilerRegistersOnceAndStopsBothRequestEntries)
{
	using namespace Durin;
	InitializeDObjectSystem();
	auto& Aggregate = FAssetCompilingManager::Get();
	struct FResume { ~FResume() { FShaderCompilingManager::Get().Start(); } } Resume;
	const auto Diagnostics = Aggregate.GetDiagnostics();
	EXPECT_EQ(std::ranges::count_if(Diagnostics.Compilers, [](const auto& Item) { return Item.CompilerName == FName("Durin.Shader"); }), 1);
	EXPECT_EQ(std::ranges::count_if(Diagnostics.Compilers, [](const auto& Item) { return Item.CompilerName == FName("Durin.Material"); }), 0);
	auto& Compiler = FShaderCompilingManager::Get();
	EXPECT_TRUE(IsMaterialCompilationAcceptingRequests());
	Compiler.Shutdown();
	EXPECT_FALSE(IsMaterialCompilationAcceptingRequests());
	uint32 ShaderCalls = 0;
	auto Shader = Compiler.PrepareJobs("/Closed", {}, {}, [&](auto Output) { EXPECT_EQ(Output.Status, EShaderBuildStatus::Canceled); ++ShaderCalls; });
	EXPECT_EQ(ShaderCalls, 0u);
	Compiler.SubmitJobs(Shader);
	EXPECT_EQ(Shader.Wait(), EShaderBuildWaitResult::Completed);
	EXPECT_EQ(ShaderCalls, 1u);
	auto Material = FShaderCompilingManager::Get().CompileMaterial(std::make_shared<const MIR::FCompilerInput>(), {},
		[](auto) { ADD_FAILURE() << "Rejected material must not complete."; });
	ASSERT_FALSE(Material);
	EXPECT_EQ(Material.error(), "Shader compilation manager is stopped.");
	auto* Asset = MakeObject<DMaterial>("RejectedResource");
	EXPECT_FALSE(RequestMaterialRecompile(*Asset));
	EXPECT_EQ(Asset->GetMaterialCompileStatus().State, EMaterialCompileState::Failed);
	EXPECT_FALSE(HasPendingMaterialCompilation(*Asset));
	const auto& Errors = Asset->GetMaterialCompileDiagnostics();
	ASSERT_EQ(Errors.size(), 1u);
	EXPECT_EQ(Errors.front().Message, Material.error());
	EXPECT_TRUE(Compiler.Start());
	EXPECT_TRUE(IsMaterialCompilationAcceptingRequests());
}

TEST_F(FMaterialAsyncCompileTests, FeatureLevelResourcesSelectBranchesWithoutReplacingTheDefaultProgram)
{
	using namespace Durin;
	auto* Material = MakeObject<DMaterial>("FeatureResourceOwner");
	auto* Low = MakeObject<DMaterialExpressionScalarParameter>("FeatureLowValue");
	auto* High = MakeObject<DMaterialExpressionScalarParameter>("FeatureHighValue");
	auto* Select = MakeObject<DMaterialExpressionFeatureLevelSwitch>("FeatureResourceSwitch");
	Low->Id = FGuid::NewGuid(); Low->Metadata = {.Id = FGuid::NewGuid(), .Name = "LowTierValue"}; Low->DefaultValue = 0.25f;
	High->Id = FGuid::NewGuid(); High->Metadata = {.Id = FGuid::NewGuid(), .Name = "HighTierValue"}; High->DefaultValue = 0.5f;
	Select->Id = FGuid::NewGuid();
	Select->DefaultValue.Connection = {Low};
	Select->SM5 = {High};
	Select->SM6 = {High};
	FMaterialRootInputs Outputs; Outputs.Get(EMaterialProperty::MP_Roughness) = {Select};
	const std::array<DMaterialExpression*, 3> Expressions{Low, High, Select};
	ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
	FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
	const auto Default = Material->GetGameThreadShaderMap();
	ASSERT_TRUE(Default);
	ASSERT_EQ(Default->CompilationOutput.FeatureLevel, ERHIFeatureLevel::SM5);
	EXPECT_EQ(Durin::Testing::CaptureMaterialTestState(*Material, ERHIFeatureLevel::ES3_1).ShaderMap, nullptr);
	Material->CacheResourceShadersForRendering(ERHIFeatureLevel::ES3_1);
	FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
	const auto Resource = Durin::Testing::CaptureMaterialTestState(*Material, ERHIFeatureLevel::ES3_1);
	ASSERT_TRUE(Resource.HasValidGameThreadShaderMap()) << FormatMaterialProgramDiagnostics(Material->GetMaterialCompileDiagnostics(ERHIFeatureLevel::ES3_1));
	EXPECT_EQ(Resource.ShaderMap->CompilationOutput.FeatureLevel, ERHIFeatureLevel::ES3_1);
	EXPECT_EQ(Material->GetGameThreadShaderMap(), Default);
	EXPECT_NE(Resource.ShaderMap->ShaderMapId, Default->ShaderMapId);
	ASSERT_EQ(Resource.Parameters.size(), 1u);
	EXPECT_EQ(Resource.Parameters.front().Id, Low->Metadata.Name.ToString());
	EXPECT_FLOAT_EQ(Resource.Parameters.front().Value.GetScalar(), 0.25f);
	auto* Dynamic = DMaterialInstanceDynamic::Create(Material);
	ASSERT_NE(Dynamic, nullptr);
	ASSERT_TRUE(Dynamic->SetScalarParameterValue("LowTierValue", 0.75f));
	const auto DynamicLow = Durin::Testing::CaptureMaterialTestState(*Dynamic, ERHIFeatureLevel::ES3_1);
	ASSERT_EQ(DynamicLow.Parameters.size(), 1u);
	EXPECT_EQ(DynamicLow.ShaderMap, Resource.ShaderMap);
	EXPECT_FLOAT_EQ(DynamicLow.Parameters.front().Value.GetScalar(), 0.75f);
	EXPECT_EQ(Durin::Testing::CaptureMaterialTestState(*Dynamic, ERHIFeatureLevel::SM5).ShaderMap, Default);
	Material->CacheResourceShadersForRendering(ERHIFeatureLevel::SM6, EMaterialShaderPrecompileMode::Synchronous);
	EXPECT_EQ(Material->GetMaterialCompileStatus(ERHIFeatureLevel::SM6).State, EMaterialCompileState::Failed);
	const auto UnsupportedTier = Material->GetMaterialCompileDiagnostics(ERHIFeatureLevel::SM6);
	ASSERT_EQ(UnsupportedTier.size(), 1u);
	EXPECT_EQ(UnsupportedTier.front().Message, "Material feature level exceeds RHI capability.");
	EXPECT_TRUE(Dynamic->GetMaterialCompileDiagnostics(ERHIFeatureLevel::SM6).empty());
	const auto* FailedResource = Dynamic->GetMaterialResource(ERHIFeatureLevel::SM6);
	ASSERT_TRUE(FailedResource);
	EXPECT_EQ(FailedResource->GetCompileStatus().State, EMaterialCompileState::Failed);
	EXPECT_EQ(FailedResource->Diagnostics.data(), UnsupportedTier.data());
	EXPECT_TRUE(Material->GetMaterialCompileDiagnostics(ERHIFeatureLevel::ES3_1).empty());
	EXPECT_TRUE(Material->GetMaterialCompileDiagnostics().empty());
	MarkAsGarbage(Dynamic);
	Material->CacheResourceShadersForRendering(ERHIFeatureLevel::ES3_1, EMaterialShaderPrecompileMode::Synchronous);
	EXPECT_EQ(Durin::Testing::CaptureMaterialTestState(*Material, ERHIFeatureLevel::ES3_1).ShaderMap, Resource.ShaderMap);

	// Defaults are evaluated for each resource layout. Structural edits invalidate every prepared
	// configuration, even configurations that have never created a proxy.
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	ASSERT_TRUE(Material->SetScalarParameterValue("LowTierValue", 0.625f));
	const auto* LowResource = Material->GetMaterialResource(ERHIFeatureLevel::ES3_1);
	ASSERT_NE(LowResource, nullptr);
	ASSERT_TRUE(LowResource->GetGameThreadShaderMap());
	ASSERT_EQ(Material->GetMaterialRenderParameters(ERHIFeatureLevel::ES3_1).GetParameterCount(), 1u);
	EXPECT_FLOAT_EQ(Material->GetMaterialRenderParameters(ERHIFeatureLevel::ES3_1).GetFields().front().Value.GetScalar(), 0.625f);
	Outputs.Get(EMaterialProperty::MP_Roughness) = {High};
	const std::array<DMaterialExpression*, 1> RemainingExpressions{High};
	ASSERT_TRUE(Material->SetMaterialExpressions(RemainingExpressions, Outputs));
	EXPECT_FALSE(Material->GetGameThreadShaderMap(ERHIFeatureLevel::ES3_1));
	EXPECT_TRUE(Material->GetMaterialRenderParameters(ERHIFeatureLevel::ES3_1).GetParameterCount() == 0);

}

TEST_F(FMaterialAsyncCompileTests, FeatureLevelPreparationRejectsStaleAuthoredResultsAndPreservesTheDefaultResource)
{
	using namespace Durin;
	auto* Material = MakeObject<DMaterial>("StaleFeatureResourceOwner");
	FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
	Material->CacheResourceShadersForRendering(ERHIFeatureLevel::ES3_1);
	ASSERT_TRUE(EditRoughnessDefault(*Material, 0.03125f));
	FAssetCompilingManager::Get().FinishAllCompilation();
	const auto Selected = Durin::Testing::CaptureMaterialTestState(*Material, ERHIFeatureLevel::ES3_1);
	ASSERT_TRUE(Selected.HasValidGameThreadShaderMap()) << FormatMaterialProgramDiagnostics(Material->GetMaterialCompileDiagnostics(ERHIFeatureLevel::ES3_1));
	FMaterialCompilerEnvironment Environment;
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Environment));
	Environment.FeatureLevel = ERHIFeatureLevel::ES3_1;
	auto Snapshot = SnapshotMaterialCompilerInput(*Material, std::move(Environment));
	ASSERT_TRUE(Snapshot);
	const auto Expected = PrepareMaterialProgram(Snapshot.Snapshot->Input);
	ASSERT_TRUE(Expected);
	EXPECT_EQ(Selected.ShaderMap->ShaderMapId, Expected.Identity);
	EXPECT_EQ(Material->GetGameThreadShaderMap()->GetCompilationOutput().FeatureLevel, ERHIFeatureLevel::SM5);
}

TEST_F(FMaterialAsyncCompileTests, CanceledFeatureLevelPreparationCanBeExplicitlyResubmitted)
{
	using namespace Durin;
	auto* Material = MakeObject<DMaterial>("CanceledFeatureResourceOwner");
	Material->CacheResourceShadersForRendering(EMaterialShaderPrecompileMode::Synchronous);
	ASSERT_TRUE(Material->GetGameThreadShaderMap());
	const auto Default = Material->GetGameThreadShaderMap();
	Material->CacheResourceShadersForRendering(ERHIFeatureLevel::ES3_1);
	FAssetCompilingManager::Get().MarkCompilationAsCanceled(*Material);
	EXPECT_EQ(Material->GetMaterialCompileStatus(ERHIFeatureLevel::ES3_1).State, EMaterialCompileState::Canceled);
	EXPECT_EQ(Material->GetMaterialCompileStatus().State, EMaterialCompileState::Ready);
	FAssetCompilingManager::Get().FinishAllCompilation();
	EXPECT_EQ(Material->GetMaterialCompileStatus(ERHIFeatureLevel::ES3_1).State, EMaterialCompileState::Canceled);
	Material->CacheResourceShadersForRendering(ERHIFeatureLevel::ES3_1, EMaterialShaderPrecompileMode::Synchronous);
	ASSERT_TRUE(Material->GetGameThreadShaderMap(ERHIFeatureLevel::ES3_1));
	EXPECT_EQ(Material->GetGameThreadShaderMap(), Default);
}

TEST_F(FMaterialAsyncCompileTests, ConfigurationRequestsHaveIndependentAssociationsAndOneInvalidationBoundary)
{
	using namespace Durin;
	auto* Material = MakeObject<DMaterial>("ConcurrentResourceRequests");
	FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
	const auto Installed = Material->GetGameThreadShaderMap();
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	const auto Before = GetMaterialCompilationStatistics().AcceptedRequests;
	ASSERT_TRUE(RequestMaterialRecompile(*Material));
	Material->CacheResourceShadersForRendering(ERHIFeatureLevel::ES3_1);
	EXPECT_EQ(GetMaterialCompilationStatistics().AcceptedRequests, Before + 2);
	EXPECT_EQ(Material->GetMaterialCompileStatus().State, EMaterialCompileState::Running);
	EXPECT_EQ(Material->GetMaterialCompileStatus(ERHIFeatureLevel::ES3_1).State, EMaterialCompileState::Running);
	ASSERT_TRUE(EditRoughnessDefault(*Material, 0.042f));
	EXPECT_TRUE(Material->IsCompilationFinished());
	EXPECT_NE(Material->GetMaterialCompileStatus().State, EMaterialCompileState::Running);
	EXPECT_NE(Material->GetMaterialCompileStatus(ERHIFeatureLevel::ES3_1).State, EMaterialCompileState::Running);
	const auto Detached = GetMaterialCompilationStatistics().AcceptedRequests;
	FAssetCompilingManager::Get().FinishAllCompilation();
	EXPECT_EQ(GetMaterialCompilationStatistics().AcceptedRequests, Detached);
	EXPECT_EQ(Material->GetGameThreadShaderMap(), Installed);
	EXPECT_FALSE(Material->GetGameThreadShaderMap(ERHIFeatureLevel::ES3_1));
	ASSERT_TRUE(Material->CompileEdits());
	Material->CacheResourceShadersForRendering(ERHIFeatureLevel::ES3_1);
	FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
	EXPECT_TRUE(Material->IsCompilationFinished());
	EXPECT_TRUE(Material->GetMaterialCompileStatus().IsCurrent());
	EXPECT_TRUE(Material->GetMaterialCompileStatus(ERHIFeatureLevel::ES3_1).IsCurrent());
	ASSERT_TRUE(Material->GetGameThreadShaderMap(ERHIFeatureLevel::ES3_1));
	EXPECT_EQ(Material->GetGameThreadShaderMap()->GetCompilationOutput().FeatureLevel, ERHIFeatureLevel::SM5);
	EXPECT_EQ(Material->GetGameThreadShaderMap(ERHIFeatureLevel::ES3_1)->GetCompilationOutput().FeatureLevel, ERHIFeatureLevel::ES3_1);
}

TEST_F(FMaterialAsyncCompileTests, PreviewCacheReusesPendingSelectionAndPreservesOtherResources)
{
	using namespace Durin;
	auto* Material = MakeObject<DMaterial>("StableConfigurationResources");
	Material->CacheResourceShadersForRendering(ERHIFeatureLevel::SM5, EMaterialQualityLevel::High, EMaterialShaderPrecompileMode::Synchronous);
	Material->CacheResourceShadersForRendering(ERHIFeatureLevel::ES3_1, EMaterialQualityLevel::High, EMaterialShaderPrecompileMode::Synchronous);
	const auto DefaultProxy = Material->GetRenderProxy(ERHIFeatureLevel::SM5, EMaterialQualityLevel::High);
	const auto ES31HighProxy = Material->GetRenderProxy(ERHIFeatureLevel::ES3_1, EMaterialQualityLevel::High);
	const auto DefaultMap = Material->GetGameThreadShaderMap(ERHIFeatureLevel::SM5, EMaterialQualityLevel::High);
	const auto ES31HighMap = Material->GetGameThreadShaderMap(ERHIFeatureLevel::ES3_1, EMaterialQualityLevel::High);
	ASSERT_TRUE(DefaultMap && ES31HighMap);
	ASSERT_TRUE(Material->RequestPreviewProgramCompile(EMaterialQualityLevel::High, ERHIFeatureLevel::ES3_1));
	Material->CacheResourceShadersForRendering(EMaterialShaderPrecompileMode::Synchronous);
	EXPECT_EQ(Material->GetGameThreadShaderMap(), DefaultMap);
	ASSERT_TRUE(Material->RequestPreviewProgramCompile(EMaterialQualityLevel::Low, ERHIFeatureLevel::ES3_1));
	constexpr auto Level = ERHIFeatureLevel::ES3_1;
	constexpr auto Quality = EMaterialQualityLevel::Low;
	const auto Request = Material->GetMaterialCompileDebugInfo(Level, Quality).RequestId;
	EXPECT_TRUE(Material->GetMaterialCompileStatus().IsCurrent());
	EXPECT_FALSE(Material->GetGameThreadShaderMap(Level, Quality));
	Material->CacheResourceShadersForRendering(Level, Quality, EMaterialShaderPrecompileMode::Synchronous);
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo(Level, Quality).RequestId, Request);
	EXPECT_TRUE(Material->GetMaterialCompileStatus(Level, Quality).IsCurrent());
	const auto Selected = Material->GetGameThreadShaderMap(Level, Quality);
	ASSERT_TRUE(Selected);
	EXPECT_EQ(Material->GetGameThreadShaderMap(), DefaultMap);
	EXPECT_EQ(Selected->GetCompilationOutput().FeatureLevel, ERHIFeatureLevel::ES3_1);
	EXPECT_EQ(Selected->GetCompilationOutput().Quality, EMaterialQualityLevel::Low);
	EXPECT_EQ(Material->GetRenderProxy(ERHIFeatureLevel::SM5, EMaterialQualityLevel::High), DefaultProxy);
	EXPECT_EQ(Material->GetRenderProxy(ERHIFeatureLevel::ES3_1, EMaterialQualityLevel::High), ES31HighProxy);
	EXPECT_EQ(Material->GetGameThreadShaderMap(ERHIFeatureLevel::SM5, EMaterialQualityLevel::High), DefaultMap);
	EXPECT_EQ(Material->GetGameThreadShaderMap(ERHIFeatureLevel::ES3_1, EMaterialQualityLevel::High), ES31HighMap);
}

TEST_F(FMaterialAsyncCompileTests, SynchronousCacheKeepsPendingRequestWhenShaderDependenciesMatch)
{
	using namespace Durin;
	auto* Material = MakeObject<DMaterial>("ColdPendingShaderReload");
	ASSERT_TRUE(RequestMaterialRecompile(*Material));
	const auto Before = Material->GetMaterialCompileDebugInfo().RequestId;
	AdvanceShaderReloadGeneration();
	NotifyMaterialShaderReload(EMaterialShaderReloadScope::Changed);
	Material->CacheResourceShadersForRendering(EMaterialShaderPrecompileMode::Synchronous);
	EXPECT_TRUE(Material->IsComplete());
	EXPECT_TRUE(Material->GetMaterialCompileStatus().IsCurrent());
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().RequestId, Before);
}

TEST_F(FMaterialAsyncCompileTests, SynchronousResourceCacheDoesNotWaitForAnotherConfiguration)
{
	using namespace Durin;
	auto* Material = MakeObject<DMaterial>("IndependentConfigurationFinish");
	auto* Low = MakeObject<DMaterialExpressionScalarConstant>("LowConfigurationConstant");
	auto* High = MakeObject<DMaterialExpressionScalarConstant>("HighConfigurationConstant");
	auto* Select = MakeObject<DMaterialExpressionQualitySwitch>("ConfigurationQualitySwitch");
	Low->Id = FGuid::NewGuid(); Low->Value = .21319f;
	High->Id = FGuid::NewGuid(); High->Value = .71319f;
	Select->Id = FGuid::NewGuid(); Select->Low = {Low}; Select->High = {High};
	FMaterialRootInputs Outputs; Outputs.Get(EMaterialProperty::MP_Roughness) = {Select};
	const std::array<DMaterialExpression*, 3> Expressions{Low, High, Select};
	ASSERT_TRUE(Material->SetMaterialExpressions(Expressions, Outputs));
	Material->CacheResourceShadersForRendering(EMaterialShaderPrecompileMode::Synchronous);
	FThreadEvent Entered, Release;
	std::atomic_bool TimedOut = false;
	struct FRelease {
		FThreadEvent& Event;
		~FRelease() { Event.Trigger(); MaterialBuildPrivate::SetMaterialBuildCompletionHookForTests({}); }
	} Cleanup{Release};
	MaterialBuildPrivate::SetMaterialBuildCompletionHookForTests([&](EMaterialQualityLevel Quality, bool BeforeCallback) {
		if (Quality == EMaterialQualityLevel::Low && BeforeCallback) { Entered.Trigger(); if (!Release.WaitFor(10)) TimedOut = true; }
	});
	Material->CacheResourceShadersForRendering(ERHIFeatureLevel::ES3_1, EMaterialQualityLevel::Low);
	ASSERT_TRUE(Entered.WaitFor(5));
	ASSERT_TRUE(RequestMaterialRecompile(*Material));
	Material->CacheResourceShadersForRendering(ERHIFeatureLevel::SM5, EMaterialQualityLevel::High, EMaterialShaderPrecompileMode::Synchronous);
	EXPECT_FALSE(TimedOut.load());
	EXPECT_EQ(Material->GetMaterialCompileStatus(ERHIFeatureLevel::ES3_1, EMaterialQualityLevel::Low).State, EMaterialCompileState::Running);
	EXPECT_TRUE(Material->GetMaterialCompileStatus(ERHIFeatureLevel::SM5, EMaterialQualityLevel::High).IsCurrent());
	Release.Trigger();
	FAssetCompilingManager::Get().FinishCompilationForObject(*Material);
}

TEST_F(FMaterialAsyncCompileTests, DebugQueriesDoNotSubmitOrScheduleEdits)
{
	using namespace Durin;
	auto* Material = MakeObject<DMaterial>("DebugQueriesAreObservational");
	Material->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	ASSERT_TRUE(Material->CompileEdits());
	ASSERT_TRUE(WaitForMaterialCompile(*Material));
	const auto Request = Material->GetMaterialCompileDebugInfo().RequestId;
	ASSERT_TRUE(EditRoughnessDefault(*Material, .283f));
	const auto Before = GetMaterialCompilationStatistics();
	const auto* Resource = Material->GetMaterialResource();
	ASSERT_NE(Resource, nullptr);
	EXPECT_EQ(Material->GetMaterialResource(), Resource);
	EXPECT_EQ(Material->GetMaterialResource(ERHIFeatureLevel::ES3_1, EMaterialQualityLevel::Low), nullptr);
	(void)Material->GetMaterialResourceProperties();
	(void)Material->GetMaterialRenderParameters();
	(void)Material->GetMaterialResourceProperties(ERHIFeatureLevel::ES3_1, EMaterialQualityLevel::Low);
	EXPECT_TRUE(Material->GetMaterialRenderParameters(ERHIFeatureLevel::ES3_1, EMaterialQualityLevel::Low).GetParameterCount() == 0);
	EXPECT_EQ(Material->GetMaterialResource(ERHIFeatureLevel::ES3_1, EMaterialQualityLevel::Low), nullptr);
	const auto Status = Material->GetMaterialCompileStatus();
	const auto Debug = Material->GetMaterialCompileDebugInfo();
	const auto Other = Material->GetMaterialCompileDebugInfo(ERHIFeatureLevel::ES3_1, EMaterialQualityLevel::Low);
	EXPECT_EQ(Debug.RequestId, Request);
	EXPECT_EQ(Debug.AuthoredRevision, Material->GetMaterialContentRevision());
	EXPECT_EQ(Other.RequestId, 0u);
	EXPECT_TRUE(Status.HasUnsubmittedEdits());
	EXPECT_FALSE(Status.IsCurrent());
	EXPECT_FALSE(Status.HasScheduledEdits());
	EXPECT_EQ(Material->GetMaterialCompileStatus().State, Status.State);
	EXPECT_EQ(GetMaterialCompilationStatistics().AcceptedRequests, Before.AcceptedRequests);
}
