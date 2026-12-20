#include <gtest/gtest.h>
#include "AssetRegistry/Scan.h"
#include "Misc/MountPaths.h"
#include "Misc/MountPathTestSupport.h"
#include "RenderingThread.h"
#include "Client/ViewportClient.h"
#include "Texture/Texture.h"
#include "Texture/Texture2D.h"
#include "RHITextureReference.h"
#include "DObject/Package.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "Materials/MaterialCompileTypes.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "Asset/AssetCompilingManager.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "Materials/MaterialShaderMap.h"
#include "ExplicitMaterialProgramTestFixture.h"
#include "MaterialTestSupport.h"
#include "MaterialResourceTestSupport.h"

#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialUpdateContext.h"


namespace
{
	template<typename TName>
	auto MakeExpandedMaterial(Durin::DObject* Outer, TName&& Name,
		Durin::EMaterialBlendMode BlendMode = Durin::EMaterialBlendMode::Opaque)
		-> Durin::DMaterial*
	{
		auto* Material = Durin::NewObject<Durin::DMaterial>(
			Outer ? Outer : Durin::GetTransientPackage(), std::forward<TName>(Name));
		if (!Material) return nullptr;
		if (BlendMode != Durin::EMaterialBlendMode::Opaque)
		{
			auto Properties = Material->GetStaticProperties();
			Properties.BlendMode = BlendMode;
			if (!Material->SetStaticProperties(Properties)) return nullptr;
		}
		const auto Applied = Durin::Testing::MakePBRMaterialExpressionsForTest().Apply(*Material);
		if (!Applied) { ADD_FAILURE() << Durin::FormatMaterialProgramDiagnostics(Applied.Diagnostics); return nullptr; }
		if (!FinishMaterialCompileForTest(*Material)) { ADD_FAILURE() << FormatMaterialProgramDiagnostics(Material->GetMaterialCompileDiagnostics()); return nullptr; }
		return Material;
	}

	auto CanRender(const Durin::FMaterialRenderProxyRef& Target) -> bool
	{
		return Durin::Testing::ReadMaterialProxy(Target, [](const Durin::FMaterialRenderProxy& Proxy) {
			return Proxy.EvaluateUniformExpressions_RenderThread();
		});
	}
}

TEST(FMaterialRenderProxyTests, DefaultProxyFollowsQualityWithoutRetargetingPinnedPreview)
{
	using namespace Durin;
	FRenderSceneHarness Harness;
	auto* Material = MakeExpandedMaterial(nullptr, "PinnedPreview");
	ASSERT_TRUE(Material);
	const auto Level = Harness.Scene->GetFeatureLevel();
	const auto Original = GetMaterialQualityLevel();
	const auto Alternate = Original == EMaterialQualityLevel::High ? EMaterialQualityLevel::Low : EMaterialQualityLevel::High;
	Material->CacheResourceShadersForRendering(Level, Alternate, EMaterialShaderPrecompileMode::Synchronous);
	const auto Initial = Material->GetGameThreadShaderMap(Level, Original);
	const auto Other = Material->GetGameThreadShaderMap(Level, Alternate);
	ASSERT_TRUE(Initial && Other && Initial != Other);
	const auto Default = Material->GetRenderProxy();
	const auto Pinned = Material->GetRenderProxy(Level, Original);
	ASSERT_TRUE(Default && Pinned && Default != Pinned);
	FViewportClient Preview;
	Preview.SetPostProcessMaterial(Material, Pinned);
	EXPECT_EQ(Testing::CaptureMaterialShaderMap(Default), Initial);
	EXPECT_EQ(Testing::CaptureMaterialShaderMap(Pinned), Initial);

	ASSERT_TRUE(SetMaterialQualityLevel(Alternate));
	EXPECT_EQ(Material->GetRenderProxy(), Default);
	EXPECT_EQ(Testing::CaptureMaterialShaderMap(Default), Other);
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(Preview.GetViewSettings().PostProcess.Material.get(), Pinned.GetReference());
	EXPECT_EQ(Material->GetRenderProxy(Level, Original), Pinned);
	EXPECT_EQ(Testing::CaptureMaterialShaderMap(Pinned), Initial);
	EXPECT_TRUE(SetMaterialQualityLevel(Original));
	EXPECT_EQ(Material->GetRenderProxy(), Default);
	EXPECT_EQ(Testing::CaptureMaterialShaderMap(Default), Initial);
	Preview.SetPostProcessMaterial(nullptr);
	MarkAsGarbage(Material);
}

