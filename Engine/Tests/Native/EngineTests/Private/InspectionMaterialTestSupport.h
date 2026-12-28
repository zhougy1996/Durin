#pragma once

#include "SceneQualificationFrame.h"
#include "InspectionMaterials.h"
#include "Image/ImageDecoder.h"
#include "BufferVisualizationData.h"
#include "BufferVisualizationCapture.h"
#include "QualificationViewPreparation.h"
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
#include "Renderers/PostProcessMaterialInputs.h"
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
				Assets[I].Reset(LoadObject<DMaterial>(Testing::MakePackageLeafAssetObjectPathForTests(Path)));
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
		FFixture& Fixture, const FPreDisplayInputs& Display, FPostProcessMaterialInputs Inputs, FOutputs* Readbacks, FMaterialRenderProxy* Custom)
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
			auto Draw = PostProcess::PrepareMaterial(Commands, Geometry, Fixture.Resources, View, Fixture.Scene.Get(), I == 0 && Custom ? Custom : Fixture.Proxies[I]);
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

	inline void AttachInspection(FSceneViewFamily& Family, FRHICommandListImmediate& Commands, FFixture& Fixture, FInputs* Readbacks, FMaterialRenderProxy* Custom = nullptr)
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
		Capture->PreDisplay = [&, Inputs, Readbacks, Custom](FRDGBuilder& Graph, const FPreDisplayInputs& Display) {
			AddInspectionPasses(Graph, Commands, Fixture, Display, *Inputs, Readbacks ? &Readbacks->Outputs : nullptr, Custom);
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
			FSceneQualificationFrame Frame(Commands);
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

	inline auto Wait(const std::shared_ptr<FBufferVisualizationCapture>& Capture)
	{
		for (int I = 0; I < 1000; ++I)
		{
			const auto State = Capture->GetState();
			if (State == EBufferCaptureState::Processing)
			{
				EnqueueRenderCommand("PollInspection", [](FRHICommandListImmediate& Commands) { Commands.PollReadbacks(); });
				FRenderCommandFence Fence;
				Fence.BeginFence(ERenderCommandFenceMode::RHIThread);
				Fence.Wait();
			}
			else return State;
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		return Capture->GetState();
	}

	inline void VerifyProject(FRendererModule& Renderer, FFixture& Fixture)
	{
		auto& Data = GetBufferVisualizationData();
		ASSERT_TRUE(Data.Initialize());
		ASSERT_TRUE(Data.GetMaterial("SurfaceMix"));
		EXPECT_EQ(Data.GetMaterial("SurfaceMix"), Data.GetMaterial("M_Mix"));
		EXPECT_FALSE(Data.GetRecord("Hidden"));
		EXPECT_FALSE(Data.GetRecord("Missing"));
		const FName Slots[] = {"SurfaceMix", {}, "AfterMix", {}, "SurfaceMix"};
		ASSERT_TRUE(std::ranges::equal(Data.GetOverviewMaterials(), Slots));
		const auto Level = Fixture.Scene->GetFeatureLevel();
		const auto Quality = EMaterialQualityLevel::High;
		for (auto Name : {"SurfaceMix", "AfterMix", "FinalImage"})
		{
			auto* Material = Data.GetMaterial(Name);
			ASSERT_TRUE(Material);
			Material->CacheResourceShadersForRendering(Level, Quality, EMaterialShaderPrecompileMode::Synchronous);
			const auto Map = Material->GetGameThreadShaderMap(Level, Quality);
			ASSERT_TRUE(Map);
			EXPECT_TRUE(Map->IsComplete(Map->RequiredEntries));
		}

		FInputs Reference;
		float EV = 3.f;
		bool FXAA = true, Effect = false;
		const auto Render = [&](const char* Name, FByteBuffer& Out, std::shared_ptr<FBufferVisualizationCapture> Pipe = {}) {
			auto View = MakeView(64, 64);
			View.FeatureLevel = Level;
			if (Name)
			{
				if (*Name) { ASSERT_TRUE(Data.SetVisualizationTarget(View.Settings, Name)); }
				View.Settings.PostProcess.ExposureEV = EV;
				View.Settings.PostProcess.bEnableBloom = true;
				View.Settings.PostProcess.bEnableFXAA = FXAA;
				if (Effect)
					View.Settings.PostProcess.Materials.emplace_back(*Data.GetMaterial("AfterMix"), Level, Quality)
						.Location = EBlendableLocation::BL_SceneColorAfterTonemapping;
			}
			FSceneViewFamily Family(&*Fixture.Scene, View, {});
			auto& Submitted = Family.GetViews().front();
			Submitted.MaterialQualityOverride = Quality;
			Submitted.Settings.BufferCapture = Pipe;
			Submitted.ResolvePostProcessMaterials_GameThread();
			const auto& Visualization = Submitted.GetBufferVisualizationSettings();
			if (Pipe) { ASSERT_EQ(Visualization.OutputCount, Pipe->Request.Targets.size()); }
			for (const auto& Entry : Visualization.Materials)
				ASSERT_EQ(Entry.Material, Data.GetMaterial(Entry.Name)->GetRenderProxy(Level, Quality));
			auto* Proxy = Data.GetMaterial("SurfaceMix")->GetRenderProxy(Level, Quality);
			EnqueueRenderCommand("ProjectVisualization", [&](FRHICommandListImmediate& Commands) {
				auto Target = GDynamicRHI->RHICreateTexture(Commands, TargetDesc(64, 64));
				ASSERT_TRUE(Target);
				Submitted.Settings.BufferCapture.reset();
				ASSERT_TRUE(PrepareQualificationView(Renderer, Commands, Family, Target));
				Submitted.Settings.BufferCapture = Pipe;
				FSceneQualificationFrame Frame(Commands);
				if (!Name)
				{
					ASSERT_TRUE(Proxy->EvaluateUniformExpressions_RenderThread());
					AttachInspection(Family, Commands, Fixture, &Reference, Proxy);
				}
				auto Result = Renderer.RenderViewFamily_RenderThread(Commands, Family, Target);
				ASSERT_EQ(Result.Result, ERenderViewResult::Success);
				Water::ReadWaterPixels(Commands, Target, Out);
			});
			FlushRenderingCommands();
			ASSERT_EQ(Out.size(), 64u * 64 * 4);
		};
		FByteBuffer Plain, Single, After, Grid;
		ASSERT_NO_FATAL_FAILURE(Render("M_Mix", Single));
		ASSERT_NO_FATAL_FAILURE(Render(nullptr, Plain));
		ASSERT_NO_FATAL_FAILURE(Render("AfterMix", After));
		auto Pipe = std::make_shared<FBufferVisualizationCapture>(FBufferCaptureRequest{.Targets = {"SurfaceMix", "M_After"}});
		ASSERT_NO_FATAL_FAILURE(Render("Overview", Grid, Pipe));
		ASSERT_EQ(Wait(Pipe), EBufferCaptureState::Complete) << Pipe->GetResult().Error;
		const auto& Images = Pipe->GetResult().Images;
		ASSERT_EQ(Images.size(), 2u);
		for (const auto& Image : Images) ASSERT_EQ(Image.Pixels.size(), 64u * 64 * 16);
		ASSERT_EQ(Reference.Outputs[0].size(), 64u * 64 * 8);
		const auto Linear = [&](int I) {
			uint16 Value;
			std::memcpy(&Value, Reference.Outputs[0].data() + I * 2, 2);
			return glm::unpackHalf2x16(Value).x;
		};
		const auto SRGB = [](float V) {
			return 255 * (V <= .0031308f ? V * 12.92f : 1.055f * std::pow(V, 1.f / 2.4f) - .055f);
		};
		bool ExtraPrecision = false;
		for (int I = 0; I < 64 * 64 * 4; ++I)
		{
			if (I % 4 == 3) continue;
			const float V = Linear(I);
			ASSERT_NEAR(std::to_integer<int>(Single[I]), SRGB(V), 2) << I;
			ASSERT_NEAR(std::to_integer<int>(After[I]), SRGB(V), 2) << I;
			for (const auto& Image : Images)
			{
				float Raw;
				std::memcpy(&Raw, Image.Pixels.data() + I * 4, 4);
				ASSERT_NEAR(Raw, V, .001f);
				ExtraPrecision |= std::abs(Raw - V) > 1e-6f;
			}
		}
		EXPECT_TRUE(ExtraPrecision);
		const auto CheckTiles = [&](std::initializer_list<int> TileSlots) {
			for (int Y = 1; Y < 15; ++Y)
				for (int X = 1; X < 15; ++X)
					for (int C = 0; C < 3; ++C)
					{
						float Sum = 0;
						for (int J = 0; J < 4; ++J)
							for (int I = 0; I < 4; ++I)
								Sum += Linear(((4 * Y + J) * 64 + 4 * X + I) * 4 + C);
						for (int Slot : TileSlots)
						{
							const int Offset = ((Slot / 4 * 16 + Y) * 64 + Slot % 4 * 16 + X) * 4 + C;
							ASSERT_NEAR(std::to_integer<int>(Grid[Offset]), SRGB(Sum / 16), 2) << Slot;
						}
					}
		};
		ASSERT_NO_FATAL_FAILURE(CheckTiles({0, 2, 4}));

		// FinalImage must see the normal fused display pass, or the last production
		// material when present. The latter replaces RGB with the known mix above.
		const auto Compare = [](const FByteBuffer& A, const FByteBuffer& B) {
			ASSERT_EQ(A.size(), B.size());
			for (size_t I = 0; I < A.size(); ++I)
				if (I % 4 != 3) ASSERT_NEAR(std::to_integer<int>(A[I]), std::to_integer<int>(B[I]), 2) << I;
		};
		FByteBuffer Production, Final, Selected;
		for (float Exposure : {-2.f, 3.f})
		{
			EV = Exposure;
			for (bool Filter : {false, true})
			{
				SCOPED_TRACE(std::format("EV={} FXAA={}", Exposure, Filter));
				FXAA = Filter;
				Effect = false;
				ASSERT_NO_FATAL_FAILURE(Render("", Plain));
				auto Probe = std::make_shared<FBufferVisualizationCapture>(
					FBufferCaptureRequest{.Targets = {"FinalImage"}, .Pixel = FIntPoint{32, 32}});
				ASSERT_NO_FATAL_FAILURE(Render("", Selected, Probe));
				ASSERT_EQ(Wait(Probe), EBufferCaptureState::Complete);
				EXPECT_TRUE(Plain == Selected) << "Capture changed production bytes";
				ASSERT_NO_FATAL_FAILURE(Render("FinalImage", Final));
				ASSERT_NO_FATAL_FAILURE(Compare(Plain, Final));
				Effect = true;
				ASSERT_NO_FATAL_FAILURE(Render("", Production));
				EXPECT_NE(Plain, Production);
				ASSERT_NO_FATAL_FAILURE(Render("M_PP_FinalImage", Final));
				ASSERT_NO_FATAL_FAILURE(Compare(Production, Final));
				ASSERT_NO_FATAL_FAILURE(Compare(After, Final));
			}
		}

		Data.SetCurrentOverviewMaterialNames("FinalImage,,M_PP_FinalImage");
		FBufferCaptureRequest Request{.Targets = {"FinalImage"}, .Directory = std::filesystem::current_path() / "FinalImage"};
		auto Raw = std::make_shared<FBufferVisualizationCapture>(Request);
		ASSERT_NO_FATAL_FAILURE(Render("Overview", Grid, Raw));
		ASSERT_EQ(Wait(Raw), EBufferCaptureState::Complete) << Raw->GetResult().Error;
		const auto& Pixels = Raw->GetResult().Images.front().Pixels;
		ASSERT_EQ(Pixels.size(), 64u * 64 * 16);
		for (int I = 0; I < 64 * 64 * 4; ++I)
		{
			if (I % 4 == 3) continue;
			float Value;
			std::memcpy(&Value, Pixels.data() + I * 4, 4);
			ASSERT_NEAR(Value, Linear(I), .001f);
		}
		ASSERT_NO_FATAL_FAILURE(CheckTiles({0, 2}));
		Request.Pixel = FIntPoint{32, 32};
		auto Pixel = std::make_shared<FBufferVisualizationCapture>(Request);
		ASSERT_NO_FATAL_FAILURE(Render("", Selected, Pixel));
		EXPECT_EQ(Production, Selected);
		ASSERT_EQ(Wait(Pixel), EBufferCaptureState::Complete);
		const auto& Value = Pixel->GetResult().Images.front().Pixels;
		ASSERT_EQ(Value.size(), 16u);
		EXPECT_EQ(std::memcmp(Value.data(), Pixels.data() + (32 * 64 + 32) * 16, 16), 0);

		Request.Pixel.reset();
		Request.Output = EBufferCaptureOutput::LinearPFM;
		auto File = std::make_shared<FBufferVisualizationCapture>(Request);
		ASSERT_NO_FATAL_FAILURE(Render("", Selected, File));
		ASSERT_EQ(Wait(File), EBufferCaptureState::Complete);
		const auto PFM = FFileHelper::LoadFileToArray(File->GetResult().Images.front().File);
		ASSERT_TRUE(PFM);
		constexpr size_t Header = std::string_view("PF\n64 64\n-1.0\n").size();
		ASSERT_EQ(PFM->size(), Header + 64*64*12);
		for (int Y = 0; Y < 64; ++Y)
			for (int X = 0; X < 64; ++X)
				ASSERT_EQ(std::memcmp(PFM->data() + Header + ((63-Y)*64+X)*12, Pixels.data() + (Y*64+X)*16, 12), 0);

		Effect = false;
		Request.Output = EBufferCaptureOutput::PNG;
		auto PNG = std::make_shared<FBufferVisualizationCapture>(Request);
		ASSERT_NO_FATAL_FAILURE(Render("SurfaceMix", Selected, PNG));
		ASSERT_EQ(Wait(PNG), EBufferCaptureState::Complete);
		ASSERT_NO_FATAL_FAILURE(Compare(Single, Selected));
		EXPECT_NE(Plain, Selected);
		auto Decoded = Image::DecodeImageFromFile(PNG->GetResult().Images.front().File.string());
		ASSERT_TRUE(Decoded);
		ASSERT_NO_FATAL_FAILURE(Compare(Plain, Decoded->Pixels));
		Data.SetCurrentOverviewMaterialNames("SurfaceMix,,M_After,Missing,M_Mix");
	}
}
