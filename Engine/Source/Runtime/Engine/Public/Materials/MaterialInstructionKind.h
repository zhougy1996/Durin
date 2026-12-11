#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	namespace MIR
	{
		enum class EParameter : uint8
		{
			Parameter,
			TextureParameter,
		};

		enum class EOperator : uint8
		{
			Add,
			Subtract,
			Multiply,
			Divide,
			Minimum,
			Maximum,
			Negate,
			OneMinus,
			Absolute,
			Saturate,
			Normalize,
			Clamp,
			Lerp,
			DecodeNormalRG,
			BlendNormalsRNM,
			Sine,
			Cosine,
			Dot,
			Cross,
			Length,
			Distance,
			Pow,
			Sqrt,
			Exp,
			Log,
			Floor,
			Ceil,
			Round,
			Frac,
			Fmod,
			Step,
			SmoothStep,
			Sign,
			Reflect,
		};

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

		enum class EAuthoring : uint8
		{
			FunctionInput,
			FunctionOutput,
			FunctionCall,
			GetMaterialAttributes,
			SetMaterialAttributes,
			TextureSampleParameter2D,
			TextureSampleParameterCube,
			TextureCoordinates,
			AppendVector,
			StaticBool,
			StaticSwitch,
			QualitySwitch,
			FeatureLevelSwitch,
			BlendMaterialAttributes,
		};

	}

}
