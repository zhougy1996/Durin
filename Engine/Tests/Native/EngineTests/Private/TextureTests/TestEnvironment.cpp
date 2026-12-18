#include "AssetForgeBuiltinsEnvironment.h"
#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeAssetRuntimeTestSupport.h"
#include "NativeTaskEnvironment.h"
#include "Texture/TextureTestSupport.h"
#include "NativeAssetBuildTestSupport.h"
#include "Asset/AssetCompilingManager.h"

namespace
{
	// TextureTests is an editor-process root for concrete post-load features.
	class FTextureTestEnvironment final : public testing::Environment
	{
	public:
		auto SetUp() -> void override
		{
			StartTasks();
			Durin::Testing::InitializeAssetSystemForTests();
			Durin::InitializeAssetCompilingManager();
			Durin::Testing::LoadAssetBuildModulesForTests();
		}

		auto TearDown() -> void override
		{
			Durin::FAssetCompilingManager::Get().FinishAllCompilation();
			EXPECT_EQ(Durin::FAssetCompilingManager::Get().GetNumRemainingAssets(), 0u);
			Durin::ShutdownAssetCompilingManager();
			Tasks.reset();
		}

		auto StartTasks() -> void
		{
			Tasks.emplace(Durin::Testing::FTaskEnvironmentOptions{.bGameThreadExecutor = true});
		}

		auto StopTasks() -> void
		{
			Durin::FAssetCompilingManager::Get().FinishAllCompilation();
			Tasks.reset();
		}

	private:
		std::optional<Durin::Testing::FScopedTaskEnvironment> Tasks;
	};

	auto* GTextureTestEnvironment = new FTextureTestEnvironment;
	[[maybe_unused]] auto* Cache = testing::AddGlobalTestEnvironment(
		new Durin::Testing::FDerivedDataCacheEnvironment);
	[[maybe_unused]] auto* Registration = testing::AddGlobalTestEnvironment(GTextureTestEnvironment);
	[[maybe_unused]] auto* Builtins = testing::AddGlobalTestEnvironment(new Durin::Testing::FAssetForgeBuiltinsEnvironment);
}

auto FTextureCookedBaseStateTests::SetUpTestSuite() -> void
{
	GTextureTestEnvironment->StopTasks();
}

auto FTextureCookedBaseStateTests::TearDownTestSuite() -> void
{
	GTextureTestEnvironment->StartTasks();
}