TEST(FMaterialRenderProxyTests, SceneBindingRequestsTheInheritedPermutation)
{
	using namespace Durin;
	FRenderSceneHarness Harness;
	const auto Level = Harness.Scene->GetFeatureLevel();
	const auto Quality = GetMaterialQualityLevel() == EMaterialQualityLevel::High
		? EMaterialQualityLevel::Low : EMaterialQualityLevel::High;
	Harness.Scene->SetMaterialQualityOverride(Quality);
	auto* Parent = MakeExpandedMaterial(nullptr, "SceneDemandParent");
	ASSERT_TRUE(Parent);
	auto* Child = DMaterialInstanceDynamic::Create(Parent);
	ASSERT_TRUE(Child);
	const auto Retained = Child->GetRenderProxy(Level, Quality);
	ASSERT_TRUE(Retained);
	ASSERT_TRUE(RequestMaterialRecompile(*Parent));
	FAssetCompilingManager::Get().FinishAllCompilation();
	EXPECT_FALSE(Parent->GetMaterialResource(Level, Quality));

	auto* Component = Harness.CreateStaticMeshComponent("SceneDemandMesh");
	auto* Mesh = DStaticMesh::CreateDebugTriangle();
	ASSERT_TRUE(Component && Mesh);
	Component->SetStaticMesh(Mesh);
	Component->SetMaterial(0, Child);
	Component->RegisterComponent();
	WaitForRenderingThread();
	ASSERT_TRUE(RequestMaterialRecompile(*Parent));
	FAssetCompilingManager::Get().FinishAllCompilation();
	const auto Map = Parent->GetGameThreadShaderMap(Level, Quality);
	ASSERT_TRUE(Map);
	EXPECT_EQ(Testing::CaptureMaterialShaderMap(Retained), Map);
	Component->UnregisterComponent();
	WaitForRenderingThread();
	MarkAsGarbage(Mesh);
	AddToRoot(Child);
	MarkAsGarbage(Parent);
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_FALSE(Child->GetParent());
	EXPECT_EQ(Child->GetRenderProxy(Level, Quality), Retained);
	EXPECT_FALSE(CanRender(Retained));
	RemoveFromRoot(Child);
	MarkAsGarbage(Child);
}

TEST(FMaterialRenderProxyTests, LastStandaloneReleaseCancelsMaplessDemandOnEitherThread)
{
	using namespace Durin;
	std::vector<std::weak_ptr<FMaterialResource>> Installed;
	{
		FRenderSceneHarness Harness;
		for (bool Initialized : {false, true})
			for (bool DropOnRT : {false, true})
			{
				auto Proxy = MakeRefCount<FMaterialRenderProxy>();
				EnqueueRenderCommand("RequestWithoutMap", [&](FRHICommandListImmediate& Commands) {
					auto Resource = std::make_shared<FMaterialResource>(FMaterialCompilationConfiguration{});
					Installed.emplace_back(Resource);
					Proxy->SetMaterial_RenderThread(Resource, {});
					if (Initialized) Proxy->InitResource(Commands);
					EXPECT_FALSE(Proxy->EvaluateUniformExpressions_RenderThread());
					if (DropOnRT) Proxy = nullptr;
				});
				WaitForRenderingThread();
				// Otherwise the GT drops the last reference at the end of this iteration.
			}
	}
	for (const auto& Resource : Installed) EXPECT_TRUE(Resource.expired());
}

TEST(FMaterialRenderProxyTests, TextureFenceCoversEitherOwnerOrder)
{
	using namespace Durin;
	FRenderSceneHarness Harness;
	auto* TextureOuter = NewObject<DTexture2D>();
	auto* InnerOwner = NewObject<DMaterial>(TextureOuter);
	auto* OwnerOuter = NewObject<DMaterial>();
	auto* InnerTexture = NewObject<DTexture2D>(OwnerOuter);
	const auto InnerProxy = InnerOwner->GetRenderProxy();
	const auto OuterProxy = OwnerOuter->GetRenderProxy();
	auto Gate = std::make_shared<std::atomic<bool>>(false);
	EnqueueRenderCommand("HoldUndrawnParameters", [Gate](FRHICommandListImmediate&) { Gate->wait(false); });
	auto Bind = [](FMaterialRenderProxy& Proxy, DTexture* Texture) {
		FMaterialInstanceParameterSet Values;
		Values.SetParameter(0, FMaterialParameterValue::MakeTexture(Texture));
		Proxy.SetMaterial_GameThread(nullptr, std::move(Values));
	};
	Bind(*InnerProxy, TextureOuter);
	Bind(*OuterProxy, InnerTexture);
	const auto Pinned = OwnerOuter->GetRenderProxy(Harness.Scene->GetFeatureLevel(), EMaterialQualityLevel::Low);
	Bind(*Pinned, InnerTexture);
	MarkObjectHierarchyAsGarbage(TextureOuter);
	MarkObjectHierarchyAsGarbage(OwnerOuter);
	CollectGarbage(EObjectFlags::Standalone, false);
	EXPECT_TRUE(IsIncrementalPurgePending());
	EXPECT_FALSE(TextureOuter->IsReadyForFinishDestroy());
	EXPECT_FALSE(InnerTexture->IsReadyForFinishDestroy());
	Gate->store(true);
	Gate->notify_all();
	IncrementalPurgeGarbage(false);
	EnqueueRenderCommand("CheckUndrawnRetirement", [=](FRHICommandListImmediate&) {
		for (const auto& Proxy : {InnerProxy, OuterProxy, Pinned})
		{
			EXPECT_FALSE(Proxy->IsInitialized());
			auto Resource = std::make_shared<FMaterialResource>(FMaterialCompilationConfiguration{});
			Resource->SetRenderingThreadShaderMap(std::make_shared<FMaterialShaderMap>(), {}, false);
			Proxy->SetMaterial_RenderThread(Resource, {});
			EXPECT_NE(Proxy->GetMaterialNoFallback(Proxy->GetFeatureLevel()), Resource.get());
			EXPECT_FALSE(Proxy->EvaluateUniformExpressions_RenderThread());
		}
	});
	WaitForRenderingThread();
}

