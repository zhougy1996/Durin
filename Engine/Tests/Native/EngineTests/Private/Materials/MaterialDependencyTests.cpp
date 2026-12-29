#include "DObject/Class.h"
#include "DObject/Property.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/DObjectGlobals.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "DObject/DObjectArray.h"
#include "../../../MaterialTestGraph.h"
#include "DObject/Package.h"
#include "Materials/ObjectCacheContext.h"
#include <gtest/gtest.h>

namespace
{
	auto MaterialKeys(const auto& Materials) -> std::vector<Durin::FObjectKey>
	{
		std::vector<Durin::FObjectKey> Result;
		for (auto* Material : Materials) Result.emplace_back(Material);
		return Result;
	}

	auto ExpectedKeys(const std::vector<Durin::DMaterialInterface*>& Materials) -> std::vector<Durin::FObjectKey>
	{
		auto Result = MaterialKeys(Materials);
		std::ranges::sort(Result);
		return Result;
	}
}

TEST(FMaterialDependencyTests, ScopedResultsSurviveLaterQueriesAndFilterRetiredMaterials)
{
	auto* Base = Durin::NewObject<Durin::DMaterial>();
	auto* Child = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	auto* Leaf = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	const Durin::FObjectKey LeafKey(Leaf);
	ASSERT_TRUE(Child->SetParentEditorOnly(Base));
	ASSERT_TRUE(Leaf->SetParentEditorOnly(Child));
	const auto Family = ExpectedKeys({Base, Child, Leaf});
	{
		Durin::FObjectCacheContext Context;
		const auto First = Context.GetMaterialsAffectedByMaterial(Base);
		EXPECT_EQ(MaterialKeys(First), Family);
		Durin::DMaterialInterface* Roots[] = {Base, Child, Leaf, Base, nullptr};
		EXPECT_EQ(MaterialKeys(Context.GetMaterialsAffectedByMaterials(Roots)), Family);
		EXPECT_EQ(MaterialKeys(First), Family); // Later queries cannot replace owned result storage.
		Context.EndDiscovery();
		Durin::MarkAsGarbage(Leaf);
		Durin::RequestGarbageCollection();
		EXPECT_TRUE(Durin::IsGarbageCollectionRequested());
		EXPECT_EQ(Durin::GDObjectArray.Resolve(LeafKey), Leaf);
		EXPECT_EQ(MaterialKeys(First), ExpectedKeys({Base, Child}));
	}
	Durin::MarkAsGarbage(Child);
	Durin::MarkAsGarbage(Base);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialDependencyTests, ReflectedInstanceEditsPropagateShaderPropertiesToChildren)
{
	auto* Base = Durin::NewObject<Durin::DMaterial>();
	Base->SetEditCompileMode(Durin::EMaterialEditCompileMode::Manual);
	auto* Instance = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	auto* Child = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base));
	ASSERT_TRUE(Child->SetParentEditorOnly(Instance));

	auto* ParentProperty = Instance->GetClass()->FindPropertyByName("Parent");
	auto* OverridesProperty = Instance->GetClass()->FindPropertyByName("PropertyOverrides");
	auto* ScalarProperty = Instance->GetClass()->FindPropertyByName("ScalarParameterValues");
	ASSERT_NE(ParentProperty, nullptr);
	ASSERT_NE(OverridesProperty, nullptr);
	ASSERT_NE(ScalarProperty, nullptr);
	const auto Revision = Instance->GetMaterialContentRevision();
	const auto ChildRevision = Child->GetMaterialContentRevision();
	Instance->PostEditChangeProperty({.MemberProperty = ParentProperty});
	EXPECT_GT(Instance->GetMaterialContentRevision(), Revision);
	EXPECT_GT(Child->GetMaterialContentRevision(), ChildRevision);
	auto* Overrides = OverridesProperty->ContainerPtrToValuePtr<Durin::FMaterialPropertyOverrides>(Instance);
	Overrides->bOverrideShadingModel = true;
	Overrides->Values.ShadingModel = Durin::EMaterialShadingModel::Unlit;
	Instance->PostEditChangeProperty({.MemberProperty = OverridesProperty});
	EXPECT_EQ(Child->GetStaticProperties().ShadingModel, Durin::EMaterialShadingModel::Unlit);
	const auto DynamicRevision = Instance->GetMaterialContentRevision();
	Instance->PostEditChangeProperty({.MemberProperty = ScalarProperty});
	Instance->PostEditChangeProperty({.MemberProperty = nullptr});
	EXPECT_EQ(Instance->GetMaterialContentRevision(), DynamicRevision);

	Durin::MarkAsGarbage(Child);
	Durin::MarkAsGarbage(Instance);
	Durin::MarkAsGarbage(Base);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialDependencyTests, ParameterNotificationsFollowCompleteDependentPublication)
{
	auto* Base = Durin::NewObject<Durin::DMaterial>();
	Durin::Testing::FMaterialTestGraph Graph;
	const Durin::FName Name("Weight");
	Graph.Outputs.Get(Durin::EMaterialProperty::MP_Roughness) = {Graph.Parameter(Name)};
	ASSERT_TRUE(Graph.ApplyTo(*Base));
	auto* Instance = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	auto* Child = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base));
	ASSERT_TRUE(Child->SetParentEditorOnly(Instance));
	uint32 InstanceNotifications = 0, ChildNotifications = 0, BaseNotifications = 0;
	auto CheckPublished = [&] {
		float Inherited = 0;
		ASSERT_TRUE(Child->GetScalarParameterValue(Name, Inherited));
		EXPECT_FLOAT_EQ(Inherited, 0.375f);
	};
	const auto InstanceHandle = Instance->GetParameterChanges().AddLambda([&] {
		++InstanceNotifications;
		CheckPublished();
	});
	const auto ChildHandle = Child->GetParameterChanges().AddLambda([&] {
		++ChildNotifications;
		CheckPublished();
	});
	const auto BaseHandle = Base->GetParameterChanges().AddLambda([&] { ++BaseNotifications; });
	ASSERT_TRUE(Instance->SetScalarParameterValue(Name, 0.375f));
	EXPECT_EQ(InstanceNotifications, 1u);
	EXPECT_EQ(ChildNotifications, 1u);
	EXPECT_EQ(BaseNotifications, 0u);
	Instance->GetParameterChanges().Remove(InstanceHandle);
	Child->GetParameterChanges().Remove(ChildHandle);
	Base->GetParameterChanges().Remove(BaseHandle);
	Durin::MarkAsGarbage(Child);
	Durin::MarkAsGarbage(Instance);
	Durin::MarkAsGarbage(Base);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialDependencyTests, ReentrantParentEditUsesFreshBatchAndCompletesSynchronously)
{
	auto* Base = Durin::NewObject<Durin::DMaterial>();
	auto* Other = Durin::NewObject<Durin::DMaterial>();
	Base->SetEditCompileMode(Durin::EMaterialEditCompileMode::Manual);
	Other->SetEditCompileMode(Durin::EMaterialEditCompileMode::Manual);
	auto* Instance = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	auto* Leaf = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	const Durin::FObjectKey LeafKey(Leaf);
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base));
	ASSERT_TRUE(Leaf->SetParentEditorOnly(Instance));
	uint32 LeafNotifications = 0;
	const auto LeafListener = Leaf->GetParameterChanges().AddLambda([&] { ++LeafNotifications; });
	const auto Listener = Instance->GetParameterChanges().AddLambda([&] {
		EXPECT_TRUE(Leaf->SetParentEditorOnly(Other));
		EXPECT_EQ(Leaf->GetParent(), Other);
		Durin::RequestGarbageCollection();
		EXPECT_TRUE(Durin::IsGarbageCollectionRequested());
		EXPECT_EQ(Durin::GDObjectArray.Resolve(LeafKey), Leaf);
	});
	Instance->PostEditChangeProperty({});
	EXPECT_EQ(LeafNotifications, 2u); // Nested publication, then the outer prepared notification.
	Instance->GetParameterChanges().Remove(Listener);
	Instance->PostEditChangeProperty({});
	EXPECT_EQ(LeafNotifications, 2u); // The next batch sees the new canonical parent.
	Leaf->GetParameterChanges().Remove(LeafListener);
	Durin::MarkAsGarbage(Leaf);
	Durin::MarkAsGarbage(Instance);
	Durin::MarkAsGarbage(Other);
	Durin::MarkAsGarbage(Base);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialDependencyTests, NotificationMayRetireLaterRecipientWithoutDanglingPointers)
{
	auto* Base = Durin::NewObject<Durin::DMaterial>();
	Base->SetEditCompileMode(Durin::EMaterialEditCompileMode::Manual);
	auto* Instance = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	auto* Leaf = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base));
	ASSERT_TRUE(Leaf->SetParentEditorOnly(Instance));
	const Durin::FObjectKey LeafKey(Leaf);
	uint32 LeafNotifications = 0;
	Leaf->GetParameterChanges().AddLambda([&] { ++LeafNotifications; });
	const auto Listener = Instance->GetParameterChanges().AddLambda([&] {
		Durin::MarkAsGarbage(Leaf);
		Durin::RequestGarbageCollection();
		EXPECT_TRUE(Durin::IsGarbageCollectionRequested());
		EXPECT_EQ(Durin::GDObjectArray.Resolve(LeafKey), Leaf);
	});
	Instance->PostEditChangeProperty({});
	EXPECT_EQ(LeafNotifications, 0u);
	Instance->GetParameterChanges().Remove(Listener);
	Durin::MarkAsGarbage(Instance);
	Durin::MarkAsGarbage(Base);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Durin::GDObjectArray.Resolve(LeafKey), nullptr);
}
