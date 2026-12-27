#include "../../../../../Source/Runtime/Engine/Private/Materials/MaterialUniformExpressionTrace.h"
#include "AssetSceneVulkanTest.h"
#include "DObject/DObjectArray.h"
#include "DObject/ObjectLifecycle.h"
#include "AssetForge/Builtins/PBRSurfaceMaterial.h"
#include <gtest/gtest.h>
#include "AssetRegistry/Scan.h"
#include "Misc/MountPaths.h"
#include "Misc/MountPathTestSupport.h"
#include "RenderingThread.h"
#include "Tasks/Task.h"
#include "Client/ViewportClient.h"
#include "Texture/Texture.h"
#include "Texture/Texture2D.h"
#include "RHITextureReference.h"
#include "DObject/Package.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialExpressionArithmetic.h"
#include "Materials/MaterialCompileTypes.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "Asset/AssetCompilingManager.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "Materials/MaterialShaderMap.h"
#include "MaterialTestSupport.h"
#include "MaterialResourceTestSupport.h"
#include "NestedSurfaceTestFixture.h"
#include "TexturedSurfaceTestFixture.h"

#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialUpdateContext.h"

using FMaterialSceneVulkanTests = Durin::Testing::FAssetSceneVulkanTest;

namespace
{
	auto CanRender(const Durin::FMaterialRenderProxy* Target) -> bool
	{
		return Durin::Testing::ReadMaterialProxy(Target, [](const Durin::FMaterialRenderProxy& Proxy) {
			return Proxy.EvaluateUniformExpressions_RenderThread();
		});
	}
}

TEST_F(FMaterialSceneVulkanTests, DefaultProxyFollowsQualityWithoutRetargetingPinnedPreview)
{
	using namespace Durin;
	FRenderSceneHarness Harness;
	// View settings borrow the proxy. The preview owner keeps the asset alive across GC.
	TStrongObjectPtr<DMaterial> Material(MakeCompiledPBRMaterialForTest());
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
	Preview.SetViewSettings({.PostProcess = {.Materials = {FPostProcessMaterialNode(*Material, Level, Original)}}});
	EXPECT_EQ(Testing::CaptureMaterialShaderMap(Default), Initial);
	EXPECT_EQ(Testing::CaptureMaterialShaderMap(Pinned), Initial);

	ASSERT_TRUE(SetMaterialQualityLevel(Alternate));
	EXPECT_EQ(Material->GetRenderProxy(), Default);
	EXPECT_EQ(Testing::CaptureMaterialShaderMap(Default), Other);
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_EQ(Preview.GetViewSettings().PostProcess.Materials.front().GetProxy_GameThread(), Pinned);
	EXPECT_EQ(Material->GetRenderProxy(Level, Original), Pinned);
	EXPECT_EQ(Testing::CaptureMaterialShaderMap(Pinned), Initial);
	EXPECT_TRUE(SetMaterialQualityLevel(Original));
	EXPECT_EQ(Material->GetRenderProxy(), Default);
	EXPECT_EQ(Testing::CaptureMaterialShaderMap(Default), Initial);
	Preview.SetViewSettings({});
	MarkAsGarbage(Material.Get());
}

