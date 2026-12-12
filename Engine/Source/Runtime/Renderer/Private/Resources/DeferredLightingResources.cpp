#include "Resources/DeferredLightingResources.h"

#include "Math/DurinMath.h"
#include "RHI.h"
#include "RHICommandList.h"

namespace Durin
{
	auto FDeferredLightingResources::EnsureCommonResources() -> bool
	{
		if (!AdditiveBlend)
		{
			FBlendStateInitializerRHI Blend{};
			Blend[0] = {.bEnable = true, .DstColorFactor = ERHIBlendFactor::One,
				.SrcAlphaFactor = ERHIBlendFactor::Zero, .DstAlphaFactor = ERHIBlendFactor::One};
			AdditiveBlend = RHICreateBlendState(Blend);
		}
		if (!FallbackEnvironmentSampler)
			FallbackEnvironmentSampler = RHICreateSampler(FRHISamplerDesc::LinearClamp());
		if (!FallbackShadowSampler)
		{
			FRHISamplerDesc ShadowDesc = FRHISamplerDesc::LinearClamp();
			ShadowDesc.AddressU = ESamplerAddressMode::ClampToBorder;
			ShadowDesc.AddressV = ESamplerAddressMode::ClampToBorder;
			ShadowDesc.AddressW = ESamplerAddressMode::ClampToBorder;
			ShadowDesc.BorderColor = ESamplerBorderColor::FloatOpaqueWhite;
			ShadowDesc.bEnableCompare = true;
			ShadowDesc.CompareOp = ESamplerCompareOp::LessOrEqual;
			FallbackShadowSampler = RHICreateSampler(ShadowDesc);
		}
		return AdditiveBlend && FallbackEnvironmentSampler && FallbackShadowSampler;
	}

	auto FDeferredLightingResources::EnsureVolumeMesh(FRHICommandListImmediate& Commands) -> bool
	{
		if (VolumeVertices && VolumeIndices && ExitRasterizer && VolumeDeclaration && EntryRasterizer && NearOrEqual[0] && NearOrEqual[1]) return true;
		FVertexDeclarationElementList Elements{};
		Elements[0] = FVertexElement(0, 0, EVertexElementType::Float4, 0, sizeof(FVector4f));
		VolumeDeclaration = GDynamicRHI->RHICreateVertexDeclaration(Elements);
		ExitRasterizer = RHICreateRasterizerState({.CullMode = ERHICullMode::Front});
		EntryRasterizer = RHICreateRasterizerState({.CullMode = ERHICullMode::Back});
		for (int Reversed = 0; Reversed < 2; ++Reversed)
			NearOrEqual[Reversed] = RHICreateDepthStencilState({.bEnableTest = true, .bEnableWrite = false,
				.CompareOp = Reversed ? ERHIDepthCompareOp::GreaterOrEqual : ERHIDepthCompareOp::LessOrEqual});
		std::array<FVector4f, Sides * (Rings + 1)> Vertices;
		std::array<uint16, NumIndices> Indices;
		// Inflate the inscribed mesh so that every face encloses the physical sphere.
		constexpr float Pi = 3.14159265359f;
		const float Scale = 1.f / (std::cos(Pi / Sides) * std::cos(Pi / (2 * Rings)));
		for (uint32 Y = 0; Y <= Rings; ++Y)
		{
			const float Latitude = Pi * Y / Rings;
			for (uint32 X = 0; X < Sides; ++X)
			{
				const float Longitude = 2 * Pi * X / Sides;
				const uint32 A = Y * Sides + X, B = Y * Sides + (X + 1) % Sides;
				const float Ring = Y == 0 || Y == Rings ? 0.f : std::sin(Latitude);
				Vertices[A] = FVector4f(Scale * FVector3f(Ring * std::cos(Longitude), Ring * std::sin(Longitude), std::cos(Latitude)), 2.f * Y / Rings);
				if (Y < Rings)
				{
					const std::array<uint16, 6> Face{uint16(A), uint16(A + Sides), uint16(B), uint16(B), uint16(A + Sides), uint16(B + Sides)};
					std::copy(Face.begin(), Face.end(), Indices.begin() + 6 * A);
				}
			}
		}
		auto V = FRHIBufferCreateDesc::CreateVertex("DeferredLightVolume.Vertices", sizeof(Vertices));
		V.InitialData = {Vertices.data(), sizeof(Vertices)};
		VolumeVertices = GDynamicRHI->RHICreateBuffer(Commands, V);
		auto I = FRHIBufferCreateDesc::CreateIndex("DeferredLightVolume.Indices", sizeof(Indices), sizeof(uint16));
		I.InitialData = {Indices.data(), sizeof(Indices)};
		VolumeIndices = GDynamicRHI->RHICreateBuffer(Commands, I);
		return VolumeVertices && VolumeIndices && ExitRasterizer && VolumeDeclaration && EntryRasterizer && NearOrEqual[0] && NearOrEqual[1];
	}
} // namespace Durin
