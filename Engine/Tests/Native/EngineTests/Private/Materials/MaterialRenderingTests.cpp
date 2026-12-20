#include <gtest/gtest.h>
#include "Misc/MountPathTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "AssetForge/Builtins/PBRMaterialParameters.h"
#include "Materials/MaterialRenderProxy.h"
#include "MaterialRenderingTestFixture.h"
#include "Asset/PackageReload.h"
#include "DObject/PackagePersistence.h"
#include "NativeAssetTestSupport.h"

TEST(FMaterialRenderingTests, AuthoredSpecularMatchesIndependentAlignedDirectAndEnvironmentEquations)
{
	using namespace Durin;
	constexpr float Pi = 3.14159265358979323846f;
	for (const float Metallic : {0.f, .5f, 1.f})
	for (const float Specular : {-1.f, 0.f, .25f, .5f, 1.f, 2.f})
	{
		SCOPED_TRACE(std::format("metallic {} specular {}", Metallic, Specular));
		const float F0 = .08f * std::clamp(Specular, 0.f, 1.f) * (1.f - Metallic) + .5f * Metallic;
		FPBRDirectLightingInput Direct; Direct.BaseColor = FVector3f(.5f);
		Direct.Metallic = Metallic; Direct.Specular = Specular;
		const float ExpectedDirect = ((1.f - F0) * (1.f - Metallic) * .5f + 4.f * F0) / Pi;
		FPBREnvironmentLightingInput Environment; Environment.BaseColor = FVector3f(.5f);
		Environment.Metallic = Metallic; Environment.Specular = Specular;
		Environment.Irradiance = FVector3f(Pi); Environment.PrefilteredRadiance = FVector3f(2.f);
		Environment.BrdfLut = {.5f, .125f};
		const float ExpectedEnvironment = .5f * (1.f - F0) * (1.f - Metallic) + F0 + .25f;
		for (uint32 C = 0; C < 3; ++C)
		{
			EXPECT_NEAR(EvaluatePBRDirectLighting(Direct)[C], ExpectedDirect, 1e-4f);
			EXPECT_NEAR(EvaluatePBREnvironmentLighting(Environment)[C], ExpectedEnvironment, 1e-4f);
		}
	}
}

TEST(FMaterialRenderingTests, LocalLightAttenuationHasFiniteExactBoundaries)
{
	EXPECT_FLOAT_EQ(Durin::EvaluatePointLightAttenuation(1.0f, 1.0f), 0.0f);
	EXPECT_FLOAT_EQ(Durin::EvaluatePointLightAttenuation(4.0f, 1.0f), 0.0f);
	EXPECT_TRUE(std::isfinite(Durin::EvaluatePointLightAttenuation(0.0f, 10.0f)));
	EXPECT_GT(Durin::EvaluatePointLightAttenuation(0.0f, 10.0f), 0.0f);
	EXPECT_GT(Durin::EvaluatePointLightAttenuation(0.25f, 1.0f), 0.0f);
	EXPECT_FLOAT_EQ(
		Durin::EvaluateSpotLightConeAttenuation(0.5f, 1.0f, 0.5f), 0.0f);
	EXPECT_FLOAT_EQ(
		Durin::EvaluateSpotLightConeAttenuation(1.0f, 1.0f, 0.5f), 1.0f);
	EXPECT_NEAR(
		Durin::EvaluateSpotLightConeAttenuation(0.75f, 1.0f, 0.5f), 0.5f, 1.0e-6f);
	EXPECT_FLOAT_EQ(
		Durin::EvaluateSpotLightConeAttenuation(0.5f, 0.5f, 0.5f), 0.0f);
	EXPECT_FLOAT_EQ(
		Durin::EvaluateSpotLightConeAttenuation(0.5001f, 0.5f, 0.5f), 1.0f);
}

TEST(FMaterialRenderingTests, DirectPBRReferenceMatchesFrozenAlignedLightValues)
{
	Durin::FPBRDirectLightingInput Input;
	Input.BaseColor = Durin::FVector3f(0.5f);
	Input.Metallic = 0.0f;
	Input.Roughness = 0.5f;
	const Durin::FVector3f Dielectric =
		Durin::EvaluatePBRDirectLighting(Input);
	EXPECT_NEAR(Dielectric.r, 0.20371833f, 1.0e-6f);
	EXPECT_NEAR(Dielectric.g, 0.20371833f, 1.0e-6f);
	EXPECT_NEAR(Dielectric.b, 0.20371833f, 1.0e-6f);

	Input.BaseColor = Durin::FVector3f(0.8f, 0.2f, 0.1f);
	Input.Metallic = 1.0f;
	const Durin::FVector3f Metal =
		Durin::EvaluatePBRDirectLighting(Input);
	EXPECT_NEAR(Metal.r, 1.01859164f, 1.0e-6f);
	EXPECT_NEAR(Metal.g, 0.25464791f, 1.0e-6f);
	EXPECT_NEAR(Metal.b, 0.12732395f, 1.0e-6f);

	Input.BaseColor = Durin::FVector3f(0.5f);
	Input.Metallic = 0.0f;
	Input.Roughness = 1.0f;
	const Durin::FVector3f RoughDielectric =
		Durin::EvaluatePBRDirectLighting(Input);
	EXPECT_NEAR(RoughDielectric.r, 0.15597184f, 1.0e-6f);
	EXPECT_NEAR(RoughDielectric.g, 0.15597184f, 1.0e-6f);
	EXPECT_NEAR(RoughDielectric.b, 0.15597184f, 1.0e-6f);
}