TEST_F(FMaterialSceneVulkanTests, PinnedQualityEditsAndParentReplacementPublishOnlyActiveInputs)
{
	using namespace Durin;
	FRenderSceneHarness Harness;
	const auto Level = Harness.Scene->GetFeatureLevel();
	constexpr auto Low = EMaterialQualityLevel::Low;
	constexpr auto High = EMaterialQualityLevel::High;
	const auto MakeParent = [&](float LowDefault, float HighDefault) {
		auto* Parent = NewObject<DMaterial>();
		auto* A = NewObject<DMaterialExpressionScalarParameter>();
		auto* B = NewObject<DMaterialExpressionScalarParameter>();
		A->Id = FGuid::NewGuid();
		B->Id = FGuid::NewGuid();
		A->Metadata = {.Id = FGuid::NewGuid(), .Name = "LowValue"};
		B->Metadata = {.Id = FGuid::NewGuid(), .Name = "HighValue"};
		A->DefaultValue = LowDefault;
		B->DefaultValue = HighDefault;
		auto* Switch = NewObject<DMaterialExpressionQualitySwitch>();
		Switch->Id = FGuid::NewGuid();
		Switch->Low = {A};
		Switch->High = {B};
		FMaterialRootInputs Outputs;
		Outputs.Get(EMaterialProperty::MP_Roughness) = {Switch};
		EXPECT_TRUE(Parent->SetMaterialExpressions(std::array<DMaterialExpression*, 3>{A, B, Switch}, Outputs));
		for (const auto Quality : {Low, High})
			Parent->CacheResourceShadersForRendering(Level, Quality, EMaterialShaderPrecompileMode::Synchronous);
		return Parent;
	};
	auto* Parent = NewObject<DMaterialInstanceConstant>();
	ASSERT_TRUE(Parent->SetParentEditorOnly(MakeParent(.1f, .2f)));
	auto* Child = DMaterialInstanceDynamic::Create(Parent);
	ASSERT_TRUE(Child);
	auto* A = Child->GetRenderProxy(Level, Low);
	auto* B = Child->GetRenderProxy(Level, High);
	const auto Check = [&](float ExpectedLow, float ExpectedHigh) {
		EnqueueRenderCommand("CheckPinnedValues", [=](FRHICommandListImmediate&) {
			for (auto* Proxy : {A, B})
			{
				ASSERT_TRUE(Proxy->EvaluateUniformExpressions_RenderThread());
				const auto Bytes = Proxy->GetUniformExpressionCache().GetRepresentation().GetUniformPayload();
				ASSERT_EQ(Bytes.size(), MaterialUniformHeaderBytes + 16);
				float Actual;
				std::memcpy(&Actual, Bytes.data() + MaterialUniformHeaderBytes, sizeof(Actual));
				EXPECT_FLOAT_EQ(Actual, Proxy == A ? ExpectedLow : ExpectedHigh);
			}
		});
		WaitForRenderingThread();
	};
	Check(.1f, .2f);
	ASSERT_TRUE(Child->SetScalarParameterValue("LowValue", .75f));
	Check(.75f, .2f);
	ASSERT_TRUE(Child->ClearParameterValueByInfo({.Name = "LowValue"}));
	Check(.1f, .2f);
	ASSERT_TRUE(Parent->SetParentEditorOnly(MakeParent(.3f, .4f)));
	Check(.3f, .4f);
	const std::array Updates{
		FMaterialDynamicParameterUpdate::SetByInfo({.Name = "HighValue"}, .6f),
		FMaterialDynamicParameterUpdate::SetByInfo({.Name = "LowValue"}, .5f)};
	ASSERT_TRUE(Child->ApplyDynamicParameterUpdates(Updates));
	Check(.5f, .6f);
}

