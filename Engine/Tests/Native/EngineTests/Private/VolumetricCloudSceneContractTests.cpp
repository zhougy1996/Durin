#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeTaskEnvironment.h"
#include "NativeAssetEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "CloudCandidateTestSupport.h"
#include "Actors/VolumetricCloudActor.h"
#include "DObject/Package.h"
#include "Components/VolumetricCloudComponent.h"
#include "DObject/Archive.h"
#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Property.h"
#include "Rendering/VolumetricCloudSceneProxy.h"
#include "DObject/DObjectGlobals.h"
#include "NativeDObjectTestSupport.h"
#include "Renderers/VolumetricCloudScenePreparation.h"

#include <gtest/gtest.h>

namespace Durin::Testing
{
#if DURIN_WITH_EDITOR
	static TTestEnvironments<FDerivedDataCacheEnvironment, FTaskEnvironment, FAssetEnvironment, FAuthoredShaderEnvironment> Environments;
#else
	static TTestEnvironments<FTaskEnvironment, FAssetEnvironment> Environments;
#endif
}

TEST(FVolumetricCloudSceneContractTests, ReflectedDefaultsAndPersistentIdentityAreStable)
{
	const auto* Default = static_cast<const Durin::DVolumetricCloudComponent*>(
		Durin::DVolumetricCloudComponent::StaticClass()->GetDefaultObject()
	);
	ASSERT_NE(Default, nullptr);
	EXPECT_FALSE(Default->GetVolumetricCloudSceneId().IsValid());
	EXPECT_TRUE(Default->IsEnabled());
	EXPECT_EQ(Default->GetPriority(), 0);
	EXPECT_DOUBLE_EQ(Default->GetMinimumZ(), 1500.0);
	EXPECT_DOUBLE_EQ(Default->GetMaximumZ(), 3500.0);
	EXPECT_DOUBLE_EQ(Default->GetMaximumDistance(), 100000.0);
	EXPECT_EQ(Default->GetBaseFrequency(), Durin::FVector3f(0.00008f));
	EXPECT_EQ(Default->GetDetailFrequency(), Durin::FVector3f(0.00032f));
	EXPECT_EQ(Default->GetWindOffset(), Durin::FVector3f(0.0f));
	EXPECT_EQ(Default->GetWeatherFrequency(), Durin::FVector2f(0.00004f));
	EXPECT_EQ(Default->GetWeatherOffset(), Durin::FVector2f(0.0f));
	EXPECT_FLOAT_EQ(Default->GetCoverage(), 0.55f);
	EXPECT_FLOAT_EQ(Default->GetDetailErosion(), 0.30f);
	EXPECT_FLOAT_EQ(Default->GetExtinction(), 0.0015f);
	EXPECT_FLOAT_EQ(Default->GetLightExtinction(), 0.0020f);
	EXPECT_FLOAT_EQ(Default->GetAmbient(), 0.12f);
	auto* BaseFrequencyProperty = static_cast<Durin::FStructProperty*>(
		Durin::DVolumetricCloudComponent::StaticClass()->FindPropertyByName(
			"BaseFrequency"
		)
	);
	auto* WeatherFrequencyProperty = static_cast<Durin::FStructProperty*>(
		Durin::DVolumetricCloudComponent::StaticClass()->FindPropertyByName(
			"WeatherFrequency"
		)
	);
	ASSERT_NE(BaseFrequencyProperty, nullptr);
	ASSERT_NE(WeatherFrequencyProperty, nullptr);
	EXPECT_EQ(BaseFrequencyProperty->GetStruct()->GetQualifiedName().ToString(), "Durin::FVector3f");
	EXPECT_EQ(WeatherFrequencyProperty->GetStruct()->GetQualifiedName().ToString(), "Durin::FVector2f");

	auto* Runtime = Durin::NewObject<Durin::DVolumetricCloudComponent>();
	ASSERT_NE(Runtime, nullptr);
	EXPECT_TRUE(Runtime->GetVolumetricCloudSceneId().IsValid());
	Runtime->SetPriority(5000);
	EXPECT_EQ(Runtime->GetPriority(), 1000);
	Runtime->SetLayer(-20'000'000.0, 20'000'000.0, 0.0);
	EXPECT_DOUBLE_EQ(Runtime->GetMinimumZ(), -10'000'000.0);
	EXPECT_DOUBLE_EQ(Runtime->GetMaximumZ(), 10'000'000.0);
	EXPECT_DOUBLE_EQ(Runtime->GetMaximumDistance(), 1.0);
	Runtime->SetOpticalProperties(2.0f, -1.0f, 0.5f, 2.0f, -2.0f);
	EXPECT_FLOAT_EQ(Runtime->GetCoverage(), 1.0f);
	EXPECT_FLOAT_EQ(Runtime->GetDetailErosion(), 0.0f);
	EXPECT_FLOAT_EQ(Runtime->GetExtinction(), 0.5f);
	EXPECT_FLOAT_EQ(Runtime->GetLightExtinction(), 1.0f);
	EXPECT_FLOAT_EQ(Runtime->GetAmbient(), 0.0f);
	Runtime->SetDensityMapping(
		Durin::FVector3f(0.0f, 0.5f, 2.0f),
		Durin::FVector3f(0.25f),
		Durin::FVector3f(-2'000'000.0f, 0.0f, 2'000'000.0f),
		Durin::FVector2f(0.0f, 2.0f),
		Durin::FVector2f(-2'000'000.0f, 2'000'000.0f)
	);
	EXPECT_EQ(Runtime->GetBaseFrequency(), Durin::FVector3f(0.00000001f, 0.5f, 1.0f));
	EXPECT_EQ(Runtime->GetDetailFrequency(), Durin::FVector3f(0.25f));
	EXPECT_EQ(Runtime->GetWindOffset(), Durin::FVector3f(-1'000'000.0f, 0.0f, 1'000'000.0f));
	EXPECT_EQ(Runtime->GetWeatherFrequency(), Durin::FVector2f(0.00000001f, 1.0f));
	EXPECT_EQ(Runtime->GetWeatherOffset(), Durin::FVector2f(-1'000'000.0f, 1'000'000.0f));
	Durin::MarkAsGarbage(Runtime);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}

