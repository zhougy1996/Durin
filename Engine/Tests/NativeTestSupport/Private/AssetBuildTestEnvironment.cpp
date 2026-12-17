#include "NativeAssetBuildTestSupport.h"
#include "NativeAssetEnvironment.h"
#include "NativeTaskEnvironment.h"

#include "Asset/AssetCompilingManager.h"

namespace
{
	class FAssetBuildEnvironment final : public Durin::Testing::FAssetEnvironment
	{
	public:
		auto SetUp() -> void override
		{
			Tasks.emplace();
			ASSERT_NO_FATAL_FAILURE(FAssetEnvironment::SetUp());
			Durin::Testing::LoadAssetBuildModulesForTests();
			Durin::InitializeAssetCompilingManager();
			bCompiling = true;
		}

		auto TearDown() -> void override
		{
			if (bCompiling)
			{
				auto& Manager = Durin::FAssetCompilingManager::Get();
				Manager.FinishAllCompilation();
				EXPECT_EQ(Manager.GetNumRemainingAssets(), 0u);
				Durin::ShutdownAssetCompilingManager();
				bCompiling = false;
			}
			FAssetEnvironment::TearDown();
			Tasks.reset();
		}

	private:
		std::optional<Durin::Testing::FScopedTaskEnvironment> Tasks;
		bool bCompiling = false;
	};

	[[maybe_unused]] auto* GAssetBuildEnvironment =
		testing::AddGlobalTestEnvironment(new FAssetBuildEnvironment);
}