TEST_F(FMaterialSceneVulkanTests, SceneBindingRequestsTheInheritedPermutation)
{
	using namespace Durin;
	FRenderSceneHarness Harness(EWorldType::Editor);
	const auto Level = Harness.Scene->GetFeatureLevel();
	const auto Quality = GetMaterialQualityLevel() == EMaterialQualityLevel::High
		? EMaterialQualityLevel::Low : EMaterialQualityLevel::High;
	Harness.Scene->SetMaterialQualityOverride(Quality);
	auto* Parent = MakeCompiledPBRMaterialForTest();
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
	Harness.World->SendAllEndOfFrameUpdates();
	WaitForRenderingThread();
	EXPECT_FALSE(Component->GetPSOPrecacheComponentData().IsPSOPrecacheCalled());
	ASSERT_TRUE(Parent->GetMaterialResource(Level, Quality));
	FAssetCompilingManager::Get().FinishAllCompilation();
	const auto Map = Parent->GetGameThreadShaderMap(Level, Quality);
	ASSERT_TRUE(Map);
	EXPECT_EQ(Testing::CaptureMaterialShaderMap(Retained), Map);
	Component->UnregisterComponent();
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

TEST_F(FMaterialSceneVulkanTests, StandaloneOwnerCancelsMaplessDemandOnEitherThread)
{
	using namespace Durin;
	std::vector<std::weak_ptr<FMaterialResource>> Installed;
	{
		FRenderSceneHarness Harness;
		for (bool Initialized : {false, true})
			for (bool DropOnRT : {false, true})
			{
				auto Proxy = FMaterialRenderProxy::Create();
				EnqueueRenderCommand("RequestWithoutMap", [&](FRHICommandListImmediate& Commands) {
					auto Resource = std::make_shared<FMaterialResource>(FMaterialCompilationConfiguration{});
					Installed.emplace_back(Resource);
					Proxy->SetMaterial_RenderThread(Resource, {});
					if (Initialized) Proxy->InitResource(Commands);
					EXPECT_FALSE(Proxy->EvaluateUniformExpressions_RenderThread());
					if (DropOnRT) Proxy = nullptr;
				});
				WaitForRenderingThread();
				// Otherwise the GT destroys the owner at the end of this iteration.
			}
	}
	for (const auto& Resource : Installed) EXPECT_TRUE(Resource.expired());
}

TEST_F(FMaterialSceneVulkanTests, TextureFenceCoversEitherOwnerOrder)
{
	using namespace Durin;
	FRenderSceneHarness Harness;
	auto* TextureOuter = NewObject<DTexture2D>();
	auto* InnerOwner = NewObject<DMaterial>(TextureOuter);
	auto* OwnerOuter = NewObject<DMaterial>();
	auto* InnerTexture = NewObject<DTexture2D>(OwnerOuter);
	FMaterialRenderProxy* InnerProxy = InnerOwner->GetRenderProxy();
	FMaterialRenderProxy* OuterProxy = OwnerOuter->GetRenderProxy();
	auto Gate = std::make_shared<std::atomic<bool>>(false);
	EnqueueRenderCommand("HoldUndrawnParameters", [Gate](FRHICommandListImmediate&) { Gate->wait(false); });
	const FGuid Id{1,0,0,1};
	const std::array Declarations{FMaterialCompilerParameterDeclaration{Id, EMaterialParameterType::Texture}};
	const auto Program = FUniformExpressionBuilder::DeclareInputs(Declarations).value().Finalize().value();
	auto Bind = [&](FMaterialRenderProxy& Proxy, DTexture* Texture) {
		FMaterialUniformInputs Values(Program);
		ASSERT_TRUE(Values.SetParameter(*Program->FindInput(Id), FMaterialParameterValue::MakeTexture(Texture)));
		Proxy.SetMaterial_GameThread(nullptr, std::move(Values));
	};
	Bind(*InnerProxy, TextureOuter);
	Bind(*OuterProxy, InnerTexture);
	FMaterialRenderProxy* Pinned = OwnerOuter->GetRenderProxy(Harness.Scene->GetFeatureLevel(), EMaterialQualityLevel::Low);
	Bind(*Pinned, InnerTexture);
	MarkObjectHierarchyAsGarbage(TextureOuter);
	MarkObjectHierarchyAsGarbage(OwnerOuter);
	CollectGarbage(EObjectFlags::Standalone, false);
	Durin::FinalizeIncrementalReachabilityAnalysis();
	Durin::UnhashUnreachableObjects(false);
	EXPECT_TRUE(IsIncrementalPurgePending());
	EXPECT_FALSE(TextureOuter->IsReadyForFinishDestroy());
	EXPECT_FALSE(InnerTexture->IsReadyForFinishDestroy());
	// Queue this probe behind retirement while RT is blocked. Deferred deletion
	// cannot be enqueued until the retirement commands execute.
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
	Gate->store(true);
	Gate->notify_all();
	IncrementalPurgeGarbage(false);
	WaitForRenderingThread();
}

TEST_F(FMaterialSceneVulkanTests, ResourcePublishesWithoutAProxyAndRetiresInCommandOrder)
{
	using namespace Durin;
	FRenderSceneHarness Harness;
	auto* Asset = MakeCompiledPBRMaterialForTest();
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
	const FPostProcessMaterialNode Binding(*Asset, Level, Low);
	auto* Proxy = Binding.GetProxy_GameThread();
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
	EXPECT_FALSE(Binding.GetProxy_GameThread());
	Resource.reset();
	WaitForRenderingThread();
	EXPECT_TRUE(Retained.expired());
}

TEST_F(FMaterialSceneVulkanTests, RejectsOutOfRangeAndMistypedParameterWrites)
{
	using namespace Durin;
	Testing::FTexturedSurfaceFixture Fixture;
	FRenderSceneHarness Harness;
	ASSERT_NO_FATAL_FAILURE(Fixture.Initialize());
	auto* Material = Fixture.LoadBase();
	ASSERT_TRUE(Material);
	ASSERT_TRUE(FinishMaterialCompileForTest(*Material));
	const auto Map = Material->GetGameThreadShaderMap();
	ASSERT_TRUE(Map);
	const auto Field = Map->FindParameterInput({.Name = "Roughness"});
	ASSERT_TRUE(Field);
	EnqueueRenderCommand("RejectInvalidInputs", [Proxy = Material->GetRenderProxy(), Index = *Field,
		Values = Material->GetMaterialRenderParameters()](FRHICommandListImmediate&) {
		const auto* Current = Proxy->GetMaterialNoFallback(Proxy->GetFeatureLevel());
		ASSERT_TRUE(Current);
		const auto Resource = Current->shared_from_this();
		const auto& Program = Resource->GetRenderingThreadShaderMap()->GetUniformProgram();
		FMaterialUniformInputs Invalid(Program);
		auto InvalidInput = Index;
		InvalidInput.Index = UINT32_MAX;
		EXPECT_FALSE(Invalid.SetParameter(InvalidInput, 0.5f));
		Proxy->SetMaterial_RenderThread(Resource, std::move(Invalid));
		EXPECT_FALSE(Proxy->EvaluateUniformExpressions_RenderThread());

		Proxy->SetMaterial_RenderThread(Resource, Values);
		ASSERT_TRUE(Proxy->EvaluateUniformExpressions_RenderThread());
		EXPECT_TRUE(Proxy->GetUniformExpressionCache().IsEvaluatedFor(Resource->GetRenderingThreadShaderMap().get()));
		const auto Before = Proxy->GetUniformExpressionCache().GetRepresentation();
		ASSERT_FALSE(Before.GetResources().empty());
		const auto& Cache = Proxy->GetUniformExpressionCache();
		FScopedUniformExpressionTrace Trace(Cache);
		for (const auto& Declaration : Program->TextureParameters)
		{
			const auto Input = Program->FindInput(Declaration.Id).value();
			const auto& Previous = Values.GetTextures()[Input.Index];
			ASSERT_TRUE(Previous);
			FMaterialParameterValue Texture(*Previous);
			auto& Fallback = Texture.GetTexture().TextureFallback;
			Fallback = Fallback == EMaterialTextureFallback::White ? EMaterialTextureFallback::Black : EMaterialTextureFallback::White;
			Proxy->UpdateParameter_RenderThread(Input, Texture);
			EXPECT_FALSE(Cache.IsEvaluatedFor(Resource->GetRenderingThreadShaderMap().get()));
			ASSERT_TRUE(Proxy->EvaluateUniformExpressions_RenderThread());
			EXPECT_EQ(Trace.Executions, 0u);
			EXPECT_EQ(Trace.Rebindings, 1u);
			EXPECT_NE(Cache.GetRepresentation(), Before);
			Proxy->UpdateParameter_RenderThread(Input, *Previous);
			break;
		}
		Proxy->UpdateParameter_RenderThread(Index, FVector2(0.1, 0.2));
		Proxy->UpdateParameter_RenderThread(InvalidInput, 0.5f);
		auto Stale = Index;
		Stale.Id = std::string("Other");
		Proxy->UpdateParameter_RenderThread(Stale, 0.89f);
		ASSERT_TRUE(Proxy->EvaluateUniformExpressions_RenderThread());
		EXPECT_EQ(Cache.GetRepresentation(), Before);
		EXPECT_EQ(Trace.Rebindings, 2u);
		EXPECT_EQ(Trace.Executions, 0u);
	});
	WaitForRenderingThread();
}

TEST_F(FMaterialSceneVulkanTests, StructuralUpdatesRetireSharedSceneBindingsOnceBeforeReuse)
{
	using namespace Durin;
	Testing::FTexturedSurfaceFixture Fixture;
	FRenderSceneHarness Harness;
	ASSERT_NO_FATAL_FAILURE(Fixture.Initialize());
	auto* Parent = Fixture.LoadBase();
	ASSERT_TRUE(Parent);
	ASSERT_TRUE(FinishMaterialCompileForTest(*Parent));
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
	Harness.World->SendAllEndOfFrameUpdates();
	auto A = Parent->GetRenderProxy(Harness.Scene->GetFeatureLevel());
	auto B = Child->GetRenderProxy(Harness.Scene->GetFeatureLevel());
	ASSERT_TRUE(A && B && A != B);
	auto ReadOcclusionRevision = [&] {
		uint64 Result = 0;
		EnqueueRenderCommand("ReadMaterialSceneRevision", [&](FRHICommandListImmediate&) {
			Harness.Scene->UpdateAllPrimitiveSceneInfos();
			Result = Harness.Scene->GetOcclusionRevision_RenderThread();
		});
		WaitForRenderingThread();
		return Result;
	};
	// Switching to an equivalent resource must keep recorded draws valid.
	ASSERT_TRUE(CanRender(A));
	const auto CompatibleRevision = ReadOcclusionRevision();
	auto Resource = std::make_shared<FMaterialResource>(FMaterialCompilationConfiguration{});
	const auto Parameters = Parent->GetMaterialRenderParameters();
	EnqueueRenderCommand("SwitchEquivalentMaterial", [A, Resource, Parameters](FRHICommandListImmediate&) {
		const auto* Current = A->GetMaterialNoFallback(A->GetFeatureLevel());
		ASSERT_TRUE(Current);
		Resource->SetRenderingThreadShaderMap(Current->GetRenderingThreadShaderMap(), Current->GetEffectiveProperties(), false);
		// The replacement has only a render installation. A joined task must see the same publication.
		auto Read = Tasks::Launch("ReadPublishedMaterial", [Resource, Map = Current->GetShaderMapToUse(),
			Properties = &Resource->GetEffectiveProperties()] {
			EXPECT_EQ(Resource->GetShaderMapToUse(), Map);
			EXPECT_EQ(&Resource->GetEffectiveProperties(), Properties);
		});
		EXPECT_TRUE(Read.Wait());
		A->SetMaterial_RenderThread(Resource, Parameters);
		EXPECT_EQ(A->GetMaterialNoFallback(A->GetFeatureLevel()), Resource.get());
	});
	EXPECT_EQ(ReadOcclusionRevision(), CompatibleRevision);
	EXPECT_EQ(Resource->GetShaderMapToUse(), nullptr);
	ASSERT_TRUE(CanRender(A));
	EnqueueRenderCommand("ClearInstalledMapInPlace", [A, Resource, Parameters](FRHICommandListImmediate&) {
		Resource->SetRenderingThreadShaderMap(nullptr, Resource->GetEffectiveProperties(), true);
		A->SetMaterial_RenderThread(Resource, Parameters);
		EXPECT_FALSE(A->HasStableOpaqueDepth_RenderThread());
	});
	EXPECT_EQ(ReadOcclusionRevision(), CompatibleRevision + 1);
	EXPECT_FALSE(CanRender(A));
	// The batch must merge the child's history invalidation with the parent retirement.
	ASSERT_TRUE(Child->SetScalarParameterValue("Metallic", 0.875f));
	const auto Before = ReadOcclusionRevision();
	{
		FMaterialUpdateContext Updates;
		Updates.AddMaterialInterface(Child);
		Updates.AddMaterialInterface(Parent);
		Updates.AddMaterialInterface(Child);
		EXPECT_TRUE(First->HasSceneProxy());
		EXPECT_TRUE(Second->HasSceneProxy());
	}
	EXPECT_EQ(ReadOcclusionRevision(), Before + 1);
	EXPECT_TRUE(CanRender(A));
	EXPECT_TRUE(CanRender(B));
	ASSERT_TRUE(Child->SetScalarParameterValue("Metallic", 0.375f));
	// An identical Set or missing Clear must not turn a numeric edit into a full rebind.
	EnqueueRenderCommand("ValidateChildDepth", [B](FRHICommandListImmediate&) {
		EXPECT_TRUE(B->HasStableOpaqueDepth_RenderThread());
	});
	const auto StableRevision = ReadOcclusionRevision();
	const std::array Mixed{
		FMaterialDynamicParameterUpdate::ClearByInfo({.Name = "Missing"}),
		FMaterialDynamicParameterUpdate::SetByInfo({.Name = "Metallic"}, FMaterialParameterValue::MakeScalar(0.375f)),
		FMaterialDynamicParameterUpdate::SetByInfo({.Name = "Roughness"}, FMaterialParameterValue::MakeScalar(0.625f))};
	ASSERT_TRUE(Child->ApplyDynamicParameterUpdates(Mixed));
	EXPECT_EQ(ReadOcclusionRevision(), StableRevision);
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
	Parent->SetEditCompileMode(EMaterialEditCompileMode::Manual);
	Properties.BlendMode = EMaterialBlendMode::Masked;
	ASSERT_TRUE(Parent->SetStaticProperties(Properties));
	EXPECT_FALSE(CanRender(A));
	EXPECT_FALSE(CanRender(B));
	First->UnregisterComponent();
	A = nullptr;
	B = nullptr;
	MarkAsGarbage(Mesh);
	MarkAsGarbage(Child);
}

TEST_F(FMaterialSceneVulkanTests, RecompiledParentResolvesDynamicOverrideByIdentity)
{
	using namespace Durin;
	Testing::FTexturedSurfaceFixture Fixture;
	FRenderSceneHarness Harness;
	ASSERT_NO_FATAL_FAILURE(Fixture.Initialize());
	auto* Parent = Fixture.LoadBase();
	ASSERT_TRUE(Parent);
	ASSERT_TRUE(FinishMaterialCompileForTest(*Parent));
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
		EXPECT_EQ(Selected, Proxy);
	});
	WaitForRenderingThread();
	ASSERT_TRUE(Initial->FindParameterInput(Metallic));

	auto Graph = Durin::AssetForge::Builtins::MakePBRSurfaceMaterialMRExpressions();
	for (const auto& Node : Graph.Expressions)
		if (auto* Scalar = Cast<DMaterialExpressionScalarParameter>(Node.Get()); Scalar && Scalar->Metadata.Name == FName("Roughness"))
			Scalar->Metadata.Name = "BeforeMetallic";
	ASSERT_TRUE(Graph.Apply(*Parent));
	ASSERT_TRUE(FinishMaterialCompileForTest(*Parent));
	const auto Rebound = Dynamic->GetGameThreadShaderMap();
	ASSERT_TRUE(Rebound);
	const auto NewField = Rebound->FindParameterInput(Metallic);
	ASSERT_TRUE(NewField);
	ASSERT_NE(Initial, Rebound);
	EXPECT_FLOAT_EQ(Dynamic->GetMaterialRenderParameters().FindNumeric(*NewField).value()[0], 0.375f);
	ASSERT_TRUE(Dynamic->SetScalarParameterValue(Metallic.Name, 0.625f));
	EXPECT_FLOAT_EQ(Dynamic->GetMaterialRenderParameters().FindNumeric(*NewField).value()[0], 0.625f);

	Proxy = nullptr;
	MarkAsGarbage(Dynamic);
}

