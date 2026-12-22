#pragma once

#include "InspectionMaterials.h"
#include "Asset/Load.h"
#include "DObject/StrongObjectPtr.h"
#include "GBufferContract.h"
#include "GBufferReadbackTestSupport.h"
#include "GeometrySubmissionTestSupport.h"
#include "Materials/Material.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialShaderMap.h"
#include "Misc/FileHelper.h"
#include "NativeDObjectTestSupport.h"
#include "PreDisplayReadbackTestSupport.h"
#include "Renderers/PostProcessPasses.h"
#include "Resources/FullscreenGeometryResources.h"
#include "SceneTestAccess.h"
#include "WaterRenderingTestSupport.h"
#include <glm/gtc/packing.hpp>

namespace Durin::Tests::Inspection
{
	using FOutputs = std::array<FByteBuffer, InspectionMaterials.size()>;

	struct FInputs
	{
		std::array<FByteBuffer, 3> Packed;
		FByteBuffer HDR;
		FOutputs Outputs;
	};

	inline void CheckSamples(const FInputs& Data)
	{
		const auto Half = [](const FByteBuffer& Bytes, size_t Index) {
			uint16 Value;
			std::memcpy(&Value, Bytes.data() + 2 * Index, 2);
			return glm::unpackHalf2x16(Value).x;
		};
		for (const auto& Buffer : Data.Packed) ASSERT_EQ(Buffer.size(), 64 * 64 * 4);
		for (const auto& Buffer : Data.Outputs) ASSERT_EQ(Buffer.size(), 64 * 64 * 8);
		ASSERT_EQ(Data.HDR.size(), 64 * 64 * 8);
		uint32 Receivers = 0;
		for (uint32 P = 0; P < 64 * 64 * 4; P += 4)
		{
			const auto Unpack = [P](const FByteBuffer& Bytes) {
				FVector4f V;
				for (int C = 0; C != 4; ++C) V[C] = float(std::to_integer<uint8>(Bytes[P + C])) / 255.f;
				return V;
			};
			const auto Record = GBufferContract::DecodeRecord(Unpack(Data.Packed[0]), Unpack(Data.Packed[1]), Unpack(Data.Packed[2]));
			const bool Lit = Record.IsStandardLit() || Record.IsClearCoat();
			Receivers += Lit;
			const auto Normal = Lit ? Record.ShadingNormal : FVector3f(0.f);
			// Geometry is a plane at Z = 0.5. Zclip = 1 - Z, W = 1. Clear depth is zero.
			const std::array Expected{Lit ? Record.BaseColor : FVector3f(0.f), Normal * .5f + .5f,
				FVector3f(Lit ? Record.Roughness : 0.f), FVector3f(Lit ? Record.Metallic : 0.f),
				FVector3f(Lit ? .005f : 0.f), FVector3f(Lit ? Record.AmbientOcclusion : 0.f)};
			for (size_t I = 0; I < Expected.size(); ++I)
			{
				for (uint32 C = 0; C < 3; ++C)
					ASSERT_NEAR(Half(Data.Outputs[I], P + C), Expected[I][C], I == 4 ? .00001f : .002f)
						<< InspectionMaterials[I] << " pixel " << P / 4;
				ASSERT_EQ(Half(Data.Outputs[I], P + 3), Half(Data.HDR, P + 3));
			}
			if (Lit)
			{
				FVector3f N;
				for (int C = 0; C < 3; ++C) N[C] = 2 * Half(Data.Outputs[1], P + C) - 1;
				ASSERT_GT(glm::dot(glm::normalize(N), Normal), .99984f);
			}
		}
		EXPECT_GT(Receivers, 0u);
		EXPECT_LT(Receivers, 64u * 64u);
	}

	struct FFixture
	{
		FSceneTestOwner Scene;
		FFullscreenGeometryResources Geometry;
		FPostProcessResources Resources;
		~FFixture()
		{
			EnqueueRenderCommand("ReleaseInspectionGeometry", [this](FRHICommandListImmediate&) {
				Geometry.ReleaseResources_RenderThread();
			});
			FlushRenderingCommands();
		}
		std::array<TStrongObjectPtr<DMaterial>, InspectionMaterials.size()> Assets;
		std::array<FMaterialRenderProxy*, InspectionMaterials.size()> Proxies{};