TEST(FMaterialRenderProxyTests, ResourcePublishesWithoutAProxyAndRetiresInCommandOrder)
{
	using namespace Durin;
	FRenderSceneHarness Harness;
	auto* Asset = MakeExpandedMaterial(nullptr, "ResourceLifetime");
	ASSERT_TRUE(Asset);
	const auto Level = Harness.Scene->GetFeatureLevel();
	constexpr auto Low = EMaterialQualityLevel::Low;
	Asset->CacheResourceShadersForRendering(Level, Low, EMaterialShaderPrecompileMode::Synchronous);
	const auto* Configured = Asset->GetMaterialResource(Level, Low);
	ASSERT_TRUE(Configured);
	auto Resource = Configured->shared_from_this();
	const auto Map = Resource->GetGameThreadShaderMap();
	ASSERT_TRUE(Map);
	EnqueueRenderCommand("CheckUnboundMaterialResource", [Resource, Map](FRHICommandListImmediate&) {
		EXPECT_EQ(Resource->GetRenderingThreadShaderMap(), Map);
		EXPECT_TRUE(Resource->IsRenderingThreadShaderMapComplete());
	});
	auto Proxy = Asset->GetRenderProxy(Level, Low);
	auto Temporary = Proxy;
	Temporary = nullptr;
	EnqueueRenderCommand("CheckQueuedMaterialBeforeRelease", [Resource, Proxy, Map](FRHICommandListImmediate&) {
		const auto* Data = Proxy->GetMaterialNoFallback(Proxy->GetFeatureLevel());
		ASSERT_TRUE(Data);
		EXPECT_EQ(Data->GetRenderingThreadShaderMap(), Map);
		EXPECT_EQ(Resource->GetRenderingThreadShaderMap(), Map);
		ASSERT_TRUE(Proxy->EvaluateUniformExpressions_RenderThread());
	});
	MarkAsGarbage(Asset);
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_FALSE(Resource->GetMaterialInterface());
	EXPECT_FALSE(Resource->GetGameThreadShaderMap());
	const std::weak_ptr<const FMaterial> Retained = Resource;
	// A late non-null installation must not resurrect the retired resource.
	Proxy->SetMaterial_GameThread(Resource, {});
	Resource.reset();
	EnqueueRenderCommand("CheckDetachedMaterialResource", [Proxy](FRHICommandListImmediate&) {
		EXPECT_FALSE(Proxy->EvaluateUniformExpressions_RenderThread());
		EXPECT_FALSE(Proxy->GetMaterialNoFallback(Proxy->GetFeatureLevel()));
	});
	WaitForRenderingThread();
	EXPECT_TRUE(Retained.expired());
}

TEST(FMaterialRenderProxyTests, RejectsOutOfRangeAndMistypedParameterWrites)
{
	using namespace Durin;
	FRenderSceneHarness Harness;
	auto* Material = MakeExpandedMaterial(nullptr, "InvalidFields");
	ASSERT_TRUE(Material);
	const auto Map = Material->GetGameThreadShaderMap();
	ASSERT_TRUE(Map);
	const auto Field = Map->FindParameterField({.Name = "Roughness"});
	ASSERT_TRUE(Field);
	EnqueueRenderCommand("RejectInvalidFields", [Proxy = Material->GetRenderProxy(), Index = *Field](FRHICommandListImmediate&) {
		const auto* Current = Proxy->GetMaterialNoFallback(Proxy->GetFeatureLevel());
		ASSERT_TRUE(Current);
		const auto Resource = Current->shared_from_this();
		FMaterialInstanceParameterSet Invalid;
		Invalid.SetParameter(UINT32_MAX, 0.5f);
		Proxy->SetMaterial_RenderThread(Resource, std::move(Invalid));
		EXPECT_FALSE(Proxy->EvaluateUniformExpressions_RenderThread());

		Proxy->SetMaterial_RenderThread(Resource, {});
		Proxy->UpdateParameter_RenderThread(Index, FVector2(0.1, 0.2));
		EXPECT_FALSE(Proxy->EvaluateUniformExpressions_RenderThread());
	});
	WaitForRenderingThread();
	MarkAsGarbage(Material);
}

