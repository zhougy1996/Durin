#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "AssetForge/Builtins/PBRSurfaceMaterial.h"
#include "MaterialTestSupport.h"
#include "Math/Color.h"

TEST(FMeshComponentMaterialTests, CreatesAndReusesDynamicSlotMaterials)
{
	using namespace Durin;
	auto* Component = NewObject<DStaticMeshComponent>();
	Component->SetStaticMesh(DStaticMesh::CreateDebugTriangle());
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
	using namespace Durin::AssetForge::Builtins;
	auto* Base = MakeCompiledPBRMaterialForTest();
	ASSERT_NE(Base, nullptr);
	auto* Mesh = DStaticMesh::CreateDebugTriangle();
	AddDebugMaterialSlot(Mesh, "Second");
	AddDebugMaterialSlot(Mesh, "Unrelated");
	AddDebugMaterialSlot(Mesh, "Empty");
	auto* Component = NewObject<DStaticMeshComponent>();
	Component->SetStaticMesh(Mesh);
	auto* Unrelated = NewObject<DMaterial>();
	ASSERT_TRUE(Component->SetMaterial(0, Base));
	ASSERT_TRUE(Component->SetMaterial(1, Base));
	ASSERT_TRUE(Component->SetMaterial(2, Unrelated));

	const auto Roughness = MaterialParameters::RoughnessName();
	const auto Color = MaterialParameters::BaseColorName();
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
		ASSERT_TRUE(Instance->GetLocalParameterValueByInfo({.Name = Color}, Value));
		EXPECT_EQ(Value.GetVector4(), FVector4(.25, .5, 2, 1));
	}
	Component->SetColorParameterValueOnMaterials(Color, FLinearColor(2, .5f, .25f, .125f));
	for (auto* Instance : {First, Second})
	{
		FMaterialParameterValue Value;
		ASSERT_TRUE(Instance->GetLocalParameterValueByInfo({.Name = Color}, Value));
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

TEST(FMeshComponentMaterialTests, DefaultInstanceIsIsolatedUntilExplicitlyShared)
{
	using namespace Durin;
	auto* Base = MakeCompiledPBRMaterialForTest();
	ASSERT_NE(Base, nullptr);
	auto* Default = NewObject<DMaterialInstanceConstant>();
	ASSERT_TRUE(Default->SetParentEditorOnly(Base));
	auto* Mesh = DStaticMesh::CreateDebugTriangle();
	Mesh->SetMaterialSlotDefaultMaterial(0, Default);
	auto* A = NewObject<DStaticMeshComponent>();
	auto* B = NewObject<DStaticMeshComponent>();
	A->SetStaticMesh(Mesh);
	B->SetStaticMesh(Mesh);
	auto* First = A->CreateDynamicMaterialInstance(0);
	auto* Second = B->CreateDynamicMaterialInstance(0);
	ASSERT_NE(First, nullptr);
	ASSERT_NE(Second, nullptr);
	EXPECT_NE(First, Second);
	EXPECT_EQ(First->GetParent(), Default);
	EXPECT_EQ(Second->GetParent(), Default);
	const auto Name = AssetForge::Builtins::MaterialParameters::RoughnessName();
	A->SetScalarParameterValueOnMaterials(Name, .25f);
	EXPECT_FALSE(Second->HasLocalParameterValueByInfo({.Name = Name}));
	ASSERT_TRUE(B->SetMaterial(0, First));
	B->SetScalarParameterValueOnMaterials(Name, .75f);
	float Value = 0;
	ASSERT_TRUE(A->GetMaterial(0)->GetScalarParameterValue(Name, Value));
	EXPECT_FLOAT_EQ(Value, .75f);
	EXPECT_TRUE(A->ResetMaterial(0));
	EXPECT_EQ(A->GetMaterial(0), Default);
	EXPECT_EQ(B->GetMaterial(0), First);
}

TEST(FMeshComponentMaterialTests, InactiveParameterPreservesDefaultBinding)
{
	using namespace Durin;
	auto Graph = Durin::AssetForge::Builtins::MakePBRSurfaceMaterialMRExpressions();
	Graph.Outputs.Get(EMaterialProperty::MP_Roughness).Connection = {};
	auto* Base = NewObject<DMaterial>();
	ASSERT_TRUE(Graph.Apply(*Base));
	ASSERT_TRUE(FinishMaterialCompileForTest(*Base));
	const auto Name = AssetForge::Builtins::MaterialParameters::RoughnessName();
	ASSERT_NE(Base->FindParameterDefinition(Name), nullptr);
	auto* Mesh = DStaticMesh::CreateDebugTriangle();
	Mesh->SetMaterialSlotDefaultMaterial(0, Base);
	auto* Component = NewObject<DStaticMeshComponent>();
	Component->SetStaticMesh(Mesh);
	Component->SetScalarParameterValueOnMaterials(Name, .25f);
	EXPECT_FALSE(Component->HasMaterialOverride(0));
	EXPECT_EQ(Component->GetMaterial(0), Base);
}
