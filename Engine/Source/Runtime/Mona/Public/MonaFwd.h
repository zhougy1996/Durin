#pragma once

#include "CoreMinimal.h"

#include "RHIFwd.h"
#include "ApplicationCoreFwd.h"
#include "MonaCoreFwd.h"

namespace Durin
{
	class FShaderMapBase;
	class FShaderType;
	class MWindow;
	class MViewport;
}

namespace Durin::Mona
{
	class FMonaApplication;
	class FMonaRenderer;
	class FMonaRHIRenderer;
	class FMonaNullRenderer;
	struct FMonaWindowDraw;
	class FSurfaceResources;
	struct FSurfaceBuffers;
	using FPrepareSurfaceShaders = bool (*)(FShaderMapBase&, std::span<const FShaderType* const>);
}
