#include "Actors/SkyLightActor.h"
#include "Components/SkyLightComponent.h"
#include "DObject/Archive.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "Misc/UnifiedError.h"
#include <gtest/gtest.h>

TEST(FSkyLightTests, DuplicatePreservesSourceIdentityAndIntensityRejectsNonfiniteInput)
{
	auto* Actor = Durin::NewObject<Durin::ASkyLightActor>();
	auto* Component = Actor->GetSkyLightComponent();
	ASSERT_NE(Component, nullptr);
	Component->SetIntensity(100.0f);
	EXPECT_EQ(Component->GetIntensity(), 16.0f);
	Component->SetIntensity(std::numeric_limits<float>::quiet_NaN());
	EXPECT_EQ(Component->GetIntensity(), 16.0f);
	Component->SetPriority(-2000);
	EXPECT_EQ(Component->GetPriority(), -1000);
	Component->SetSource(Durin::ESkyLightSourceMode::CapturedSky, nullptr);
	const auto Id = Component->GetPersistentId();
	EXPECT_TRUE(Id.IsValid());
	const auto Copy = Durin::DuplicateObject(Actor, Durin::GetTransientPackage(), "CopiedSkyLight");
	ASSERT_TRUE(Copy) << Durin::ToString(Copy.error());
	auto* Loaded = *Copy;
	EXPECT_EQ(Loaded->GetSkyLightComponent()->GetPersistentId(), Id);
	EXPECT_EQ(Loaded->GetSkyLightComponent()->GetSourceMode(), Durin::ESkyLightSourceMode::CapturedSky);
	EXPECT_EQ(Loaded->GetSkyLightComponent()->GetIntensity(), 16.0f);
	Durin::MarkObjectHierarchyAsGarbage(Actor);
	Durin::MarkObjectHierarchyAsGarbage(Loaded);
	Durin::CollectGarbage(Durin::EObjectFlags::Standalone);
}
