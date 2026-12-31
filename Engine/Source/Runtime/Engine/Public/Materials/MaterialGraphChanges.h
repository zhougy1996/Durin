#pragma once

#include "CoreMinimal.h"
#include "Misc/Build.h"
#if DURIN_WITH_EDITORONLY_DATA

#include "EngineAPI.h"
#include "Delegates/Delegate.h"

namespace Durin
{
	class DObject;

	// Layout preserves pins. Every other publication invalidates the complete projection.
	enum class EMaterialGraphChange : uint8 { Layout, Graph };

	using FOnMaterialGraphChanged = TMulticastDelegate<void(EMaterialGraphChange)>;
	ENGINE_API auto GetMaterialGraphChanged(DObject& Owner) -> FOnMaterialGraphChanged&;
}
#endif