TEST(FMaterialRenderingTests, DirectPBRReferenceStabilizesValidatedExtremes)
{
	Durin::FPBRDirectLightingInput Input;
	Input.BaseColor = Durin::FVector3f(
		std::numeric_limits<float>::infinity(), -1.0f, 2.0f);
	Input.Metallic = std::numeric_limits<float>::quiet_NaN();
	Input.Roughness = 0.0f;
	Input.Normal = Durin::FVector3f(0.0f);
	Input.ToLight = Durin::FVector3f(0.0f);
	Input.ToView = Durin::FVector3f(0.0f);
	Input.LightRadiance = Durin::FVector3f(
		std::numeric_limits<float>::infinity());
	const Durin::FVector3f Result =
		Durin::EvaluatePBRDirectLighting(Input);
	EXPECT_TRUE(std::isfinite(Result.r));
	EXPECT_TRUE(std::isfinite(Result.g));
	EXPECT_TRUE(std::isfinite(Result.b));
	EXPECT_EQ(Result, Durin::FVector3f(0.0f));
}

TEST(FMaterialRenderingTests, DirectPBRReferenceMatchesFrozenLowRoughnessSweep)
{
	struct FReference
	{
		float Roughness;
		float Aligned;
		float OffAxis;
	};
	constexpr std::array References{
		FReference{0.045f, 776.39996338f, 0.12223225f},
		FReference{0.1f, 31.98376846f, 0.12226272f},
		FReference{0.2f, 2.14222503f, 0.12272578f},
		FReference{0.5f, 0.20371832f, 0.13030937f},
		FReference{1.0f, 0.15597184f, 0.12506039f},
	};

	Durin::FPBRDirectLightingInput Input;
	Input.BaseColor = Durin::FVector3f(0.5f);
	Input.Metallic = 0.0f;
	for (const FReference& Reference : References)
	{
		Input.Roughness = Reference.Roughness;
		Input.ToLight = Durin::FVector3f(0.0f, 0.0f, 1.0f);
		const Durin::FVector3f Aligned =
			Durin::EvaluatePBRDirectLighting(Input);
		const float AlignedTolerance =
			std::max(1.0e-6f, Reference.Aligned * 1.0e-5f);
		EXPECT_NEAR(Aligned.r, Reference.Aligned, AlignedTolerance);
		EXPECT_NEAR(Aligned.g, Reference.Aligned, AlignedTolerance);
		EXPECT_NEAR(Aligned.b, Reference.Aligned, AlignedTolerance);

		Input.ToLight = Durin::FVector3f(0.6f, 0.0f, 0.8f);
		const Durin::FVector3f OffAxis =
			Durin::EvaluatePBRDirectLighting(Input);
		EXPECT_NEAR(OffAxis.r, Reference.OffAxis, 1.0e-6f);
		EXPECT_NEAR(OffAxis.g, Reference.OffAxis, 1.0e-6f);
		EXPECT_NEAR(OffAxis.b, Reference.OffAxis, 1.0e-6f);
	}
}

TEST(FMaterialRenderingTests, SpecularAARoughnessFilteringIsFiniteBoundedAndMonotonic)
{
	EXPECT_FLOAT_EQ(Durin::FilterSpecularRoughness(0.2f, 0.0f), 0.2f);
	EXPECT_FLOAT_EQ(
		Durin::FilterSpecularRoughness(0.2f, 100.0f, false), 0.2f);
	EXPECT_FLOAT_EQ(Durin::FilterSpecularRoughness(0.0f, 0.0f), 0.045f);
	EXPECT_FLOAT_EQ(Durin::FilterSpecularRoughness(2.0f, 0.0f), 1.0f);

	const float LowVariance =
		Durin::FilterSpecularRoughness(0.2f, 0.1f);
	const float HighVariance =
		Durin::FilterSpecularRoughness(0.2f, 1.0f);
	EXPECT_NEAR(LowVariance, std::sqrt(0.07f), 1.0e-6f);
	EXPECT_NEAR(HighVariance, std::sqrt(0.24f), 1.0e-6f);
	EXPECT_GT(LowVariance, 0.2f);
	EXPECT_GT(HighVariance, LowVariance);
	EXPECT_FLOAT_EQ(
		Durin::FilterSpecularRoughness(0.2f, 100.0f), HighVariance);

	EXPECT_FLOAT_EQ(
		Durin::FilterSpecularRoughness(
			std::numeric_limits<float>::quiet_NaN(), 0.0f),
		0.5f);
	EXPECT_FLOAT_EQ(
		Durin::FilterSpecularRoughness(
			0.2f, std::numeric_limits<float>::quiet_NaN()),
		0.2f);
	EXPECT_FLOAT_EQ(
		Durin::FilterSpecularRoughness(
			0.2f, std::numeric_limits<float>::infinity()),
		0.2f);
}

