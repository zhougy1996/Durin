#include "Components/StaticMeshComponent.h"
#include "Materials/MaterialInstance.h"
#include "../../../MaterialTestGraph.h"
#include "../StaticMesh/DebugTriangle.h"
#include "Math/Color.h"
#include <gtest/gtest.h>

TEST(FMeshComponentMaterialTests, CreatesAndReusesDynamicSlotMaterials)
{
	using namespace Durin;
	auto* Component = NewObject<DStaticMeshComponent>();
	Component->SetStaticMesh(Durin::Testing::CreateDebugTriangle());
	auto* Base = NewObject<DMaterial>();
	EXPECT_EQ(Component->CreateDynamicMaterialInstance(0), nullptr);
	EXPECT_EQ(Component->CreateDynamicMaterialInstance(1, Base), nullptr);
	EXPECT_TRUE(Component->GetOverrideMaterials().empty());

	ASSERT_TRUE(Component->SetMaterial(0, Base));
	auto* First = Component->CreateDynamicMaterialInstance(0, nullptr, "SlotInstance");
	ASSERT_NE(First, nullptr);
	EXPECT_EQ(First->GetParent(), Base);
	EXPECT_EQ(First->GetOuter(), Component);
	EXPECT_EQ(First->GetFName(), FName("SlotInstance"));
	EXPECT_EQ(Component->GetMaterial(0), First);
	EXPECT_EQ(Component->CreateDynamicMaterialInstance(0), First);

	auto* Constant = NewObject<DMaterialInstanceConstant>();
	EXPECT_EQ(Component->CreateDynamicMaterialInstance(0, Constant), nullptr);
	EXPECT_EQ(Component->GetMaterial(0), First);
	ASSERT_TRUE(Constant->SetParentEditorOnly(Base));
	auto* Second = Component->CreateDynamicMaterialInstance(0, Constant);
	ASSERT_NE(Second, nullptr);
	EXPECT_EQ(Second->GetParent(), Constant);
	EXPECT_EQ(Component->GetMaterial(0), Second);
	EXPECT_EQ(Component->CreateDynamicMaterialInstance(0, First), First);
	EXPECT_EQ(Component->GetMaterial(0), First);
}

TEST(FMeshComponentMaterialTests, UpdatesOnlyMatchingMaterialSlots)
{
	using namespace Durin;
	auto* Base = NewObject<DMaterial>();
	Testing::FMaterialTestGraph Graph;
	const FName Roughness("Roughness"), Color("Tint");
	Graph.Outputs.Get(EMaterialProperty::MP_Roughness) = {Graph.Parameter(Roughness)};
	Graph.Outputs.Get(EMaterialProperty::MP_BaseColor) = {Graph.Parameter<DMaterialExpressionVector4Parameter>(Color)};
	ASSERT_TRUE(Graph.ApplyTo(*Base));
	ASSERT_TRUE(Testing::CompileForRendering(*Base));
	auto* Mesh = Durin::Testing::CreateDebugTriangle(nullptr, {"Second", "Unrelated", "Empty"});
	auto* Component = NewObject<DStaticMeshComponent>();
	Component->SetStaticMesh(Mesh);
	auto* Unrelated = NewObject<DMaterial>();
	ASSERT_TRUE(Component->SetMaterial(0, Base));
	ASSERT_TRUE(Component->SetMaterial(1, Base));
	ASSERT_TRUE(Component->SetMaterial(2, Unrelated));

	float Original = 0;
	ASSERT_TRUE(Base->GetScalarParameterValue(Roughness, Original));
	Component->SetScalarParameterValueOnMaterials(Color, .5f);
	Component->SetVectorParameterValueOnMaterials(Roughness, FVector3(1));
	Component->SetScalarParameterValueOnMaterials(Roughness, std::numeric_limits<float>::infinity());
	EXPECT_EQ(Component->GetMaterial(0), Base);
	EXPECT_EQ(Component->GetMaterial(1), Base);

	Component->SetScalarParameterValueOnMaterials(Roughness, .25f);
	auto* First = Cast<DMaterialInstanceDynamic>(Component->GetMaterial(0));
	auto* Second = Cast<DMaterialInstanceDynamic>(Component->GetMaterial(1));
	ASSERT_NE(First, nullptr);
	ASSERT_NE(Second, nullptr);
	EXPECT_NE(First, Second);
	Component->SetScalarParameterValueOnMaterials(Roughness, .25f);
	EXPECT_EQ(Component->GetMaterial(0), First);
	EXPECT_EQ(Component->GetMaterial(1), Second);
	Component->SetVectorParameterValueOnMaterials(Color, FVector3(.25, .5, 2));
	for (auto* Instance : {First, Second})
	{
		float Scalar = 0;
		ASSERT_TRUE(Instance->GetScalarParameterValue(Roughness, Scalar));
		EXPECT_FLOAT_EQ(Scalar, .25f);
		FMaterialParameterValue Value;
		ASSERT_TRUE(Instance->GetLocalParameterValueByInfo(EMaterialParameterType::Vector4, {.Name = Color}, Value));
		EXPECT_EQ(Value.GetVector4(), FVector4(.25, .5, 2, 1));
	}
	Component->SetColorParameterValueOnMaterials(Color, FLinearColor(2, .5f, .25f, .125f));
	for (auto* Instance : {First, Second})
	{
		FMaterialParameterValue Value;
		ASSERT_TRUE(Instance->GetLocalParameterValueByInfo(EMaterialParameterType::Vector4, {.Name = Color}, Value));
		EXPECT_EQ(Value.GetVector4(), FVector4(2, .5, .25, .125));
	}
	float Current = 0;
	ASSERT_TRUE(Base->GetScalarParameterValue(Roughness, Current));
	EXPECT_FLOAT_EQ(Current, Original);
	EXPECT_EQ(Component->GetMaterial(0), First);
	EXPECT_EQ(Component->GetMaterial(1), Second);
	EXPECT_EQ(Component->GetMaterial(2), Unrelated);
	EXPECT_EQ(Component->GetMaterial(3), nullptr);
}

TEST(FMeshComponentMaterialTests, InactiveParameterPreservesDefaultBinding)
{
	using namespace Durin;
	auto* Base = NewObject<DMaterial>();
	Testing::FMaterialTestGraph Graph;
	const FName Name("Unused");
	Graph.Parameter(Name);
	ASSERT_TRUE(Graph.ApplyTo(*Base));
	ASSERT_TRUE(Testing::CompileForRendering(*Base));
	auto* Mesh = Durin::Testing::CreateDebugTriangle();
	Mesh->SetMaterialSlotDefaultMaterial(0, Base);
	auto* Component = NewObject<DStaticMeshComponent>();
	Component->SetStaticMesh(Mesh);
	Component->SetScalarParameterValueOnMaterials(Name, .25f);
	EXPECT_FALSE(Component->HasMaterialOverride(0));
	EXPECT_EQ(Component->GetMaterial(0), Base);
}
