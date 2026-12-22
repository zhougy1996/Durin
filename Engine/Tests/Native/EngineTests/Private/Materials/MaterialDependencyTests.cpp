#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "DObject/DObjectArray.h"
#include "AssetForge/Builtins/PBRSurfaceMaterial.h"
#include "DObject/Package.h"
#include "MaterialTestSupport.h"
#include "Materials/ObjectCacheContext.h"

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
		EXPECT_EQ(MaterialKeys(Context.GetDirectMaterialChildren(Base)), ExpectedKeys({Child}));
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

TEST(FMaterialDependencyTests, DependentsFollowParentEditsUndoAndRetirement)
{
	using namespace Durin;
	auto* Base = NewObject<DMaterial>();
	auto* Other = NewObject<DMaterial>();
	AddToRoot(Base);
	AddToRoot(Other);
	auto* Child = NewObject<DMaterialInstanceConstant>();
	auto* Leaf = NewObject<DMaterialInstanceConstant>();
	ASSERT_TRUE(Child->SetParentEditorOnly(Base));
	ASSERT_TRUE(Leaf->SetParentEditorOnly(Child));
	const auto CheckFamilies = [&](DMaterial* Current, DMaterial* OtherRoot) {
		EXPECT_EQ(GetLoadedMaterialDependents(Current), ExpectedKeys({Current, Child, Leaf}));
		EXPECT_EQ(GetLoadedMaterialDependents(OtherRoot), ExpectedKeys({OtherRoot}));
	};
	CheckFamilies(Base, Other);
	ASSERT_TRUE(Child->SetParentEditorOnly(Other));
	CheckFamilies(Other, Base);
	// Reflected edits (including history replay) refresh the edge before publication.
	auto* Property = static_cast<FObjectProperty*>(Child->GetClass()->FindPropertyByName("Parent"));
	Property->SetObjectPropertyValue(Child, Base);
	Child->PostEditChangeProperty({.MemberProperty = Property});
	CheckFamilies(Base, Other);
	for (auto [RestoredParent, PreviousParent] : {std::pair{Other, Base}, std::pair{Base, Other}})
	{
		Child->PreEditUndo();
		Property->SetObjectPropertyValue(Child, RestoredParent);
		Child->PostEditChangeProperty({.MemberProperty = Property, .Origin = EPropertyChangeOrigin::Undo});
		Child->PostEditUndo();
		CheckFamilies(RestoredParent, PreviousParent);
	}
	const FObjectKey RetiredChild(Child);
	MarkAsGarbage(Leaf);
	MarkAsGarbage(Child);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(RetiredChild.ResolveObjectPtr(), nullptr);
	EXPECT_TRUE(GetLoadedDirectMaterialChildren(Base).empty());
	auto* Replacement = NewObject<DMaterialInstanceConstant>();
	ASSERT_TRUE(Replacement->SetParentEditorOnly(Base));
	const auto Children = GetLoadedDirectMaterialChildren(Base);
	ASSERT_EQ(Children.size(), 1u);
	EXPECT_EQ(Children.front(), FObjectKey(Replacement));
	EXPECT_NE(Children.front(), RetiredChild);
	MarkAsGarbage(Replacement);
	RemoveFromRoot(Other);
	RemoveFromRoot(Base);
	MarkAsGarbage(Other);
	MarkAsGarbage(Base);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialDependencyTests, RetiredIntermediateStillConnectsLiveDescendants)
{
	auto* Base = Durin::NewObject<Durin::DMaterial>();
	auto* Middle = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	auto* Leaf = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_TRUE(Middle->SetParentEditorOnly(Base));
	ASSERT_TRUE(Leaf->SetParentEditorOnly(Middle));
	Durin::MarkAsGarbage(Middle);
	EXPECT_EQ(Durin::GetLoadedMaterialDependents(Base), ExpectedKeys({Base, Leaf}));
	Durin::MarkAsGarbage(Leaf);
	Durin::MarkAsGarbage(Base);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialDependencyTests, CanonicalParentChainDefinesDependencySemantics)
{
	Durin::DMaterial* Base = Durin::NewObject<Durin::DMaterial>();
	Durin::DMaterial* Unrelated = Durin::NewObject<Durin::DMaterial>();
	auto* Direct = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	auto* Transitive = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_TRUE(Direct->SetParentEditorOnly(Base));
	ASSERT_TRUE(Transitive->SetParentEditorOnly(Direct));

	EXPECT_FALSE(Base->IsDependent(nullptr));
	EXPECT_TRUE(Base->IsDependent(Base));
	EXPECT_FALSE(Base->IsDependent(Direct));
	EXPECT_TRUE(Direct->IsDependent(Direct));
	EXPECT_TRUE(Direct->IsDependent(Base));
	EXPECT_TRUE(Transitive->IsDependent(Direct));
	EXPECT_TRUE(Transitive->IsDependent(Base));
	EXPECT_FALSE(Transitive->IsDependent(Unrelated));

	Durin::MarkAsGarbage(Transitive);
	Durin::MarkAsGarbage(Direct);
	Durin::MarkAsGarbage(Unrelated);
	Durin::MarkAsGarbage(Base);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialDependencyTests, CorruptParentCycleTerminatesDependencyQueries)
{
	Durin::DMaterial* Unrelated = Durin::NewObject<Durin::DMaterial>();
	auto* First = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	auto* Second = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	auto* Third = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	Durin::FProperty* ParentProperty = First->GetClass()->FindPropertyByName("Parent");
	ASSERT_NE(ParentProperty, nullptr);
	auto* ObjectParentProperty = static_cast<Durin::FObjectProperty*>(ParentProperty);
	ASSERT_TRUE(First->SetParentEditorOnly(Second));
	// Simulate a malformed asset that bypassed the parent setter.
	ObjectParentProperty->SetObjectPropertyValue(Second, First);
	Second->RefreshReloadedAssetBindings();
	EXPECT_EQ(Durin::GetLoadedMaterialDependents(First), ExpectedKeys({First, Second}));

	EXPECT_TRUE(First->IsDependent(First));
	EXPECT_TRUE(First->IsDependent(Second));
	EXPECT_FALSE(First->IsDependent(Unrelated));
	EXPECT_FALSE(Second->IsDependent(Unrelated));
	EXPECT_FALSE(Third->SetParentEditorOnly(First));
	EXPECT_EQ(Third->GetParent(), nullptr);
	ObjectParentProperty->SetObjectPropertyValue(Third, First);
	Third->PostLoad();
	EXPECT_EQ(Third->GetParent(), nullptr);
	EXPECT_FALSE(Third->IsDependent(First));
	EXPECT_NE(&Third->GetStaticProperties(), nullptr);

	ObjectParentProperty->SetObjectPropertyValue(First, nullptr);
	ObjectParentProperty->SetObjectPropertyValue(Second, nullptr);
	ObjectParentProperty->SetObjectPropertyValue(Third, nullptr);
	Durin::MarkAsGarbage(Third);
	Durin::MarkAsGarbage(Second);
	Durin::MarkAsGarbage(First);
	Durin::MarkAsGarbage(Unrelated);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialDependencyTests, LoadedQueriesSeparateDirectChildrenFromTransitiveDependents)
{
	Durin::DMaterial* Base = Durin::NewObject<Durin::DMaterial>();
	Durin::DMaterial* Unrelated = Durin::NewObject<Durin::DMaterial>();
	auto* First = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	auto* Second = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	auto* Other = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_TRUE(First->SetParentEditorOnly(Base));
	ASSERT_TRUE(Second->SetParentEditorOnly(First));
	ASSERT_TRUE(Other->SetParentEditorOnly(Unrelated));

	EXPECT_EQ(Durin::GetLoadedDirectMaterialChildren(Base), ExpectedKeys({First}));
	EXPECT_EQ(Durin::GetLoadedMaterialDependents(Base), ExpectedKeys({Base, First, Second}));

	EXPECT_TRUE(Durin::GetLoadedDirectMaterialChildren(nullptr).empty());
	EXPECT_TRUE(Durin::GetLoadedMaterialDependents(nullptr).empty());

	Durin::MarkAsGarbage(Other);
	Durin::MarkAsGarbage(Second);
	Durin::MarkAsGarbage(First);
	Durin::MarkAsGarbage(Unrelated);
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
	Base->SetEditCompileMode(Durin::EMaterialEditCompileMode::Manual);
	ASSERT_TRUE(Durin::AssetForge::Builtins::MakePBRSurfaceMaterialMRExpressions().Apply(*Base));
	auto* Instance = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	auto* Child = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base));
	ASSERT_TRUE(Child->SetParentEditorOnly(Instance));
	uint32 InstanceNotifications = 0, ChildNotifications = 0, BaseNotifications = 0;
	const auto Name = Durin::AssetForge::Builtins::MaterialParameters::OpacityName();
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