TEST(FVolumetricCloudSceneContractTests, ValidationAndP1TranslationPreserveTheFrozenBoundary)
{
	Durin::FVolumetricCloudSceneData Data = MakeCandidate(
		3, 2, Durin::FGuid(1, 2, 3, 4), "Cloud"
	);
	EXPECT_TRUE(Durin::AreVolumetricCloudParametersValid(Data));
	EXPECT_FALSE(Durin::IsVolumetricCloudCandidateEligible(Data));
	Data.MaximumZ = Data.MinimumZ;
	EXPECT_FALSE(Durin::AreVolumetricCloudParametersValid(Data));
	Data.MaximumZ = 4200.0;
	Data.MinimumZ = 1200.0;
	Data.MaximumDistance = 85000.0;
	Data.BaseFrequency = {0.1f, 0.2f, 0.3f};
	Data.DetailFrequency = {0.4f, 0.5f, 0.6f};
	Data.WindOffset = {0.7f, 0.8f, 0.9f};
	Data.WeatherFrequency = {0.01f, 0.02f};
	Data.WeatherOffset = {0.03f, 0.04f};
	Data.Coverage = 0.65f;
	Data.DetailErosion = 0.25f;
	Data.Extinction = 0.005f;
	Data.LightExtinction = 0.006f;
	Data.Ambient = 0.2f;
	Durin::FDirectionalLightSceneData Light;
	Light.Direction = {0.0, 0.0, -1.0};
	Light.Color = {0.5f, 0.25f, 1.0f};
	Light.Intensity = 2.0f;
	Light.AmbientIntensity = 0.4f;
	const Durin::FDirectionalLightSceneProxy MainLight(Durin::FLightComponentId(9), Light);

	const auto Parameters = Durin::BuildVolumetricCloudParameters(Data, &MainLight);
	EXPECT_DOUBLE_EQ(Parameters.MinimumZ, Data.MinimumZ);
	EXPECT_DOUBLE_EQ(Parameters.MaximumZ, Data.MaximumZ);
	EXPECT_EQ(Parameters.BaseFrequency, Data.BaseFrequency);
	EXPECT_EQ(Parameters.WindOffset, Data.WindOffset);
	EXPECT_EQ(Parameters.LightDirection, Durin::FVector3f(0.0f, 0.0f, 1.0f));
	EXPECT_EQ(Parameters.LightColor, Durin::FVector3f(1.0f, 0.5f, 2.0f));
	EXPECT_EQ(Parameters.AmbientColor, Durin::FVector3f(0.2f, 0.1f, 0.4f));
	EXPECT_EQ(Parameters.PrimarySampleCount, 32u);
	EXPECT_EQ(Parameters.LightSampleCount, 4u);
	EXPECT_FLOAT_EQ(Parameters.TransmittanceCutoff, 0.01f);
	const uint64 LightingKey =
		Durin::CalculateVolumetricCloudLightingKey(&MainLight);
	EXPECT_NE(LightingKey, 0u);
	Light.Intensity = 3.0f;
	const Durin::FDirectionalLightSceneProxy Updated(MainLight.GetDesc(), Light);
	EXPECT_NE(Durin::CalculateVolumetricCloudLightingKey(&Updated), LightingKey);
	EXPECT_EQ(Durin::CalculateVolumetricCloudLightingKey(nullptr), 0u);
}

