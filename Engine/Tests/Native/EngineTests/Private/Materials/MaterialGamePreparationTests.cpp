#include "NativeCookFixture.h"
#include "Shader/ShaderData.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "NativeTestSupport.h"

#include <gtest/gtest.h>

TEST(FMaterialGamePreparationTests, CookedOnlyPreparationReportsFailureOnTheRequestedResource)
{
	using namespace Durin;
	Testing::InitializeAssetSystemForTests();
	Testing::FScopedAssetRuntimeForTests Runtime;
	const auto Root = std::filesystem::absolute(Testing::CreateTestFixtureDirectory("MaterialGamePreparation")).lexically_normal();
	ASSERT_TRUE(Testing::WriteCookFixtureManifest(Root));
	ASSERT_TRUE(Runtime.RestartCooked(Root));
	const auto Shaders = InitializeShaderData(FShaderDataConfiguration::Cooked(Root));
	ASSERT_TRUE(Shaders) << Shaders.error();
	struct FShaderScope { ~FShaderScope() { ShutdownShaderData(); } } ShaderScope;

	auto* Material = NewObject<DMaterial>();
	ASSERT_FALSE(Material->GetMaterialResource());
	EXPECT_FALSE(Material->GetGameThreadShaderMap());
	EXPECT_EQ(Material->GetMaterialCompileStatus().State, EMaterialCompileState::NeverRequested);
	EXPECT_TRUE(Material->GetMaterialCompileDiagnostics().empty());
	EXPECT_EQ(Material->GetMaterialCompileDebugInfo().RequestId, 0u);
	EXPECT_FALSE(Material->GetMaterialResource());

	const auto Level = ERHIFeatureLevel::ES3_1;
	Material->CacheResourceShadersForRendering(Level, EMaterialShaderPrecompileMode::Synchronous);
	ASSERT_TRUE(Material->GetMaterialResource(Level));
	EXPECT_EQ(Material->GetMaterialCompileStatus(Level).State, EMaterialCompileState::Failed);
	EXPECT_FALSE(Material->GetGameThreadShaderMap(Level));
	const auto Errors = Material->GetMaterialCompileDiagnostics(Level);
	ASSERT_EQ(Errors.size(), 1u);
	EXPECT_EQ(Errors.front().Message, "Cooked material programs are unavailable.");

	auto* Instance = DMaterialInstanceDynamic::Create(Material);
	ASSERT_TRUE(Instance);
	const FMaterialParameterInfo Info{.Name = "Roughness"};
	const auto Revision = Instance->GetRenderChangeCount();
	EXPECT_FALSE(Instance->SetParameterValueByInfo(Info, FMaterialParameterValue::MakeScalar(0.5f)));
	EXPECT_FALSE(Instance->HasLocalParameterValueByInfo(Info));
	const std::array Clear{FMaterialDynamicParameterUpdate::ClearByInfo(Info)};
	EXPECT_TRUE(Instance->ApplyDynamicParameterUpdates(Clear));
	EXPECT_EQ(Instance->GetRenderChangeCount(), Revision);
}
