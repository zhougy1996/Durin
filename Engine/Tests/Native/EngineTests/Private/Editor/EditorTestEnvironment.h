#pragma once

#include "Editor/EditorEngineTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "DObject/StrongObjectPtr.h"
#include <gtest/gtest.h>

namespace Durin::Testing
{
	// Service-only editor hosts. Workflows that test startup can defer StartEditor.
	class FEditorTestEnvironment : public ::testing::Test
	{
	protected:
		auto SetUp() -> void override
		{
			InitializeDObjectSystemForTests();
			ASSERT_EQ(GEditor, nullptr);
		}

		auto CreateUnstartedHost() -> DEditorEngine*
		{
			auto* Host = NewObject<DEditorEngine>();
			Hosts.emplace_back(Host);
			return Host;
		}

		auto MakeHost() -> DEditorEngine*
		{
			auto* Host = CreateUnstartedHost();
			FEditorEngineTestAccess::StartEditor(*Host);
			return Host;
		}

		auto ReleaseHosts() -> void
		{
			Hosts.clear();
			CollectGarbage(EObjectFlags::Standalone);
		}

		auto TearDown() -> void override
		{
			for (auto& Host : Hosts)
			{
				Host->PreExit();
				MarkObjectHierarchyAsGarbage(Host.Get());
			}
			ReleaseHosts();
			EXPECT_EQ(GEditor, nullptr);
		}

	private:
		std::vector<TStrongObjectPtr<DEditorEngine>> Hosts;
	};
}