TEST(FMaterialRenderingTests, MappedNormalReferencePreservesRNMAndMirroredHandedness)
{
	Durin::FPBRMappedNormalInput Input;
	Input.EncodedTextureNormal = Durin::FVector2f(0.5f, 0.75f);
	const Durin::FVector3f Ordinary = Durin::EvaluatePBRMappedNormal(Input);
	EXPECT_NEAR(Ordinary.x, 0.0f, 1.0e-6f);
	EXPECT_NEAR(Ordinary.y, 0.5f, 1.0e-6f);
	EXPECT_NEAR(Ordinary.z, 0.8660254f, 1.0e-6f);

	Input.DeterminantSign = -1.0f;
	const Durin::FVector3f Mirrored = Durin::EvaluatePBRMappedNormal(Input);
	EXPECT_NEAR(Mirrored.x, Ordinary.x, 1.0e-6f);
	EXPECT_NEAR(Mirrored.y, -Ordinary.y, 1.0e-6f);
	EXPECT_NEAR(Mirrored.z, Ordinary.z, 1.0e-6f);

	Input.ConstantTangentNormal = Durin::FVector3f(0.6f, 0.0f, 0.8f);
	Input.EncodedTextureNormal = Durin::FVector2f(0.5f, 0.5f);
	Input.DeterminantSign = 1.0f;
	const Durin::FVector3f ConstantOnly =
		Durin::EvaluatePBRMappedNormal(Input);
	EXPECT_NEAR(ConstantOnly.x, 0.6f, 1.0e-6f);
	EXPECT_NEAR(ConstantOnly.y, 0.0f, 1.0e-6f);
	EXPECT_NEAR(ConstantOnly.z, 0.8f, 1.0e-6f);
}

TEST(FMaterialRenderingTests, MappedNormalReferenceFallsBackForMissingTangentData)
{
	Durin::FPBRMappedNormalInput Input;
	Input.EncodedTextureNormal = Durin::FVector2f(1.0f, 1.0f);
	Input.GeometricNormal = Durin::FVector3f(0.0f, 1.0f, 0.0f);
	Input.Tangent = Durin::FVector3f(0.0f);
	EXPECT_EQ(
		Durin::EvaluatePBRMappedNormal(Input), Input.GeometricNormal);
}

TEST(FMaterialRenderingTests, EnvironmentPBRReferenceScopesAOToIndirectLighting)
{
	Durin::FPBREnvironmentLightingInput Input;
	Input.BaseColor = Durin::FVector3f(0.5f, 0.25f, 0.125f);
	Input.Irradiance = Durin::FVector3f(0.3f, 0.4f, 0.5f);
	Input.PrefilteredRadiance = Durin::FVector3f(0.8f, 0.7f, 0.6f);
	Input.BrdfLut = Durin::FVector2f(0.75f, 0.02f);
	const Durin::FVector3f Full = Durin::EvaluatePBREnvironmentLighting(Input);
	EXPECT_GT(Full.r, 0.0f);
	EXPECT_GT(Full.g, 0.0f);
	EXPECT_GT(Full.b, 0.0f);
	Input.AmbientOcclusion = 0.25f;
	const Durin::FVector3f Occluded = Durin::EvaluatePBREnvironmentLighting(Input);
	EXPECT_NEAR(Occluded.r, Full.r * 0.25f, 1.0e-6f);
	EXPECT_NEAR(Occluded.g, Full.g * 0.25f, 1.0e-6f);
	EXPECT_NEAR(Occluded.b, Full.b * 0.25f, 1.0e-6f);
	Input.AmbientOcclusion = 0.0f;
	EXPECT_EQ(
		Durin::EvaluatePBREnvironmentLighting(Input),
		Durin::FVector3f(0.0f));
}

TEST(FMaterialRenderingTests, StaticMeshProxyCapturesAssignedMaterialRenderData)
{
	FRenderSceneHarness Harness;
	Durin::DMaterial* Material = MakeCompiledPBRMaterialForTest();
	Material->SetVectorParameterValue(Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(), Durin::FVector3(0.25, 0.5, 0.75));
	Durin::DStaticMesh* Mesh = Durin::DStaticMesh::CreateDebugTriangle();
	Durin::DStaticMeshComponent* Component = Harness.CreateStaticMeshComponent("MeshComponent");
	Component->SetStaticMesh(Mesh);
	Component->SetMaterial(Material);
	Component->RegisterComponent();

	const FMaterialSlotsSnapshot Snapshot = CaptureMaterialSlots(Harness.Scene);
	ASSERT_NE(Snapshot.Proxy, nullptr);
	ASSERT_EQ(Snapshot.Materials.size(), 1u);
	ExpectColorNear(GetMaterialBinding(Snapshot.Materials[0]).BaseColor, Durin::FVector4f(0.25f, 0.5f, 0.75f, 1.0f));

	Component->UnregisterComponent();
	Durin::MarkAsGarbage(Component);
	Durin::MarkAsGarbage(Mesh);
	Durin::MarkAsGarbage(Material);
}