TEST_F(FMaterialSceneVulkanTests, ParentProgramChangesReevaluateDormantOverrides)
{
	FRenderSceneHarness Harness;
	auto* Base = MakeCompiledPBRMaterialForTest();
	ASSERT_NE(Base, nullptr);
	auto* Instance = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base));
	ASSERT_TRUE(Instance->SetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(), Durin::FVector3(0.1, 0.3, 0.8)));
	auto Proxy = Instance->GetRenderProxy();
	ASSERT_TRUE(CanRender(Proxy));
	auto Validation = Base->SetMaterialExpressions({}, {});
	ASSERT_TRUE(Validation);
	ASSERT_TRUE(FinishMaterialCompileForTest(*Base));
	ASSERT_TRUE(CanRender(Proxy));
	EXPECT_FALSE(Instance->SetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(), Durin::FVector3(0.9)));
	EXPECT_TRUE(Instance->IsParameterValueOrphanByInfo({.Name = Durin::AssetForge::Builtins::MaterialParameters::BaseColorName()}));
	ASSERT_TRUE((Validation = Durin::AssetForge::Builtins::MakePBRSurfaceMaterialMRExpressions().Apply(*Base)));
	ASSERT_TRUE(FinishMaterialCompileForTest(*Base));
	ASSERT_TRUE(CanRender(Proxy));
	Durin::FVector3 Color;
	ASSERT_TRUE(Instance->GetVectorParameterValue("BaseColor", Color));
	EXPECT_EQ(Durin::FVector3f(Color), Durin::FVector3f(0.1f, 0.3f, 0.8f));
	const auto Field = Instance->GetGameThreadShaderMap()->FindParameterInput({.Name = "BaseColor"}).value();
	const auto Packed = Instance->GetMaterialRenderParameters().FindNumeric(Field).value();
	EXPECT_EQ(Durin::FVector3f(Packed[0], Packed[1], Packed[2]), Durin::FVector3f(Color));
	Proxy = nullptr;
	Durin::MarkAsGarbage(Instance);
	Durin::MarkAsGarbage(Base);
}