TEST(FMaterialRenderProxyTests, StructuralUpdatesRetireSharedSceneBindingsOnceBeforeReuse)
{
	using namespace Durin;
	FRenderSceneHarness Harness;
	auto* Parent = MakeExpandedMaterial(nullptr, "BatchedParent");
	ASSERT_TRUE(Parent);
	auto* Child = DMaterialInstanceDynamic::Create(Parent);
	ASSERT_TRUE(Child);
	auto* Mesh = DStaticMesh::CreateDebugTriangle();
	ASSERT_TRUE(Mesh);
	auto* First = Harness.CreateStaticMeshComponent("BatchedFirst");
	auto* Second = Harness.CreateStaticMeshComponent("BatchedSecond");
	ASSERT_TRUE(First && Second);
	First->SetStaticMesh(Mesh);
	Second->SetStaticMesh(Mesh);
	First->SetMaterial(0, Parent);
	Second->SetMaterial(0, Child);
	First->RegisterComponent();
	Second->RegisterComponent();
	auto A = Parent->GetRenderProxy(Harness.Scene->GetFeatureLevel());
	auto B = Child->GetRenderProxy(Harness.Scene->GetFeatureLevel());
	ASSERT_TRUE(A && B && A.GetReference() != B.GetReference());
	uint64 OcclusionRevision = 0;
	auto Revision = [&] {
		uint64 Result = 0;
		EnqueueRenderCommand("ReadMaterialSceneRevision", [&](FRHICommandListImmediate&) {
			Harness.Scene->UpdateAllPrimitiveSceneInfos();
			Result = Harness.Scene->GetHitProxyRevision_RenderThread();
			OcclusionRevision = Harness.Scene->GetOcclusionRevision_RenderThread();
		});
		WaitForRenderingThread();
		return Result;
	};
	// Switching to an equivalent resource must keep recorded draws valid.
	ASSERT_TRUE(CanRender(A));
	const auto CompatibleRevision = Revision();
	const auto CompatibleOcclusion = OcclusionRevision;
	auto Resource = std::make_shared<FMaterialResource>(FMaterialCompilationConfiguration{});
	const auto Parameters = Parent->GetMaterialRenderParameters();
	EnqueueRenderCommand("SwitchEquivalentMaterial", [A, Resource, Parameters](FRHICommandListImmediate&) {
		const auto* Current = A->GetMaterialNoFallback(A->GetFeatureLevel());
		ASSERT_TRUE(Current);
		Resource->SetRenderingThreadShaderMap(Current->GetRenderingThreadShaderMap(), Current->GetRenderingThreadProperties(), false);
		A->SetMaterial_RenderThread(Resource, Parameters);
		EXPECT_EQ(A->GetMaterialNoFallback(A->GetFeatureLevel()), Resource.get());
	});
	EXPECT_EQ(Revision(), CompatibleRevision);
	EXPECT_EQ(OcclusionRevision, CompatibleOcclusion);
	ASSERT_TRUE(CanRender(A));
	EnqueueRenderCommand("ClearInstalledMapInPlace", [A, Resource, Parameters](FRHICommandListImmediate&) {
		Resource->SetRenderingThreadShaderMap(nullptr, Resource->GetRenderingThreadProperties(), true);
		A->SetMaterial_RenderThread(Resource, Parameters);
		EXPECT_FALSE(A->HasStableOpaqueDepth_RenderThread());
	});
	EXPECT_EQ(Revision(), CompatibleRevision + 1);
	EXPECT_EQ(OcclusionRevision, CompatibleOcclusion + 1);
	EXPECT_FALSE(CanRender(A));
	// The batch must merge the child's history invalidation with the parent retirement.
	ASSERT_TRUE(Child->SetScalarParameterValue("Metallic", 0.875f));
	const auto Before = Revision();
	const auto OcclusionBefore = OcclusionRevision;
	{
		FMaterialUpdateContext Updates;
		Updates.AddMaterialInterface(Child);
		Updates.AddMaterialInterface(Parent);
		Updates.AddMaterialInterface(Child);
		EXPECT_TRUE(First->HasSceneProxy());
		EXPECT_TRUE(Second->HasSceneProxy());
	}
	EXPECT_EQ(Revision(), Before + 1);
	EXPECT_EQ(OcclusionRevision, OcclusionBefore + 1);
	EXPECT_TRUE(CanRender(A));
	EXPECT_TRUE(CanRender(B));
	ASSERT_TRUE(Child->SetScalarParameterValue("Metallic", 0.375f));
	EXPECT_EQ(Revision(), Before + 1);
	// An identical Set or missing Clear must not turn a numeric edit into a full rebind.
	EnqueueRenderCommand("ValidateChildDepth", [B](FRHICommandListImmediate&) {
		EXPECT_TRUE(B->HasStableOpaqueDepth_RenderThread());
	});
	const auto StableRevision = Revision();
	const auto StableOcclusion = OcclusionRevision;
	const std::array Mixed{
		FMaterialDynamicParameterUpdate::ClearByInfo({.Name = "Missing"}),
		FMaterialDynamicParameterUpdate::SetByInfo({.Name = "Metallic"}, FMaterialParameterValue::MakeScalar(0.375f)),
		FMaterialDynamicParameterUpdate::SetByInfo({.Name = "Roughness"}, FMaterialParameterValue::MakeScalar(0.625f))};
	ASSERT_TRUE(Child->ApplyDynamicParameterUpdates(Mixed));
	EXPECT_EQ(Revision(), StableRevision);
	EXPECT_EQ(OcclusionRevision, StableOcclusion);
	ASSERT_TRUE(Parent->SetScalarParameterValue("Metallic", 0.8125f));
	float Value = 0;
	ASSERT_TRUE(Child->GetScalarParameterValue("Metallic", Value));
	EXPECT_FLOAT_EQ(Value, 0.375f);
	ASSERT_TRUE(Child->ClearParameterValueByInfo({.Name = "Metallic"}));
	ASSERT_TRUE(Child->GetScalarParameterValue("Metallic", Value));
	EXPECT_FLOAT_EQ(Value, 0.8125f);
	ASSERT_TRUE(Child->GetScalarParameterValue("Roughness", Value));
	EXPECT_FLOAT_EQ(Value, 0.625f);
	// The production edit path must include both configured proxies in one update.
	auto Properties = Parent->GetStaticProperties();
	Properties.DepthWritePolicy = EMaterialDepthWritePolicy::Disabled;
	ASSERT_TRUE(Parent->SetStaticProperties(Properties));
	EXPECT_EQ(Revision(), Before + 2);
	EnqueueRenderCommand("CheckDepthPolicy", [A, B](FRHICommandListImmediate&) {
		for (const auto& Proxy : {A, B})
		{
			const auto* Material = Proxy->GetMaterialNoFallback(Proxy->GetFeatureLevel());
			ASSERT_TRUE(Material);
			EXPECT_EQ(Material->GetDepthWritePolicy(), EMaterialDepthWritePolicy::Disabled);
		}
	});
	WaitForRenderingThread();
	Second->UnregisterComponent();
	const auto Detached = Revision();
	Parent->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	Properties.BlendMode = EMaterialBlendMode::Masked;
	ASSERT_TRUE(Parent->SetStaticProperties(Properties));
	EXPECT_EQ(Revision(), Detached + 1);
	EXPECT_FALSE(CanRender(A));
	EXPECT_FALSE(CanRender(B));
	First->UnregisterComponent();
	A = nullptr;
	B = nullptr;
	MarkAsGarbage(Mesh);
	MarkAsGarbage(Child);
	MarkAsGarbage(Parent);
}

