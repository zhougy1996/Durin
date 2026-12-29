#pragma once

#include "Application/MonaApplicationBase.h"
#include "Application/MonaMenuStack.h"

namespace Durin
{
	class FMonaHeadlessApplication final : public FMonaApplicationBase
	{
	public:
		auto GetMenuStack() -> FMonaMenuStack& override { return MenuStack; }

	private:
		FMonaMenuStack MenuStack;
	};
}