TEST_F(FMaterialSceneVulkanTests, TemplateIdentitiesDoNotOverrideEditedDeclarations)
{
	FRenderSceneHarness Harness;
	auto* Base = Durin::NewObject<Durin::DMaterial>();
	auto Graph = Durin::AssetForge::Builtins::MakePBRSurfaceMaterialMRExpressions();
	for (auto& Expression : Graph.Expressions)
	{
		if (auto* Scalar = Durin::Cast<Durin::DMaterialExpressionScalarParameter>(Expression.Get());
			Scalar && Scalar->Metadata.Name == Durin::AssetForge::Builtins::MaterialParameters::RoughnessName())
		{
			Scalar->MaximumValue = 4.f;
			Scalar->DefaultValue = 2.5f;
		}
	}
	ASSERT_TRUE(Graph.Apply(*Base));
	ASSERT_TRUE(FinishMaterialCompileForTest(*Base));
	float Roughness = 0;
	ASSERT_TRUE(Base->GetScalarParameterValue("Roughness", Roughness));
	EXPECT_FLOAT_EQ(Roughness, 2.5f);
	Durin::MarkAsGarbage(Base);
}

TEST_F(FMaterialSceneVulkanTests, NonFiniteUniformFailsEvaluationUntilCorrected)
{
	using namespace Durin;
	Testing::FScopedMountRegistryFixture DefaultMounts;
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(RefreshAssetRegistry());
	FRenderSceneHarness Harness;
	auto* Material = NewObject<DMaterial>();
	auto* Input = NewObject<DMaterialExpressionScalarParameter>();
	Input->Id = FGuid::NewGuid();
	Input->Metadata = {.Id = FGuid::NewGuid(), .Name = "Roughness"};
	auto* Square = NewObject<DMaterialExpressionMultiply>();
	Square->Id = FGuid::NewGuid();
	Square->A = {Input};
	Square->B = {Input};
	FMaterialRootInputs Outputs;
	Outputs.Get(EMaterialProperty::MP_Roughness) = {Square};
	ASSERT_TRUE(Material->SetMaterialExpressions(std::array<DMaterialExpression*, 2>{Input, Square}, Outputs));
	ASSERT_TRUE(FinishMaterialCompileForTest(*Material));
	const auto Field = Material->GetGameThreadShaderMap()->FindParameterInput({.Name = "Roughness"});
	ASSERT_TRUE(Field);
	EnqueueRenderCommand("CheckInvalidUniform", [Proxy = Material->GetRenderProxy(), Index = *Field](FRHICommandListImmediate& Commands) {
		const auto* Material = Proxy->GetMaterialNoFallback(Proxy->GetFeatureLevel());
		ASSERT_TRUE(Material);
		const auto& Map = Material->GetRenderingThreadShaderMap();
		const auto& Cache = Proxy->GetUniformExpressionCache();
		const auto Drain = [&] {
			FMaterialRenderProxy::UpdateDeferredCachedUniformExpressions(Commands, [&](const auto& Selected, FUniformExpressionCache& Target) {
				if (&Target == &Cache) Target.UpdateUniformBuffer(Commands, Selected);
			});
		};
		Proxy->UpdateParameter_RenderThread(Index, .375f);
		{
			FScopedUniformExpressionTrace Depth(Cache);
			ASSERT_TRUE(Proxy->HasStableOpaqueDepth_RenderThread());
			EXPECT_EQ(Depth.Executions, 1u);
			Drain();
			EXPECT_EQ(Depth.Executions, 1u);
			EXPECT_EQ(Depth.Publications, 1u);
			const auto Sealed = Cache.GetRetainedUniformRange(Map.get());
			ASSERT_TRUE(Sealed.Buffer);
			const auto Copy = std::make_shared<FMaterialShaderMap>(*Map);
			EXPECT_FALSE(Cache.GetRetainedUniformRange(Copy.get()).Buffer);
			Proxy->UpdateParameter_RenderThread(Index, std::numeric_limits<float>::quiet_NaN());
			EXPECT_TRUE(Cache.IsUpToDate(Map.get()));
			Proxy->UpdateParameter_RenderThread(Index, std::numeric_limits<float>::max());
			EXPECT_FALSE(Proxy->HasStableOpaqueDepth_RenderThread());
			EXPECT_FALSE(Cache.GetRetainedUniformRange(Map.get()).Buffer);
			EXPECT_TRUE(Sealed.ResourceOwner);
			EXPECT_EQ(Depth.Executions, 2u);
			Proxy->UpdateParameter_RenderThread(Index, .5f);
			ASSERT_TRUE(Proxy->HasStableOpaqueDepth_RenderThread());
			EXPECT_EQ(Depth.Executions, 3u);
			EXPECT_FALSE(Cache.GetRetainedUniformRange(Map.get()).Buffer);
			Drain();
			EXPECT_EQ(Depth.Executions, 3u);
			EXPECT_EQ(Depth.Publications, 2u);
		}

		FScopedUniformExpressionTrace Deferred(Cache);
		Proxy->UpdateParameter_RenderThread(Index, .5f);
		ASSERT_TRUE(Proxy->EvaluateUniformExpressions_RenderThread());
		EXPECT_EQ(Deferred.Executions, 0u);
		Proxy->UpdateParameter_RenderThread(Index, .25f);
		Proxy->UpdateParameter_RenderThread(Index, .75f);
		EXPECT_EQ(Deferred.Executions, 0u);
		Drain();
		EXPECT_EQ(Deferred.Executions, 1u);
		EXPECT_EQ(Deferred.Publications, 1u);
		float Result;
		std::memcpy(&Result, Cache.GetRepresentation().GetUniformPayload().data() + MaterialUniformHeaderBytes, sizeof(Result));
		EXPECT_FLOAT_EQ(Result, .75f * .75f);
		Drain();
		ASSERT_TRUE(Proxy->EvaluateUniformExpressions_RenderThread());
		EXPECT_EQ(Deferred.Demands, 3u);
		EXPECT_EQ(Deferred.Executions, 1u);
		EXPECT_EQ(Deferred.Publications, 1u);
	});
	WaitForRenderingThread();
	MarkAsGarbage(Material);
}

