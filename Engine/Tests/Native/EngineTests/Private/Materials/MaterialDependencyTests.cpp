#include "ExplicitMaterialProgramTestFixture.h"
#include "MaterialTestSupport.h"
#include "Materials/ObjectCacheContext.h"

namespace
{
	auto LegacyDependents(const Durin::DMaterialInterface* Root) -> std::vector<Durin::FObjectKey>
	{
		std::vector<Durin::FObjectKey> Result;
		for (auto* Object : Durin::GDObjectArray.Snapshot(Durin::EObjectQueryScope::LiveOnly))
			if (auto* Material = Durin::Cast<Durin::DMaterialInterface>(Object);
				Durin::IsValid(Material) && Material->IsDependent(Root)) Result.emplace_back(Material);
		std::ranges::sort(Result);
		return Result;
	}

}

TEST(FMaterialDependencyTests, ScopedResultsSurviveLaterQueriesAndFilterRetiredMaterials)
{
	InitializeDObjectSystem();
	auto* Base = Durin::NewObject<Durin::DMaterial>(nullptr, "CacheBase");
	auto* Child = Durin::NewObject<Durin::DMaterialInstanceConstant>(nullptr, "CacheChild");
	auto* Leaf = Durin::NewObject<Durin::DMaterialInstanceConstant>(nullptr, "CacheLeaf");
	ASSERT_TRUE(Child->SetParentEditorOnly(Base));
	ASSERT_TRUE(Leaf->SetParentEditorOnly(Child));
	const auto Expected = LegacyDependents(Base);
	{
		Durin::FObjectCacheContext Context;
		const auto First = Context.GetMaterialsAffectedByMaterial(Base);
		std::vector<Durin::FObjectKey> Actual;
		for (auto* Object : First) Actual.emplace_back(Object);
		EXPECT_EQ(Actual, Expected);
		Durin::DMaterialInterface* Roots[] = {Base, Child, Leaf, Base, nullptr};
		Actual.clear();
		for (auto* Object : Context.GetMaterialsAffectedByMaterials(Roots)) Actual.emplace_back(Object);
		EXPECT_EQ(Actual, Expected);
		Actual.clear();
		for (auto* Object : Context.GetDirectMaterialChildren(Base)) Actual.emplace_back(Object);
		EXPECT_EQ(Actual, Durin::GetLoadedDirectMaterialChildren(Base));
		EXPECT_EQ(Context.GetDiagnostics().ParentTableBuildCount, 0u);
		Actual.clear();
		for (auto* Object : First) Actual.emplace_back(Object);
		EXPECT_EQ(Actual, Expected); // Later queries cannot replace owned result storage.
		Context.EndDiscovery();
		Durin::MarkAsGarbage(Leaf);
		Durin::RequestGarbageCollection();
		EXPECT_TRUE(Durin::IsGarbageCollectionRequested());
		EXPECT_TRUE(Durin::GDObjectArray.Contains(Leaf));
		Actual.clear();
		for (auto* Object : First) Actual.emplace_back(Object);
		EXPECT_EQ(Actual.size(), 2u); // Logical retirement is filtered before the host collects.
	}
	Durin::MarkAsGarbage(Child);
	Durin::MarkAsGarbage(Base);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialDependencyTests, IndexedQueriesVisitOnlyTheAffectedFamilyAndTrackParentEdits)
{
	using namespace Durin;
	InitializeDObjectSystem();
	auto* Base = NewObject<DMaterial>(nullptr, "IndexedBase");
	auto* Other = NewObject<DMaterial>(nullptr, "IndexedOther");
	AddToRoot(Base);
	AddToRoot(Other);
	auto* Child = NewObject<DMaterialInstanceConstant>(nullptr, "IndexedChild");
	auto* Leaf = NewObject<DMaterialInstanceConstant>(nullptr, "IndexedLeaf");
	ASSERT_TRUE(Child->SetParentEditorOnly(Base));
	ASSERT_TRUE(Leaf->SetParentEditorOnly(Child));
	std::vector<DObject*> Unrelated;
	for (uint32 I = 0; I < 512; ++I) Unrelated.push_back(NewObject<DObject>(nullptr, NAME_None));
	for (uint32 I = 0; I < 32; ++I)
	{
		auto* Instance = NewObject<DMaterialInstanceConstant>(nullptr, NAME_None);
		ASSERT_TRUE(Instance->SetParentEditorOnly(Other));
		Unrelated.push_back(Instance);
	}
	for (auto* Object : Unrelated) AddToRoot(Object);
	{
		FObjectCacheContext Context;
		std::vector<FObjectKey> Actual;
		for (auto* Material : Context.GetMaterialsAffectedByMaterial(Base)) Actual.emplace_back(Material);
		EXPECT_EQ(Actual, LegacyDependents(Base));
		EXPECT_EQ(Actual.size(), 3u);
		EXPECT_EQ(Context.GetDiagnostics().ScannedObjectCount, 0u);
		EXPECT_EQ(Context.GetDiagnostics().ParentTableBuildCount, 0u);
		EXPECT_EQ(Context.GetDiagnostics().ScannedMaterialCount, 3u);
	}
	ASSERT_TRUE(Child->SetParentEditorOnly(Other));
	EXPECT_EQ(GetLoadedMaterialDependents(Base), LegacyDependents(Base));
	EXPECT_EQ(GetLoadedMaterialDependents(Other), LegacyDependents(Other));
	// Reflected edits (including history replay) refresh the edge before publication.
	auto* Property = static_cast<FObjectProperty*>(Child->GetClass()->FindPropertyByName("Parent"));
	Property->SetObjectPropertyValue(Child, Base);
	Child->PostEditChangeProperty({.MemberProperty = Property});
	EXPECT_EQ(GetLoadedMaterialDependents(Base), LegacyDependents(Base));
	EXPECT_EQ(GetLoadedMaterialDependents(Other), LegacyDependents(Other));
	for (auto* RestoredParent : {Other, Base})
	{
		const auto Before = Leaf->GetRenderChangeCount();
		Child->PreEditUndo();
		Property->SetObjectPropertyValue(Child, RestoredParent);
		Child->PostEditChangeProperty({.MemberProperty = Property, .Origin = EPropertyChangeOrigin::Undo});
		EXPECT_EQ(Leaf->GetRenderChangeCount(), Before);
		Child->PostEditUndo();
		EXPECT_GT(Leaf->GetRenderChangeCount(), Before);
		EXPECT_EQ(GetLoadedMaterialDependents(Base), LegacyDependents(Base));
		EXPECT_EQ(GetLoadedMaterialDependents(Other), LegacyDependents(Other));
	}
	const FObjectKey RetiredChild(Child);
	MarkAsGarbage(Leaf);
	MarkAsGarbage(Child);
	CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(RetiredChild.ResolveObjectPtr(), nullptr);
	EXPECT_TRUE(GetLoadedDirectMaterialChildren(Base).empty());
	auto* Replacement = NewObject<DMaterialInstanceConstant>(nullptr, "IndexedReplacement");
	ASSERT_TRUE(Replacement->SetParentEditorOnly(Base));
	const auto Children = GetLoadedDirectMaterialChildren(Base);
	ASSERT_EQ(Children.size(), 1u);
	EXPECT_EQ(Children.front(), FObjectKey(Replacement));
	EXPECT_NE(Children.front(), RetiredChild);
	MarkAsGarbage(Replacement);
	for (auto* Object : Unrelated) { RemoveFromRoot(Object); MarkAsGarbage(Object); }
	RemoveFromRoot(Other);
	RemoveFromRoot(Base);
	MarkAsGarbage(Other);
	MarkAsGarbage(Base);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialDependencyTests, ScopedQueriesPreserveExcludedAncestorsAndCorruptCycles)
{
	InitializeDObjectSystem();
	auto* Base = Durin::NewObject<Durin::DMaterial>(nullptr, "CacheCycleBase");
	auto* Middle = Durin::NewObject<Durin::DMaterialInstanceConstant>(nullptr, "CacheCycleMiddle");
	auto* Leaf = Durin::NewObject<Durin::DMaterialInstanceConstant>(nullptr, "CacheCycleLeaf");
	ASSERT_TRUE(Middle->SetParentEditorOnly(Base));
	ASSERT_TRUE(Leaf->SetParentEditorOnly(Middle));
	Durin::MarkAsGarbage(Middle);
	{
		Durin::FObjectCacheContext Context;
		std::vector<Durin::FObjectKey> Actual;
		for (auto* Object : Context.GetMaterialsAffectedByMaterial(Base)) Actual.emplace_back(Object);
		EXPECT_EQ(Actual, LegacyDependents(Base));
		EXPECT_TRUE(std::ranges::contains(Actual, Durin::FObjectKey(Leaf)));
	}
	auto* Parent = static_cast<Durin::FObjectProperty*>(Leaf->GetClass()->FindPropertyByName("Parent"));
	Parent->SetObjectPropertyValue(Middle, Leaf);
	Middle->RefreshReloadedAssetBindings();
	{
		Durin::FObjectCacheContext Context;
		std::vector<Durin::FObjectKey> Actual;
		for (auto* Object : Context.GetMaterialsAffectedByMaterial(Leaf)) Actual.emplace_back(Object);
		EXPECT_EQ(Actual, LegacyDependents(Leaf));
	}
	Durin::MarkAsGarbage(Leaf);
	Durin::MarkAsGarbage(Base);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialDependencyTests, CanonicalParentChainDefinesDependencySemantics)
{
	InitializeDObjectSystem();
	Durin::DMaterial* Base = Durin::NewObject<Durin::DMaterial>(nullptr, "DependencyBase");
	Durin::DMaterial* Unrelated = Durin::NewObject<Durin::DMaterial>(nullptr, "DependencyUnrelated");
	auto* Direct = Durin::NewObject<Durin::DMaterialInstanceConstant>(nullptr, "DependencyDirect");
	auto* Transitive = Durin::NewObject<Durin::DMaterialInstanceConstant>(nullptr, "DependencyTransitive");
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
	InitializeDObjectSystem();
	Durin::DMaterial* Unrelated = Durin::NewObject<Durin::DMaterial>(nullptr, "CycleGuardUnrelated");
	auto* First = Durin::NewObject<Durin::DMaterialInstanceConstant>(nullptr, "CycleGuardFirst");
	auto* Second = Durin::NewObject<Durin::DMaterialInstanceConstant>(nullptr, "CycleGuardSecond");
	auto* Third = Durin::NewObject<Durin::DMaterialInstanceConstant>(nullptr, "CycleGuardThird");
	Durin::FProperty* ParentProperty = First->GetClass()->FindPropertyByName("Parent");
	ASSERT_NE(ParentProperty, nullptr);
	auto* ObjectParentProperty = static_cast<Durin::FObjectProperty*>(ParentProperty);
	ObjectParentProperty->SetObjectPropertyValue(First, Second);
	ObjectParentProperty->SetObjectPropertyValue(Second, First);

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
	InitializeDObjectSystem();
	Durin::DMaterial* Base = Durin::NewObject<Durin::DMaterial>(nullptr, "LoadedQueryBase");
	Durin::DMaterial* Unrelated = Durin::NewObject<Durin::DMaterial>(nullptr, "LoadedQueryUnrelated");
	auto* First = Durin::NewObject<Durin::DMaterialInstanceConstant>(nullptr, "LoadedQueryFirst");
	auto* Second = Durin::NewObject<Durin::DMaterialInstanceConstant>(nullptr, "LoadedQuerySecond");
	auto* Other = Durin::NewObject<Durin::DMaterialInstanceConstant>(nullptr, "LoadedQueryOther");
	ASSERT_TRUE(First->SetParentEditorOnly(Base));
	ASSERT_TRUE(Second->SetParentEditorOnly(First));
	ASSERT_TRUE(Other->SetParentEditorOnly(Unrelated));

	const std::vector<Durin::FObjectKey> Direct = Durin::GetLoadedDirectMaterialChildren(Base);
	ASSERT_EQ(Direct.size(), 1);
	EXPECT_EQ(Direct.front(), Durin::FObjectKey(First));
	EXPECT_FALSE(std::ranges::contains(Direct, Durin::FObjectKey(Base)));
	EXPECT_FALSE(std::ranges::contains(Direct, Durin::FObjectKey(Second)));

	const std::vector<Durin::FObjectKey> Dependents = Durin::GetLoadedMaterialDependents(Base);
	EXPECT_EQ(Dependents.size(), 3);
	EXPECT_TRUE(std::ranges::contains(Dependents, Durin::FObjectKey(Base)));
	EXPECT_TRUE(std::ranges::contains(Dependents, Durin::FObjectKey(First)));
	EXPECT_TRUE(std::ranges::contains(Dependents, Durin::FObjectKey(Second)));
	EXPECT_FALSE(std::ranges::contains(Dependents, Durin::FObjectKey(Other)));
	EXPECT_TRUE(std::ranges::is_sorted(Dependents));

	EXPECT_TRUE(Durin::GetLoadedDirectMaterialChildren(nullptr).empty());
	EXPECT_TRUE(Durin::GetLoadedMaterialDependents(nullptr).empty());

	Durin::MarkAsGarbage(Other);
	Durin::MarkAsGarbage(Second);
	Durin::MarkAsGarbage(First);
	Durin::MarkAsGarbage(Unrelated);
	Durin::MarkAsGarbage(Base);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialDependencyTests, InstancePropertyEditPublishesDependentsOnce)
{
	InitializeDObjectSystem();
	auto* Base = Durin::NewObject<Durin::DMaterial>(nullptr, "EditNotificationBase");
	Base->SetEditCompileMode(Durin::EMaterialEditCompileMode::Manual);
	auto* Instance = Durin::NewObject<Durin::DMaterialInstanceConstant>(nullptr, "EditNotificationInstance");
	auto* Child = Durin::NewObject<Durin::DMaterialInstanceConstant>(nullptr, "EditNotificationChild");
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base));
	ASSERT_TRUE(Child->SetParentEditorOnly(Instance));

	auto ExpectSingleNotification = [&](Durin::FProperty* Property) {
		const auto InstanceVersion = Instance->GetRenderChangeCount();
		const auto ChildVersion = Child->GetRenderChangeCount();
		const auto BaseVersion = Base->GetRenderChangeCount();
		Instance->PostEditChangeProperty({.MemberProperty = Property});
		EXPECT_EQ(Instance->GetRenderChangeCount(), InstanceVersion + 1);
		EXPECT_EQ(Child->GetRenderChangeCount(), ChildVersion + 1);
		EXPECT_EQ(Base->GetRenderChangeCount(), BaseVersion);
	};

	auto* ParentProperty = Instance->GetClass()->FindPropertyByName("Parent");
	auto* OverridesProperty = Instance->GetClass()->FindPropertyByName("PropertyOverrides");
	auto* ScalarProperty = Instance->GetClass()->FindPropertyByName("ScalarParameterValues");
	ASSERT_NE(ParentProperty, nullptr);
	ASSERT_NE(OverridesProperty, nullptr);
	ASSERT_NE(ScalarProperty, nullptr);
	const auto Revision = Instance->GetMaterialCompileDebugInfo().AuthoredRevision;
	const auto ChildRevision = Child->GetMaterialCompileDebugInfo().AuthoredRevision;
	ExpectSingleNotification(ParentProperty);
	EXPECT_EQ(Instance->GetMaterialCompileDebugInfo().AuthoredRevision, Revision + 1);
	EXPECT_EQ(Child->GetMaterialCompileDebugInfo().AuthoredRevision, ChildRevision + 1);
	auto* Overrides = OverridesProperty->ContainerPtrToValuePtr<Durin::FMaterialPropertyOverrides>(Instance);
	Overrides->bOverrideShadingModel = true;
	Overrides->Values.ShadingModel = Durin::EMaterialShadingModel::Unlit;
	ExpectSingleNotification(OverridesProperty);
	EXPECT_EQ(Instance->GetMaterialCompileDebugInfo().AuthoredRevision, Revision + 2);
	EXPECT_EQ(Child->GetMaterialCompileDebugInfo().AuthoredRevision, ChildRevision + 2);
	EXPECT_EQ(Child->GetStaticProperties().ShadingModel, Durin::EMaterialShadingModel::Unlit);
	const auto DynamicRevision = Instance->GetMaterialCompileDebugInfo().AuthoredRevision;
	ExpectSingleNotification(ScalarProperty);
	ExpectSingleNotification(nullptr);
	EXPECT_EQ(Instance->GetMaterialCompileDebugInfo().AuthoredRevision, DynamicRevision);

	Durin::MarkAsGarbage(Child);
	Durin::MarkAsGarbage(Instance);
	Durin::MarkAsGarbage(Base);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialDependencyTests, ParameterNotificationsFollowCompleteDependentPublication)
{
	InitializeDObjectSystem();
	auto* Base = Durin::NewObject<Durin::DMaterial>(nullptr, "NotificationOrderBase");
	Base->SetEditCompileMode(Durin::EMaterialEditCompileMode::Manual);
	ASSERT_TRUE(Durin::Testing::MakePBRMaterialExpressionsForTest().Apply(*Base));
	auto* Instance = Durin::NewObject<Durin::DMaterialInstanceConstant>(nullptr, "NotificationOrderInstance");
	auto* Child = Durin::NewObject<Durin::DMaterialInstanceConstant>(nullptr, "NotificationOrderChild");
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base));
	ASSERT_TRUE(Child->SetParentEditorOnly(Instance));
	const auto InstanceVersion = Instance->GetRenderChangeCount();
	const auto ChildVersion = Child->GetRenderChangeCount();
	const auto BaseVersion = Base->GetRenderChangeCount();
	uint32 InstanceNotifications = 0, ChildNotifications = 0, BaseNotifications = 0;
	const auto Name = Durin::AssetForge::Builtins::MaterialParameters::OpacityName();
	auto CheckPublished = [&] {
		float Inherited = 0;
		ASSERT_TRUE(Child->GetScalarParameterValue(Name, Inherited));
		EXPECT_FLOAT_EQ(Inherited, 0.375f);
		EXPECT_EQ(Instance->GetRenderChangeCount(), InstanceVersion + 1);
		EXPECT_EQ(Child->GetRenderChangeCount(), ChildVersion + 1);
		EXPECT_EQ(Base->GetRenderChangeCount(), BaseVersion);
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
	InitializeDObjectSystem();
	Durin::DMaterial* Base = Durin::NewObject<Durin::DMaterial>(nullptr, "FilteredQueryBase");
	auto* Live = Durin::NewObject<Durin::DMaterialInstanceConstant>(nullptr, "FilteredQueryLive");
	auto* Garbage = Durin::NewObject<Durin::DMaterialInstanceConstant>(nullptr, "FilteredQueryGarbage");
	ASSERT_TRUE(Live->SetParentEditorOnly(Base));
	ASSERT_TRUE(Garbage->SetParentEditorOnly(Base));
	const Durin::FObjectKey GarbageHandle = Durin::FObjectKey(Garbage);
	Durin::MarkAsGarbage(Garbage);

	const std::vector<Durin::FObjectKey> Direct = Durin::GetLoadedDirectMaterialChildren(Base);
	ASSERT_EQ(Direct.size(), 1);
	EXPECT_EQ(Direct.front(), Durin::FObjectKey(Live));
	EXPECT_FALSE(std::ranges::contains(Direct, GarbageHandle));

	Durin::AddToRoot(Base);
	Durin::AddToRoot(Live);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Durin::ResolveObjectKey(GarbageHandle), nullptr);
	auto* Replacement = Durin::NewObject<Durin::DMaterialInstanceConstant>(nullptr, "FilteredQueryReplacement");
	const Durin::FObjectKey ReplacementHandle = Durin::FObjectKey(Replacement);
	EXPECT_NE(ReplacementHandle, GarbageHandle);
	EXPECT_EQ(Durin::ResolveObjectKey(GarbageHandle), nullptr);

	Durin::RemoveFromRoot(Live);
	Durin::RemoveFromRoot(Base);
	Durin::MarkAsGarbage(Replacement);
	Durin::MarkAsGarbage(Live);
	Durin::MarkAsGarbage(Base);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialDependencyTests, ReentrantParentEditUsesFreshBatchAndCompletesSynchronously)
{
	InitializeDObjectSystem();
	auto* Base = Durin::NewObject<Durin::DMaterial>(nullptr, "ReentrantBase");
	auto* Other = Durin::NewObject<Durin::DMaterial>(nullptr, "ReentrantOther");
	Base->SetEditCompileMode(Durin::EMaterialEditCompileMode::Manual);
	Other->SetEditCompileMode(Durin::EMaterialEditCompileMode::Manual);
	auto* Instance = Durin::NewObject<Durin::DMaterialInstanceConstant>(nullptr, "ReentrantInstance");
	auto* Leaf = Durin::NewObject<Durin::DMaterialInstanceConstant>(nullptr, "ReentrantLeaf");
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base));
	ASSERT_TRUE(Leaf->SetParentEditorOnly(Instance));
	const auto Before = Leaf->GetRenderChangeCount();
	uint32 LeafNotifications = 0;
	const auto LeafListener = Leaf->GetParameterChanges().AddLambda([&] { ++LeafNotifications; });
	const auto Listener = Instance->GetParameterChanges().AddLambda([&] {
		EXPECT_EQ(Leaf->GetRenderChangeCount(), Before + 1);
		EXPECT_TRUE(Leaf->SetParentEditorOnly(Other));
		EXPECT_EQ(Leaf->GetParent(), Other);
		EXPECT_EQ(Leaf->GetRenderChangeCount(), Before + 2);
		Durin::RequestGarbageCollection();
		EXPECT_TRUE(Durin::IsGarbageCollectionRequested());
		EXPECT_TRUE(Durin::GDObjectArray.Contains(Leaf));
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
	InitializeDObjectSystem();
	auto* Base = Durin::NewObject<Durin::DMaterial>(nullptr, "RetireNotificationBase");
	Base->SetEditCompileMode(Durin::EMaterialEditCompileMode::Manual);
	auto* Instance = Durin::NewObject<Durin::DMaterialInstanceConstant>(nullptr, "RetireNotificationInstance");
	auto* Leaf = Durin::NewObject<Durin::DMaterialInstanceConstant>(nullptr, "RetireNotificationLeaf");
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base));
	ASSERT_TRUE(Leaf->SetParentEditorOnly(Instance));
	const Durin::FObjectKey LeafKey(Leaf);
	uint32 LeafNotifications = 0;
	Leaf->GetParameterChanges().AddLambda([&] { ++LeafNotifications; });
	const auto Listener = Instance->GetParameterChanges().AddLambda([&] {
		Durin::MarkAsGarbage(Leaf);
		Durin::RequestGarbageCollection();
		EXPECT_TRUE(Durin::IsGarbageCollectionRequested());
		EXPECT_TRUE(Durin::GDObjectArray.Contains(Leaf));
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
	InitializeDObjectSystem();
	auto* Base = Durin::NewObject<Durin::DMaterial>(nullptr, "DeepQueryBase");
	std::vector<Durin::DMaterialInterface*> Chain{Base};
	for (uint32 I = 0; I < Durin::MaterialMaximumParentDepth + 2; ++I)
	{
		auto* Child = Durin::NewObject<Durin::DMaterialInstanceConstant>(nullptr, Durin::FName(std::format("DeepQuery{}", I).c_str()));
		auto* Parent = static_cast<Durin::FObjectProperty*>(Child->GetClass()->FindPropertyByName("Parent"));
		Parent->SetObjectPropertyValue(Child, Chain.back());
		Child->RefreshReloadedAssetBindings();
		Chain.push_back(Child);
	}
	{
		Durin::FObjectCacheContext Context;
		std::vector<Durin::FObjectKey> Actual;
		for (auto* Object : Context.GetMaterialsAffectedByMaterial(Base)) Actual.emplace_back(Object);
		EXPECT_EQ(Actual, LegacyDependents(Base));
		EXPECT_EQ(Actual.size(), Chain.size());
	}
	for (auto* Object : Chain) Durin::MarkAsGarbage(Object);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}