TEST(FMaterialDependencyTests, LoadedQueriesFilterGarbageAndReturnGenerationSafeHandles)
{
	Durin::DMaterial* Base = Durin::NewObject<Durin::DMaterial>();
	auto* Live = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	auto* Garbage = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_TRUE(Live->SetParentEditorOnly(Base));
	ASSERT_TRUE(Garbage->SetParentEditorOnly(Base));
	const Durin::FObjectKey GarbageHandle = Durin::FObjectKey(Garbage);
	Durin::MarkAsGarbage(Garbage);

	EXPECT_EQ(Durin::GetLoadedDirectMaterialChildren(Base), ExpectedKeys({Live}));

	Durin::AddToRoot(Base);
	Durin::AddToRoot(Live);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(GarbageHandle.ResolveObjectPtr(), nullptr);
	auto* Replacement = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	const Durin::FObjectKey ReplacementHandle = Durin::FObjectKey(Replacement);
	EXPECT_NE(ReplacementHandle, GarbageHandle);
	EXPECT_EQ(GarbageHandle.ResolveObjectPtr(), nullptr);

	Durin::RemoveFromRoot(Live);
	Durin::RemoveFromRoot(Base);
	Durin::MarkAsGarbage(Replacement);
	Durin::MarkAsGarbage(Live);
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
TEST(FMaterialDependencyTests, DependencyCacheDoesNotApplyPropertyResolutionDepthLimit)
{
	auto* Base = Durin::NewObject<Durin::DMaterial>();
	std::vector<Durin::DMaterialInterface*> Chain{Base};
	for (uint32 I = 0; I < Durin::MaterialMaximumParentDepth + 2; ++I)
	{
		auto* Child = Durin::NewObject<Durin::DMaterialInstanceConstant>(Durin::GetTransientPackage(), Durin::FName(std::format("DeepQuery{}", I).c_str()));
		auto* Parent = static_cast<Durin::FObjectProperty*>(Child->GetClass()->FindPropertyByName("Parent"));
		Parent->SetObjectPropertyValue(Child, Chain.back());
		Child->RefreshReloadedAssetBindings();
		Chain.push_back(Child);
	}
	EXPECT_EQ(Durin::GetLoadedMaterialDependents(Base), ExpectedKeys(Chain));
	for (auto* Object : Chain) Durin::MarkAsGarbage(Object);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}
