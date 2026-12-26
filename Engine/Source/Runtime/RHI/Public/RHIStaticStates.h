#pragma once

#include "RHIResources.h"

namespace Durin
{
	// Keep a canonical CPU description alive for each specialization. Only the
	// first lookup needs the RHI fixed-state registry.
	template<ERHIPolygonMode Fill = ERHIPolygonMode::Fill, ERHICullMode Cull = ERHICullMode::Back,
		ERHIFrontFace Front = ERHIFrontFace::Clockwise, bool DepthBias = false>
	auto GetStaticRasterizerState() -> const FRasterizerStateRHIRef&
	{
		static const auto State = RHICreateRasterizerState({.PolygonMode = Fill, .CullMode = Cull,
			.FrontFace = Front, .bEnableDepthBias = DepthBias});
		return State;
	}

	template<bool Test = false, bool Write = false, ERHIDepthCompareOp Compare = ERHIDepthCompareOp::Less>
	auto GetStaticDepthStencilState() -> const FDepthStencilStateRHIRef&
	{
		static const auto State = RHICreateDepthStencilState({.bEnableTest = Test, .bEnableWrite = Write, .CompareOp = Compare});
		return State;
	}

	template<ERHIColorWriteMask Mask = ERHIColorWriteMask::All, bool AlphaBlend = false>
	auto GetStaticBlendState() -> const FBlendStateRHIRef&
	{
		static const auto State = [] {
			FBlendStateInitializerRHI Blend{};
			if constexpr (AlphaBlend) Blend[0] = FRHIColorBlendState::StraightAlpha();
			Blend[0].ColorWriteMask = Mask;
			return RHICreateBlendState(Blend);
		}();
		return State;
	}
}
