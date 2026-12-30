#include "SurfaceFunctionTestSupport.h"
#include "Materials/MaterialExpressionEditing.h"
#include "MaterialExpressionTestFactory.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Asset/SceneAssetImportData.h"
#include "DObject/Property.h"
#include "AssetRegistry/Scan.h"
#include "../../../MaterialTestGraph.h"
#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/ObjectLifecycle.h"
#include "Asset/PackageSerialization.h"
#include "DObject/DObjectArray.h"
#include "NativeDObjectTestSupport.h"
#include <gtest/gtest.h>
#include "Asset/AssetImportData.h"
#include "Texture/Texture.h"
#include "Texture/Texture2D.h"
#include "DObject/Package.h"
#include "Misc/UnifiedError.h"
#include "NativePackageUnloadTestSupport.h"
#include "Asset/Load.h"
#include "Materials/MaterialInstance.h"
#include "DObject/PackageCapture.h"
#include "Materials/MaterialObjectValidation.h"
#include "Misc/MountPathTestSupport.h"
#include "Asset/OfflinePreparation.h"
#include "NativeAssetTestSupport.h"

TEST(FMaterialInstanceTests, TypedValueAlternativesAndReferenceRewriting)
{
	using namespace Durin;
	auto Scalar = FMaterialParameterValue::MakeScalar(.5f);
	auto Vector2 = FMaterialParameterValue::MakeVector2(FVector2(1, 2));
	auto Vector3 = FMaterialParameterValue::MakeVector(FVector3(1, 2, 3));
	auto Vector4 = FMaterialParameterValue::MakeVector4(FVector4(1, 2, 3, 4));
	EXPECT_EQ(Scalar.GetType(), EMaterialParameterType::Scalar);
	EXPECT_EQ(Vector2.GetType(), EMaterialParameterType::Vector2);
	EXPECT_EQ(Vector3.GetType(), EMaterialParameterType::Vector);
	EXPECT_EQ(Vector4.GetType(), EMaterialParameterType::Vector4);
	Vector2.GetVector2().y = 5;
	EXPECT_EQ(Vector2, FMaterialParameterValue::MakeVector2(FVector2(1, 5)));
	EXPECT_NE(Vector3, Vector4);
	auto* Original = NewObject<DTexture2D>();
	auto* Replacement = NewObject<DTexture2D>();
	auto Texture = FMaterialParameterValue::MakeTexture(Original, {}, EMaterialTextureFallback::Black);
	class FRewrite final : public FReferenceCollector
	{
	public:
		DObject* Replacement = nullptr;
		uint32 Visits = 0;
		auto AddReferencedObject(DObject*& Object) -> void override { ++Visits; Object = Replacement; }
	} Collector;
	Collector.Replacement = Replacement;
	Scalar.AddReferencedObjects(Collector);
	Vector2.AddReferencedObjects(Collector);
	Vector3.AddReferencedObjects(Collector);
	Vector4.AddReferencedObjects(Collector);
	EXPECT_EQ(Collector.Visits, 0u);
	Texture.AddReferencedObjects(Collector);
	EXPECT_EQ(Collector.Visits, 1u);
	EXPECT_EQ(Texture.GetTexture().Texture.Get(), Replacement);
	EXPECT_EQ(Texture.GetTexture().TextureFallback, EMaterialTextureFallback::Black);
	Collector.Replacement = nullptr;
	Texture.AddReferencedObjects(Collector);
	EXPECT_EQ(Texture.GetTexture().Texture.Get(), nullptr);
	MarkAsGarbage(Original);
	MarkAsGarbage(Replacement);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialInstanceTests, TypedOverrideArraysRoundTripOrphansAndRejectCrossTypeDuplicates)
{
	using namespace Durin;
	FScopedOfflinePreparation Offline;
	const auto Root = Testing::CreateTestFixtureDirectory("TypedOverrides");
	const std::array Mounts{FMountPoint{.VirtualRoot = "/TypedOverrides/", .Owner = EMountOwner::Test,
		.Root = Root, .bAutoScan = true, .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid());
	ASSERT_TRUE(RefreshAssetRegistry());
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/TypedOverrides/Instance", Path));
	DMaterialInstanceConstant* Instance = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Instance));
	uint32 Index = 0;
	for (const auto Type : {EMaterialParameterType::Scalar, EMaterialParameterType::Vector4, EMaterialParameterType::Texture})
	{
		ASSERT_TRUE(VisitMaterialParameterValueType(Type, [&]<typename TRecord>() {
			auto* Property = Instance->GetClass()->FindPropertyByName(TRecord::PropertyName());
			if (!Property) return false;
			auto* Records = Property->template ContainerPtrToValuePtr<std::vector<TRecord>>(Instance);
			TRecord Record;
			Record.ParameterId = {0x47ddc368, 1, 2, ++Index};
			if constexpr (std::is_same_v<TRecord, FMaterialScalarParameterValue>) Record.Value = .75f;
			else if constexpr (std::is_same_v<TRecord, FMaterialTextureParameterValue>)
			{
				Record.Value.SamplerSource = ESamplerSourceMode::SharedClamp;
				Record.Value.TextureFallback = EMaterialTextureFallback::FlatRGNormal;
			}
			else
			{
				Record.Value = FVector4f(.25f);
			}
			Records->push_back(Record);
			return true;
		}));
	}
	ASSERT_TRUE(SavePackage(Instance->GetPackage()));
	auto Capture = [](const DMaterialInstance& Value) {
		std::vector<std::pair<FGuid, FMaterialParameterValue>> Result;
		Value.VisitLocalParameterOverrides([&](const auto&, const FGuid& Id, const FMaterialParameterValue& Local) { Result.emplace_back(Id, Local); });
		return Result;
	};
	const auto Before = Capture(*Instance);
	ASSERT_EQ(Before.size(), 3u);
	Instance->VisitLocalParameterOverrides([](const auto& Info, const FGuid& Id, const auto&) { EXPECT_FALSE(Info.IsGlobal()); EXPECT_TRUE(Id.IsValid()); });
	ASSERT_TRUE(UnloadPackage(Path));
	CollectGarbage(Durin::EObjectFlags::Standalone);
	Instance = nullptr;
	{
		auto LoadedValue = LoadObject<DMaterialInstanceConstant>(Testing::MakePackageLeafAssetObjectPathForTests(Path), Durin::EObjectLoadFlags::NoWarn);
		Instance = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	EXPECT_EQ(Capture(*Instance), Before);
	auto* Property = Instance->GetClass()->FindPropertyByName("VectorParameterValues");
	auto* Records = Property->ContainerPtrToValuePtr<std::vector<FMaterialVectorParameterValue>>(Instance);
	const auto Id = Records->front().ParameterId;
	Records->front().ParameterId = Before.front().first;
	FByteBuffer Rejected;
	EXPECT_FALSE(SerializeAssetPackageBytes(Instance->GetPackage(), Rejected));
	FPropertyEditProposal Proposal;
	Proposal.MemberProperty = Property;
	Proposal.DraftRootProperty = Property;
	Proposal.DraftRootContainer = Instance;
	const auto Edit = Instance->PreEditChangeProperty(Proposal);
	ASSERT_FALSE(Edit);
	EXPECT_EQ(Edit.error().Code, EObjectValidationError::PropertyRejected);
	EXPECT_EQ(Edit.error().PropertyName, "VectorParameterValues");
	ObjectPackage::FLinkerTables Linker;
	const auto Captured = CapturePackage(Instance->GetPackage(), Linker);
	ASSERT_FALSE(Captured);
	Records->front().ParameterId = Id;
	const auto FiniteValue = Records->front().Value;
	Records->front().Value.x = std::numeric_limits<float>::infinity();
	EXPECT_FALSE(Instance->PreEditChangeProperty(Proposal));
	EXPECT_FALSE(CapturePackage(Instance->GetPackage(), Linker));
	Records->front().Value = FiniteValue;
	const auto Resaved = SavePackageDetailed(Instance->GetPackage());
	ASSERT_TRUE(Resaved) << Resaved.Error->ToString();
	ASSERT_TRUE(UnloadPackage(Path));
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialInstanceTests, NamedOrphanRoundTripsAndClearsWithoutAnExpressionGuid)
{
	using namespace Durin;
	const auto Root = Testing::CreateTestFixtureDirectory("NamedMaterialOrphan");
	const std::array Mounts{FMountPoint{.VirtualRoot = "/NamedMaterialOrphan/", .Owner = EMountOwner::Test,
		.Root = Root, .bAutoScan = true, .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid());
	ASSERT_TRUE(RefreshAssetRegistry());
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/NamedMaterialOrphan/Instance", Path));
	DMaterialInstanceConstant* Instance = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Instance));
	auto* Property = Instance->GetClass()->FindPropertyByName(FMaterialScalarParameterValue::PropertyName());
	ASSERT_NE(Property, nullptr);
	const FMaterialParameterInfo Info{.Name = "LostParameter"};
	auto* Records = Property->ContainerPtrToValuePtr<std::vector<FMaterialScalarParameterValue>>(Instance);
	Records->push_back({.Value = .375f, .ParameterInfo = Info});
	ASSERT_TRUE(SavePackage(Instance->GetPackage()));
	ASSERT_TRUE(Testing::EnsurePackageNotResident(Path));
	Instance = LoadObject<DMaterialInstanceConstant>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
	ASSERT_NE(Instance, nullptr);
	FMaterialParameterValue Value;
	ASSERT_TRUE(Instance->GetLocalParameterValueByInfo(EMaterialParameterType::Scalar, Info, Value));
	EXPECT_FLOAT_EQ(Value.GetScalar(), .375f);
	EXPECT_TRUE(Instance->ClearParameterValueByInfo(EMaterialParameterType::Scalar, Info));
}

