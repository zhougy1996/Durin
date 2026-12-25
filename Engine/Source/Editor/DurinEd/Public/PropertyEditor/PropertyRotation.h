#pragma once

#include "CoreMinimal.h"
#include "DObject/Class.h"
#include "PropertyRotation.gen.h"

namespace Durin
{
	// Editor projection of a quaternion. These descriptors never enter the owner's property path.
	DSTRUCT()
	struct FPropertyRotation
	{
		GENERATED_BODY()

		DPROPERTY(Edit, Units = "Degrees", Step = "0.25", Precision = 3, ToolTip = "Roll around the forward X axis")
		double Roll = 0;
		DPROPERTY(Edit, Units = "Degrees", Step = "0.25", Precision = 3, ToolTip = "Pitch around the right Y axis")
		double Pitch = 0;
		DPROPERTY(Edit, Units = "Degrees", Step = "0.25", Precision = 3, ToolTip = "Yaw around the up Z axis")
		double Yaw = 0;
	};
}
