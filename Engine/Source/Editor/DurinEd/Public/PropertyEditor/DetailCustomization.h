#pragma once

#include "CoreMinimal.h"
#include "PropertyEditor/DetailLayoutBuilder.h"

namespace Durin
{
	// Defines an editor-side layout for one reflected object class.
	class IDetailCustomization
	{
	public:
		virtual ~IDetailCustomization() = default;
		virtual auto CustomizeDetails(IDetailLayoutBuilder& Builder) -> void = 0;
		// Runs after every registered customization has declared its rows and targets.
		virtual auto FinalizeDetails(IDetailLayoutBuilder&) -> void {}
	};
}