TEST(FMaterialRenderingTests, StaticPropertyChangesUpdateStaticPropertiesWithoutRecreatingProxy)
{
	FRenderSceneHarness Harness;
	auto* Material = MakeCompiledPBRMaterialForTest();
	auto* Mesh = Durin::DStaticMesh::CreateDebugTriangle();
	auto* Component = Harness.CreateStaticMeshComponent("StaticIdentityComponent");
	Component->SetStaticMesh(Mesh);
	Component->SetMaterial(Material);
	Component->RegisterComponent();

	const FMaterialSlotsSnapshot Initial = CaptureMaterialSlots(Harness.Scene);
	ASSERT_EQ(Initial.Materials.size(), 1u);

	Durin::FMaterialStaticProperties Properties;
	Properties.BlendMode = Durin::EMaterialBlendMode::Masked;
	Properties.ShadingModel = Durin::EMaterialShadingModel::Unlit;
	Properties.bTwoSided = true;
	Properties.DepthWritePolicy = Durin::EMaterialDepthWritePolicy::Disabled;
	Properties.OpacityMaskThreshold = 0.6f;
	ASSERT_TRUE(Material->SetStaticProperties(Properties));

	const FMaterialSlotsSnapshot Updated = CaptureMaterialSlots(Harness.Scene);
	ASSERT_EQ(Updated.Materials.size(), 1u);
	EXPECT_EQ(Updated.Proxy, Initial.Proxy);

	EXPECT_EQ(Updated.MaterialProxies, Initial.MaterialProxies);
	EXPECT_NE(
		Updated.Properties[0],
		Initial.Properties[0]);

	Component->UnregisterComponent();
	Durin::MarkAsGarbage(Component);
	Durin::MarkAsGarbage(Mesh);
	Durin::MarkAsGarbage(Material);
}

