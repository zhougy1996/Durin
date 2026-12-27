#pragma once

#include "CoreMinimal.h"
#include "RHITextureReference.h"
#include "RHIResources.h"

namespace Durin
{
	struct FReflectionCaptureProxy
	{
		FRHITextureReferenceRef Texture;
		FVector3 Center;
		float Radius;
		float Brightness;
		std::string SelectionKey;
	};
}