TEST(FMaterialRenderProxyTests, RecompiledParentRebindsDynamicOverrideToShiftedField)
{
	using namespace Durin;
	FRenderSceneHarness Harness;
	auto* Parent = MakeExpandedMaterial(nullptr, "ShiftedMaterialFields");
	ASSERT_NE(Parent, nullptr);
	auto* Dynamic = DMaterialInstanceDynamic::Create(Parent);
	ASSERT_NE(Dynamic, nullptr);
	const FMaterialParameterInfo Metallic{.Name = "Metallic"};
	auto Proxy = Dynamic->GetRenderProxy();
	ASSERT_TRUE(Dynamic->SetScalarParameterValue(Metallic.Name, 0.375f));
	const auto Initial = Dynamic->GetGameThreadShaderMap();
	ASSERT_TRUE(Initial);
	EnqueueRenderCommand("CheckInheritedMaterialSelection", [Proxy, ParentProxy = Parent->GetRenderProxy()](FRHICommandListImmediate&) {
		const FMaterialRenderProxy* Selected = nullptr;
		const auto Level = Proxy->GetFeatureLevel();
		const auto& Material = Proxy->GetMaterialWithFallback(Level, Selected);
		EXPECT_EQ(&Material, ParentProxy->GetMaterialNoFallback(Level));
		EXPECT_EQ(Selected, Proxy.GetReference());
	});
	WaitForRenderingThread();
	const auto OldField = Initial->FindParameterField(Metallic);
	ASSERT_TRUE(OldField);

	auto Graph = Testing::MakePBRMaterialExpressionsForTest();
	for (const auto& Node : Graph.Expressions)
		if (auto* Scalar = Cast<DMaterialExpressionScalarParameter>(Node.Get()); Scalar && Scalar->Metadata.Name == FName("Roughness"))
			Scalar->Metadata.Name = "BeforeMetallic";
	ASSERT_TRUE(Graph.Apply(*Parent));
	ASSERT_TRUE(FinishMaterialCompileForTest(*Parent));
	const auto Rebound = Dynamic->GetGameThreadShaderMap();
	ASSERT_TRUE(Rebound);
	const auto NewField = Rebound->FindParameterField(Metallic);
	ASSERT_TRUE(NewField);
	ASSERT_NE(*OldField, *NewField);
	FMaterialParameterValue Value;
	ASSERT_TRUE(Dynamic->GetMaterialRenderParameters().GetParameterValue(*NewField, Value));
	EXPECT_FLOAT_EQ(Value.GetScalar(), 0.375f);
	ASSERT_TRUE(Dynamic->SetScalarParameterValue(Metallic.Name, 0.625f));
	ASSERT_TRUE(Dynamic->GetMaterialRenderParameters().GetParameterValue(*NewField, Value));
	EXPECT_FLOAT_EQ(Value.GetScalar(), 0.625f);

	Proxy = nullptr;
	MarkAsGarbage(Dynamic);
	MarkAsGarbage(Parent);
}