TEST(FMaterialRenderingTests, StaticMeshProxyUsesSharedEngineDefaultForUnassignedSlots)
{
	Durin::Testing::FScopedMountRegistryFixture DefaultMounts;
	ASSERT_TRUE(Durin::FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(Durin::RefreshAssetRegistry());
	FRenderSceneHarness Harness;
	Durin::DStaticMesh* Mesh = Durin::DStaticMesh::CreateDebugTriangle();
	AddDebugMaterialSlot(Mesh, "Second");
	Durin::DStaticMeshComponent* Component = Harness.CreateStaticMeshComponent("FallbackMeshComponent");
	constexpr auto Reason = Durin::EMaterialFallbackReason::UnassignedDefault;
	const auto Before = Durin::GetMaterialFallbackDiagnosticsSnapshot().Get(Reason);
	Component->SetStaticMesh(Mesh);
	Component->RegisterComponent();

	const FMaterialSlotsSnapshot Snapshot = CaptureMaterialSlots(Harness.Scene);
	ASSERT_EQ(Snapshot.Materials.size(), 2u);
	for (uint32 SlotIndex = 0; SlotIndex < 2; ++SlotIndex)
	{
		const auto& Default = Snapshot.Materials[SlotIndex];
		const auto Binding = GetMaterialBinding(Default);
		EXPECT_EQ(Binding.Textures[0], nullptr);
		ExpectColorNear(Binding.BaseColor, Durin::FVector4f(0.f, 0.f, 0.f, 1.f));
		EXPECT_NE(Default.GetRecordId(), 0u);
		EXPECT_NE(Snapshot.MaterialProxies[SlotIndex], nullptr);
	}
	EXPECT_EQ(Snapshot.MaterialProxies[0], Snapshot.MaterialProxies[1]);
	EXPECT_EQ(Durin::GetMaterialFallbackDiagnosticsSnapshot().Get(Reason), Before + 2u);

	Component->UnregisterComponent();
	Durin::MarkAsGarbage(Component);
	Durin::MarkAsGarbage(Mesh);
}

TEST(FMaterialRenderingTests, StaticMeshProxyResolvesPrecedenceAndUpdatesEverySharedMaterialSlot)
{
	Durin::Testing::FScopedMountRegistryFixture DefaultMounts;
	ASSERT_TRUE(Durin::FMountPaths::InitDefaultMountPoints());
	ASSERT_TRUE(Durin::RefreshAssetRegistry());
	FRenderSceneHarness Harness;
	auto* Shared = MakeCompiledPBRMaterialForTest();
	auto* Override = MakeCompiledPBRMaterialForTest();
	Shared->SetVectorParameterValue(Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(), Durin::FVector3(0.1, 0.2, 0.3));
	Override->SetVectorParameterValue(Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(), Durin::FVector3(0.8, 0.7, 0.6));
	auto* Mesh = Durin::DStaticMesh::CreateDebugTriangle();
	Mesh->SetMaterialSlotDefaultMaterial(0, Shared);
	AddDebugMaterialSlot(Mesh, "Override");
	AddDebugMaterialSlot(Mesh, "SharedAgain");
	AddDebugMaterialSlot(Mesh, "Fallback");
	Mesh->SetMaterialSlotDefaultMaterial(1, Shared);
	Mesh->SetMaterialSlotDefaultMaterial(2, Shared);
	auto* Component = Harness.CreateStaticMeshComponent("SharedSlotComponent");
	Component->SetStaticMesh(Mesh);
	ASSERT_TRUE(Component->SetMaterial(1, Override));
	Component->RegisterComponent();

	const FMaterialSlotsSnapshot Initial = CaptureMaterialSlots(Harness.Scene);
	ASSERT_EQ(Initial.Materials.size(), 4u);
	ExpectColorNear(GetMaterialBinding(Initial.Materials[0]).BaseColor, Durin::FVector4f(0.1f, 0.2f, 0.3f, 1.0f));
	ExpectColorNear(GetMaterialBinding(Initial.Materials[1]).BaseColor, Durin::FVector4f(0.8f, 0.7f, 0.6f, 1.0f));
	ExpectColorNear(GetMaterialBinding(Initial.Materials[2]).BaseColor, Durin::FVector4f(0.1f, 0.2f, 0.3f, 1.0f));
	ExpectColorNear(
		GetMaterialBinding(Initial.Materials[3]).BaseColor,
		Durin::FVector4f(0.f, 0.f, 0.f, 1.f));
	EXPECT_EQ(Component->GetMaterial(2), Shared);

	Shared->SetVectorParameterValue(Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(), Durin::FVector3(0.4, 0.5, 0.6));
	const FMaterialSlotsSnapshot Updated = CaptureMaterialSlots(Harness.Scene);
	EXPECT_EQ(Updated.Proxy, Initial.Proxy);

	EXPECT_EQ(Updated.MaterialProxies, Initial.MaterialProxies);
	ExpectColorNear(GetMaterialBinding(Updated.Materials[0]).BaseColor, Durin::FVector4f(0.4f, 0.5f, 0.6f, 1.0f));
	ExpectColorNear(GetMaterialBinding(Updated.Materials[1]).BaseColor, Durin::FVector4f(0.8f, 0.7f, 0.6f, 1.0f));
	ExpectColorNear(GetMaterialBinding(Updated.Materials[2]).BaseColor, Durin::FVector4f(0.4f, 0.5f, 0.6f, 1.0f));
	ExpectColorNear(
		GetMaterialBinding(Updated.Materials[3]).BaseColor,
		Durin::FVector4f(0.f, 0.f, 0.f, 1.f));
	EXPECT_EQ(
		Updated.Properties[0],
		Initial.Properties[0]);
	EXPECT_EQ(Updated.MaterialProxies[0], Updated.MaterialProxies[2]);

	auto* SmallerMesh = Durin::DStaticMesh::CreateDebugTriangle();
	Component->SetStaticMesh(SmallerMesh);
	const FMaterialSlotsSnapshot Dormant = CaptureMaterialSlots(Harness.Scene);
	ASSERT_EQ(Dormant.Materials.size(), 1u);
	ExpectColorNear(
		GetMaterialBinding(Dormant.Materials[0]).BaseColor,
		Durin::FVector4f(0.f, 0.f, 0.f, 1.f));
	EXPECT_EQ(Component->GetMaterialOverride(1), Override);
	Component->SetStaticMesh(Mesh);
	const FMaterialSlotsSnapshot Reactivated = CaptureMaterialSlots(Harness.Scene);
	ASSERT_EQ(Reactivated.Materials.size(), 4u);
	ExpectColorNear(
		GetMaterialBinding(Reactivated.Materials[1]).BaseColor,
		Durin::FVector4f(0.8f, 0.7f, 0.6f, 1.0f));

	Component->UnregisterComponent();
	Durin::MarkAsGarbage(Component);
	Durin::MarkAsGarbage(SmallerMesh);
	Durin::MarkAsGarbage(Mesh);
	Durin::MarkAsGarbage(Override);
	Durin::MarkAsGarbage(Shared);
}

TEST(FMaterialRenderingTests, PackageReloadRefreshesAllSlotsRegardlessOfLastOverride)
{
	using namespace Durin;
	const auto Root = Testing::CreateTestFixtureDirectory("ReloadMaterialSlots");
	Durin::Testing::FScopedMountRegistryFixture DefaultMounts;
	ASSERT_TRUE(FMountPaths::InitDefaultMountPoints());
	const auto Defaults = FMountPaths::GetRegisteredMountPoints();
	std::vector<FMountPoint> Mounts(Defaults.begin(), Defaults.end());
	Mounts.push_back({.VirtualRoot = "/ReloadMaterialSlots/", .Owner = EMountOwner::Test,
		.Root = Root, .bAutoScan = true, .bContentWritable = true});
	Testing::FScopedMountRegistryFixture Registry(Mounts);
	ASSERT_TRUE(Registry.IsValid()) << Registry.GetError();
	ASSERT_TRUE(RefreshAssetRegistry());
	FRenderSceneHarness Harness;
	FPackagePath Path;
	ASSERT_TRUE(FPackagePath::TryCreate("/ReloadMaterialSlots/Shared", Path));
	DMaterial* Shared = nullptr;
	ASSERT_TRUE(CreatePackageLeafAssetForTesting(Path, Shared));
	ASSERT_TRUE(Testing::MakePBRMaterialExpressionsForTest().Apply(*Shared));
	ASSERT_TRUE(FinishMaterialCompileForTest(*Shared));
	ASSERT_TRUE(SavePackage(Shared->GetPackage()));
	auto* Mesh = DStaticMesh::CreateDebugTriangle();
	AddDebugMaterialSlot(Mesh, "Override");
	AddDebugMaterialSlot(Mesh, "Other");
	Mesh->SetMaterialSlotDefaultMaterial(0, Shared);
	auto* Component = Harness.CreateStaticMeshComponent("ReloadSlots");
	Component->SetStaticMesh(Mesh);
	ASSERT_TRUE(Component->SetMaterial(1, Shared));
	auto* Other = MakeCompiledPBRMaterialForTest();
	ASSERT_NE(Other, nullptr);
	ASSERT_TRUE(Component->SetMaterial(2, Other));
	Component->RegisterComponent();
	// Observe this primitive only. One accepted update changing both shared slots
	// distinguishes a whole-slot refresh from a sequence of individual edits.
	struct FReloadProxy final : FStaticMeshSceneProxy
	{
		using FStaticMeshSceneProxy::FStaticMeshSceneProxy;
		uint32 Updates = 0;

		auto UpdateMaterialBinding_RenderThread(const FMaterialRenderProxyBindingUpdate& Update) -> bool override
		{
			++Updates;
			return FStaticMeshSceneProxy::UpdateMaterialBinding_RenderThread(Update);
		}
	};
	auto Initial = Component->CreateSceneProxy();
	ASSERT_NE(Initial, nullptr);
	const auto Slots = Initial->GetUsedMaterials();
	auto Recording = std::make_unique<FReloadProxy>(Mesh->GetRenderData(),
		std::vector<FMaterialRenderProxyRef>(Slots.begin(), Slots.end()));
	auto* Observer = Recording.get();
	ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Harness.Scene,
		Component->GetPrimitiveComponentId(), std::move(Recording), FMatrix(1.0f)));
	Initial.reset();
	const auto Before = CaptureMaterialSlots(Harness.Scene);
	ASSERT_EQ(Before.MaterialProxies.size(), 3u);
	EXPECT_EQ(Before.MaterialProxies[0], Before.MaterialProxies[1]);
	ASSERT_EQ(Before.Proxy, Observer);

	FPackageReloadRequest Request{.Packages = {Shared->GetPackage()}};
	ASSERT_TRUE(ReloadPackages(Request).Wait().Succeeded());
	auto* Reloaded = Component->GetMaterial(0);
	ASSERT_NE(Reloaded, nullptr);
	EXPECT_EQ(Component->GetMaterial(1), Reloaded);
	const auto Expected = Reloaded->GetRenderProxy(Harness.Scene->GetFeatureLevel(), Harness.Scene->GetMaterialQuality());
	const auto After = CaptureMaterialSlots(Harness.Scene);
	ASSERT_EQ(After.MaterialProxies.size(), 3u);
	ASSERT_EQ(After.Proxy, Before.Proxy);
	EXPECT_EQ(Observer->Updates, 1u);
	EXPECT_NE(Expected.GetReference(), Before.MaterialProxies[0]);
	EXPECT_EQ(After.MaterialProxies[0], Expected.GetReference());
	EXPECT_EQ(After.MaterialProxies[1], Expected.GetReference());
	EXPECT_EQ(After.MaterialProxies[2], Before.MaterialProxies[2]);
	Component->UnregisterComponent();
	MarkAsGarbage(Component);
	MarkAsGarbage(Mesh);
	MarkAsGarbage(Other);
}

