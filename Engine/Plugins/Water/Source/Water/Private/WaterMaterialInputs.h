#pragma once

#include "CoreMinimal.h"

#if DURIN_WITH_EDITOR
#include "Materials/MaterialExpressionBuild.h"
#include "WaterSurfaceData.h"

namespace Durin::WaterMaterialInputs
{
	namespace Layout = WaterSurfaceData;

	// All returned values are MIR indices in the current expression build.
	inline auto ReadZoneXY(MIR::FEmitter& E) -> MIR::FValueRef
	{
		return E.UVChannel(Layout::ZoneXY);
	}

	inline auto ReadSteepness(MIR::FEmitter& E) -> MIR::FValueRef
	{
		return E.Channel(E.UVChannel(Layout::SteepnessAndTravelTime), Layout::Steepness);
	}

	inline auto ReadTangentFlow(MIR::FEmitter& E) -> MIR::FValueRef
	{
		return E.UVChannel(Layout::TangentFlow);
	}

	inline auto ReadRiverSpeed(MIR::FEmitter& E) -> MIR::FValueRef
	{
		return E.Channel(E.UVChannel(Layout::DistanceAndSpeed), Layout::Speed);
	}

	class FMouth
	{
	public:
		explicit FMouth(MIR::FEmitter& Emitter)
			: E(Emitter), Color(E.Emit(MIR::FExternal{EMaterialProgramValueType::Float4, MIR::EExternal::VertexColor}))
		{}

		auto OceanWeight() const -> MIR::FValueRef { return E.Channel(Color, Layout::OceanWeight); }
		auto OutsideMask() const -> MIR::FValueRef { return E.Channel(Color, Layout::OutsideMouth); }

		// Detail blending only needs the weights. Emit gradient decoding on demand.
		auto Gradient(uint8 Axis) const -> MIR::FValueRef
		{
			const auto Packed = E.Channel(Color, Layout::GradientChannels[Axis]);
			return E.Multiply(E.Subtract(Packed, E.Constant(Layout::GradientZero)), E.Constant(1.f / Layout::GradientScale));
		}

	private:
		MIR::FEmitter& E;
		MIR::FValueRef Color;
	};
}
#endif
