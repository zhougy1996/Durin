#include "Materials/MaterialUniformTestSupport.h"
#include "CoreMinimal.h"
#include "NativeTaskEnvironment.h"
#include "Materials/MaterialCompiledLayout.h"
#include "Materials/MaterialRenderTypes.h"
#include "Materials/MaterialRenderProxy.h"
#include "Math/Operations.h"
#include "Renderers/StaticMeshRenderPreparation.h"
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"
#include "Threading/ThreadEvent.h"
#include <gtest/gtest.h>

TEST(FStaticMeshPreparationTests, FamilyPublicationFallsBackInlineWithoutScheduler)
{
	using namespace Durin;
	ASSERT_FALSE(IsTaskSchedulerRunning());
	auto Collected = std::make_shared<FCollectedStaticMeshView>();
	Collected->Primitives.resize(256);
	for (auto& Primitive : Collected->Primitives) Primitive.bPresent = true;
	auto Inputs = std::make_shared<FStaticMeshPreparationInputs>();
	Inputs->Primitives.resize(Collected->Primitives.size());
	Inputs->Collected = std::move(Collected);
	FPreparedStaticMeshView Output;
	auto Work = StartStaticMeshPreparation(std::move(Inputs), EStaticMeshPreparationPolicy::Tasks, {}, &Output);
	EXPECT_TRUE(Work.Workers.empty());
	EXPECT_FALSE(Work.Completion.IsValid());
	EXPECT_EQ(Output.RejectedPrimitives, 256u);
	EXPECT_FALSE(Output.bPreparationFailed);
}

TEST(FStaticMeshPreparationTests, SchedulerShutdownDrainsAdmittedMeshPreparation)
{
	using namespace Durin;
	ASSERT_FALSE(IsTaskSchedulerRunning());
	FThreadEvent Started;
	std::optional<Testing::FScopedTaskEnvironment> Scheduler(
		std::in_place, Testing::FTaskEnvironmentOptions{.Workers = 1});
	auto Blocker = Tasks::Launch("Hold worker until scheduler closes admission", [&] {
		Started.Trigger();
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
		while (IsTaskSchedulerRunning() && std::chrono::steady_clock::now() < Deadline)
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		return !IsTaskSchedulerRunning();
	});
	ASSERT_TRUE(Started.WaitFor(5));
	auto Collected = std::make_shared<FCollectedStaticMeshView>();
	Collected->Primitives.resize(256);
	for (auto& Primitive : Collected->Primitives) Primitive.bPresent = true;
	auto Inputs = std::make_shared<FStaticMeshPreparationInputs>();
	Inputs->Primitives.resize(Collected->Primitives.size());
	Inputs->Collected = std::move(Collected);
	const std::weak_ptr<const FStaticMeshPreparationInputs> Lifetime = Inputs;
	auto Work = StartStaticMeshPreparation(std::move(Inputs));
	EXPECT_FALSE(Work.Workers.empty());
	EXPECT_FALSE(Work.Completion.IsCompleted());
	EXPECT_FALSE(Lifetime.expired());
	Scheduler.reset();
	EXPECT_TRUE(Blocker.GetResult());
	for (const auto& Worker : Work.Workers) EXPECT_TRUE(Worker.IsCompleted());
	EXPECT_TRUE(Work.Completion.IsCompleted());
	auto Prepared = FinishStaticMeshPreparation(std::move(Work));
	ASSERT_TRUE(Prepared);
	EXPECT_EQ(Prepared->RejectedPrimitives, 256u);
	EXPECT_TRUE(Lifetime.expired());
}