TEST(FMaterialRenderingTests, StaticMeshProxyOrdersBindingChangesAcrossProxyLifetimes)
{
	FRenderSceneHarness Harness;
	auto* First = MakeCompiledPBRMaterialForTest();
	auto* Second = MakeCompiledPBRMaterialForTest();
	auto* Replacement = MakeCompiledPBRMaterialForTest();
	auto* Mesh = Durin::DStaticMesh::CreateDebugTriangle();
	AddDebugMaterialSlot(Mesh, "Second");
	auto* Component = Harness.CreateStaticMeshComponent("RapidSlotComponent");
	Component->SetStaticMesh(Mesh);
	ASSERT_TRUE(Component->SetMaterial(0, First));
	ASSERT_TRUE(Component->SetMaterial(1, Second));
	EXPECT_EQ(Component->GetNumMaterials(), 2u);
	EXPECT_EQ(Component->GetMaterial(), First);
	EXPECT_EQ(Component->GetMaterial(1), Second);
	Component->RegisterComponent();
	const FMaterialSlotsSnapshot Initial = CaptureMaterialSlots(Harness.Scene);
	ASSERT_EQ(Initial.MaterialProxies.size(), 2u);
	const auto Level = Harness.Scene->GetFeatureLevel();
	const auto Quality = Harness.Scene->GetMaterialQuality();
	EXPECT_EQ(Initial.MaterialProxies[0], First->GetRenderProxy(Level, Quality).GetReference());
	EXPECT_EQ(Initial.MaterialProxies[1], Second->GetRenderProxy(Level, Quality).GetReference());

	First->SetVectorParameterValue(Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(), Durin::FVector3(0.2, 0.3, 0.4));
	Second->SetVectorParameterValue(Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(), Durin::FVector3(0.7, 0.6, 0.5));
	const FMaterialSlotsSnapshot Rapid = CaptureMaterialSlots(Harness.Scene);
	ASSERT_EQ(Rapid.Materials.size(), 2u);
	ExpectColorNear(GetMaterialBinding(Rapid.Materials[0]).BaseColor, Durin::FVector4f(0.2f, 0.3f, 0.4f, 1.0f));
	ExpectColorNear(GetMaterialBinding(Rapid.Materials[1]).BaseColor, Durin::FVector4f(0.7f, 0.6f, 0.5f, 1.0f));

	Replacement->SetVectorParameterValue(
		Durin::AssetForge::Builtins::MaterialParameters::BaseColorName(),
		Durin::FVector3(0.9, 0.8, 0.7));
	Component->SetMaterial(0, Replacement);
	const FMaterialSlotsSnapshot Rebound = CaptureMaterialSlots(Harness.Scene);
	EXPECT_EQ(Rebound.Proxy, Initial.Proxy);

	EXPECT_NE(Rebound.MaterialProxies[0], Rapid.MaterialProxies[0]);
	EXPECT_EQ(Rebound.MaterialProxies[1], Rapid.MaterialProxies[1]);
	ExpectColorNear(
		GetMaterialBinding(Rebound.Materials[0]).BaseColor,
		Durin::FVector4f(0.9f, 0.8f, 0.7f, 1.0f));

	// Bindings and proxy lifecycle commands share the game-thread ordered queue.
	// Do not flush between mutations: an old publication must retire before the new one.
	Component->SetMaterial(0, First);
	Component->SetMaterial(1, Replacement);
	Component->UnregisterComponent();
	Component->SetMaterial(0, Replacement);
	Component->SetMaterial(1, First);
	Component->RegisterComponent();
	Component->SetMaterial(1, Second);
	const FMaterialSlotsSnapshot Ordered = CaptureMaterialSlots(Harness.Scene);
	ASSERT_EQ(Ordered.MaterialProxies.size(), 2u);
	EXPECT_EQ(Ordered.MaterialProxies[0], Replacement->GetRenderProxy(Harness.Scene->GetFeatureLevel()).GetReference());
	EXPECT_EQ(Ordered.MaterialProxies[1], Second->GetRenderProxy(Harness.Scene->GetFeatureLevel()).GetReference());
	ExpectColorNear(GetMaterialBinding(Ordered.Materials[0]).BaseColor,
		Durin::FVector4f(0.9f, 0.8f, 0.7f, 1.0f));
	ExpectColorNear(GetMaterialBinding(Ordered.Materials[1]).BaseColor,
		Durin::FVector4f(0.7f, 0.6f, 0.5f, 1.0f));

	Component->UnregisterComponent();
	Durin::MarkAsGarbage(Component);
	Durin::MarkAsGarbage(Mesh);
	Durin::MarkAsGarbage(Replacement);
	Durin::MarkAsGarbage(Second);
	Durin::MarkAsGarbage(First);
}

