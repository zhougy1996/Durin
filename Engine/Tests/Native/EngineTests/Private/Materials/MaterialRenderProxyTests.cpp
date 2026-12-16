#include "MaterialRenderProxyUpdateTestSupport.h"
#include "Shader/ShaderData.h"
#include "Texture/Texture.h"
#include "Texture/Texture2D.h"
#include "RHITextureReference.h"
#include "DObject/Package.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "MaterialProxyTestAccess.h"
#include "Materials/MaterialCompileTypes.h"
#include "MaterialCompileFailureTestSupport.h"
#include "MaterialResourceTestSupport.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "Materials/MaterialShaderMap.h"
#include "ExplicitMaterialProgramTestFixture.h"
#include "MaterialTestSupport.h"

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

	struct FMaterialProxySnapshot
	{
		Durin::FMaterialRenderRepresentation Representation;
		std::shared_ptr<const Durin::FMaterialShaderMap> ShaderMap;
		const Durin::FUniformExpressionCache* Cache = nullptr;
		Durin::EMaterialDepthWritePolicy DepthWritePolicy{};
		uint64 PublicationCount = 0;
		uint64 ResolutionCount = 0;
		bool bHasMaterial = false;
	};

	auto CaptureMaterialProxy(
		const Durin::FMaterialRenderProxyRef& Proxy,
		bool bResolve = true
	) -> FMaterialProxySnapshot
	{
		FMaterialProxySnapshot Snapshot;
		Durin::EnqueueRenderCommand("CaptureMaterialRenderProxy",
			[Proxy, &Snapshot, bResolve](
				Durin::FRHICommandListImmediate&) {
				if (bResolve)
				{
					const auto* Selected = Proxy->GetMaterialNoFallback(Proxy->GetFeatureLevel());
					Snapshot.Cache = &Proxy->GetUniformExpressionCache();
					Snapshot.bHasMaterial = Proxy->EvaluateUniformExpressions_RenderThread();
					if (Snapshot.bHasMaterial)
					{
						Snapshot.Representation = Snapshot.Cache->Representation;
						Snapshot.ShaderMap = Selected->GetRenderingThreadShaderMap();
						Snapshot.DepthWritePolicy = Selected->GetDepthWritePolicy();
					}
				}
				Snapshot.PublicationCount =
					Proxy->GetPublicationCount_RenderThread();
				Snapshot.ResolutionCount =
					Proxy->GetResolutionCount_RenderThread();
			});
		WaitForRenderingThread();
		return Snapshot;
	}

		auto ExpectRepresentationMatches(
		const Durin::FMaterialRenderRepresentation& Actual,
		const Durin::FMaterialRenderRepresentation& Expected
	) -> void
	{
		const auto ActualBinding = GetMaterialBinding(Actual);
		const auto ExpectedBinding = GetMaterialBinding(Expected);
		ExpectColorNear(ActualBinding.BaseColor, ExpectedBinding.BaseColor);
		EXPECT_EQ(
			ActualBinding.Textures[0],
			ExpectedBinding.Textures[0]);
		EXPECT_EQ(
			Actual.GetLayout().Identity,
			Expected.GetLayout().Identity);
		EXPECT_TRUE(std::ranges::equal(
			Actual.GetUniformPayload(),
			Expected.GetUniformPayload()));
		EXPECT_TRUE(std::ranges::equal(
			Actual.GetResources(),
			Expected.GetResources()));
	}
}

TEST(FMaterialRenderProxyTests, PendingProgramDoesNotBecomeInvalidMaterial)
{
	using namespace Durin;
	FModuleManager::Get().LoadModule("RenderCore");
	FRenderSceneHarness Harness;
	FMaterialRenderProxyRef Proxy = new FMaterialRenderProxy;
	Durin::Testing::FMaterialTestState Pending;
	Pending.bIsCompiling = true;
	const auto Before = GetMaterialFallbackDiagnosticsSnapshot();
	const auto Counters = GetMaterialRenderProxyCounters();
	Durin::Testing::QueueMaterialTestState(*Proxy, Pending);
	const auto Compiling = CaptureMaterialProxy(Proxy);
	EXPECT_FALSE(Compiling.bHasMaterial);
	EXPECT_FALSE(Compiling.ShaderMap);
	EXPECT_EQ(GetMaterialFallbackDiagnosticsSnapshot().Get(EMaterialFallbackReason::MaterialDataInvalid),
		Before.Get(EMaterialFallbackReason::MaterialDataInvalid));
	EXPECT_EQ(GetMaterialRenderProxyCounters().RepresentationValidationFailureCount, Counters.RepresentationValidationFailureCount);
	Durin::Testing::QueueMaterialTestState(*Proxy, {});
	const auto Failed = CaptureMaterialProxy(Proxy);
	EXPECT_FALSE(Failed.bHasMaterial);
	EXPECT_FALSE(Failed.ShaderMap);
	EXPECT_EQ(GetMaterialFallbackDiagnosticsSnapshot().Get(EMaterialFallbackReason::MaterialDataInvalid),
		Before.Get(EMaterialFallbackReason::MaterialDataInvalid));
	ReleaseMaterialRenderProxy_GameThread(std::move(Proxy));
	WaitForRenderingThread();
	Harness.Shutdown();
	CollectGarbage(Durin::EObjectFlags::Standalone);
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
	EnqueueRenderCommand("CheckQueuedMaterialBeforeRelease", [Resource, Proxy, Map](FRHICommandListImmediate&) {
		const auto* Data = Proxy->GetMaterialNoFallback(Proxy->GetFeatureLevel());
		ASSERT_TRUE(Data);
		EXPECT_EQ(Data->GetRenderingThreadShaderMap(), Map);
		EXPECT_EQ(Resource->GetRenderingThreadShaderMap(), Map);
	});
	MarkAsGarbage(Asset);
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_FALSE(Resource->GetMaterialInterface());
	EXPECT_FALSE(Resource->GetGameThreadShaderMap());
	const std::weak_ptr<const FMaterial> Retained = Resource;
	Resource.reset();
	EnqueueRenderCommand("CheckDetachedMaterialResource", [Retained, Proxy, Map](FRHICommandListImmediate&) {
		const auto Live = Retained.lock();
		ASSERT_TRUE(Live);
		EXPECT_EQ(Live->GetRenderingThreadShaderMap(), Map);
		EXPECT_TRUE(Live->IsRenderingThreadShaderMapComplete());
		const auto* Data = Proxy->GetMaterialNoFallback(Proxy->GetFeatureLevel());
		ASSERT_TRUE(Data);
		EXPECT_EQ(Data->GetRenderingThreadShaderMap(), Map);
	});
	ReleaseMaterialRenderProxy_GameThread(std::move(Proxy));
	WaitForRenderingThread();
	Harness.Shutdown();
	CollectGarbage(EObjectFlags::Standalone);
	EXPECT_TRUE(Retained.expired());
}