TEST(FMaterialRenderProxyTests, MixedBatchResolvesOnlyActiveFieldsForEachPinnedLayout)
{
	using namespace Durin;
	FRenderSceneHarness Harness;
	auto* Base = NewObject<DMaterial>();
	auto* Low = NewObject<DMaterialExpressionScalarParameter>(Base);
	auto* High = NewObject<DMaterialExpressionScalarParameter>(Base);
	auto* Switch = NewObject<DMaterialExpressionFeatureLevelSwitch>(Base);
	Low->Id = FGuid::NewGuid();
	Low->Metadata = {.Id = FGuid::NewGuid(), .Name = "Mobile"};
	Low->DefaultValue = 0.25f;
	High->Id = FGuid::NewGuid();
	High->Metadata = {.Id = FGuid::NewGuid(), .Name = "Desktop"};
	High->DefaultValue = 0.5f;
	Switch->Id = FGuid::NewGuid();
	Switch->DefaultValue.Connection = {Low};
	Switch->SM5 = {High};
	Switch->SM6 = {High};
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_Roughness) = {Switch};
	ASSERT_TRUE(Base->SetMaterialExpressions(std::array<DMaterialExpression*, 3>{Low, High, Switch}, Outputs));
	ASSERT_TRUE(FinishMaterialCompileForTest(*Base));
	Base->CacheResourceShadersForRendering(ERHIFeatureLevel::ES3_1, EMaterialShaderPrecompileMode::Synchronous);
	auto* Child = DMaterialInstanceDynamic::Create(Base);
	ASSERT_TRUE(Child);
	const auto Check = [Child](ERHIFeatureLevel Level, FName Name, float Expected) {
		const auto Map = Child->GetGameThreadShaderMap(Level);
		ASSERT_TRUE(Map);
		const auto Field = Map->FindParameterField({.Name = Name});
		ASSERT_TRUE(Field);
		FMaterialParameterValue Value;
		ASSERT_TRUE(Child->GetMaterialRenderParameters(Level).GetParameterValue(*Field, Value));
		EXPECT_FLOAT_EQ(Value.GetScalar(), Expected);
	};
	ASSERT_TRUE(Child->SetScalarParameterValue("Mobile", 0.75f));
	Check(ERHIFeatureLevel::SM5, "Desktop", 0.5f);
	Check(ERHIFeatureLevel::ES3_1, "Mobile", 0.75f);
	const std::array Batch{
		FMaterialDynamicParameterUpdate::ClearByInfo({.Name = "Mobile"}),
		FMaterialDynamicParameterUpdate::SetByInfo({.Name = "Desktop"}, FMaterialParameterValue::MakeScalar(0.875f))};
	ASSERT_TRUE(Child->ApplyDynamicParameterUpdates(Batch));
	Check(ERHIFeatureLevel::ES3_1, "Mobile", 0.25f);
	Check(ERHIFeatureLevel::SM5, "Desktop", 0.875f);
	MarkAsGarbage(Child);
	MarkAsGarbage(Base);
}

TEST(FMaterialRenderProxyTests, ParentProgramChangesReevaluateDormantOverrides)
{
	FRenderSceneHarness Harness;
	auto* Base = MakeExpandedMaterial(nullptr, "ChangingContract");
	ASSERT_NE(Base, nullptr);
	auto* Instance = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base));
	ASSERT_TRUE(Instance->SetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(), Durin::FVector3(0.1, 0.3, 0.8)));
	auto Proxy = Instance->GetRenderProxy();
	ASSERT_TRUE(CanRender(Proxy));
	auto Validation = Base->SetMaterialExpressions({}, {});
	ASSERT_TRUE(Validation);
	ASSERT_TRUE(CanRender(Proxy));
	EXPECT_FALSE(Instance->SetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(), Durin::FVector3(0.9)));
	EXPECT_TRUE(Instance->IsParameterValueOrphanByInfo({.Name = Durin::AssetForge::Builtins::MaterialParameters::BaseColorName()}));
	ASSERT_TRUE((Validation = Durin::Testing::MakePBRMaterialExpressionsForTest().Apply(*Base)));
	ASSERT_TRUE(CanRender(Proxy));
	Durin::FVector3 Color;
	ASSERT_TRUE(Instance->GetVectorParameterValue("BaseColor", Color));
	EXPECT_EQ(Durin::FVector3f(Color), Durin::FVector3f(0.1f, 0.3f, 0.8f));
	Proxy = nullptr;
	Durin::MarkAsGarbage(Instance);
	Durin::MarkAsGarbage(Base);
}