TEST_F(FMaterialSceneVulkanTests, ReparentingAnAncestorUpdatesTheLeaf)
{
	using namespace Durin;
	Testing::FTexturedSurfaceFixture Fixture;
	FRenderSceneHarness Harness;
	ASSERT_NO_FATAL_FAILURE(Fixture.Initialize());
	auto* Base = Fixture.LoadBase();
	ASSERT_TRUE(Base);
	ASSERT_TRUE(FinishMaterialCompileForTest(*Base));
	auto* Alternate = NewObject<DMaterialInstanceConstant>();
	ASSERT_TRUE(Alternate->SetParentEditorOnly(Base));
	ASSERT_TRUE(Alternate->SetScalarParameterValue("Metallic", .75f));
	auto* Parent = NewObject<DMaterialInstanceConstant>();
	ASSERT_TRUE(Parent->SetParentEditorOnly(Base));
	auto* Leaf = DMaterialInstanceDynamic::Create(Parent);
	ASSERT_TRUE(Leaf);
	float Value = 0;
	ASSERT_TRUE(Leaf->GetScalarParameterValue("Metallic", Value));
	EXPECT_NE(Value, .75f);
	ASSERT_TRUE(Parent->SetParentEditorOnly(Alternate));
	ASSERT_TRUE(Leaf->GetScalarParameterValue("Metallic", Value));
	EXPECT_EQ(Value, .75f);
	MarkAsGarbage(Leaf);
	MarkAsGarbage(Parent);
	MarkAsGarbage(Alternate);
}

