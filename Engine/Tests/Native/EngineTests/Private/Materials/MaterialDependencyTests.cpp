#include "DObject/Class.h"
#include "DObject/Property.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/DObjectGlobals.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Materials/ObjectCacheContext.h"
#include <gtest/gtest.h>

TEST(FMaterialDependencyTests, QueriesFollowReparentingAndDeduplicateOverlappingRoots)
{
	auto* Base = Durin::NewObject<Durin::DMaterial>();
	auto* Child = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	auto* Leaf = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_TRUE(Child->SetParentEditorOnly(Base));
	ASSERT_TRUE(Leaf->SetParentEditorOnly(Child));
	const std::array<Durin::DMaterialInterface*, 3> Family{Base, Child, Leaf};
	{
		Durin::FObjectCacheContext Context;
		Durin::DMaterialInterface* Roots[] = {Base, Child, Leaf, Base, nullptr};
		EXPECT_TRUE(std::ranges::is_permutation(Context.GetMaterialsAffectedByMaterials(Roots), Family));
	}
	ASSERT_TRUE(Child->SetParentEditorOnly(nullptr));
	{
		Durin::FObjectCacheContext Context;
		EXPECT_EQ(Context.GetMaterialsAffectedByMaterial(Base), std::vector<Durin::DMaterialInterface*>{Base});
		const std::array<Durin::DMaterialInterface*, 2> Detached{Child, Leaf};
		EXPECT_TRUE(std::ranges::is_permutation(Context.GetMaterialsAffectedByMaterial(Child), Detached));
	}
	Durin::MarkAsGarbage(Leaf);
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