TEST(FMaterialRenderProxyTests, TemplateIdentitiesDoNotOverrideEditedDeclarations)
{
	FRenderSceneHarness Harness;
	auto* Base = Durin::NewObject<Durin::DMaterial>();
	auto Definitions = Durin::AssetForge::Builtins::MakePBRMaterialParameterDefinitions();
	for (auto& Definition : Definitions)
	{
		if (Definition.Name == Durin::AssetForge::Builtins::MaterialParameters::RoughnessName())
		{
			Definition.MaximumValue = 4.0f;
			Definition.Value = Durin::FMaterialParameterValue::MakeScalar(2.5f);
		}
	}
	auto Graph = Durin::Testing::MakePBRMaterialExpressionsForTest();
	Graph.SetParameterDefaults(Definitions);
	for (auto& Expression : Graph.Expressions)
	{
		if (auto* Scalar = Durin::Cast<Durin::DMaterialExpressionScalarParameter>(Expression.Get());
			Scalar && Scalar->Metadata.Name == Durin::AssetForge::Builtins::MaterialParameters::RoughnessName()) Scalar->MaximumValue = 4.f;
	}
	ASSERT_TRUE(Graph.Apply(*Base));
	ASSERT_TRUE(FinishMaterialCompileForTest(*Base));
	float Roughness = 0;
	ASSERT_TRUE(Base->GetScalarParameterValue("Roughness", Roughness));
	EXPECT_FLOAT_EQ(Roughness, 2.5f);
	Durin::MarkAsGarbage(Base);
}

TEST(FMaterialRenderProxyTests, NonFiniteUniformFallsBackUntilCorrected)
{
	using namespace Durin;
	Testing::FScopedMountRegistryFixture DefaultMounts;
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(RefreshAssetRegistry());
	FRenderSceneHarness Harness;
	auto* Material = MakeExpandedMaterial(nullptr, "NonFiniteUniform");
	ASSERT_TRUE(Material);
	const auto Field = Material->GetGameThreadShaderMap()->FindParameterField({.Name = "Roughness"});
	ASSERT_TRUE(Field);
	EnqueueRenderCommand("CheckInvalidUniformFallback", [Proxy = Material->GetRenderProxy(), Index = *Field](FRHICommandListImmediate&) {
		const auto Level = Proxy->GetFeatureLevel();
		const auto* Default = FMaterialRenderProxy::GetDefaultMaterial_RenderThread(Level);
		ASSERT_TRUE(Default);
		const FMaterialRenderProxy* Selected = nullptr;
		Proxy->GetMaterialWithFallback(Level, Selected);
		ASSERT_EQ(Selected, Proxy.GetReference());

		// Exercise the render boundary directly. Authored setters reject NaN before publication.
		Proxy->UpdateParameter_RenderThread(Index, std::numeric_limits<float>::quiet_NaN());
		EXPECT_FALSE(Proxy->EvaluateUniformExpressions_RenderThread());
		EXPECT_EQ(&Proxy->GetMaterialWithFallback(Level, Selected), Default->GetMaterialNoFallback(Level));
		EXPECT_EQ(Selected, Default);

		Proxy->UpdateParameter_RenderThread(Index, 0.375f);
		Proxy->GetMaterialWithFallback(Level, Selected);
		ASSERT_EQ(Selected, Proxy.GetReference());
		EXPECT_TRUE(Selected->EvaluateUniformExpressions_RenderThread());
	});
	WaitForRenderingThread();
	MarkAsGarbage(Material);
}

