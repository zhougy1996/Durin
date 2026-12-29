#pragma once

#include "EditorEngineTestSupport.h"
#include "DObject/StrongObjectPtr.h"
#include "NativeDObjectTestSupport.h"

#include <gtest/gtest.h>

namespace Durin::Testing
{
	class FEditorHostFixture : public testing::Test
	{
	protected:
		auto SetUp() -> void override
		{
			InitializeDObjectSystemForTests();
			StartHost();
		}

		auto StartHost() -> void
		{
			Host.Reset(NewObject<DEditorEngine>());
			FEditorEngineTestAccess::StartEditor(*Host);
		}

		auto StopHost() -> void
		{
			if (!Host) return;
			Host->PreExit();
			MarkObjectHierarchyAsGarbage(Host.Get());
			Host.Reset();
			CollectGarbage(EObjectFlags::Standalone);
		}

		auto TearDown() -> void override { StopHost(); }
		TStrongObjectPtr<DEditorEngine> Host;
	};
}
