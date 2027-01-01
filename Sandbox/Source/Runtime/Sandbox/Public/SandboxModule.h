#pragma once

#include "CoreMinimal.h"

#include "Modules/ModuleManager.h"
#include "SandboxAPI.h"

namespace Durin
{
	class FMonaNamedStyleSet;

	class SANDBOX_API FSandboxModule final : public IModuleInterface
	{
	public:
		auto StartupModule() -> void override;
		auto ShutdownModule() -> void override;

	private:
		std::shared_ptr<const FMonaNamedStyleSet> Styles;
	};
}