TEST_F(FMaterialSceneVulkanTests, DuplicateRetiresProxyAfterQueuedDrawPreparation)
{
	FRenderSceneHarness Harness;
	auto* Base = MakeCompiledPBRMaterialForTest();
	ASSERT_TRUE(Base);
	auto* Source = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_TRUE(Source->SetParentEditorOnly(Base));
	ASSERT_TRUE(Source->SetScalarParameterValue("Metallic", 0.45f));

	auto* Duplicate = Durin::Cast<Durin::DMaterialInstance>(
		Durin::DuplicateObject(
			Source, Durin::GetTransientPackage(), "ProxyLifetimeDuplicate").value());
	ASSERT_NE(Duplicate, nullptr);
	const Durin::FObjectKey DuplicateKey(Duplicate);
	const Durin::FObjectKey SourceKey(Source);
	const Durin::FObjectKey BaseKey(Base);
	const Durin::FPostProcessMaterialNode Binding(*Duplicate);
	auto* DuplicateProxy = Binding.GetProxy_GameThread();
	Durin::EnqueueRenderCommand("PrepareDuplicateBeforeRetirement", [DuplicateProxy](Durin::FRHICommandListImmediate&) {
		EXPECT_TRUE(DuplicateProxy->EvaluateUniformExpressions_RenderThread());
	});

	Durin::MarkAsGarbage(Duplicate);
	Durin::MarkAsGarbage(Source);
	Durin::MarkAsGarbage(Base);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_EQ(Durin::GDObjectArray.Resolve(DuplicateKey), nullptr);
	EXPECT_EQ(Durin::GDObjectArray.Resolve(SourceKey), nullptr);
	EXPECT_EQ(Durin::GDObjectArray.Resolve(BaseKey), nullptr);

	EXPECT_FALSE(Binding.GetProxy_GameThread());
}

TEST_F(FMaterialSceneVulkanTests, RemovingAndRestoringParentRetiresAndRecoversThePublishedMaterial)
{
	using namespace Durin;
	FRenderSceneHarness Harness(EWorldType::Editor);
	Testing::FNestedSurfaceFixture Fixture;
	ASSERT_NO_FATAL_FAILURE(Fixture.Initialize());
	auto* Root = Fixture.LoadMaterial();
	ASSERT_TRUE(Root);
	ASSERT_TRUE(FinishMaterialCompileForTest(*Root));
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
	ASSERT_NO_FATAL_FAILURE(Fixture.Unload());
}