TEST(FMaterialRenderingTests, DebugStaticMeshProvidesCompleteSplitVertexAttributes)
{
	Durin::DStaticMesh* Mesh = Durin::DStaticMesh::CreateDebugTriangle();
	const Durin::FStaticMeshRenderData* RenderData = Mesh->GetRenderData();
	ASSERT_NE(RenderData, nullptr);
	ASSERT_EQ(RenderData->LODResources.size(), 1u);
	ASSERT_EQ(RenderData->MaterialSlots.size(), 1u);
	const Durin::FStaticMeshLODResources& LOD = RenderData->LODResources[0];
	const auto& Positions =
		LOD.VertexBuffers.PositionVertexBuffer.GetPositions();
	const auto& TangentsVertexBuffer =
		LOD.VertexBuffers.StaticMeshVertexBuffer.TangentsVertexBuffer;
	EXPECT_EQ(Positions.size(), 3u);
	EXPECT_EQ(
		TangentsVertexBuffer.GetNormals().size(),
		Positions.size());
	EXPECT_EQ(
		TangentsVertexBuffer.GetTangents().size(),
		Positions.size());
	EXPECT_EQ(
		LOD.VertexBuffers.ColorVertexBuffer.GetColors().size(),
		Positions.size());
	for (const auto& Channel :
		LOD.VertexBuffers.StaticMeshVertexBuffer
			.TexCoordVertexBuffer.GetTexCoords())
	{
		EXPECT_EQ(Channel.size(), Positions.size());
	}
	ASSERT_EQ(LOD.Sections.size(), 1u);
	EXPECT_EQ(LOD.Sections[0].FirstIndex, 0u);
	EXPECT_EQ(LOD.Sections[0].IndexCount, 3u);

	const Durin::FStaticMeshPackedTangentBasis PackedTangentBasis =
		Durin::PackStaticMeshTangentBasis(
			Durin::FVector3f(0.0f, 0.0f, 1.0f),
			Durin::FVector4f(1.0f, 0.0f, 0.0f, -1.0f));
	const Durin::FStaticMeshColorVertex PackedColor =
		Durin::PackStaticMeshColor(
			Durin::FVector4f(1.0f, 0.5f, 0.0f, 0.25f));
	EXPECT_EQ(PackedTangentBasis.Normal[2], 32767);
	EXPECT_EQ(PackedTangentBasis.Tangent[0], 32767);
	EXPECT_EQ(PackedTangentBasis.Tangent[3], -32767);
	EXPECT_EQ(PackedColor.Color[0], 255);
	EXPECT_EQ(PackedColor.Color[1], 128);
	EXPECT_EQ(PackedColor.Color[2], 0);
	EXPECT_EQ(PackedColor.Color[3], 64);

	Durin::MarkAsGarbage(Mesh);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FMaterialRenderingTests, ClearCoatMatchesIndependentAlignedLayerEquationsAndZeroIsExact)
{
	using namespace Durin;
	constexpr double Pi = 3.14159265358979323846;
	for (float M : {0.f, .5f, 1.f})
		for (float C : {0.f, .5f, 1.f})
			for (float R : {.045f, .1f, .4f, 1.f})
			{
				FPBRDirectLightingInput D;
				D.BaseColor = FVector3f(.5f);
				D.Metallic = M;
				D.Specular = .25f;
				const double F0 = .02 * (1. - M) + .5 * M;
				const double Base = ((1. - F0) * (1. - M) * .5 + 4. * F0) / Pi;
				const auto Bare = EvaluatePBRDirectLighting(D);
				D.ClearCoat = C;
				D.ClearCoatRoughness = R;
				const double Expected = (1. - C * .04) * (1. - C * .04) * Base + C * .04 / (4. * Pi * std::pow(double(R), 4.));
				const auto Result = EvaluatePBRDirectLighting(D);
				if (C == 0) EXPECT_EQ(Result, Bare);
				for (uint32 Channel = 0; Channel < 3; ++Channel)
					EXPECT_NEAR(Result[Channel], Expected, std::max(1e-5, Expected * 1e-5));
				FPBREnvironmentLightingInput E;
				E.BaseColor = FVector3f(.5f);
				E.Metallic = M;
				E.Specular = .25f;
				E.Irradiance = FVector3f(float(Pi));
				E.PrefilteredRadiance = FVector3f(2.f);
				E.BrdfLut = {.5f, .125f};
				E.CoatPrefilteredRadiance = FVector3f(3.f);
				E.CoatBrdfLut = {.4f, .07f};
				const auto BareIBL = EvaluatePBREnvironmentLighting(E);
				E.ClearCoat = C;
				const double BaseIBL = .5 * (1. - F0) * (1. - M) + F0 + .25;
				const double ExpectedIBL = (1. - C * .04) * (1. - C * .04) * BaseIBL + C * 3. * (.04 * .4 + .07);
				const auto IBL = EvaluatePBREnvironmentLighting(E);
				if (C == 0) EXPECT_EQ(IBL, BareIBL);
				for (uint32 Channel = 0; Channel < 3; ++Channel)
					EXPECT_NEAR(IBL[Channel], ExpectedIBL, 1e-5);
			}
}