		void Init()
		{
			const auto Level = Scene->GetFeatureLevel();
			for (size_t I = 0; I < Assets.size(); ++I)
			{
				SCOPED_TRACE(InspectionMaterials[I]);
				FPackagePath Path;
				ASSERT_TRUE(FPackagePath::TryCreate(InspectionMaterials[I], Path));
				Assets[I] = LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path));
				auto* Material = Assets[I].Get();
				ASSERT_TRUE(Material);
				ASSERT_EQ(Material->GetDomain(), EMaterialDomain::PostProcess);
				ASSERT_EQ(Material->GetStaticProperties().BlendableLocation, EBlendableLocation::BL_SceneColorBeforeBloom);
				Material->CacheResourceShadersForRendering(Level, EMaterialQualityLevel::High, EMaterialShaderPrecompileMode::Synchronous);
				const auto Map = Material->GetGameThreadShaderMap(Level, EMaterialQualityLevel::High);
				ASSERT_TRUE(Map);
				ASSERT_EQ(Map->GetCompilationOutput().Entries.size(), 1u);
				if (I == 4)
				{
					float Range = 0;
					ASSERT_TRUE(Material->GetScalarParameterValue("InspectionRange", Range));
					ASSERT_FLOAT_EQ(Range, 100.f);
				}
				Proxies[I] = Material->GetRenderProxy(Level, EMaterialQualityLevel::High);
				ASSERT_TRUE(Proxies[I]);
			}
			auto* Default = DMaterial::GetDefaultMaterial()->GetRenderProxy();
			EnqueueRenderCommand("InspectionPlane", [&](FRHICommandListImmediate& Commands) {
				Geometry.EnsureResources_RenderThread(Commands);
				for (auto* Proxy : Proxies) Proxy->EvaluateUniformExpressions_RenderThread();
				auto Primitive = std::make_unique<FProceduralProxy>();
				Primitive->Geometry = FProceduralGeometry::Create(Commands, 1, false);
				Primitive->Materials = {Default, Default};
				ASSERT_TRUE(Primitive->PublishGeometry());
				ASSERT_TRUE(FSceneInterfaceTestAccess::ReplacePrimitiveProxy(*Scene, FPrimitiveComponentId(1), std::move(Primitive), FMatrix(1.0)));
			});
			FlushRenderingCommands();
		}
	};

	// Keep every output alive simultaneously, as a later overview compositor would.
	inline void AddInspectionPasses(FRDGBuilder& Graph, FRHICommandListImmediate& Commands,
		FFixture& Fixture, const FPreDisplayInputs& Display, FPostProcessMaterialInputs Inputs, FOutputs* Readbacks)
	{
		auto& Geometry = Fixture.Geometry;
		const auto& View = Display.View;
		const FIntPoint Size(View.ViewRect.Width, View.ViewRect.Height);
		Inputs.SetInput(EPostProcessMaterialInput::SceneColor, {Display.SceneColor, {}, Size});
		Inputs.SceneTextures.SceneDepth = FScreenPassTexture{Display.Depth, {}, Size};
		const auto Rows = Math::TransposeToFloat(View.ProjectionMatrix);
		for (int I = 0; I < 4; ++I) Inputs.SceneTextures.ProjectionRows[I] = Rows[I];
		Inputs.bAllowSceneColorInputAsOutput = false;
		std::array<TRDGTextureAccess<ERHIAccess::TransferRead>, InspectionMaterials.size()> Sources{};
		for (size_t I = 0; I < Sources.size(); ++I)
		{
			SCOPED_TRACE(InspectionMaterials[I]);
			auto Draw = PostProcess::PrepareMaterial(Commands, Geometry, Fixture.Resources, View, Fixture.Scene.Get(), Fixture.Proxies[I]);
			ASSERT_TRUE(Draw);
			auto Result = AddPostProcessMaterialPass(Graph, Commands, Geometry, View, Inputs, std::move(Draw));
			ASSERT_TRUE(Result) << Result.error();
			ASSERT_NE(Result->Texture, Display.SceneColor);
			ASSERT_EQ(Result->Texture->Desc.Format, EPixelFormat::RGBA16_FLOAT);
			for (size_t J = 0; J < I; ++J) ASSERT_NE(Sources[J].Texture, Result->Texture);
			Sources[I] = {Result->Texture, {ERHITextureAspect::Color, 0, 1, 0, 1}};
		}
		AddEnqueueCopyPass(Graph, RDG_EVENT_NAME("Test.ObserveMaterials"), Sources,
			[Readbacks](FRHICommandListImmediate& Cmd, const auto& Resolved) {
				if (Readbacks)
					for (size_t I = 0; I < Resolved.size(); ++I)
						ReadCopySourcePixels(Cmd, Resolved[I].Texture, (*Readbacks)[I]);
			});
	}

	inline FSceneViewInitOptions MakeView(uint32 Width, uint32 Height)
	{
		FSceneViewInitOptions View;
		View.UnconstrainedViewRect = {0, 0, Width, Height};
		View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
		View.Settings.PostProcess.bEnableBloom = View.Settings.PostProcess.bEnableFXAA = false;
		View.Settings.AmbientOcclusion.bEnabled = false;
		View.ProjectionMatrix[2][2] = -1;
		View.ProjectionMatrix[3][2] = 1;
		return View;
	}

	inline auto TargetDesc(uint32 Width, uint32 Height)
	{
		return FRHITextureCreateDesc::Create2D("InspectionScene", Width, Height, EPixelFormat::SRGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy);
	}

	inline void AttachInspection(FSceneViewFamily& Family, FRHICommandListImmediate& Commands, FFixture& Fixture, FInputs* Readbacks)
	{
		auto Capture = std::make_shared<FPassCapture>();
		auto Inputs = std::make_shared<FPostProcessMaterialInputs>();
		Capture->PostRenderBasePass = [Inputs, Readbacks](FRDGBuilder& Graph, const FGBufferGraphOutput& Output) {
			ASSERT_TRUE(Output.Textures);
			const auto& Colors = Output.Textures->Colors;
			const FIntPoint Size(Colors[0]->Desc.Extent.x, Colors[0]->Desc.Extent.y);
			Inputs->SceneTextures.GBufferMaterial = FScreenPassTexture{Colors[0], {}, Size};
			Inputs->SceneTextures.GBufferNormals = FScreenPassTexture{Colors[1], {}, Size};
			Inputs->SceneTextures.GBufferSurface = FScreenPassTexture{Colors[2], {}, Size};
			if (Readbacks) AddGBufferReadbackPass(Graph, Output,
				{&Readbacks->Packed[0], &Readbacks->Packed[1], &Readbacks->Packed[2], nullptr});
		};
		Capture->PreDisplay = [&, Inputs, Readbacks](FRDGBuilder& Graph, const FPreDisplayInputs& Display) {
			AddInspectionPasses(Graph, Commands, Fixture, Display, *Inputs, Readbacks ? &Readbacks->Outputs : nullptr);
			return Readbacks ? AddPreDisplayReadbackPass(Graph, Display, &Readbacks->HDR) : FRDGPassHandle{};
		};
		Family.AddViewExtension(Capture);
	}

	inline void Verify(FRendererModule& Renderer, FFixture& Fixture)
	{
		const auto View = MakeView(64, 64);
		const auto Desc = TargetDesc(64, 64);
		FByteBuffer Baseline, Final;
		ASSERT_EQ(Water::RenderPreparedGeometryView(Renderer, *Fixture.Scene, View, Desc, {},
			[&](auto& Cmd, auto* Target) { Water::ReadWaterPixels(Cmd, Target, Baseline); }), ERenderViewResult::Success);
		FInputs Data;
		EnqueueRenderCommand("InspectMaterials", [&](FRHICommandListImmediate& Commands) {
			Water::FGeometryQualificationFrame Frame(Commands);
			auto Target = GDynamicRHI->RHICreateTexture(Commands, Desc);
			FSceneViewFamily Family(&*Fixture.Scene, View, {});
			Family.bCaptureGraph = true;
			AttachInspection(Family, Commands, Fixture, &Data);
			const auto Result = Renderer.RenderViewFamily_RenderThread(Commands, Family, Target);
			ASSERT_EQ(Result.Result, ERenderViewResult::Success);
			ASSERT_TRUE(Result.GraphCapture);
			const auto& Passes = Result.GraphCapture->Passes;
			EXPECT_EQ(std::ranges::count(Passes, "Scene.GBuffer", &FRDGPassCapture::Name), 1);
			EXPECT_EQ(std::ranges::count(Passes, "Scene.PostProcessMaterial", &FRDGPassCapture::Name), 6);
			Water::ReadWaterPixels(Commands, Target, Final);
		});
		FlushRenderingCommands();
		ASSERT_FALSE(Baseline.empty());
		EXPECT_EQ(Final, Baseline);
		CheckSamples(Data);
	}
}