TEST(FMaterialRenderProxyTests, IndexedFieldsMatchSymbolicWritesAfterLayoutReplacement)
{
	using namespace Durin;
	FModuleManager::Get().LoadModule("RenderCore");
	FRenderSceneHarness Harness;
	Durin::Testing::FMaterialTestState Layer;
	Layer.Parameters = {
		{std::string("1Amount"), 0.25f}, {std::string("2Coordinates"), FVector2(0.1, 0.2)},
		{std::string("3Direction"), FVector3(0.3, 0.4, 0.5)},
		{std::string("4Tint"), FVector4(0.6, 0.7, 0.8, 0.9)},
		{std::string("5Texture"), FMaterialParameterValue::MakeTexture(nullptr, {}, EMaterialTextureFallback::Black)}};
	auto Program = std::make_shared<FMaterialShaderMap>();
	for (const auto& Parameter : Layer.Parameters) Program->CompilationOutput.UniformExpressionSet.ActiveParameters.push_back({Parameter.Id, Parameter.GetType()});
	const auto Layout = CompileMaterialLayout(Program->CompilationOutput.UniformExpressionSet.ActiveParameters);
	ASSERT_TRUE(Layout);
	Program->CompilationOutput.UniformExpressionSet.Layout = Layout.Layout;
	Layer.ShaderMap = Program;
	Layer.StaticProperties = FMaterialStaticProperties{};
	FMaterialRenderProxyRef Proxy = new FMaterialRenderProxy;
	EnqueueRenderCommand("PreboundMaterialFields", [&](FRHICommandListImmediate&) {
		const auto Before = GetMaterialRenderProxyCounters();
		const FUniformExpressionCache* Publisher = nullptr;
		for (uint64 Version = 1; Version <= 3; ++Version)
		{
			if (Version == 2)
			{
				auto Configured = std::make_shared<FMaterialShaderMap>(*Program);
				Configured->CompilationOutput.Quality = EMaterialQualityLevel::Low;
				Layer.ShaderMap = std::move(Configured);
			}
			Layer.Parameters[0].Value = 0.1f * Version;
			Durin::Testing::ApplyMaterialTestState(*Proxy, Layer);
			EXPECT_FALSE(Proxy->HasStableOpaqueDepth_RenderThread());
			const auto* Partial = Proxy->GetMaterialNoFallback(Proxy->GetFeatureLevel());
			ASSERT_TRUE(Partial);
			EXPECT_FALSE(Partial->IsRenderingThreadShaderMapComplete());
			ASSERT_TRUE(Proxy->EvaluateUniformExpressions_RenderThread());
			const auto& Published = Proxy->GetUniformExpressionCache();
			if (Publisher) EXPECT_EQ(&Published, Publisher);
			Publisher = &Published;
			const auto& Actual = Published.Representation;
			EXPECT_EQ(&Actual.GetLayout(), &Proxy->GetMaterialNoFallback(Proxy->GetFeatureLevel())->GetRenderingThreadShaderMap()->CompilationOutput.UniformExpressionSet.Layout);
			FMaterialRenderRepresentationBuilder ExpectedBuilder(Program->CompilationOutput.UniformExpressionSet.Layout);
			for (const auto& Parameter : Layer.Parameters) ASSERT_TRUE(ExpectedBuilder.SetParameter(Parameter.Id, Parameter.Value));
			FMaterialRenderRepresentation Expected;
			FMaterialRenderValidationDiagnostic Diagnostic;
			ASSERT_TRUE(ExpectedBuilder.Build(Expected, Diagnostic));
			EXPECT_TRUE(std::ranges::equal(Actual.GetUniformPayload(), Expected.GetUniformPayload()));
			EXPECT_TRUE(std::ranges::equal(Actual.GetResources(), Expected.GetResources()));
			EXPECT_TRUE(std::ranges::equal(Actual.GetSamplers(), Expected.GetSamplers()));
			EXPECT_TRUE(std::ranges::equal(Actual.GetTextureFallbacks(), Expected.GetTextureFallbacks()));
		}
		EXPECT_EQ(GetMaterialRenderProxyCounters().IndexedParameterWriteCount - Before.IndexedParameterWriteCount, 15u);
		// Removing the first declaration shifts every later field's index.
		auto Replacement = std::make_shared<FMaterialShaderMap>(*Program);

		Replacement->CompilationOutput.UniformExpressionSet.ActiveParameters.erase(Replacement->CompilationOutput.UniformExpressionSet.ActiveParameters.begin());
		Replacement->CompilationOutput.UniformExpressionSet.Layout = CompileMaterialLayout(Replacement->CompilationOutput.UniformExpressionSet.ActiveParameters).Layout;
		Layer.ShaderMap = Replacement;
		Durin::Testing::ApplyMaterialTestState(*Proxy, Layer);
		ASSERT_TRUE(Proxy->EvaluateUniformExpressions_RenderThread());
		const auto& Changed = Proxy->GetUniformExpressionCache().Representation;
		EXPECT_FALSE(Proxy->HasStableOpaqueDepth_RenderThread());
		EXPECT_EQ(Changed.GetLayout().Fields.front().ParameterId, Layer.Parameters[1].Id);
		FMaterialRenderRepresentationBuilder Rebound(Replacement->CompilationOutput.UniformExpressionSet.Layout);
		for (size_t Index = 1; Index < Layer.Parameters.size(); ++Index)
			ASSERT_TRUE(Rebound.SetParameter(Layer.Parameters[Index].Id, Layer.Parameters[Index].Value));
		FMaterialRenderRepresentation ExpectedRebound;
		FMaterialRenderValidationDiagnostic ReboundDiagnostic;
		ASSERT_TRUE(Rebound.Build(ExpectedRebound, ReboundDiagnostic));
		EXPECT_TRUE(std::ranges::equal(Changed.GetUniformPayload(), ExpectedRebound.GetUniformPayload()));
		Layer.Parameters.erase(Layer.Parameters.begin());
		Durin::Testing::ApplyMaterialTestState(*Proxy, Layer);
		EXPECT_TRUE(Proxy->EvaluateUniformExpressions_RenderThread());
		Layer.Parameters[0].Value = 0.5f; // An orphan type must not reuse the old vector write.
		Durin::Testing::ApplyMaterialTestState(*Proxy, Layer);
		EXPECT_TRUE(Proxy->EvaluateUniformExpressions_RenderThread());
		const auto Failures = GetMaterialRenderProxyCounters().RepresentationValidationFailureCount;
		// Supply prebound records directly so neither invalid write is filtered by name lookup.
		const uint32 PastEnd = static_cast<uint32>(Replacement->CompilationOutput.UniformExpressionSet.Layout.Fields.size());
		FMaterialInstanceParameterSet Invalid;
		Invalid.SetParameter(PastEnd, 0.5f);
		Proxy->InitParameters_RenderThread(std::move(Invalid));
		EXPECT_FALSE(Proxy->EvaluateUniformExpressions_RenderThread());
		EXPECT_EQ(GetMaterialRenderProxyCounters().RepresentationValidationFailureCount, Failures + 1);

		Proxy->InitParameters_RenderThread({});
		Proxy->UpdateParameter_RenderThread(0, 0.5f); // Field zero now requires a Vector2.
		EXPECT_FALSE(Proxy->EvaluateUniformExpressions_RenderThread());
		EXPECT_EQ(GetMaterialRenderProxyCounters().RepresentationValidationFailureCount, Failures + 2);
	});
	FlushRenderingCommands();
	Proxy = {};
	// Retire World children while their stack-owned Engine outer is still alive.
	Harness.Shutdown();
	CollectGarbage(Durin::EObjectFlags::Standalone);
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
	auto Revision = [&] {
		uint64 Result = 0;
		EnqueueRenderCommand("ReadMaterialSceneRevision", [&](FRHICommandListImmediate&) {
			Harness.Scene->UpdateAllPrimitiveSceneInfos();
			Result = Harness.Scene->GetHitProxyRevision_RenderThread();
		});
		WaitForRenderingThread();
		return Result;
	};
	const auto Before = Revision();
	const auto ChildRevision = Child->GetRenderChangeCount();
	{
		FMaterialUpdateContext Updates(0);
		Updates.AddMaterialInstance(Child);
		Updates.AddMaterial(Parent);
		Updates.AddMaterialInterface(Child);
		EXPECT_EQ(Updates.GetUpdatedMaterials().size(), 2u);
		EXPECT_TRUE(Updates.GetUpdatedMaterials().contains(Parent));
		EXPECT_EQ(Child->GetRenderChangeCount(), ChildRevision);
	}
	EXPECT_EQ(Child->GetRenderChangeCount(), ChildRevision + 1);
	EXPECT_EQ(Revision(), Before + 1);
	EXPECT_TRUE(CaptureMaterialProxy(A).bHasMaterial);
	const auto Backend = GetRuntimeShaderTarget().Backend;
	{
		FMaterialUpdateContext Inactive(FMaterialUpdateContext::EOptions::Default,
			Backend == EShaderRuntimeBackend::Vulkan ? ERHIBackend::Metal : ERHIBackend::Vulkan);
		Inactive.AddMaterial(Parent);
		EXPECT_TRUE(First->HasSceneProxy());
	}
	EXPECT_EQ(Child->GetRenderChangeCount(), ChildRevision + 1);
	ASSERT_TRUE(Child->SetScalarParameterValue("Metallic", 0.375f));
	EXPECT_FLOAT_EQ(GetMaterialBinding(CaptureMaterialProxy(B).Representation).Metallic, 0.375f);
	EXPECT_EQ(Revision(), Before + 1);
	// The production edit path must include both configured proxies in one update.
	auto Properties = Parent->GetStaticProperties();
	Properties.DepthWritePolicy = EMaterialDepthWritePolicy::Disabled;
	ASSERT_TRUE(Parent->SetStaticProperties(Properties));
	EXPECT_EQ(Revision(), Before + 2);
	EXPECT_EQ(CaptureMaterialProxy(A).DepthWritePolicy, Properties.DepthWritePolicy);
	EXPECT_EQ(CaptureMaterialProxy(B).DepthWritePolicy, Properties.DepthWritePolicy);
	{
		FMaterialUpdateContext Updates;
		EXPECT_FALSE(First->HasSceneProxy());
		Updates.AddMaterial(Parent);
	}
	EXPECT_TRUE(First->HasSceneProxy());
	EXPECT_TRUE(Second->HasSceneProxy());
	{
		FMaterialUpdateContext Updates(FMaterialUpdateContext::EOptions::ReregisterComponents);
		EXPECT_FALSE(First->IsRegistered());
		Updates.AddMaterialInterface(Parent);
	}
	EXPECT_TRUE(First->IsRegistered());
	EXPECT_TRUE(Second->IsRegistered());
	Second->UnregisterComponent();
	const auto Detached = Revision();
	{
		FMaterialUpdateContext Updates(FMaterialUpdateContext::EOptions::SkipUpdateStaticDrawLists);
		Updates.AddMaterialInstance(Child);
		const auto Previous = Child->GetRenderChangeCount();
		{
			FMaterialUpdateContext Inner(0);
			Inner.AddMaterialInstance(Child);
		}
		EXPECT_EQ(Child->GetRenderChangeCount(), Previous + 1);
		EXPECT_EQ(Updates.GetUpdatedMaterials().size(), 1u);
	}
	EXPECT_EQ(Revision(), Detached);
	First->UnregisterComponent();
	ReleaseMaterialRenderProxy_GameThread(std::move(A));
	ReleaseMaterialRenderProxy_GameThread(std::move(B));
	MarkAsGarbage(Mesh);
	MarkAsGarbage(Child);
	MarkAsGarbage(Parent);
	Harness.Shutdown();
	CollectGarbage(EObjectFlags::Standalone);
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
	const auto Initial = CaptureMaterialProxy(Proxy);
	ASSERT_TRUE(Initial.ShaderMap);
	EnqueueRenderCommand("CheckInheritedMaterialSelection", [Proxy, ParentProxy = Parent->GetRenderProxy()](FRHICommandListImmediate&) {
		const FMaterialRenderProxy* Selected = nullptr;
		const auto Level = Proxy->GetFeatureLevel();
		const auto& Material = Proxy->GetMaterialWithFallback(Level, Selected);
		EXPECT_EQ(&Material, ParentProxy->GetMaterialNoFallback(Level));
		EXPECT_EQ(Selected, Proxy.GetReference());
		EXPECT_NE(&Selected->GetUniformExpressionCache(), &ParentProxy->GetUniformExpressionCache());
	});
	WaitForRenderingThread();
	const auto OldField = Initial.ShaderMap->FindParameterField(Metallic);
	ASSERT_TRUE(OldField);
	EXPECT_FLOAT_EQ(GetMaterialBinding(Initial.Representation).Metallic, 0.375f);

	auto Graph = Testing::MakePBRMaterialExpressionsForTest();
	for (const auto& Node : Graph.Expressions)
		if (auto* Scalar = Cast<DMaterialExpressionScalarParameter>(Node.Get()); Scalar && Scalar->Metadata.Name == FName("Roughness"))
			Scalar->Metadata.Name = "BeforeMetallic";
	ASSERT_TRUE(Graph.Apply(*Parent));
	ASSERT_TRUE(FinishMaterialCompileForTest(*Parent));
	const auto Rebound = CaptureMaterialProxy(Proxy);
	ASSERT_TRUE(Rebound.ShaderMap);
	const auto NewField = Rebound.ShaderMap->FindParameterField(Metallic);
	ASSERT_TRUE(NewField);
	ASSERT_NE(*OldField, *NewField);
	EXPECT_FLOAT_EQ(GetMaterialBinding(Rebound.Representation).Metallic, 0.375f);
	ASSERT_TRUE(Dynamic->SetScalarParameterValue(Metallic.Name, 0.625f));
	EXPECT_FLOAT_EQ(GetMaterialBinding(CaptureMaterialProxy(Proxy).Representation).Metallic, 0.625f);

	ReleaseMaterialRenderProxy_GameThread(std::move(Proxy));
	MarkAsGarbage(Dynamic);
	MarkAsGarbage(Parent);
	Harness.Shutdown();
	CollectGarbage(EObjectFlags::Standalone);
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
	const auto Initial = CaptureMaterialProxy(Proxy);
	ExpectColorNear(GetMaterialBinding(Initial.Representation).BaseColor,
		Durin::FVector4f(0.1f, 0.3f, 0.8f, 1.0f));
	auto Validation = Base->SetMaterialExpressions({}, {});
	ASSERT_TRUE(Validation);
	const auto Dormant = CaptureMaterialProxy(Proxy);
	EXPECT_GT(Dormant.PublicationCount, Initial.PublicationCount);
	EXPECT_GT(Dormant.ResolutionCount, Initial.ResolutionCount);
	ExpectRepresentationMatches(Dormant.Representation, Durin::Testing::CaptureMaterialRepresentation(*Instance));
	EXPECT_FALSE(Instance->SetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(), Durin::FVector3(0.9)));
	EXPECT_TRUE(Instance->IsParameterValueOrphanByInfo({.Name = Durin::AssetForge::Builtins::MaterialParameters::BaseColorName()}));
	ASSERT_TRUE((Validation = Durin::Testing::MakePBRMaterialExpressionsForTest().Apply(*Base)));
	const auto Restored = CaptureMaterialProxy(Proxy);
	EXPECT_GT(Restored.PublicationCount, Dormant.PublicationCount);
	ExpectColorNear(GetMaterialBinding(Restored.Representation).BaseColor,
		Durin::FVector4f(0.1f, 0.3f, 0.8f, 1.0f));
	Durin::ReleaseMaterialRenderProxy_GameThread(std::move(Proxy));
	Durin::MarkAsGarbage(Instance);
	Durin::MarkAsGarbage(Base);
	Harness.Shutdown();
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialRenderProxyTests, StableIdentityAppliesSnapshotsInCommandOrder)
{
	FRenderSceneHarness Harness;
	auto* Material = MakeExpandedMaterial(
		nullptr, "StableProxyMaterial");
	ASSERT_NE(Material, nullptr);
	Durin::FMaterialRenderProxyRef Proxy =
		Material->GetRenderProxy();
	Durin::FMaterialRenderProxyRef SameProxy =
		Material->GetRenderProxy();
	ASSERT_TRUE(Proxy);
	EXPECT_EQ(Proxy.GetReference(), SameProxy.GetReference());

	const FMaterialProxySnapshot Initial =
		CaptureMaterialProxy(Proxy);
	EXPECT_GT(Initial.PublicationCount, 0);
	EXPECT_GT(Initial.ResolutionCount, 0);
	ExpectRepresentationMatches(
		Initial.Representation, Durin::Testing::CaptureMaterialRepresentation(*Material));
	const FMaterialProxySnapshot Cached =
		CaptureMaterialProxy(Proxy);
	EXPECT_EQ(Cached.ResolutionCount, Initial.ResolutionCount);

	ASSERT_TRUE(Material->SetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(),
		Durin::FVector3(0.2, 0.4, 0.7)));
	const FMaterialProxySnapshot Updated =
		CaptureMaterialProxy(Proxy);
	EXPECT_GT(Updated.PublicationCount, Initial.PublicationCount);
	EXPECT_GT(Updated.ResolutionCount, Initial.ResolutionCount);
	ExpectRepresentationMatches(
		Updated.Representation, Durin::Testing::CaptureMaterialRepresentation(*Material));

	Durin::FMaterialStaticProperties StaticProperties;
	StaticProperties.BlendMode =
		Durin::EMaterialBlendMode::Masked;
	StaticProperties.ShadingModel =
		Durin::EMaterialShadingModel::Unlit;
	StaticProperties.bTwoSided = true;
	StaticProperties.DepthWritePolicy =
		Durin::EMaterialDepthWritePolicy::Disabled;
	StaticProperties.OpacityMaskThreshold = 0.55f;
	ASSERT_TRUE(Material->SetVectorParameterValue(Durin::AssetForge::Builtins::MaterialParameters::EmissiveName(), Durin::FVector3(.2, .4, .7)));
	ASSERT_TRUE(Material->SetStaticProperties(StaticProperties));
	const FMaterialProxySnapshot StaticUpdated =
		CaptureMaterialProxy(Proxy);
	EXPECT_GT(
		StaticUpdated.PublicationCount, Updated.PublicationCount);
	EXPECT_GT(
		StaticUpdated.ResolutionCount, Updated.ResolutionCount);
	ExpectRepresentationMatches(
		StaticUpdated.Representation, Durin::Testing::CaptureMaterialRepresentation(*Material));

	Durin::Testing::FMaterialTestState Publication;
	Publication.ShaderMap = StaticUpdated.ShaderMap;
	Publication.StaticProperties = StaticProperties;
	Publication.Parameters.push_back({
		.Id = Durin::AssetForge::Builtins::MaterialParameters::EmissiveName().ToString(),
		.Value = Durin::FVector4(0.0),
	});
	Durin::Testing::QueueMaterialTestState(*Proxy, std::move(Publication));
	const auto Replaced = CaptureMaterialProxy(Proxy);
	EXPECT_EQ(Replaced.PublicationCount, StaticUpdated.PublicationCount + 2);
	EXPECT_EQ(Replaced.ResolutionCount, StaticUpdated.ResolutionCount + 1);
	EXPECT_EQ(GetMaterialBinding(Replaced.Representation).Emissive, Durin::FVector3f(0.0f));
	// Previously resolved values remain independent of later proxy updates.
	EXPECT_EQ(GetMaterialBinding(StaticUpdated.Representation).Emissive,
		Durin::FVector3f(0.2f, 0.4f, 0.7f));
	EXPECT_FALSE(std::ranges::equal(StaticUpdated.Representation.GetUniformPayload(),
		Replaced.Representation.GetUniformPayload()));

	Durin::MarkAsGarbage(Material);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	Durin::ReleaseMaterialRenderProxy_GameThread(std::move(Proxy));
	Durin::ReleaseMaterialRenderProxy_GameThread(
		std::move(SameProxy));
	WaitForRenderingThread();
	Harness.Shutdown();
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialRenderProxyTests, AuthoredValuesMatchDirectCompilationForBasesAndInstances)
{
	FRenderSceneHarness Harness;
	auto* Base = MakeExpandedMaterial(
		nullptr, "CanonicalProxyBase");
	auto* Instance = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	auto* BaseTexture = Durin::NewObject<Durin::DTexture2D>();
	auto* OverrideTexture = Durin::NewObject<Durin::DTexture2D>();
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base));
	const auto TextureForUsage = [=](
		Durin::ETextureUsage, bool bOverride) {
		return bOverride ? OverrideTexture : BaseTexture;
	};

	ASSERT_TRUE(Base->SetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(),
		Durin::FVector3(0.15, 0.35, 0.55)));
	ASSERT_TRUE(Base->SetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::NormalName(),
		Durin::FVector3(0.0, 2.0, 0.0)));
	ASSERT_TRUE(Base->SetScalarParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::MetallicName(), 0.81f));
	ASSERT_TRUE(Base->SetScalarParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::RoughnessName(), 0.23f));
	ASSERT_TRUE(Base->SetScalarParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::AmbientOcclusionName(), 0.47f));
	ASSERT_TRUE(Base->SetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::EmissiveName(),
		Durin::FVector3(3.0, 5.0, 7.0)));
	ASSERT_TRUE(Base->SetScalarParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::OpacityName(), 0.68f));
	ASSERT_TRUE(Base->SetScalarParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::OpacityMaskName(), 0.39f));

	for (const Durin::FMaterialParameterDefinition& Definition
		: Base->GetParameterDefinitions())
	{
		if (Definition.Type == Durin::EMaterialParameterType::Texture)
		{
			auto Value = Definition.Value;
			Value.GetTexture().Texture = TextureForUsage(Definition.TextureUsage, false);
			Value.GetTexture().SamplerState.AddressU =
				Durin::EMaterialSamplerAddressMode::ClampToEdge;
			ASSERT_TRUE(Base->SetParameterValueByInfo(Definition.GetParameterInfo(), Value));
		}
		else if (Durin::AssetForge::Builtins::MaterialParameters::IsBuiltinParameter(
			Definition.Id,
			Durin::AssetForge::Builtins::MaterialParameters::EMaterialBuiltinParameterKind::UVChannel))
		{
			ASSERT_TRUE(Base->SetScalarParameterValue(
				Definition.Name, 2.6f));
		}
		else if (Durin::AssetForge::Builtins::MaterialParameters::IsBuiltinParameter(
			Definition.Id,
			Durin::AssetForge::Builtins::MaterialParameters::EMaterialBuiltinParameterKind::UVScale))
		{
			ASSERT_TRUE(Base->SetVector2ParameterValue(
				Definition.Name, Durin::FVector2(2.0, -3.0)));
		}
		else if (Durin::AssetForge::Builtins::MaterialParameters::IsBuiltinParameter(
			Definition.Id,
			Durin::AssetForge::Builtins::MaterialParameters::EMaterialBuiltinParameterKind::UVOffset))
		{
			ASSERT_TRUE(Base->SetVector2ParameterValue(
				Definition.Name, Durin::FVector2(7.0, -11.0)));
		}
		else if (Durin::AssetForge::Builtins::MaterialParameters::IsBuiltinParameter(
			Definition.Id,
			Durin::AssetForge::Builtins::MaterialParameters::EMaterialBuiltinParameterKind::UVRotation))
		{
			ASSERT_TRUE(Base->SetScalarParameterValue(Definition.Name, 0.75f));
		}
	}

	Durin::FMaterialRenderProxyRef BaseProxy =
		Base->GetRenderProxy();
	const FMaterialProxySnapshot BaseSnapshot =
		CaptureMaterialProxy(BaseProxy);
	ExpectRepresentationMatches(BaseSnapshot.Representation, Durin::Testing::CaptureMaterialRepresentation(*Base));
	const auto BaseBinding = GetMaterialBinding(BaseSnapshot.Representation);
	EXPECT_FLOAT_EQ(BaseBinding.Metallic, 0.81f);
	EXPECT_FLOAT_EQ(BaseBinding.Roughness, 0.23f);
	EXPECT_EQ(BaseBinding.Normal, Durin::FVector3f(0.0f, 2.0f, 0.0f));
	EXPECT_EQ(BaseBinding.Emissive, Durin::FVector3f(3.0f, 5.0f, 7.0f));
	for (size_t Role = 0; Role < BaseBinding.UVChannels.size(); ++Role)
	{
		if (!Durin::IsMaterialSurfaceOutputActive(
			Durin::AssetForge::Builtins::MaterialParameters::PBRMaterialProperties[Role], Base->GetStaticProperties()))
		{
			EXPECT_FLOAT_EQ(BaseBinding.UVChannels[Role], 0.0f);
			EXPECT_EQ(BaseBinding.UVScales[Role], Durin::FVector2f(1.0f));
			continue;
		}
		EXPECT_FLOAT_EQ(BaseBinding.UVChannels[Role], 2.6f);
		EXPECT_EQ(BaseBinding.UVScales[Role], Durin::FVector2f(2.0f, -3.0f));
		EXPECT_EQ(BaseBinding.UVOffsets[Role], Durin::FVector2f(7.0f, -11.0f));
		EXPECT_FLOAT_EQ(BaseBinding.UVRotations[Role], 0.75f);
		EXPECT_EQ(
			BaseBinding.Samplers[Role].AddressU,
			Durin::EMaterialSamplerAddressMode::ClampToEdge);
	}

	ASSERT_TRUE(Instance->SetScalarParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::MetallicName(), 0.17f));
	ASSERT_TRUE(Instance->SetScalarParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::RoughnessName(),
		2.5f));
	ASSERT_TRUE(Instance->SetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::NormalName(), Durin::FVector3(0.0)));
	ASSERT_TRUE(Instance->SetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::EmissiveName(),
		Durin::FVector3(100.0, -2.0, 4.0)));
	ASSERT_TRUE(Instance->SetScalarParameterValue(
		Durin::FName("RoughnessUVChannel"), 1.4f));
	ASSERT_TRUE(Instance->SetVector2ParameterValue(
		Durin::FName("NormalUVScale"),
		Durin::FVector2(2048.0, -2048.0)));

	Durin::FMaterialRenderProxyRef InstanceProxy =
		Instance->GetRenderProxy();
	const FMaterialProxySnapshot InstanceSnapshot =
		CaptureMaterialProxy(InstanceProxy);
	ExpectRepresentationMatches(
		InstanceSnapshot.Representation, Durin::Testing::CaptureMaterialRepresentation(*Instance));
	const auto InstanceBinding = GetMaterialBinding(InstanceSnapshot.Representation);
	EXPECT_FLOAT_EQ(InstanceBinding.Metallic, 0.17f);
	EXPECT_FLOAT_EQ(InstanceBinding.Roughness, 2.5f);
	EXPECT_EQ(InstanceBinding.Normal, Durin::FVector3f(0.0f));
	EXPECT_EQ(InstanceBinding.Emissive, Durin::FVector3f(100.0f, -2.0f, 4.0f));
	EXPECT_FLOAT_EQ(InstanceBinding.UVChannels[3], 1.4f);
	EXPECT_EQ(
		InstanceBinding.UVScales[1],
		Durin::FVector2f(2048.0f, -2048.0f));

	ASSERT_TRUE(Instance->ClearParameterValueByInfo(
		{.Name = Durin::AssetForge::Builtins::MaterialParameters::MetallicName()}));
	ASSERT_TRUE(Instance->ClearParameterValueByInfo(
		{.Name = Durin::AssetForge::Builtins::MaterialParameters::RoughnessName()}));
	ASSERT_TRUE(Instance->ClearParameterValueByInfo(
		{.Name = Durin::AssetForge::Builtins::MaterialParameters::NormalName()}));
	ASSERT_TRUE(Instance->ClearParameterValueByInfo(
		{.Name = Durin::AssetForge::Builtins::MaterialParameters::EmissiveName()}));
	ASSERT_TRUE(Instance->ClearParameterValueByInfo(
		{.Name = Durin::FName("RoughnessUVChannel")}));
	ASSERT_TRUE(Instance->ClearParameterValueByInfo(
		{.Name = Durin::FName("NormalUVScale")}));

	size_t DefinitionIndex = 0;
	size_t TextureRole = 0;
	for (const Durin::FMaterialParameterDefinition& Definition
		: Base->GetParameterDefinitions())
	{
		switch (Definition.Type)
		{
		case Durin::EMaterialParameterType::Scalar:
			ASSERT_TRUE(Instance->SetScalarParameterValue(
				Definition.Name,
				0.125f + static_cast<float>(DefinitionIndex) * 0.03125f));
			break;
		case Durin::EMaterialParameterType::Vector:
			ASSERT_TRUE(Instance->SetVectorParameterValue(
				Definition.Name,
				Durin::FVector3(
					0.25 + static_cast<double>(DefinitionIndex) * 0.01,
					0.5,
					0.75)));
			break;
		case Durin::EMaterialParameterType::Vector2:
			ASSERT_TRUE(Instance->SetVector2ParameterValue(
				Definition.Name,
				Durin::FVector2(
					4.0 + static_cast<double>(DefinitionIndex),
					-4.0 - static_cast<double>(DefinitionIndex))));
			break;
		case Durin::EMaterialParameterType::Vector4:
			ASSERT_TRUE(Instance->SetParameterValueByInfo(Definition.GetParameterInfo(),
				Durin::FMaterialParameterValue::MakeVector4(Durin::FVector4(0.25f, 0.5f, 0.75f, 1.f))));
			break;
		case Durin::EMaterialParameterType::Texture:
			ASSERT_TRUE(Instance->SetTextureParameterValue(
				Definition.Name,
				TextureForUsage(Definition.TextureUsage, true)));
			break;
		}

		EXPECT_TRUE(Instance->HasLocalParameterValueByInfo(Definition.GetParameterInfo()));
		const FMaterialProxySnapshot Overridden =
			CaptureMaterialProxy(InstanceProxy);
		ExpectRepresentationMatches(
			Overridden.Representation, Durin::Testing::CaptureMaterialRepresentation(*Instance));
		if (Definition.Type == Durin::EMaterialParameterType::Texture)
		{
			ASSERT_LT(TextureRole, size_t{8});
			const Durin::FRHITextureReferenceRef ExpectedTexture =
				OverrideTexture->GetTextureReferenceRHI();
			size_t RoleIndex = 0;
			const auto& Properties = Durin::AssetForge::Builtins::MaterialParameters::PBRMaterialProperties;
			for (; RoleIndex < Properties.size(); ++RoleIndex)
				if (Durin::AssetForge::Builtins::GetMaterialSurfaceParameterId(Properties[RoleIndex],
					Durin::AssetForge::Builtins::MaterialParameters::EMaterialBuiltinParameterKind::Texture) == Definition.Id) break;
			ASSERT_LT(RoleIndex, size_t{8});
			if (Durin::IsMaterialSurfaceOutputActive(Properties[RoleIndex], Instance->GetStaticProperties()))
			{
				EXPECT_EQ(GetMaterialBinding(Overridden.Representation).Textures[RoleIndex], ExpectedTexture);
				std::vector<Durin::DTexture*> UsedTextures;
				Instance->GetUsedTextures(UsedTextures);
				EXPECT_EQ(std::ranges::count(UsedTextures, OverrideTexture), 1);
			}
			else EXPECT_EQ(GetMaterialBinding(Overridden.Representation).Textures[RoleIndex], Durin::FRHITextureReferenceRef{});
			++TextureRole;
		}

		ASSERT_TRUE(Instance->ClearParameterValueByInfo(Definition.GetParameterInfo())) << Definition.Name.ToString();
		EXPECT_FALSE(Instance->HasLocalParameterValueByInfo(Definition.GetParameterInfo()));
		const FMaterialProxySnapshot Inherited =
			CaptureMaterialProxy(InstanceProxy);
		ExpectRepresentationMatches(
			Inherited.Representation, Durin::Testing::CaptureMaterialRepresentation(*Instance));
		ExpectRepresentationMatches(Inherited.Representation, Durin::Testing::CaptureMaterialRepresentation(*Base));
		++DefinitionIndex;
	}
	EXPECT_EQ(TextureRole, size_t{8});
	std::vector<Durin::DTexture*> UsedTextures{OverrideTexture};
	Instance->GetUsedTextures(UsedTextures);
	ASSERT_EQ(UsedTextures.size(), 1u);
	EXPECT_EQ(UsedTextures.front(), BaseTexture);

	Durin::MarkAsGarbage(OverrideTexture);
	Durin::MarkAsGarbage(BaseTexture);
	Durin::MarkAsGarbage(Instance);
	Durin::MarkAsGarbage(Base);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	Durin::ReleaseMaterialRenderProxy_GameThread(std::move(InstanceProxy));
	Durin::ReleaseMaterialRenderProxy_GameThread(std::move(BaseProxy));
	WaitForRenderingThread();
	Harness.Shutdown();
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialRenderProxyTests, TemplateIdentitiesDoNotOverrideEditedDeclarations)
{
	FRenderSceneHarness Harness;
	auto* Base = Durin::NewObject<Durin::DMaterial>();
	auto* Texture = Durin::NewObject<Durin::DTexture2D>();
	auto Definitions = Durin::AssetForge::Builtins::MakePBRMaterialParameterDefinitions();
	for (auto& Definition : Definitions)
	{
		if (Definition.Name == Durin::AssetForge::Builtins::MaterialParameters::RoughnessName())
		{
			Definition.MaximumValue = 4.0f;
			Definition.Value = Durin::FMaterialParameterValue::MakeScalar(2.5f);
		}
		if (Definition.Name == Durin::AssetForge::Builtins::MaterialParameters::NormalTextureName())
		{
			Definition.Value.GetTexture().Texture = Texture;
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
	auto Proxy = Base->GetRenderProxy();
	const auto Snapshot = CaptureMaterialProxy(Proxy);
	const auto Binding = GetMaterialBinding(Snapshot.Representation);
	EXPECT_FLOAT_EQ(Binding.Roughness, 2.5f);
	ASSERT_TRUE(Texture->GetTextureReferenceRHI());
	EXPECT_EQ(Binding.Textures[1], Texture->GetTextureReferenceRHI());
	ExpectRepresentationMatches(Snapshot.Representation, Durin::Testing::CaptureMaterialRepresentation(*Base));
	Durin::ReleaseMaterialRenderProxy_GameThread(std::move(Proxy));
	Durin::MarkAsGarbage(Base);
	Durin::MarkAsGarbage(Texture);
	WaitForRenderingThread();
	Harness.Shutdown();
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialRenderProxyTests, NonFinitePublicationUsesGenericValidation)
{
	FRenderSceneHarness Harness;
	auto* Base = MakeExpandedMaterial(nullptr, "NonFiniteTemplate");
	auto* Instance = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_TRUE(Instance->SetParentEditorOnly(Base));
	auto Proxy = Instance->GetRenderProxy();
	const auto Initial = CaptureMaterialProxy(Proxy);
	// Bypass the setter's validation to exercise the render boundary's final guard.
	Durin::Testing::FMaterialTestState Publication;
	Publication.ShaderMap = Instance->GetGameThreadShaderMap();
	Publication.StaticProperties = Durin::Testing::CaptureMaterialTestState(*Instance).GetStaticProperties();
	Publication.Parameters.push_back({
		.Id = Instance->FindParameterDefinition(
			Durin::AssetForge::Builtins::MaterialParameters::RoughnessName())->Name.ToString(),
		.Value = std::numeric_limits<float>::quiet_NaN(),
	});
	Durin::ResetMaterialRenderProxyCounters();
	Durin::Testing::QueueMaterialTestState(*Proxy, std::move(Publication));
	const auto Snapshot = CaptureMaterialProxy(Proxy);
	EXPECT_GT(Durin::GetMaterialRenderProxyCounters().RepresentationValidationFailureCount, 0u);
	ExpectRepresentationMatches(Snapshot.Representation, Durin::FMaterialRenderRepresentation{});
	Durin::ReleaseMaterialRenderProxy_GameThread(std::move(Proxy));
	Durin::MarkAsGarbage(Instance);
	Durin::MarkAsGarbage(Base);
	WaitForRenderingThread();
	Harness.Shutdown();
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialRenderProxyTests, QueuedParameterUpdatesPreserveIntermediateValues)
{
	FRenderSceneHarness Harness;
	auto* Root = MakeExpandedMaterial(nullptr, "CoalescedProxyMaterial");
	auto* Material = Durin::DMaterialInstanceDynamic::Create(Root);
	ASSERT_TRUE(Material);
	Durin::FMaterialRenderProxyRef Proxy =
		Material->GetRenderProxy();
	const auto Initial = CaptureMaterialProxy(Proxy);
	std::optional<Durin::FMaterialRenderRepresentation> Between;

	ASSERT_TRUE(Material->SetScalarParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::MetallicName(), 0.27f));
	Durin::EnqueueRenderCommand("CaptureBetweenMaterialPublications", [&](Durin::FRHICommandListImmediate&) {
		if (Proxy->EvaluateUniformExpressions_RenderThread()) Between = Proxy->GetUniformExpressionCache().Representation;
	});
	ASSERT_TRUE(Material->SetScalarParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::RoughnessName(), 0.63f));
	ASSERT_TRUE(Material->SetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::EmissiveName(),
		Durin::FVector3(2.0, 3.0, 5.0)));
	const FMaterialProxySnapshot Updated = CaptureMaterialProxy(Proxy);
	ASSERT_TRUE(Between);
	EXPECT_FLOAT_EQ(GetMaterialBinding(*Between).Metallic, 0.27f);
	EXPECT_FLOAT_EQ(GetMaterialBinding(*Between).Roughness, GetMaterialBinding(Initial.Representation).Roughness);
	const auto UpdatedBinding = GetMaterialBinding(Updated.Representation);
	EXPECT_FLOAT_EQ(UpdatedBinding.Metallic, 0.27f);
	EXPECT_FLOAT_EQ(UpdatedBinding.Roughness, 0.63f);
	EXPECT_EQ(UpdatedBinding.Emissive, Durin::FVector3f(2.0f, 3.0f, 5.0f));
	ExpectRepresentationMatches(Updated.Representation, Durin::Testing::CaptureMaterialRepresentation(*Material));
	Proxy->InvalidateUniformExpressionCache_GameThread();
	const auto Invalidated = CaptureMaterialProxy(Proxy);
	EXPECT_EQ(Invalidated.ShaderMap, Updated.ShaderMap);
	EXPECT_EQ(Invalidated.Cache, Updated.Cache);
	auto State = Durin::Testing::CaptureMaterialTestState(*Material);
	State.bIsCompiling = true;
	Durin::Testing::QueueMaterialTestState(*Proxy, State);
	const auto Pending = CaptureMaterialProxy(Proxy);
	EXPECT_TRUE(Pending.bHasMaterial);
	EXPECT_EQ(Pending.ShaderMap, Updated.ShaderMap);
	State.bIsCompiling = false;
	Durin::Testing::QueueMaterialTestState(*Proxy, State);

	Durin::MarkAsGarbage(Material);
	Durin::MarkAsGarbage(Root);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	Durin::ReleaseMaterialRenderProxy_GameThread(std::move(Proxy));
	WaitForRenderingThread();
	Harness.Shutdown();
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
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
	Durin::FMaterialRenderProxyRef LeafProxy =
		Leaf->GetRenderProxy();
	const FMaterialProxySnapshot Initial =
		CaptureMaterialProxy(LeafProxy);
	ExpectRepresentationMatches(
		Initial.Representation, Durin::Testing::CaptureMaterialRepresentation(*Leaf));

	ASSERT_TRUE(FirstBase->SetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(),
		Durin::FVector3(0.25, 0.45, 0.65)));
	const FMaterialProxySnapshot BeforeLazyResolve =
		CaptureMaterialProxy(LeafProxy, false);
	EXPECT_EQ(
		BeforeLazyResolve.ResolutionCount,
		Initial.ResolutionCount);

	const FMaterialProxySnapshot AfterLazyResolve =
		CaptureMaterialProxy(LeafProxy);
	EXPECT_GT(
		AfterLazyResolve.ResolutionCount,
		Initial.ResolutionCount);
	ExpectRepresentationMatches(
		AfterLazyResolve.Representation, Durin::Testing::CaptureMaterialRepresentation(*Leaf));

	ASSERT_TRUE(Chain.front()->SetParentEditorOnly(SecondBase));
	const FMaterialProxySnapshot Reparented =
		CaptureMaterialProxy(LeafProxy);
	EXPECT_GT(
		Reparented.ResolutionCount,
		AfterLazyResolve.ResolutionCount);
	ExpectRepresentationMatches(
		Reparented.Representation, Durin::Testing::CaptureMaterialRepresentation(*Leaf));

	ASSERT_TRUE(Chain[ChainLength / 2]->SetScalarParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::OpacityName(), 0.35f));
	const FMaterialProxySnapshot LocallyOverridden =
		CaptureMaterialProxy(LeafProxy);
	EXPECT_FLOAT_EQ(
		GetMaterialBinding(LocallyOverridden.Representation).BaseColor.a,
		0.35f);
	ExpectRepresentationMatches(
		LocallyOverridden.Representation, Durin::Testing::CaptureMaterialRepresentation(*Leaf));

	for (auto It = Chain.rbegin(); It != Chain.rend(); ++It)
	{
		Durin::MarkAsGarbage(*It);
	}
	Durin::MarkAsGarbage(SecondBase);
	Durin::MarkAsGarbage(FirstBase);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	Durin::ReleaseMaterialRenderProxy_GameThread(
		std::move(LeafProxy));
	WaitForRenderingThread();
	Harness.Shutdown();
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialRenderProxyTests, PublishedStateOutlivesOwnersAndPostLoadDuplication)
{
	FRenderSceneHarness Harness;
	auto* Base = MakeExpandedMaterial(
		nullptr, "ProxyLifetimeBase");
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
	const FMaterialProxySnapshot BeforeDestruction =
		CaptureMaterialProxy(DuplicateProxy);
	ExpectRepresentationMatches(
		BeforeDestruction.Representation, Durin::Testing::CaptureMaterialRepresentation(*Duplicate));

	Durin::MarkAsGarbage(Duplicate);
	Durin::MarkAsGarbage(Source);
	Durin::MarkAsGarbage(Base);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	EXPECT_FALSE(Durin::GDObjectArray.Contains(Duplicate));
	EXPECT_FALSE(Durin::GDObjectArray.Contains(Source));
	EXPECT_FALSE(Durin::GDObjectArray.Contains(Base));

	const FMaterialProxySnapshot AfterDestruction =
		CaptureMaterialProxy(DuplicateProxy);
	ExpectRepresentationMatches(
		AfterDestruction.Representation,
		BeforeDestruction.Representation);
	EXPECT_EQ(
		AfterDestruction.PublicationCount,
		BeforeDestruction.PublicationCount);

	Durin::ReleaseMaterialRenderProxy_GameThread(
		std::move(DuplicateProxy));
	WaitForRenderingThread();
	Harness.Shutdown();
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialRenderProxyTests, SharedUsersAndSlotsPreserveInterleavedPublicationAndDestruction)
{
	FRenderSceneHarness Harness;
	constexpr uint32 ChainLength = 3;
	constexpr uint32 SharedUserCount = 2;
	constexpr uint32 SlotCount = 2;
	constexpr uint32 UnrelatedMaterialCount = 1;
	auto CapturePrimitiveCount = [&Harness]() -> size_t {
		size_t Count = 0;
		Durin::EnqueueRenderCommand("CaptureMaterialInterleavedPrimitiveCount",
			[&Count, Scene = Harness.Scene](
				Durin::FRHICommandListImmediate&) {
				Scene->UpdateAllPrimitiveSceneInfos();
				Count = Scene->GetPrimitiveSceneInfos().size();
			});
		WaitForRenderingThread();
		return Count;
	};

	auto* Base = MakeExpandedMaterial(
		nullptr, "ProxyInterleavedBase");
	auto* AlternateBase = MakeExpandedMaterial(
		nullptr, "ProxyInterleavedAlternateBase");
	ASSERT_TRUE(Base->SetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(),
		Durin::FVector3(0.1, 0.2, 0.3)));
	ASSERT_TRUE(AlternateBase->SetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(),
		Durin::FVector3(0.8, 0.7, 0.6)));

	std::vector<Durin::DMaterialInstance*> Chain;
	Chain.reserve(ChainLength);
	Durin::DMaterialInterface* Parent = Base;
	for (uint32 Index = 0; Index < ChainLength; ++Index)
	{
		auto* Instance = Durin::NewObject<Durin::DMaterialInstanceConstant>(
			Durin::GetTransientPackage(),
			Durin::FName(std::format("ProxyInterleavedChain{}", Index)));
		ASSERT_TRUE(Instance->SetParentEditorOnly(Parent));
		Chain.push_back(Instance);
		Parent = Instance;
	}
	Durin::DMaterialInstance* Leaf = Chain.back();
	Durin::FMaterialRenderProxyRef LeafProxy =
		Leaf->GetRenderProxy();
	ASSERT_TRUE(LeafProxy);
	const FMaterialProxySnapshot InitialLeaf = CaptureMaterialProxy(LeafProxy);

	auto* Shared = MakeExpandedMaterial(
		nullptr, "ProxyInterleavedShared");
	auto* Replacement = MakeExpandedMaterial(
		nullptr, "ProxyInterleavedReplacement");
	std::vector<Durin::DMaterial*> SlotMaterials;
	SlotMaterials.reserve(SlotCount);
	for (uint32 SlotIndex = 0; SlotIndex < SlotCount; ++SlotIndex)
	{
		auto* Material = MakeExpandedMaterial(
			nullptr,
			Durin::FName(std::format("ProxyInterleavedSlotMaterial{}", SlotIndex)));
		ASSERT_TRUE(Material->SetVectorParameterValue(
			Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(),
			Durin::FVector3(
				0.05 + 0.05 * SlotIndex,
				0.15 + 0.04 * SlotIndex,
				0.25 + 0.03 * SlotIndex)));
		SlotMaterials.push_back(Material);
	}
	ASSERT_TRUE(Shared->SetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(),
		Durin::FVector3(0.2, 0.4, 0.6)));
	ASSERT_TRUE(Replacement->SetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(),
		Durin::FVector3(0.9, 0.1, 0.2)));

	Durin::DStaticMesh* Mesh = Durin::DStaticMesh::CreateDebugTriangle();
	ASSERT_NE(Mesh, nullptr);
	for (uint32 SlotIndex = 1; SlotIndex < SlotCount; ++SlotIndex)
	{
		AddDebugMaterialSlot(
			Mesh,
			std::format("ProxyInterleavedSlot{}", SlotIndex));
	}

	std::vector<Durin::DStaticMeshComponent*> Components;
	Components.reserve(SharedUserCount);
	for (uint32 UserIndex = 0; UserIndex < SharedUserCount; ++UserIndex)
	{
		auto* Component = Harness.CreateStaticMeshComponent(
			Durin::FName(std::format("ProxyInterleavedUser{}", UserIndex)));
		ASSERT_NE(Component, nullptr);
		Component->SetStaticMesh(Mesh);
		Component->SetMaterial(0, Shared);
		for (uint32 SlotIndex = 1; SlotIndex < SlotCount; ++SlotIndex)
		{
			Component->SetMaterial(SlotIndex, SlotMaterials[SlotIndex]);
		}
		Component->RegisterComponent();
		Components.push_back(Component);
	}

	const FMaterialSlotsSnapshot InitialSlots =
		CaptureMaterialSlots(Harness.Scene);
	ASSERT_EQ(InitialSlots.Materials.size(), SlotCount);
	EXPECT_EQ(
		InitialSlots.MaterialProxies[0],
		Shared->GetRenderProxy(Harness.Scene->GetFeatureLevel()).GetReference());
	EXPECT_EQ(
		CapturePrimitiveCount(),
		static_cast<size_t>(SharedUserCount));

	std::vector<Durin::DMaterial*> UnrelatedMaterials;
	UnrelatedMaterials.reserve(UnrelatedMaterialCount);
	for (uint32 Index = 0; Index < UnrelatedMaterialCount; ++Index)
	{
		UnrelatedMaterials.push_back(MakeExpandedMaterial(
			nullptr,
			Durin::FName(std::format("ProxyInterleavedUnrelated{}", Index))));
	}

	Durin::FMaterialRenderProxyRef SharedProxy =
		Shared->GetRenderProxy(Harness.Scene->GetFeatureLevel());
	Durin::FMaterialRenderProxyRef QueuedDestructionProxy;
	{
		auto* QueuedDestructionMaterial = MakeExpandedMaterial(
			nullptr, "ProxyInterleavedQueuedDestruction");
		QueuedDestructionProxy =
			QueuedDestructionMaterial->GetRenderProxy();
		ASSERT_TRUE(QueuedDestructionProxy);
		CaptureMaterialProxy(QueuedDestructionProxy);
		Durin::MarkAsGarbage(QueuedDestructionMaterial);
	}

	Durin::ResetMaterialLoadedQueryDiagnostics();
	Durin::ResetMaterialRenderProxyCounters();
	const auto CommandStarted = std::make_shared<std::promise<void>>();
	std::future<void> CommandStartedFuture = CommandStarted->get_future();
	const auto AllowCommandCompletion = std::make_shared<std::promise<void>>();
	std::shared_future<void> AllowCommandCompletionFuture =
		AllowCommandCompletion->get_future().share();
	Durin::EnqueueRenderCommand("BlockMaterialInterleavedPublication",
		[CommandStarted, AllowCommandCompletionFuture](
			Durin::FRHICommandListImmediate&) {
			CommandStarted->set_value();
			AllowCommandCompletionFuture.wait();
		});
	CommandStartedFuture.wait();

	for (uint32 UpdateIndex = 0; UpdateIndex < 6; ++UpdateIndex)
	{
		ASSERT_TRUE(Base->SetVectorParameterValue(
			Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(),
			Durin::FVector3(
				0.25 + 0.05 * UpdateIndex,
				0.35 + 0.04 * UpdateIndex,
				0.45 + 0.03 * UpdateIndex)));
		ASSERT_TRUE(Shared->SetVectorParameterValue(
			Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(),
			Durin::FVector3(
				0.3 + 0.05 * UpdateIndex,
				0.45 + 0.03 * UpdateIndex,
				0.6 - 0.02 * UpdateIndex)));
	}
	Components[0]->SetMaterial(0, Replacement);
	Components[0]->SetMaterial(0, Shared);
	Components[1]->SetMaterial(1, Replacement);
	Components[1]->SetMaterial(1, SlotMaterials[1]);

	AllowCommandCompletion->set_value();
	const FMaterialSlotsSnapshot UpdatedSlots =
		CaptureMaterialSlots(Harness.Scene);
	ASSERT_EQ(UpdatedSlots.Materials.size(), SlotCount);
	EXPECT_EQ(
		UpdatedSlots.MaterialProxies[0],
		SharedProxy.GetReference());
	EXPECT_EQ(
		CapturePrimitiveCount(),
		static_cast<size_t>(SharedUserCount));
	ExpectColorNear(
		GetMaterialBinding(UpdatedSlots.Materials[0]).BaseColor,
		Durin::FVector4f(0.55f, 0.60f, 0.50f, 1.0f));

	const FMaterialProxySnapshot UpdatedLeaf = CaptureMaterialProxy(LeafProxy);
	EXPECT_GT(UpdatedLeaf.ResolutionCount, InitialLeaf.ResolutionCount);
	ExpectColorNear(
		GetMaterialBinding(UpdatedLeaf.Representation).BaseColor,
		Durin::FVector4f(0.50f, 0.55f, 0.60f, 1.0f));
	const Durin::FMaterialLoadedQueryDiagnostics QueryDiagnostics =
		Durin::GetMaterialLoadedQueryDiagnostics();
	EXPECT_EQ(
		QueryDiagnostics.LastOperation,
		Durin::EMaterialLoadedQueryOperation::Dependents);
	EXPECT_EQ(QueryDiagnostics.QueryCount, 12);
	EXPECT_EQ(QueryDiagnostics.SnapshotCount, 12);
	EXPECT_EQ(QueryDiagnostics.ScannedObjectCount, 0u);
	EXPECT_GT(QueryDiagnostics.ScannedMaterialCount, 0);
	const Durin::FMaterialRenderProxyCounters ProxyCounters =
		Durin::GetMaterialRenderProxyCounters();
	EXPECT_GE(ProxyCounters.PublicationCount, 1);

	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
	const FMaterialProxySnapshot AfterQueuedDestruction =
		CaptureMaterialProxy(QueuedDestructionProxy);
	EXPECT_GT(AfterQueuedDestruction.ResolutionCount, 0);

	for (Durin::DStaticMeshComponent* Component : Components)
	{
		Component->UnregisterComponent();
		Durin::MarkAsGarbage(Component);
	}
	for (Durin::DMaterial* Material : UnrelatedMaterials)
	{
		Durin::MarkAsGarbage(Material);
	}
	for (Durin::DMaterial* Material : SlotMaterials)
	{
		Durin::MarkAsGarbage(Material);
	}
	for (Durin::DMaterialInstance* Instance : Chain)
	{
		Durin::MarkAsGarbage(Instance);
	}
	Durin::MarkAsGarbage(Replacement);
	Durin::MarkAsGarbage(Shared);
	Durin::MarkAsGarbage(Mesh);
	Durin::MarkAsGarbage(AlternateBase);
	Durin::MarkAsGarbage(Base);
	Durin::ReleaseMaterialRenderProxy_GameThread(std::move(QueuedDestructionProxy));
	Durin::ReleaseMaterialRenderProxy_GameThread(std::move(SharedProxy));
	Durin::ReleaseMaterialRenderProxy_GameThread(std::move(LeafProxy));
	WaitForRenderingThread();
	Harness.Shutdown();
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialRenderProxyTests, FailedCompilationPublishesErrorAndRecoveryForEachOwner)
{
	FRenderSceneHarness Harness;
	auto* Root = MakeExpandedMaterial(nullptr, "FailedCompileProxyRoot");
	ASSERT_NE(Root, nullptr);
	auto* Instance = Durin::NewObject<Durin::DMaterialInstanceConstant>();
	ASSERT_TRUE(Instance->SetParentEditorOnly(Root));
	Durin::FMaterialPropertyOverrides Masked;
	Masked.bOverrideBlendMode = true;
	Masked.Values.BlendMode = Durin::EMaterialBlendMode::Masked;
	ASSERT_TRUE(Instance->SetPropertyOverrides(Masked));
	Durin::FAssetCompilingManager::Get().FinishAllCompilation();
	for (Durin::DMaterialInterface* Owner : {static_cast<Durin::DMaterialInterface*>(Instance), static_cast<Durin::DMaterialInterface*>(Root)})
	{
		ASSERT_TRUE(Owner->GetGameThreadShaderMap());
		auto Proxy = Owner->GetRenderProxy();
		const auto Before = CaptureMaterialProxy(Proxy);
		ASSERT_TRUE(Durin::Testing::FailMaterialCompilation(*Owner));
		EXPECT_FALSE(Owner->GetGameThreadShaderMap());
		EXPECT_FALSE(Owner->GetMaterialCompileDiagnostics().empty());

		const auto Error = CaptureMaterialProxy(Proxy);
		EXPECT_GT(Error.PublicationCount, Before.PublicationCount);
		ExpectRepresentationMatches(Error.Representation, Durin::FMaterialRenderRepresentation{});
		ExpectRepresentationMatches(Durin::Testing::CaptureMaterialRepresentation(*Owner), Error.Representation);
		ASSERT_TRUE(Durin::RequestMaterialRecompile(*Owner));
		Durin::FAssetCompilingManager::Get().FinishAllCompilation();
		ASSERT_TRUE(Owner->GetMaterialCompileStatus().IsCurrent());
		const auto Recovered = CaptureMaterialProxy(Proxy);
		EXPECT_GT(Recovered.PublicationCount, Error.PublicationCount);
		ExpectRepresentationMatches(Recovered.Representation, Before.Representation);

		Durin::MIR::FCompilerInput InvalidInput;
		InvalidInput.IR.Version = 0;
		InvalidInput.StaticProperties = Owner->GetStaticProperties();

		const auto CompilerEnvironmentResult = Durin::BuildDefaultMaterialCompilerEnvironment(InvalidInput.Environment);
		ASSERT_TRUE(CompilerEnvironmentResult) << CompilerEnvironmentResult.error();
		EXPECT_FALSE(Durin::FMaterialProxyTestAccess::Submit(*Owner, std::move(InvalidInput)));
		EXPECT_EQ(Owner->GetMaterialCompileStatus().State, Durin::EMaterialCompileState::Failed);
		ExpectRepresentationMatches(CaptureMaterialProxy(Proxy).Representation, Durin::FMaterialRenderRepresentation{});
		ASSERT_TRUE(Durin::RequestMaterialRecompile(*Owner));
		Durin::FAssetCompilingManager::Get().FinishAllCompilation();
		const auto Ready = Owner->GetMaterialCompileStatus();
		ASSERT_TRUE(Ready.IsCurrent());

		Durin::ReleaseMaterialRenderProxy_GameThread(std::move(Proxy));
	}
	Durin::MarkAsGarbage(Instance);
	Durin::MarkAsGarbage(Root);
	WaitForRenderingThread();
	Harness.Shutdown();
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialResourceTests, DetachedSnapshotsSurviveOwnerRetirement)
{
	using namespace Durin;
	FRenderSceneHarness Harness;
	auto* Material = MakeExpandedMaterial(nullptr, "DetachedSnapshot");
	ASSERT_NE(Material, nullptr);
	ASSERT_NE(Material->GetMaterialResource(), nullptr);
	const auto& Owner = *Material->GetMaterialResource();
	const auto Program = Owner.GetGameThreadShaderMap();
	ASSERT_TRUE(Program);
	auto Snapshot = Durin::Testing::CaptureMaterialTestState(*Material);
	EXPECT_EQ(Snapshot.ShaderMap, Program);
	const auto Scalar = std::ranges::find(Snapshot.Parameters, EMaterialParameterType::Scalar,
		&Durin::Testing::FMaterialTestParameter::GetType);
	ASSERT_NE(Scalar, Snapshot.Parameters.end());
	const auto Original = Scalar->Value.GetScalar();
	Scalar->Value = Original + 1.f;
	const auto Current = Durin::Testing::CaptureMaterialTestState(*Material);
	EXPECT_EQ(Current.Parameters.at(Scalar - Snapshot.Parameters.begin()).Value.GetScalar(), Original);
	const FWeakObjectPtr WeakOwner(Material);
	MarkAsGarbage(Material);
	CollectGarbage(EObjectFlags::Standalone);
	WaitForRenderingThread();
	EXPECT_FALSE(WeakOwner.Get());
	EXPECT_EQ(Snapshot.ShaderMap, Program);
	EXPECT_TRUE(Snapshot.StaticProperties);
	EXPECT_EQ(Scalar->Value.GetScalar(), Original + 1.f);
	Harness.Shutdown();
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FMaterialRenderProxyTests, DynamicInstanceSwitchesFromAssetToExternalTextureAndBack)
{
	using namespace Durin;
	FRenderSceneHarness Harness;
	auto* Root = MakeExpandedMaterial(nullptr, "SwitchTextureBinding");
	ASSERT_NE(Root, nullptr);
	auto* Dynamic = DMaterialInstanceDynamic::Create(Root);
	ASSERT_NE(Dynamic, nullptr);
	auto* Asset = NewObject<DTexture2D>();
	auto* External = NewObject<DTexture2D>();
	{
		const FMaterialParameterInfo Info{.Name = AssetForge::Builtins::MaterialParameters::BaseColorTextureName()};
		const auto AssetRef = Asset->GetTextureReferenceRHI();
		const auto ExternalRef = External->GetTextureReferenceRHI();
		ASSERT_TRUE(AssetRef && ExternalRef);
		ASSERT_NE(AssetRef, ExternalRef);
		const auto Proxy = Dynamic->GetRenderProxy();
		ASSERT_TRUE(Dynamic->SetTextureParameterValue(Info.Name, Asset));
		EXPECT_EQ(GetMaterialBinding(CaptureMaterialProxy(Proxy).Representation).Textures[0], AssetRef);

		const std::array BindExternal{FMaterialDynamicParameterUpdate::SetTextureReferenceByInfo(Info, ExternalRef)};
		ASSERT_TRUE(Dynamic->ApplyDynamicParameterUpdates(BindExternal));
		EXPECT_EQ(GetMaterialBinding(CaptureMaterialProxy(Proxy).Representation).Textures[0], ExternalRef);

		ASSERT_TRUE(Dynamic->SetTextureParameterValue(Info.Name, Asset));
		FMaterialParameterValue Local;
		ASSERT_TRUE(Dynamic->GetLocalParameterValueByInfo(Info, Local));
		EXPECT_EQ(Local.GetTexture().Texture.Get(), Asset);
		EXPECT_FALSE(Local.GetTexture().TextureReference);
		EXPECT_EQ(GetMaterialBinding(CaptureMaterialProxy(Proxy).Representation).Textures[0], AssetRef);
	}
	MarkAsGarbage(Dynamic);
	MarkAsGarbage(Root);
	MarkAsGarbage(Asset);
	MarkAsGarbage(External);
	CollectGarbage(EObjectFlags::Standalone);
	WaitForRenderingThread();
	Harness.Shutdown();
	CollectGarbage(EObjectFlags::Standalone);
}