TEST(FMaterialInstanceTests, ParameterWritesRejectNonFiniteValuesWithoutMutation)
{
	using namespace Durin;
	auto* Base = NewObject<DMaterial>();
	Testing::FMaterialTestGraph Graph;
	Graph.Outputs.Get(EMaterialProperty::MP_Roughness) = {Graph.Parameter("Amount")};
	Graph.Outputs.Get(EMaterialProperty::MP_BaseColor) = {Graph.Parameter<DMaterialExpressionVector4Parameter>("Tint")};
	ASSERT_TRUE(Graph.ApplyTo(*Base));
	auto* Instance = NewObject<DMaterialInstanceConstant>();
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base));
	const FMaterialParameterInfo ScalarId{.Name = "Amount"};
	const FMaterialParameterInfo VectorId{.Name = "Tint"};
	ASSERT_TRUE(Instance->SetParameterValueByInfo(ScalarId, FMaterialParameterValue::MakeScalar(.25f)));
	uint64 Notifications = 0;
	const auto Listener = Instance->GetParameterChanges().AddLambda([&] { ++Notifications; });
	for (const auto Value : {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()})
	{
		const auto Result = Instance->SetParameterValueByInfo(ScalarId, FMaterialParameterValue::MakeScalar(Value));
		ASSERT_FALSE(Result);

		EXPECT_FALSE(Instance->SetParameterValueByInfo(VectorId, FMaterialParameterValue::MakeVector4({0, Value, 0, 1})));
	}
	EXPECT_FALSE(Instance->SetParameterValueByInfo(VectorId,
		FMaterialParameterValue::MakeVector4({std::numeric_limits<double>::max(), 0, 0, 1})));
	FMaterialParameterValue Stored;
	ASSERT_TRUE(Instance->GetLocalParameterValueByInfo(EMaterialParameterType::Scalar, ScalarId, Stored));
	EXPECT_FLOAT_EQ(Stored.GetScalar(), .25f);
	EXPECT_FALSE(Instance->HasLocalParameterValueByInfo(EMaterialParameterType::Vector4, VectorId));
	EXPECT_EQ(Notifications, 0u);
	Instance->GetParameterChanges().Remove(Listener);
	MarkAsGarbage(Instance);
	MarkAsGarbage(Base);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialInstanceTests, PerFieldPropertiesPreserveIntentAndResolveSourcesAcrossParents)
{
	auto* Root = Durin::NewObject<Durin::DMaterial>();
	Root->SetEditCompileMode(Durin::EMaterialEditCompileMode::Manual);
	ASSERT_NE(Root, nullptr);
	auto* Parent = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	auto* Child = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_TRUE(Parent->SetParentEditorOnly(Root));
	ASSERT_TRUE(Child->SetParentEditorOnly(Parent));
	Durin::FMaterialPropertyOverrides ParentOverrides;
	ParentOverrides.bOverrideTwoSided = true;
	ParentOverrides.Values.bTwoSided = true;
	ASSERT_TRUE(Parent->SetPropertyOverrides(ParentOverrides));
	Durin::FMaterialPropertyOverrides ChildOverrides;
	ChildOverrides.bOverrideOpacityMaskThreshold = true;
	ChildOverrides.Values.OpacityMaskThreshold = 0.75f;
	ChildOverrides.bOverrideBlendMode = true;
	ASSERT_TRUE(Child->SetPropertyOverrides(ChildOverrides));
	Durin::FResolvedMaterialProperties Resolved;
	std::expected<void, std::string> Error;
	ASSERT_TRUE((Error = Durin::ResolveMaterialProperties(*Child, Resolved))) << Error.error();
	EXPECT_TRUE(Resolved.Properties.bTwoSided);
	EXPECT_FLOAT_EQ(Resolved.Properties.OpacityMaskThreshold, 0.75f);
	auto RootProperties = Root->GetStaticProperties();
	RootProperties.OpacityMaskThreshold = 0.25f;
	ASSERT_TRUE(Root->SetStaticProperties(RootProperties));
	ChildOverrides.Values.BlendMode = Durin::EMaterialBlendMode::Masked;
	ASSERT_TRUE(Child->SetPropertyOverrides(ChildOverrides));
	EXPECT_FLOAT_EQ(Child->GetStaticProperties().OpacityMaskThreshold, 0.75f);
	ChildOverrides.bOverrideBlendMode = false;
	ChildOverrides.bOverrideOpacityMaskThreshold = false;
	ASSERT_TRUE(Child->SetPropertyOverrides(ChildOverrides));
	EXPECT_FLOAT_EQ(Child->GetStaticProperties().OpacityMaskThreshold, 0.25f);
	EXPECT_FLOAT_EQ(Child->GetPropertyOverrides().Values.OpacityMaskThreshold, 0.75f);
	EXPECT_EQ(Child->GetStaticProperties().BlendMode, Durin::EMaterialBlendMode::Opaque);
	ASSERT_TRUE(Child->SetParentEditorOnly(Root));
	EXPECT_FALSE(Child->GetStaticProperties().bTwoSided);
	auto* Duplicate = Durin::Cast<Durin::DMaterialInstance>(Durin::DuplicateObject(Child, Durin::GetTransientPackage(), "PropertyDuplicate").value());
	ASSERT_NE(Duplicate, nullptr);
	EXPECT_EQ(Duplicate->GetPropertyOverrides(), ChildOverrides);
	Durin::MarkAsGarbage(Duplicate);
	Durin::MarkAsGarbage(Child);
	Durin::MarkAsGarbage(Parent);
	Durin::MarkAsGarbage(Root);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialInstanceTests, PropertyResolutionRejectsDepthOverflowAndCorruptCycles)
{
	using namespace Durin;
	// Parent-depth validation does not require parameters or compiled shaders.
	FScopedOfflinePreparation Offline;
	auto* Root = NewObject<DMaterial>();
	ASSERT_NE(Root, nullptr);
	std::vector<DMaterialInstance*> Chain;
	DMaterialInterface* Previous = Root;
	for (uint32 Index = 1; Index < MaterialMaximumParentDepth; ++Index)
	{
		auto* Child = NewObject<DMaterialInstanceConstant>(Durin::GetTransientPackage(), FName(std::format("BoundedProperty{}", Index)));
		ASSERT_TRUE(Child->SetParentEditorOnly(Previous));
		Chain.push_back(Child);
		Previous = Child;
	}
	FResolvedMaterialProperties Resolved;
	std::expected<void, std::string> Error;
	ASSERT_TRUE((Error = ResolveMaterialProperties(*Previous, Resolved))) << Error.error();
	auto* Overflow = NewObject<DMaterialInstanceConstant>();
	EXPECT_FALSE(Overflow->SetParentEditorOnly(Previous));
	auto* ParentProperty = Chain.front()->GetClass()->FindPropertyByName("Parent");
	ASSERT_NE(ParentProperty, nullptr);
	*ParentProperty->ContainerPtrToValuePtr<TObjectPtr<DMaterialInterface>>(Chain.front()) = Chain.back();
	EXPECT_FALSE(Previous->ResolveShaderResourceOwner());
	EXPECT_FALSE(Previous->GetMaterial());
	const auto BeforeFailure = Resolved;
	ASSERT_FALSE((Error = ResolveMaterialProperties(*Previous, Resolved)));
	EXPECT_FALSE(Error.error().empty());
	EXPECT_EQ(Resolved.Properties, BeforeFailure.Properties);
	EXPECT_EQ(Resolved.Root, BeforeFailure.Root);
	EXPECT_EQ(Resolved.Sources, BeforeFailure.Sources);
	EXPECT_EQ(Resolved.ShaderProperties, BeforeFailure.ShaderProperties);
	*ParentProperty->ContainerPtrToValuePtr<TObjectPtr<DMaterialInterface>>(Chain.front()) = Root;
	for (auto* Child : Chain) MarkAsGarbage(Child);
	MarkAsGarbage(Overflow);
	MarkAsGarbage(Root);
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialInstanceTests, PerFieldOverridesRoundTrip)
{
	using namespace Durin;
	Testing::FScopedMountRegistryFixture MountRegistry;
	const auto Directory = Testing::GetTestWorkDirectory() / "PropertyOverridePackages";
	Testing::RemoveTestWorkDirectory(Directory);
	Testing::RegisterMountPointForTests("/PropertyOverridePackages/", Directory.generic_string() + "/");
	FPackagePath RootPath, InstancePath;
	ASSERT_TRUE(FPackagePath::TryCreate("/PropertyOverridePackages/Root", RootPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/PropertyOverridePackages/Instance", InstancePath));
	DMaterial* Root = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(RootPath, Root));
	ASSERT_TRUE(SavePackage(Root->GetPackage()));
	DMaterialInstanceConstant* Instance = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(InstancePath, Instance));
	ASSERT_TRUE(Instance->SetParentEditorOnly(Root));
	FMaterialPropertyOverrides Overrides;
	Overrides.bOverrideBlendMode = true;
	Overrides.bOverrideOpacityMaskThreshold = true;
	Overrides.Values.OpacityMaskThreshold = 0.75f;
	ASSERT_TRUE(Instance->SetPropertyOverrides(Overrides));
	ASSERT_TRUE(SavePackage(Instance->GetPackage()));
	ASSERT_TRUE(UnloadPackage(InstancePath));
	{
		auto LoadedValue = LoadObject<DMaterialInstanceConstant>(Testing::MakePackageLeafAssetObjectPathForTests(InstancePath), Durin::EObjectLoadFlags::NoWarn);
		Instance = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	EXPECT_EQ(Instance->GetPropertyOverrides(), Overrides);
	ASSERT_TRUE(UnloadPackage(InstancePath));
	// The same collection may release the now-unreferenced parent dependency.
	if (FindResidentPackage(RootPath)) ASSERT_TRUE(UnloadPackage(RootPath));
	EXPECT_EQ(FindResidentPackage(RootPath), nullptr);
}

TEST(FMaterialInstanceTests, MultiLevelResolutionReportsSupplyingSourceAndCurrentOverrideState)
{
	auto* Base = Durin::NewObject<Durin::DMaterial>();
	Durin::Testing::FMaterialTestGraph Graph;
	auto* Weight = Graph.Parameter("Weight");
	Weight->DefaultValue = 1.f;
	Graph.Outputs.Get(Durin::EMaterialProperty::MP_Roughness) = {Weight};
	ASSERT_TRUE(Graph.ApplyTo(*Base));
	auto* Parent = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	auto* Child = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_TRUE(Parent->SetParentEditorOnly(Base));
	ASSERT_TRUE(Child->SetParentEditorOnly(Parent));

	Durin::FResolvedMaterialParameter Resolved;
	ASSERT_TRUE(Child->ResolveParameterValueByInfo(Durin::EMaterialParameterType::Scalar, {.Name = "Weight"}, Resolved));
	EXPECT_EQ(Resolved.Source, Base);
	EXPECT_FALSE(Resolved.bHasLocalOverride);
	EXPECT_FLOAT_EQ(Resolved.Value.GetScalar(), 1.0f);

	ASSERT_TRUE(Parent->SetScalarParameterValue("Weight", 0.6f));
	ASSERT_TRUE(Child->ResolveParameterValueByInfo(Durin::EMaterialParameterType::Scalar, {.Name = "Weight"}, Resolved));
	EXPECT_EQ(Resolved.Source, Parent);
	EXPECT_FALSE(Resolved.bHasLocalOverride);
	EXPECT_FLOAT_EQ(Resolved.Value.GetScalar(), 0.6f);

	ASSERT_TRUE(Child->SetScalarParameterValue("Weight", 0.25f));
	ASSERT_TRUE(Child->ResolveParameterValueByInfo(Durin::EMaterialParameterType::Scalar, {.Name = "Weight"}, Resolved));
	EXPECT_EQ(Resolved.Source, Child);
	EXPECT_TRUE(Resolved.bHasLocalOverride);
	EXPECT_FLOAT_EQ(Resolved.Value.GetScalar(), 0.25f);

	Durin::MarkAsGarbage(Child);
	Durin::MarkAsGarbage(Parent);
	Durin::MarkAsGarbage(Base);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialInstanceTests, ParameterInfoFindsOverridesAcrossIndependentParentsAndTracksRenames)
{
	using namespace Durin;
	const FMaterialParameterInfo Info{.Name = "Metallic"};
	auto* Original = NewObject<DMaterial>();
	Testing::FMaterialTestGraph Graph;
	auto* Parameter = Graph.Parameter(Info.Name);
	Graph.Outputs.Get(EMaterialProperty::MP_Metallic) = {Parameter};
	ASSERT_TRUE(Graph.ApplyTo(*Original));
	auto* Replacement = NewObject<DMaterial>();
	const auto NewId = FGuid::NewGuid();
	Parameter->Metadata.Id = NewId;
	ASSERT_TRUE(Graph.ApplyTo(*Replacement));
	auto* Instance = NewObject<DMaterialInstanceConstant>();
	ASSERT_TRUE(Instance->SetParentEditorOnly(Original));
	const auto Value = FMaterialParameterValue::MakeScalar(.375f);
	ASSERT_TRUE(Instance->SetParameterValueByInfo(Info, Value));
	ASSERT_TRUE(Instance->SetParentEditorOnly(Replacement));
	FResolvedMaterialParameter Resolved;
	ASSERT_TRUE(Instance->ResolveParameterValueByInfo(EMaterialParameterType::Scalar, Info, Resolved));
	EXPECT_TRUE(Resolved.bHasLocalOverride);
	EXPECT_EQ(Resolved.Value, Value);
	EXPECT_EQ(Resolved.Definition->Id, NewId);
	const FMaterialParameterInfo Layer{.Name = Info.Name, .Association = EMaterialParameterAssociation::LayerParameter, .Index = 0};
	EXPECT_FALSE(Instance->SetParameterValueByInfo(Layer, Value));
	EXPECT_FALSE(Instance->ResolveParameterValueByInfo(EMaterialParameterType::Scalar, Layer, Resolved));
	const FMaterialParameterInfo Renamed{.Name = "MetalAmount"};
	Parameter->Metadata.Name = Renamed.Name;
	ASSERT_TRUE(Graph.ApplyTo(*Replacement));
	EXPECT_FALSE(Instance->ResolveParameterValueByInfo(EMaterialParameterType::Scalar, Info, Resolved));
	ASSERT_TRUE(Instance->ResolveParameterValueByInfo(EMaterialParameterType::Scalar, Renamed, Resolved));
	EXPECT_TRUE(Resolved.bHasLocalOverride);
	EXPECT_EQ(Resolved.Value, Value);
	EXPECT_TRUE(Instance->ClearParameterValueByInfo(EMaterialParameterType::Scalar, Renamed));
}

TEST(FMaterialInstanceTests, ReflectedInstanceOverrideKeepsNestedTextureReachable)
{
	auto* Base = Durin::NewObject<Durin::DMaterial>();
	Durin::Testing::FMaterialTestGraph Graph;
	auto* Sample = Graph.Parameter<Durin::DMaterialExpressionTextureSampleParameter2D>("Texture");
	Graph.Outputs.Get(Durin::EMaterialProperty::MP_BaseColor) = {Sample, 1};
	ASSERT_TRUE(Graph.ApplyTo(*Base));
	auto* Instance = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	Durin::DTexture2D* Texture = Durin::NewObject<Durin::DTexture2D>();
	const Durin::FObjectKey InstanceKey(Instance);
	const Durin::FObjectKey BaseKey(Base);
	const Durin::FObjectKey TextureKey(Texture);
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base));
	ASSERT_TRUE(Instance->SetTextureParameterValue("Texture", Texture));
	Durin::AddToRoot(Instance);

	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	ASSERT_EQ(Durin::GDObjectArray.Resolve(InstanceKey), Instance);
	ASSERT_EQ(Durin::GDObjectArray.Resolve(BaseKey), Base);
	ASSERT_EQ(Durin::GDObjectArray.Resolve(TextureKey), Texture);

	Durin::RemoveFromRoot(Instance);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Durin::GDObjectArray.Resolve(InstanceKey), nullptr);
	EXPECT_EQ(Durin::GDObjectArray.Resolve(BaseKey), nullptr);
	EXPECT_EQ(Durin::GDObjectArray.Resolve(TextureKey), nullptr);
}

