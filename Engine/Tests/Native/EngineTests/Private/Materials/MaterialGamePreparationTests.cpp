#include "MaterialCookedShaderTestSupport.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "NativeTestSupport.h"

#include <gtest/gtest.h>

TEST(FMaterialGamePreparationTests, CookedOnlyPreparationReportsFailureOnTheRequestedResource)
{
	using namespace Durin;
	Testing::InitializeAssetSystemForTests();
	const auto Root = std::filesystem::absolute(Testing::CreateTestFixtureDirectory("MaterialGamePreparation")).lexically_normal();
	Testing::FCookedMaterialShaderScope ShaderScope;
	const auto Shaders = ShaderScope.Start(Root);
	ASSERT_TRUE(Shaders) << Shaders.error();

	auto* Material = NewObject<DMaterial>();
	ASSERT_FALSE(Material->GetMaterialResource());
	EXPECT_FALSE(Material->GetGameThreadShaderMap());
	EXPECT_TRUE(Material->GetMaterialResourceDiagnostics().empty());
	EXPECT_FALSE(Material->GetMaterialResource());

	const auto Level = ERHIFeatureLevel::ES3_1;
	Material->CacheResourceShadersForRendering(Level, EMaterialShaderPrecompileMode::Synchronous);
	ASSERT_TRUE(Material->GetMaterialResource(Level));
	EXPECT_FALSE(Material->GetGameThreadShaderMap(Level));
	const auto Errors = Material->GetMaterialResourceDiagnostics(Level);
	ASSERT_FALSE(Errors.empty());
	EXPECT_FALSE(Errors.front().Message.empty());

	auto* Instance = DMaterialInstanceDynamic::Create(Material);
	ASSERT_TRUE(Instance);
	const FMaterialParameterInfo Info{.Name = "Roughness"};
	EXPECT_FALSE(Instance->SetParameterValueByInfo(Info, FMaterialParameterValue::MakeScalar(0.5f)));
	EXPECT_FALSE(Instance->HasLocalParameterValueByInfo(EMaterialParameterType::Scalar, Info));
	const std::array Clear{FMaterialDynamicParameterUpdate::ClearByInfo(EMaterialParameterType::Scalar, Info)};
	EXPECT_TRUE(Instance->ApplyDynamicParameterUpdates(Clear));
}