TEST(FMaterialRenderProxyTests, ClassifiedTextureValuesSeparateAuthoringFromPublication)
{
	using namespace Durin;
	FRenderSceneHarness Harness;
	auto* Root = MakeExpandedMaterial(nullptr, "UnifiedTextureValues");
	auto* Instance = NewObject<DMaterialInstanceConstant>();
	ASSERT_TRUE(Instance->SetParentEditorOnly(Root));
	auto* Dynamic = DMaterialInstanceDynamic::Create(Root);
	ASSERT_TRUE(Dynamic);
	auto* Texture = NewObject<DTexture2D>();
	{
		const auto Id = Root->FindParameterDefinition(AssetForge::Builtins::MaterialParameters::BaseColorTextureName())->Id;
		const auto Authored = FMaterialParameterValue::MakeTexture(Texture, {}, EMaterialTextureFallback::Black);
		FMaterialInstanceParameterSet Original;
		Original.SetParameter(0, Authored);
		auto Published = Original;
		Published.ResolveTextureReferences();
		EXPECT_EQ(Original.GetFields().front().Value.GetTexture().Texture.Get(), Texture);
		EXPECT_FALSE(Published.GetFields().front().Value.GetTexture().Texture);
		EXPECT_EQ(Published.GetFields().front().Value.GetTexture().TextureReference, Texture->GetTextureReferenceRHI());
		FMaterialParameterValue RenderValue;
		ASSERT_TRUE(Published.GetParameterValue(0, RenderValue));
		EXPECT_TRUE(RenderValue.IsRenderThreadValue());
		EXPECT_EQ(Authored.GetTexture().Texture.Get(), Texture);
		EXPECT_FALSE(Authored.GetTexture().TextureReference);
		const auto Info = Root->FindParameterDefinition(Id)->GetParameterInfo();
		EXPECT_FALSE(Root->SetParameterValueByInfo(Info, RenderValue));
		EXPECT_FALSE(Instance->SetParameterValueByInfo(Info, RenderValue));
		EXPECT_FALSE(Dynamic->SetParameterValueByInfo(Info, RenderValue));
		const std::array BindReference{FMaterialDynamicParameterUpdate::SetTextureReferenceByInfo(Info, Texture->GetTextureReferenceRHI())};
		ASSERT_TRUE(Dynamic->ApplyDynamicParameterUpdates(BindReference));
		FMaterialParameterValue Override;
		ASSERT_TRUE(Dynamic->GetLocalParameterValueByInfo(Info, Override));
		EXPECT_EQ(Override.GetTexture().TextureReference, Texture->GetTextureReferenceRHI());
		EXPECT_EQ(Override.GetTexture().SamplerState, Root->FindParameterDefinition(Id)->Value.GetTexture().SamplerState);
		EXPECT_TRUE(Dynamic->ClearParameterValueByInfo(Info));
		const std::array Declarations{FMaterialCompilerParameterDeclaration{Id, EMaterialParameterType::Texture}};
		const auto Layout = CompileMaterialLayout(Declarations);
		ASSERT_TRUE(Layout);
		FMaterialRenderRepresentationBuilder Invalid(Layout.Layout);
		EXPECT_FALSE(Invalid.SetParameter(Id, Authored));
		FMaterialRenderRepresentationBuilder Builder(Layout.Layout);
		ASSERT_TRUE(Builder.SetParameter(Id, RenderValue));
		FMaterialRenderRepresentation Representation;
		FMaterialRenderValidationDiagnostic Diagnostic;
		ASSERT_TRUE(Builder.Build(Representation, Diagnostic));
		Published = {};
		RenderValue = FMaterialParameterValue::MakeTexture(nullptr);
		ASSERT_EQ(Representation.GetResources().size(), 1u);
		EXPECT_EQ(Representation.GetResources().front(), Texture->GetTextureReferenceRHI());

	}
	MarkAsGarbage(Dynamic);
	MarkAsGarbage(Instance);
	MarkAsGarbage(Root);
	MarkAsGarbage(Texture);
	CollectGarbage(EObjectFlags::Standalone);
	WaitForRenderingThread();
	Harness.Shutdown();
	CollectGarbage(EObjectFlags::Standalone);
}