TEST(FMaterialInstanceTests, ImportProvenanceRoundtripsWithoutChangingGraphOrCompileRevision)
{
	using namespace Durin;
	const auto Root = Testing::CreateTestFixtureDirectory("ImportProvenance");
	const std::array Mounts{FMountPoint{.VirtualRoot = "/ImportProvenance/", .Owner = EMountOwner::Test,
		.Root = Root, .bAutoScan = true, .bContentWritable = true}};
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid());
	ASSERT_TRUE(RefreshAssetRegistry());
	FPackagePath ParentPath, InstancePath;
	ASSERT_TRUE(FPackagePath::TryCreate("/ImportProvenance/Parent", ParentPath));
	ASSERT_TRUE(FPackagePath::TryCreate("/ImportProvenance/Instance", InstancePath));
	DMaterial* Parent = nullptr;
	DMaterialInstanceConstant* Instance = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(ParentPath, Parent));
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(InstancePath, Instance));
	Parent->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	ASSERT_TRUE(Instance->SetParentEditorOnly(Parent));
	const auto ExpressionCount = Parent->GetExpressionCollection().Expressions.size();
	const auto Revision = Parent->GetMaterialContentRevision();
	auto* ParentData = NewObject<DSceneAssetImportData>(Parent, "AssetImportData");
	ParentData->SourceIdentity = "source.gltf";
	ParentData->OutputIdentity = Parent->GetFName().ToString();
	ASSERT_TRUE(Parent->SetAssetImportData(*ParentData));

	auto* InstanceData = NewObject<DSceneAssetImportData>(Instance, "AssetImportData");
	InstanceData->SourceIdentity = "source.gltf";
	InstanceData->OutputIdentity = Instance->GetFName().ToString();
	ASSERT_TRUE(Instance->SetAssetImportData(*InstanceData));
	EXPECT_EQ(Parent->GetMaterialContentRevision(), Revision);
	EXPECT_EQ(Parent->GetExpressionCollection().Expressions.size(), ExpressionCount);
	EXPECT_TRUE(Parent->GetParameterDefinitions().empty());
	ASSERT_TRUE(SavePackage(Parent->GetPackage()));
	ASSERT_TRUE(SavePackage(Instance->GetPackage()));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(InstancePath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(ParentPath));
	CollectGarbage(Durin::EObjectFlags::Standalone);
	{
		auto LoadedValue = LoadObject<DMaterialInstanceConstant>(Testing::MakePackageLeafAssetObjectPathForTests(InstancePath), Durin::EObjectLoadFlags::NoWarn);
		Instance = LoadedValue;
		ASSERT_TRUE(LoadedValue);
	}
	Parent = Cast<DMaterial>(Instance->GetParent());
	ASSERT_NE(Parent, nullptr);
	for (DMaterialInterface* Asset : std::array<DMaterialInterface*, 2>{Parent, Instance})
	{
		const auto* Data = Cast<DSceneAssetImportData>(Asset->GetAssetImportData());
		ASSERT_TRUE(Data);
		EXPECT_EQ(Data->GetOuter(), Asset);
		EXPECT_EQ(Data->SourceIdentity, "source.gltf");
		EXPECT_EQ(Data->OutputIdentity, Asset->GetFName().ToString());
	}
	EXPECT_EQ(Parent->GetExpressionCollection().Expressions.size(), ExpressionCount);
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(InstancePath));
	ASSERT_TRUE(Durin::Testing::EnsurePackageNotResident(ParentPath));
	CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialInstanceTests, FunctionDefaultsAreReadOnlyThroughMaterialButAllowOverrides)
{
	using namespace Durin;
	TStrongObjectPtr<DMaterialFunction> Function(NewObject<DMaterialFunction>());
	TStrongObjectPtr<DMaterial> Base(NewObject<DMaterial>());
	TStrongObjectPtr<DMaterialInstanceConstant> Instance(NewObject<DMaterialInstanceConstant>());
	const auto Id = FGuid::NewGuid();
	ASSERT_TRUE(Testing::SetSurfaceWeight(*Function, Id, .25f));
	auto Call = Testing::MakeGraphExpression<DMaterialExpressionFunctionCall>();
	ASSERT_TRUE(Call->SetMaterialFunction(Function.Get()));
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_Roughness) = {Call.Get(), 0, Function->GetFunctionSignature().Outputs.front().Id};
	ASSERT_TRUE(Base->SetMaterialExpressions(std::array<DMaterialExpression*, 1>{Call.Get()}, Outputs));
	ASSERT_EQ(Base->GetParameterDefinitions().size(), 1u);
	EXPECT_FALSE(Base->SetScalarParameterValue("Weight", .25f));
	EXPECT_FALSE(Base->SetScalarParameterValue("Weight", .5f));
	EXPECT_FALSE(Base->SetParameterValueEditorOnly("Weight", FMaterialParameterMetadata(Base->GetParameterDefinitions().front().Value)));
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base.Get()));
	FResolvedMaterialParameter Resolved;
	ASSERT_TRUE(Instance->ResolveParameterValueByInfo(EMaterialParameterType::Scalar, {.Name = "Weight"}, Resolved));
	EXPECT_FLOAT_EQ(Resolved.Value.GetScalar(), .25f);
	const auto Override = Instance->SetScalarParameterValue("Weight", .75f);
	ASSERT_TRUE(Override) << Override.error();
	auto Local = Testing::MakeGraphExpression<DMaterialExpressionScalarParameter>();
	Local->Metadata = {.Id = FGuid::NewGuid(), .Name = "Weight", .GroupName = "Local"};
	Local->DefaultValue = .125f;
	ASSERT_TRUE(Base->SetMaterialExpressions(std::array<DMaterialExpression*, 2>{Call.Get(), Local.Get()}, Outputs));
	ASSERT_EQ(Base->GetParameterDefinitions().size(), 1u);
	EXPECT_EQ(Base->GetParameterDefinitions().front().GroupName, FName("Local"));
	ASSERT_TRUE(Instance->ResolveParameterValueByInfo(EMaterialParameterType::Scalar, {.Name = "Weight"}, Resolved));
	EXPECT_TRUE(Resolved.bHasLocalOverride);
	EXPECT_FLOAT_EQ(Resolved.Value.GetScalar(), .75f);
	ASSERT_TRUE(Base->SetMaterialExpressions(std::array<DMaterialExpression*, 1>{Call.Get()}, Outputs));
	ASSERT_TRUE(Testing::SetSurfaceWeight(*Function, Id, .5f));
	ASSERT_EQ(Base->GetParameterDefinitions().size(), 1u);
	EXPECT_FLOAT_EQ(Base->GetParameterDefinitions().front().Value.GetScalar(), .5f);
	ASSERT_TRUE(Instance->ResolveParameterValueByInfo(EMaterialParameterType::Scalar, {.Name = "Weight"}, Resolved));
	EXPECT_FLOAT_EQ(Resolved.Value.GetScalar(), .75f);
	auto* Stored = Cast<DMaterialExpressionScalarParameter>(Function->GetExpressionCollection().Expressions.front().Get());
	ASSERT_TRUE(Stored);
	Stored->Metadata.Name = "NewWeight";
	FMaterialExpressionEditing::Publish(*Function);
	ASSERT_TRUE(Instance->ResolveParameterValueByInfo(EMaterialParameterType::Scalar, {.Name = "NewWeight"}, Resolved));
	EXPECT_TRUE(Resolved.bHasLocalOverride);
	EXPECT_FLOAT_EQ(Resolved.Value.GetScalar(), .75f);
}