TEST(FStaticMeshPreparationTests, TransformAndMaterialCachesRespectIdentityAndRevisions)
{
	using namespace Durin;
	FStaticMeshPreparationCache Cache;
	FMeshMaterialGroups Groups;
	EXPECT_FALSE(Groups.ResolveMaterial(nullptr));
	EXPECT_TRUE(Groups.MaterialIndices.empty());

	const FPrimitiveComponentId Id(1);
	const FMatrix Transform = Math::ScaleMatrix(FVector3(-2.0, 3.0, 4.0));
	EXPECT_TRUE(Cache.Admission.ResolveTransform(Id, 1, Transform).bValid);
	EXPECT_LT(Cache.Admission.ResolveTransform(Id, 1, Transform).Determinant, 0.0);
	EXPECT_EQ(Cache.Admission.GetTransformBuilds(), 1u);
	EXPECT_TRUE(Cache.Admission.ResolveTransform(Id, 2, FMatrix(1.0)).bValid);
	EXPECT_EQ(Cache.Admission.GetTransformBuilds(), 2u);
	EXPECT_FALSE(Cache.Admission.ResolveTransform(Id, 1, Math::ScaleMatrix(FVector3(0.0))).bValid);
	EXPECT_TRUE(Cache.Admission.ResolveTransform(Id, 1, Transform).bValid);
	EXPECT_EQ(Cache.Admission.GetTransformBuilds(), 4u);
	const auto& WideInverse = Cache.Admission.ResolveTransform(Id, 1, Math::ScaleMatrix(FVector3(1e-40, 1e40, 1.0)));
	EXPECT_TRUE(WideInverse.bAdmissible);
	EXPECT_FALSE(WideInverse.bValid);

	const FGuid Scalar = FGuid::NewGuid();
	const FGuid Texture = FGuid::NewGuid();
	const std::array Declarations{
		FMaterialCompilerParameterDeclaration{Scalar, EMaterialParameterType::Scalar},
		FMaterialCompilerParameterDeclaration{Texture, EMaterialParameterType::Texture}};
	const auto Layout = CompileMaterialLayout(Declarations);
	ASSERT_TRUE(Layout);
	FMaterialRenderRepresentation First;
	ASSERT_TRUE(Testing::EvaluateTestUniforms(Layout.Layout, First, {
		{Scalar, FMaterialParameterValue::MakeScalar(1.0f)},
		{Texture, FMaterialParameterValue::MakeTexture(nullptr, {}, EMaterialTextureFallback::White)}}));
	const FMaterialUniformSortKey FirstSortKey{First};
	const auto FirstProxy = MakeRefCount<FMaterialRenderProxy>();
	const auto OtherProxy = MakeRefCount<FMaterialRenderProxy>();
	const auto FirstIndex = Groups.ResolveMaterial(FirstProxy.GetReference());
	ASSERT_TRUE(FirstIndex);
	const auto Copy = FirstProxy;
	EXPECT_EQ(Groups.ResolveMaterial(Copy.GetReference()), FirstIndex);
	FMaterialRenderRepresentation Other;
	ASSERT_TRUE(Testing::EvaluateTestUniforms(Layout.Layout, Other, {
		{Scalar, FMaterialParameterValue::MakeScalar(1.0f)},
		{Texture, FMaterialParameterValue::MakeTexture(nullptr, {}, EMaterialTextureFallback::Black)}}));
	const FMaterialUniformSortKey EqualUniformKey{Other};
	EXPECT_NE(FirstSortKey.Representation.GetRecordId(), EqualUniformKey.Representation.GetRecordId());
	EXPECT_EQ(FirstSortKey, EqualUniformKey);
	const auto OtherIndex = Groups.ResolveMaterial(OtherProxy.GetReference());
	ASSERT_TRUE(OtherIndex);
	EXPECT_NE(OtherIndex, FirstIndex);
	ASSERT_TRUE(Testing::EvaluateTestUniforms(Layout.Layout, Other, {
		{Scalar, FMaterialParameterValue::MakeScalar(2.0f)},
		{Texture, FMaterialParameterValue::MakeTexture(nullptr, {}, EMaterialTextureFallback::Black)}}));
	const FMaterialUniformSortKey ChangedSortKey{Other};
	EXPECT_NE(FirstSortKey, ChangedSortKey);
	EXPECT_EQ(FirstSortKey, EqualUniformKey);
	const auto ChangedIndex = Groups.ResolveMaterial(OtherProxy.GetReference());
	ASSERT_TRUE(ChangedIndex);
	EXPECT_EQ(ChangedIndex, OtherIndex);
	EXPECT_NE(ChangedIndex, FirstIndex);
}
