#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialExpressionBuild.h"
#include "WaterSurfaceData.h"

namespace Durin::WaterMaterialInputs
{
	namespace Layout = WaterSurfaceData;

	// All returned values are MIR indices in the current expression build.
	inline auto ReadZoneXY(MIR::FEmitter& E) -> uint32
	{
		return E.UVChannel(Layout::ZoneXY);
	}

	inline auto ReadSteepness(MIR::FEmitter& E) -> uint32
	{
		return E.Channel(E.UVChannel(Layout::SteepnessAndTravelTime), Layout::Steepness);
	}

	// One contiguous float4 per wave: angle, amplitude, wavenumber, phase.
	inline auto ReadPackedWave(MIR::FEmitter& E, uint32 Index) -> uint32
	{
		constexpr auto First = Layout::WaveSlots(0);
		static_assert(First.Angle == 0 && First.Amplitude == 1 && First.Wavenumber == 2 && First.Phase == 3);
		const auto Slots = Layout::WaveSlots(Index);
		const auto Stream = Slots.bPrimitive ? MIR::ECustomData::PrimitiveCustomData : MIR::ECustomData::InstanceCustomData;
		return E.Emit({.Instruction = MIR::FCustomDataRead{Slots.Angle, Stream}, .ResultType = EMaterialProgramValueType::Float4});
	}

	inline auto ReadTangentFlow(MIR::FEmitter& E) -> uint32
	{
		return E.UVChannel(Layout::TangentFlow);
	}

	inline auto ReadRiverSpeed(MIR::FEmitter& E) -> uint32
	{
		return E.Channel(E.UVChannel(Layout::DistanceAndSpeed), Layout::Speed);
	}

	class FMouth
	{
	public:
		explicit FMouth(MIR::FEmitter& Emitter)
			: E(Emitter), Color(E.Emit({.Instruction = MIR::EExternal::VertexColor, .ResultType = EMaterialProgramValueType::Float4}))
		{}

		auto OceanWeight() const -> uint32 { return E.Channel(Color, Layout::OceanWeight); }
		auto OutsideMask() const -> uint32 { return E.Channel(Color, Layout::OutsideMouth); }

		// Detail blending only needs the weights. Emit gradient decoding on demand.
		auto Gradient(uint8 Axis) const -> uint32
		{
			const auto Packed = E.Channel(Color, Layout::GradientChannels[Axis]);
			return E.Multiply(E.Subtract(Packed, E.Constant(Layout::GradientZero)), E.Constant(1.f / Layout::GradientScale));
		}

	private:
		MIR::FEmitter& E;
		uint32 Color;
	};
}