TEST(FVolumetricCloudSceneContractTests, EligibilityDiagnosticsUseOneStableFirstFailureOrder)
{
	Durin::FVolumetricCloudSceneData Data = MakeCandidate(
		3, 2, Durin::FGuid(1, 2, 3, 4), "Cloud"
	);
	Durin::FVolumetricCloudEligibilityContext Context;
	auto ExpectReason = [&](Durin::EVolumetricCloudEligibilityReason Reason) {
		const auto Diagnostic = Durin::DiagnoseVolumetricCloudEligibility(Data, Context);
		EXPECT_EQ(Diagnostic.Reason, Reason);
		EXPECT_EQ(Diagnostic.bEligible, Reason == Durin::EVolumetricCloudEligibilityReason::Ready);
		EXPECT_FALSE(Diagnostic.Message.empty());
	};

	Data.bEnabled = false;
	ExpectReason(Durin::EVolumetricCloudEligibilityReason::Disabled);
	Data.bEnabled = true;
	Context.bOwnerHidden = true;
	ExpectReason(Durin::EVolumetricCloudEligibilityReason::OwnerHidden);
	Context.bOwnerHidden = false;
	ExpectReason(Durin::EVolumetricCloudEligibilityReason::MissingBaseDensityTexture);
	Context.bBaseDensityTextureAssigned = true;
	ExpectReason(Durin::EVolumetricCloudEligibilityReason::InvalidBaseDensityTexture);
	Context.bBaseDensityTextureReady = true;
	ExpectReason(Durin::EVolumetricCloudEligibilityReason::MissingDetailDensityTexture);
	Context.bDetailDensityTextureAssigned = true;
	ExpectReason(Durin::EVolumetricCloudEligibilityReason::InvalidDetailDensityTexture);
	Context.bDetailDensityTextureReady = true;
	Data.MaximumZ = Data.MinimumZ;
	ExpectReason(Durin::EVolumetricCloudEligibilityReason::InvalidLayer);
	Data.MaximumZ = Data.MinimumZ + 1.0;
	Data.MaximumDistance = 0.0;
	ExpectReason(Durin::EVolumetricCloudEligibilityReason::InvalidMaximumDistance);
	Data.MaximumDistance = 1.0;
	Data.BaseFrequency.x = 0.0f;
	ExpectReason(Durin::EVolumetricCloudEligibilityReason::InvalidDensityMapping);
	Data.BaseFrequency.x = 0.00008f;
	Data.Extinction = 0.0f;
	ExpectReason(Durin::EVolumetricCloudEligibilityReason::InvalidOpticalParameters);
	Data.Extinction = 0.0015f;
	ExpectReason(Durin::EVolumetricCloudEligibilityReason::Ready);
	EXPECT_TRUE(Durin::AreVolumetricCloudParametersValid(Data));

	auto* StatusProperty = Durin::DVolumetricCloudComponent::StaticClass()
							   ->FindPropertyByName("EligibilityStatus");
	ASSERT_NE(StatusProperty, nullptr);
	EXPECT_TRUE(StatusProperty->HasAnyPropertyFlags(Durin::EPropertyFlags::Edit));
	EXPECT_TRUE(StatusProperty->HasAnyPropertyFlags(Durin::EPropertyFlags::ReadOnly));
	EXPECT_TRUE(StatusProperty->HasAnyPropertyFlags(Durin::EPropertyFlags::Transient));
}

TEST(FVolumetricCloudSceneContractTests, ActorDuplicatePreservesAuthoredIntentAndPersistentIdentity)
{
	auto* Actor = Durin::NewObject<Durin::AVolumetricCloudActor>();
	auto* Component = Actor->GetVolumetricCloudComponent();
	ASSERT_NE(Component, nullptr);
	Component->SetEnabled(false);
	Component->SetPriority(42);
	Component->SetLayer(900.0, 4100.0, 75000.0);
	Component->SetOpticalProperties(0.7f, 0.2f, 0.004f, 0.006f, 0.3f);
	const Durin::FGuid PersistentId = Component->GetVolumetricCloudSceneId();
	const auto Copy = Durin::DuplicateObject(Actor, Durin::GetTransientPackage(), "CopiedCloudActor");
	ASSERT_TRUE(Copy) << Durin::ToString(Copy.error());
	auto* Loaded = *Copy;
	auto* LoadedComponent = Loaded->GetVolumetricCloudComponent();
	ASSERT_NE(LoadedComponent, nullptr);
	EXPECT_FALSE(LoadedComponent->IsEnabled());
	EXPECT_EQ(LoadedComponent->GetPriority(), 42);
	EXPECT_EQ(LoadedComponent->GetVolumetricCloudSceneId(), PersistentId);
	EXPECT_DOUBLE_EQ(LoadedComponent->GetMinimumZ(), 900.0);
	EXPECT_FLOAT_EQ(LoadedComponent->GetCoverage(), 0.7f);
	Durin::MarkAsGarbage(Actor);
	Durin::MarkAsGarbage(Loaded);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}
