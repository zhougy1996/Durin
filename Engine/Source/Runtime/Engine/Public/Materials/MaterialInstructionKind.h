#pragma once

#include "CoreMinimal.h"

#if DURIN_WITH_EDITOR
#include "Materials/MaterialNumericOperator.h"

namespace Durin
{
	namespace MIR
	{
		enum class EParameter : uint8
		{
			Parameter,
			TextureParameter,
		};

		using MaterialNumeric::EOperator;

		enum class EComposite : uint8
		{
			MakeFloat2,
			MakeFloat3,
			MakeFloat4,
			Splat2,
			Splat3,
			Splat4,
		};

		enum class ETexture : uint8
		{
			TextureSample2D,
			TextureSampleCube,
		};

		enum class ESceneTexture : uint8
		{
			SceneTexture,
			SceneDepth,
		};

		enum class ETransform : uint8
		{
			TransformPosition,
			TransformDirection,
			TransformNormal,
		};

		enum class ECustomData : uint8
		{
			PrimitiveCustomData,
			InstanceCustomData,
		};

		enum class EExternal : uint8
		{
			UVChannel,
			WorldPosition,
			Time,
			CameraPosition,
			CameraVector,
			ObjectPosition,
			VertexNormal,
			ScreenPosition,
			ViewSize,
			VertexColor,
			ViewOriginHigh,
			ViewOriginLow,
		};

	}

}
#endif