TEST(FMaterialRenderProxyTests, DescendantsResolveParentChangesLazilyAcrossMultipleGenerations)
{
	FRenderSceneHarness Harness;
	auto* FirstBase = MakeExpandedMaterial(
		nullptr, "ProxyChainFirstBase", Durin::EMaterialBlendMode::Translucent);
	ASSERT_NE(FirstBase, nullptr);
	auto* SecondBase = MakeExpandedMaterial(
		nullptr, "ProxyChainSecondBase", Durin::EMaterialBlendMode::Translucent);
	ASSERT_NE(SecondBase, nullptr);
	ASSERT_TRUE(FirstBase->SetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(),
		Durin::FVector3(0.1, 0.2, 0.3)));
	ASSERT_TRUE(SecondBase->SetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(),
		Durin::FVector3(0.7, 0.6, 0.5)));

	// Root, intermediate override, and leaf remain distinct generations. Depth
	// overflow and corrupt cycles have their own maximum-depth contract cases.
	constexpr uint32 ChainLength = 4;
	std::vector<Durin::DMaterialInstanceConstant*> Chain;
	Chain.reserve(ChainLength);
	Durin::DMaterialInterface* Parent = FirstBase;
	for (uint32 Index = 0; Index < ChainLength; ++Index)
	{
		auto* Instance = Durin::NewObject<Durin::DMaterialInstanceConstant>(
			Durin::GetTransientPackage(),
			Durin::FName(std::format("ProxyChainInstance{}", Index)));
		ASSERT_TRUE(Instance->SetParentEditorOnly(Parent));
		Chain.push_back(Instance);
		Parent = Instance;
	}

	Durin::DMaterialInstance* Leaf = Chain.back();
	Durin::FVector3 Color;
	ASSERT_TRUE(Leaf->GetVectorParameterValue("BaseColor", Color));
	EXPECT_EQ(Durin::FVector3f(Color), Durin::FVector3f(0.1f, 0.2f, 0.3f));

	ASSERT_TRUE(FirstBase->SetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(),
		Durin::FVector3(0.25, 0.45, 0.65)));
	ASSERT_TRUE(Leaf->GetVectorParameterValue("BaseColor", Color));
	EXPECT_EQ(Durin::FVector3f(Color), Durin::FVector3f(0.25f, 0.45f, 0.65f));

	ASSERT_TRUE(Chain.front()->SetParentEditorOnly(SecondBase));
	ASSERT_TRUE(Leaf->GetVectorParameterValue("BaseColor", Color));
	EXPECT_EQ(Durin::FVector3f(Color), Durin::FVector3f(0.7f, 0.6f, 0.5f));

	ASSERT_TRUE(Chain[ChainLength / 2]->SetScalarParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::OpacityName(), 0.35f));
	float Opacity = 0;
	ASSERT_TRUE(Leaf->GetScalarParameterValue("Opacity", Opacity));
	EXPECT_FLOAT_EQ(Opacity, 0.35f);

	for (auto It = Chain.rbegin(); It != Chain.rend(); ++It)
	{
		Durin::MarkAsGarbage(*It);
	}
	Durin::MarkAsGarbage(SecondBase);
	Durin::MarkAsGarbage(FirstBase);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialRenderProxyTests, DuplicateRetiresProxyAfterQueuedDrawPreparation)
{
	FRenderSceneHarness Harness;
	auto* Base = MakeExpandedMaterial(
		nullptr, "ProxyLifetimeBase", Durin::EMaterialBlendMode::Translucent);
	auto* Source = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_TRUE(Base->SetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(),
		Durin::FVector3(0.3, 0.5, 0.7)));
	ASSERT_TRUE(Source->SetParentEditorOnly(Base));
	ASSERT_TRUE(Source->SetScalarParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::OpacityName(), 0.45f));

	auto* Duplicate = Durin::Cast<Durin::DMaterialInstance>(
		Durin::DuplicateObject(
			Source, Durin::GetTransientPackage(), "ProxyLifetimeDuplicate").value());
	ASSERT_NE(Duplicate, nullptr);
	Durin::FMaterialRenderProxyRef DuplicateProxy =
		Duplicate->GetRenderProxy();
	Durin::EnqueueRenderCommand("PrepareDuplicateBeforeRetirement", [DuplicateProxy](Durin::FRHICommandListImmediate&) {
		EXPECT_TRUE(DuplicateProxy->EvaluateUniformExpressions_RenderThread());
	});

	Durin::MarkAsGarbage(Duplicate);
	Durin::MarkAsGarbage(Source);
	Durin::MarkAsGarbage(Base);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_FALSE(Durin::GDObjectArray.Contains(Duplicate));
	EXPECT_FALSE(Durin::GDObjectArray.Contains(Source));
	EXPECT_FALSE(Durin::GDObjectArray.Contains(Base));

	EXPECT_FALSE(CanRender(DuplicateProxy));

	DuplicateProxy = nullptr;
}

TEST(FMaterialRenderProxyTests, RemovingAndRestoringParentRetiresAndRecoversThePublishedMaterial)
{
	using namespace Durin;
	FRenderSceneHarness Harness;
	auto* Root = MakeExpandedMaterial(nullptr, "FailedCompileProxyRoot");
	ASSERT_TRUE(Root);
	auto* Instance = NewObject<DMaterialInstanceConstant>();
	ASSERT_TRUE(Instance->SetParentEditorOnly(Root));
	FAssetCompilingManager::Get().FinishAllCompilation();
	auto Proxy = Instance->GetRenderProxy();
	ASSERT_TRUE(CanRender(Proxy));

	ASSERT_TRUE(Instance->SetParentEditorOnly(nullptr));
	EXPECT_EQ(Instance->GetMaterialCompileStatus().State, EMaterialCompileState::Failed);
	EXPECT_FALSE(Instance->GetMaterialCompileDiagnostics().empty());
	EXPECT_FALSE(CanRender(Proxy));

	ASSERT_TRUE(Instance->SetParentEditorOnly(Root));
	FAssetCompilingManager::Get().FinishAllCompilation();
	ASSERT_TRUE(CanRender(Proxy));
	EXPECT_EQ(Testing::CaptureMaterialShaderMap(Proxy), Root->GetGameThreadShaderMap());
	MarkAsGarbage(Instance);
	MarkAsGarbage(Root);
}