TEST(FMaterialRenderingTests, ClearCoatObliqueGoldenIncludesBothFresnelAttenuationFactors)
{
	using namespace Durin;
	FPBRDirectLightingInput D;
	D.BaseColor = {.2f, .4f, .6f};
	D.Metallic = .35f;
	D.Specular = .2f;
	D.Roughness = .6f;
	D.Normal = {.2f, -.1f, 1.f};
	D.ToLight = {-.1f, .3f, 1.f};
	D.ToView = {.4f, .2f, 1.f};
	D.ClearCoat = .73f;
	D.ClearCoatRoughness = .27f;
	const FVector3f DirectGolden{.0481413344f, .0885314449f, .1240953378f};
	const auto Direct = EvaluatePBRDirectLighting(D);
	FPBREnvironmentLightingInput E;
	E.BaseColor = D.BaseColor;
	E.Metallic = D.Metallic;
	E.Specular = D.Specular;
	E.Roughness = D.Roughness;
	E.NoV = .37f;
	E.AmbientOcclusion = .6f;
	E.Irradiance = {1.2f, .8f, 2.f};
	E.PrefilteredRadiance = {3.f, 1.f, 5.f};
	E.BrdfLut = {.42f, .07f};
	E.ClearCoat = .73f;
	E.CoatPrefilteredRadiance = {2.f, .5f, 1.5f};
	E.CoatBrdfLut = {.51f, .11f};
	const FVector3f IBLGolden{.2874315098f, .1200717061f, .5739863110f};
	const auto IBL = EvaluatePBREnvironmentLighting(E);
	for (uint32 C = 0; C < 3; ++C)
	{
		EXPECT_NEAR(Direct[C], DirectGolden[C], 1e-5f);
		EXPECT_NEAR(IBL[C], IBLGolden[C], 1e-5f);
	}
}
