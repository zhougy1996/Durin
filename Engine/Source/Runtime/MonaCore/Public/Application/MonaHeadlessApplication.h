#pragma once

#include "Application/MonaApplicationBase.h"
#include "Framework/Application/MenuStack.h"

namespace Durin
{
	class FMonaHeadlessApplication final : public FMonaApplicationBase
	{
	public:
		auto GetMenuStack() -> FMenuStack& override { return MenuStack; }

	private:
		FMenuStack MenuStack;
	};
}
