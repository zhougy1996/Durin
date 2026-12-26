#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeTaskEnvironment.h"
#include "NativeAssetEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "VulkanRenderingTest.h"
#include "RHIGlobals.h"
#include "../../MaterialTestCompilation.h"
#include "PreDisplayReadbackTestSupport.h"
#include "TextureCopyReadbackTestSupport.h"
#include "Materials/MaterialExpressionSingleLayerWaterOutput.h"
#include "MaterialRenderProxyUpdateTestSupport.h"
#include "WaterRenderingTestSupport.h"
#include "Renderers/ViewRenderTelemetry.h"
#include "Renderers/RendererProfilingSamples.h"
#include "CoreMinimal.h"
#include "Materials/MaterialExpression.h"
#include "CoreGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "DynamicRHI.h"
#include "Materials/MaterialExpressionBuild.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialShaderMap.h"
#include "Modules/ModuleManager.h"
#include "Modules/ModuleTestSupport.h"
#include "Rendering/StaticMeshSceneProxy.h"
#include "StaticMesh/StaticMeshResources.h"
#include "Texture/TextureCube.h"
#include "RendererModule.h"
#include "Renderers/SceneRendererProfiling.h"
#include "RDG/RDGDiagnostics.h"
#include "SceneViewProjection.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "LightSceneTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "DObject/DObjectGlobals.h"
#include "Shader/IShaderBuildModule.h"
#include "Shader/ShaderData.h"
#include <gtest/gtest.h>
#include <glm/gtc/packing.hpp>

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, FTaskEnvironment, FAssetEnvironment, FAuthoredShaderEnvironment> Environments;
}

using namespace Durin::Tests::Water;

namespace
{
	// The UV stream retains the undisplaced XY position.
	// Keep the proof independent of plugin code and renderer extensions.
	auto MakeWaterPathInput(bool Displace) -> Durin::MIR::FCompilerInput
	{
		using namespace Durin;

		using Type = EMaterialProgramValueType;
		MIR::FCompilerInput Input;
		MIR::FGraphBuilder Empty(std::span<DMaterialExpression* const>{});
		Input.IR = Empty.FinishSurface({}).IR;
		Input.StaticProperties.bTwoSided = true;
		auto Add = [&](MIR::FNode Node) {
			std::vector<FMaterialValueSemantics> Arguments;
			for (uint32 Index : Node.Inputs) Arguments.push_back(Input.IR.Nodes[Index].GetSemantics());
			const auto Semantics = ResolveMaterialProgramNodeSemantics(Node.GetInstruction(), Node.ResultType, Arguments);
			check(Semantics.has_value());
			Node.LegalStages = Semantics->Stages;
			Input.IR.Nodes.push_back(std::move(Node));
			return uint32(Input.IR.Nodes.size() - 1);
		};
		auto Constant = [&](float Value) { return Add({.Instruction = MIR::FConstant{FMaterialProgramLiteral{Value}}}); };
		auto Binary = [&](MIR::FInstruction Code, uint32 A, uint32 B) { return Add({.Instruction = Code, .Inputs = {A, B}}); };
		const auto Zero = Constant(0), One = Constant(1);
		const auto UV = Add({.Instruction = MIR::EExternal::UVChannel, .ResultType = Type::Float2, .Inputs = {Zero}});
		const auto X = Add({.Instruction = MIR::FSwizzle{1, {0}}, .Inputs = {UV}});
		const auto Time = Add({.Instruction = MIR::EExternal::Time});
		const auto Phase = Binary(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Subtract}}, Binary(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, X, Constant(6)), Binary(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, Time, Constant(2)));
		const auto Sine = Add({.Instruction = MIR::FOperator{MIR::EOperator::Sine}, .Inputs = {Phase}});
		const auto Cosine = Add({.Instruction = MIR::FOperator{MIR::EOperator::Cosine}, .Inputs = {Phase}});
		const auto Offset = Add({.Instruction = MIR::EComposite::MakeFloat3, .ResultType = Type::Float3,
			.Inputs = {Binary(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, Cosine, Constant(.04f)), Zero, Binary(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, Sine, Constant(.08f))}});
		const auto Normal = Add({.Instruction = MIR::EComposite::MakeFloat3, .ResultType = Type::Float3,
			.Inputs = {Binary(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, Cosine, Constant(-.48f)), Zero,
				Binary(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Subtract}}, One, Binary(MIR::FInstruction{MIR::FOperator{MIR::EOperator::Multiply}}, Sine, Constant(.24f)))}});
		const auto UnitNormal = Add({.Instruction = MIR::FOperator{MIR::EOperator::Normalize}, .ResultType = Type::Float3, .Inputs = {Normal}});
		const auto NormalXY = Add({.Instruction = MIR::FSwizzle{2, {0, 1}}, .ResultType = Type::Float2,
			.Inputs = {UnitNormal}});
		const auto Half = Add({.Instruction = MIR::FConstant{FMaterialProgramLiteral{.5f, .5f}}, .ResultType = Type::Float2});
		const auto ScaledNormal = Add({.Instruction = MIR::FOperator{MIR::EOperator::Multiply}, .ResultType = Type::Float2, .Inputs = {NormalXY, Half}});
		const auto EncodedNormal = Add({.Instruction = MIR::FOperator{MIR::EOperator::Add}, .ResultType = Type::Float2, .Inputs = {ScaledNormal, Half}});
		// DecodeNormalRG gives the analytic upward normal the material terminal's
		// required Tangent/Normal semantics without adding a new expression type.
		const auto SurfaceNormal = Add({.Instruction = MIR::FOperator{MIR::EOperator::DecodeNormalRG}, .ResultType = Type::Float3, .Inputs = {EncodedNormal}});
		auto& NormalRoot = Input.IR.GetAttribute(EMaterialProperty::MP_Normal);
		NormalRoot.bExpression = true; NormalRoot.ExpressionIndex = SurfaceNormal;
		Input.IR.GetAttribute(EMaterialProperty::MP_BaseColor).Literal = {.02f, .2f, .3f};
		Input.IR.GetAttribute(EMaterialProperty::MP_Roughness).Literal = {.25f};
		Input.IR.GetAttribute(EMaterialProperty::MP_WorldPositionOffset).bExpression = Displace;
		Input.IR.GetAttribute(EMaterialProperty::MP_WorldPositionOffset).ExpressionIndex = Offset;
		return Input;
	}

	auto MakeWaterPathGrid(std::optional<double> Time = {}) -> std::unique_ptr<Durin::FStaticMeshRenderData>
	{
		using namespace Durin;
		constexpr uint32 Cells = 32, Side = Cells + 1, Count = Side * Side;
		auto Data = std::make_unique<FStaticMeshRenderData>();
		Data->MaterialSlots.resize(1); Data->LODResources.resize(1); Data->LODVertexFactories.resize(1);
		auto& LOD = Data->LODResources[0];
		std::vector<FVector3f> Positions;
		std::array<std::vector<FVector2f>, MaxStaticMeshUVChannels> UVs;
		for (uint32 Y = 0; Y <= Cells; ++Y) for (uint32 X = 0; X <= Cells; ++X)
		{
			const float PX = -.8f + 1.6f * X / Cells, PY = -.7f + 1.4f * Y / Cells;
			FVector3f Position(PX, PY, .5f);
			if (Time)
			{
				const double Phase = 6 * double(PX) - 2 * *Time;
				Position.x += float(.04 * std::cos(Phase));
				Position.z += float(.08 * std::sin(Phase));
			}
			Positions.push_back(Position);
			UVs[0].emplace_back(PX, PY);
		}
		std::vector<uint32> Indices;
		for (uint32 Y = 0; Y < Cells; ++Y) for (uint32 X = 0; X < Cells; ++X)
		{
			const uint32 A = Y * Side + X, B = A + Side;
			Indices.insert(Indices.end(), {A, A + 1, B + 1, A, B + 1, B});
		}
		LOD.VertexBuffers.PositionVertexBuffer.Init(std::move(Positions));
		LOD.VertexBuffers.StaticMeshVertexBuffer.TangentsVertexBuffer.Init(
			std::vector<FVector3f>(Count, {0, 0, 1}), std::vector<FVector4f>(Count, {1, 0, 0, 1}));
		LOD.VertexBuffers.StaticMeshVertexBuffer.TexCoordVertexBuffer.Init(std::move(UVs), Count, 1);
		LOD.VertexBuffers.ColorVertexBuffer.Init(std::vector<FVector4f>(Count, FVector4f(1)), Count);
		LOD.IndexBuffer.Init(std::move(Indices));
		// Include the full horizontal and vertical Gerstner envelope in BOTH section
		// and primitive bounds. RecalculateBounds would discard this authored padding.
		const FBox Bounds({-.84, -.7, .42}, {.84, .7, .58});
		LOD.Sections.push_back({.Name = "Water", .FirstIndex = 0, .IndexCount = Cells * Cells * 6,
			.MinVertexIndex = 0, .MaxVertexIndex = Count - 1, .MaterialSlotIndex = 0, .LocalBounds = Bounds});
		LOD.NumTexCoords = 1; LOD.bHasColorVertexData = true; LOD.LocalBounds = Bounds;
		Data->LocalBounds = Bounds;
		return Data;
	}
}

using FWaterRenderingPathVulkanTests = Durin::Testing::FVulkanRenderingTest;

TEST_F(FWaterRenderingPathVulkanTests, FiniteGerstnerGridMatchesCPUAndRemainsSelectable)
{
	using namespace Durin;
	using namespace Durin::Tests;
	auto& Renderer = Rendering->GetRenderer();
	{
		auto AnimatedInput = MakeWaterPathInput(true), ReferenceInput = MakeWaterPathInput(false);
		ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(AnimatedInput.Environment));
		AnimatedInput.Environment.FeatureLevel = FSceneInterface::GetDefaultFeatureLevel();
		AnimatedInput.Environment.Quality = GetMaterialQualityLevel();
		ReferenceInput.Environment = AnimatedInput.Environment;
		const auto Animated = Testing::CompileMaterial(AnimatedInput);
		const auto Reference = Testing::CompileMaterial(ReferenceInput);
		ASSERT_TRUE(Animated);
		ASSERT_TRUE(Reference);
		const auto AnimatedProperties = AnimatedInput.StaticProperties, ReferenceProperties = ReferenceInput.StaticProperties;
		ASSERT_TRUE(ValidateMaterialShaderMap(*Animated));
		ASSERT_TRUE(ValidateMaterialShaderMap(*Reference));
		auto AnimatedProxy = FMaterialRenderProxy::Create(), ReferenceProxy = FMaterialRenderProxy::Create();
		Durin::Testing::QueueTestShaderMap(*AnimatedProxy, Animated, AnimatedProperties);
		Durin::Testing::QueueTestShaderMap(*ReferenceProxy, Reference, ReferenceProperties);
		constexpr std::array Times{0., .7};
		auto Grid = MakeWaterPathGrid();
		std::array<std::unique_ptr<FStaticMeshRenderData>, Times.size()> CPUGrids;
		for (size_t I = 0; I < Times.size(); ++I) CPUGrids[I] = MakeWaterPathGrid(Times[I]);
		const std::shared_ptr<void> ReleaseGrids(nullptr, [&](void*) {
			EnqueueRenderCommand("ReleaseWaterGrids", [&](FRHICommandListImmediate&) {
				Grid->ReleaseResources();
				for (auto& CPUGrid : CPUGrids) CPUGrid->ReleaseResources();
			});
			FlushRenderingCommands();
		});
		EnqueueRenderCommand("InitializeWaterGrid", [&](FRHICommandListImmediate& Commands) {
			ASSERT_TRUE(Grid->InitResources(Commands));
			for (auto& CPUGrid : CPUGrids) ASSERT_TRUE(CPUGrid->InitResources(Commands));
		});
		FlushRenderingCommands();
		FSceneTestOwner Water;
		FSceneInterfaceTestAccess::AddPrimitiveProxy(*Water, FPrimitiveComponentId(740),
			std::make_unique<FStaticMeshSceneProxy>(Grid.get(), std::vector{AnimatedProxy.get()}), FMatrix(1));
		FDirectionalLightSceneData Light; Light.Intensity = 3.f;
		ASSERT_NE(PublishLightForTest<FDirectionalLightSceneProxy>(*Water, FLightComponentId(740), Light), nullptr);
		std::array<FByteBuffer, Times.size()> Pixels;
		FSceneViewInitOptions View;
		View.UnconstrainedViewRect.Width = 192; View.UnconstrainedViewRect.Height = 108;
		View.Settings.Mode.RenderMode = ERenderMode::Lit;
		View.Settings.Mode.VisibilityMode = EViewVisibilityMode::Normal;
		const auto Target = FRHITextureCreateDesc::Create2D("WaterPath", 192, 108, EPixelFormat::SRGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy);
		for (size_t I = 0; I < Times.size(); ++I)
		{
			FSceneTestOwner CPU;
			FSceneInterfaceTestAccess::AddPrimitiveProxy(*CPU, FPrimitiveComponentId(741),
				std::make_unique<FStaticMeshSceneProxy>(CPUGrids[I].get(), std::vector{ReferenceProxy.get()}), FMatrix(1));
			ASSERT_NE(PublishLightForTest<FDirectionalLightSceneProxy>(*CPU, FLightComponentId(741), Light), nullptr);
			View.MaterialTimeSeconds = Times[I];
			FByteBuffer Expected;
			ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Water, View, Target, {},
				[&](FRHICommandListImmediate& C, FRHITexture* T) { ReadWaterPixels(C, T, Pixels[I]); }), ERenderViewResult::Success);
			ASSERT_EQ(RenderPreparedGeometryView(Renderer, *CPU, View, Target, {},
				[&](FRHICommandListImmediate& C, FRHITexture* T) { ReadWaterPixels(C, T, Expected); }), ERenderViewResult::Success);
			ASSERT_EQ(Pixels[I].size(), 192u * 108u * 4u);
			ASSERT_EQ(Expected.size(), Pixels[I].size());
			size_t Different = 0, Visible = 0;
			for (size_t P = 0; P < Expected.size(); P += 4)
			{
				bool Mismatch = false;
				for (size_t C = 0; C < 3; ++C)
					Mismatch |= std::abs(std::to_integer<int>(Expected[P + C]) - std::to_integer<int>(Pixels[I][P + C])) > 2;
				Different += Mismatch;
				Visible += std::to_integer<int>(Pixels[I][P + 2]) > 16;
			}
			EXPECT_LT(Different, 192u * 108u / 100u) << "CPU/GPU displaced grid differs at time " << Times[I];
			EXPECT_GT(Visible, 4000u);
			FHitProxyRenderRequest Selection;
			Selection.View = FSceneView(View);
			Selection.View.SetViewRectangle(View.UnconstrainedViewRect);
			Selection.Primitives = {{740, {740}}};
			std::shared_ptr<const FHitProxyMap> Map;
			const auto SelectionDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
			do
			{
				EnqueueRenderCommand("SelectWaterGrid", [&](FRHICommandListImmediate& Commands) {
					FGeometryQualificationFrame Frame(Commands);
					Map = Renderer.RenderHitProxies(Commands, Water.Get(), Selection);
				});
				FlushRenderingCommands();
				if (Map) break;
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			} while (std::chrono::steady_clock::now() < SelectionDeadline);
			ASSERT_TRUE(Map);
			FHitProxyPixel Center;
			ASSERT_TRUE(Map->ReadPixel(96, 54, Center));
			EXPECT_EQ(Center.Id.Value, 740u);
		}
		EXPECT_NE(Pixels[0], Pixels[1]);
		View.MaterialTimeSeconds = Times.front();
		FByteBuffer Replay;
		ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Water, View, Target, {},
			[&](FRHICommandListImmediate& C, FRHITexture* T) { ReadWaterPixels(C, T, Replay); }), ERenderViewResult::Success);
		EXPECT_EQ(Pixels[0], Replay);
	}
}

TEST_F(FWaterRenderingPathVulkanTests, SingleLayerWaterSnapshotsAndKeepsNearestDepth)
{
	using namespace Durin;
	using namespace Durin::Tests;
	using P = EMaterialProperty;
	EXPECT_FALSE(FModuleManager::Get().IsModuleLoaded("Water"));
	auto& Renderer = Rendering->GetRenderer();

	FMaterialCompilerEnvironment Environment;
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Environment, VulkanShaderTarget));
	Environment.FeatureLevel = FSceneInterface::GetDefaultFeatureLevel();
	Environment.Quality = GetMaterialQualityLevel();
	const auto Material = [&](FMaterialStaticProperties Properties, FMaterialProgramLiteral Emissive, bool bMaskHole = false) {
		MIR::FCompilerInput Input{{.StaticProperties = Properties}, Environment};
		Input.IR.GetAttribute(P::MP_EmissiveColor).Literal = Emissive;
		if (Properties.ShadingModel == EMaterialShadingModel::SingleLayerWater)
			Input.IR.GetAttribute(P::MP_Opacity).Literal = {0};
		if (bMaskHole)
		{

			using Type = EMaterialProgramValueType;
			Input.IR.Nodes = {
				{.Instruction = MIR::FConstant{FMaterialProgramLiteral{}}, .ResultType = Type::Float},
				{.Instruction = MIR::EExternal::UVChannel, .ResultType = Type::Float2, .Inputs = {0}},
				{.Instruction = MIR::FSwizzle{1, {0}}, .ResultType = Type::Float, .Inputs = {1}},
				{.Instruction = MIR::FOperator{MIR::EOperator::Step}, .ResultType = Type::Float, .Inputs = {0, 2}},
			};
			for (auto& Node : Input.IR.Nodes)
			{
				std::vector<FMaterialValueSemantics> Operands;
				for (uint32 Link : Node.Inputs) Operands.push_back(Input.IR.Nodes[Link].GetSemantics());
				const auto Semantics = ResolveMaterialProgramNodeSemantics(Node.GetInstruction(), Node.ResultType, Operands);
				check(Semantics.has_value());
				Node.LegalStages = Semantics->Stages;
			}
			auto& Mask = Input.IR.GetAttribute(P::MP_OpacityMask);
			Mask.bExpression = true;
			Mask.ExpressionIndex = 3;
		}
		const auto Compiled = Testing::CompileMaterial(Input);
		EXPECT_TRUE(Compiled);
		auto Proxy = FMaterialRenderProxy::Create();
		if (Compiled) Durin::Testing::QueueTestShaderMap(*Proxy, Compiled, Properties);
		return Proxy;
	};
	const auto Sky = Material({.ShadingModel = EMaterialShadingModel::Unlit, .bIsSky = true}, {.1f, .35f, .8f});
	const auto Bed = Material({.bTwoSided = true}, {1, 1, 1});
	const auto Post = Material({.bTwoSided = true}, {0, 1, 0});
	const auto Overlay = Material({.BlendMode = EMaterialBlendMode::Translucent,
		.ShadingModel = EMaterialShadingModel::Unlit, .bTwoSided = true}, {1, 0, 0});
	const auto Water = Material({.ShadingModel = EMaterialShadingModel::SingleLayerWater, .bTwoSided = true}, {});
	const auto Hole = Material({.BlendMode = EMaterialBlendMode::Masked,
		.ShadingModel = EMaterialShadingModel::SingleLayerWater, .bTwoSided = true}, {}, true);
	auto AnimatedInput = MakeWaterPathInput(true);
	AnimatedInput.Environment = Environment;
	AnimatedInput.StaticProperties.ShadingModel = EMaterialShadingModel::SingleLayerWater;
	AnimatedInput.IR.GetAttribute(P::MP_Opacity).Literal = {0};
	const auto AnimatedProgram = Testing::CompileMaterial(AnimatedInput);
	ASSERT_TRUE(AnimatedProgram);
	auto Animated = FMaterialRenderProxy::Create();
	Durin::Testing::QueueTestShaderMap(*Animated, AnimatedProgram, AnimatedInput.StaticProperties);
	ASSERT_FALSE(HasFailure());
	auto Grid = MakeWaterPathGrid();
	auto DisplacedGrid = MakeWaterPathGrid(.7);
	const std::shared_ptr<void> Release(nullptr, [&](void*) {
		EnqueueRenderCommand("ReleaseWaterFixture", [&](FRHICommandListImmediate&) {
			Grid->ReleaseResources();
			DisplacedGrid->ReleaseResources();
		});
		FlushRenderingCommands();
	});
	EnqueueRenderCommand("InitializeWaterFixture", [&](FRHICommandListImmediate& Commands) {
		ASSERT_TRUE(Grid->InitResources(Commands));
		ASSERT_TRUE(DisplacedGrid->InitResources(Commands));
	});
	FlushRenderingCommands();
	ASSERT_FALSE(HasFailure());

	struct FCapture { FRDGCapture Graph; FByteBuffer Pixels; };
	struct FVariant
	{
		bool bOverlay = false;
		bool bFront = false;
		bool bBack = false;
		bool bHole = false;
		bool bSwap = false;
		bool bPost = false;
		bool bMixedDepth = false;
		bool bSky = false;
		bool bDynamicWater = false;
		bool bSplit = false;
	};
	const auto Render = [&](FVariant Variant, FCapture& Out, bool bCaptureGraph = false,
		FMaterialRenderProxy* FrontWater = {}, FStaticMeshRenderData* FrontGrid = nullptr) {
		SCOPED_TRACE(std::format("overlay={} front={} back={} hole={} swap={} post={}", Variant.bOverlay,
			Variant.bFront, Variant.bBack, Variant.bHole, Variant.bSwap, Variant.bPost));
		FSceneTestOwner Scene;
		const auto Add = [&](uint32 Id, double Z, FMaterialRenderProxy* Proxy,
			double ScaleX = 1.0, FStaticMeshRenderData* Mesh = nullptr) {
			FMatrix Transform(1);
			Transform[0][0] = ScaleX;
			Transform[3][2] = Z - .5;
			struct FDynamicGrid final : FStaticMeshSceneProxy
			{
				using FStaticMeshSceneProxy::FStaticMeshSceneProxy;
				Durin::FPrimitiveViewRelevance GetViewRelevance(const Durin::FSceneView& View) const override
				{ return FPrimitiveSceneProxy::GetViewRelevance(View); }
				void DrawStaticElements(FStaticPrimitiveDrawInterface*) const override {}
			};
			auto* Data = Mesh ? Mesh : Grid.get();
			std::unique_ptr<FStaticMeshSceneProxy> Source;
			if (Variant.bDynamicWater && Id == 702) Source = std::make_unique<FDynamicGrid>(Data, std::vector{Proxy});
			else Source = std::make_unique<FStaticMeshSceneProxy>(Data, std::vector{Proxy});
			FSceneInterfaceTestAccess::AddPrimitiveProxy(*Scene, FPrimitiveComponentId(Id), std::move(Source), Transform);
		};
		Add(700, .8, Variant.bSky ? Sky.get() : Bed.get());
		if (Variant.bOverlay) Add(701, Variant.bMixedDepth ? .36 : Variant.bPost ? .25 : .5, Overlay.get());
		if (Variant.bFront)
			Add(Variant.bSwap ? 703 : 702, .35, FrontWater ? FrontWater : (Variant.bHole ? Hole.get() : Water.get()), 1.0, FrontGrid);
		if (Variant.bBack) Add(Variant.bSwap ? 702 : 703, .65, Water.get());
		if (Variant.bPost) Add(704, Variant.bMixedDepth ? .33 : .15, Post.get(), .18);
		FSceneViewInitOptions View;
		View.UnconstrainedViewRect.Width = 86;
		View.UnconstrainedViewRect.Height = 64;
		View.AspectRatioConstraint = 2.0;
		View.MaterialTimeSeconds = .7;
		View.Settings.Mode.RenderMode = ERenderMode::Lit;
		View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
		View.Settings.AmbientOcclusion.bEnabled = false;
		{
			View.ProjectionMatrix[2][2] = -1;
			View.ProjectionMatrix[3][2] = 1;
		}
		const auto Target = FRHITextureCreateDesc::Create2D("SingleLayerWaterFixture", 86, 64, EPixelFormat::SRGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy);
		const auto Result = RenderPreparedGeometryView(Renderer, *Scene, View, Target, {},
			[&](FRHICommandListImmediate& Commands, FRHITexture* Texture) { ReadWaterPixels(Commands, Texture, Out.Pixels); },
			{}, bCaptureGraph ? &Out.Graph : nullptr);
		ASSERT_EQ(Result, ERenderViewResult::Success);
		if (!Variant.bSplit) return;
		auto ZeroView = View;
		ZeroView.MaterialTimeSeconds = 0.;
		FByteBuffer Zero;
		ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Scene, ZeroView, Target, {},
			[&](FRHICommandListImmediate& Commands, FRHITexture* Texture) { ReadWaterPixels(Commands, Texture, Zero); }),
			ERenderViewResult::Success);
		ASSERT_EQ(Zero.size(), 86u * 64 * 4);
		ASSERT_EQ(Zero.size(), Out.Pixels.size());
		ASSERT_NE(Zero, Out.Pixels);
		EnqueueRenderCommand("WaterSplitViews", [&](FRHICommandListImmediate& Commands) {
			const auto Split = GDynamicRHI->RHICreateTexture(Commands,
				FRHITextureCreateDesc::Create2D("WaterSplit", 172, 64, EPixelFormat::SRGBA8_UNORM)
					.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy));
			ASSERT_TRUE(Split);
			for (uint32 FrameIndex = 0; FrameIndex < 2; ++FrameIndex)
			{
				FGeometryQualificationFrame Frame(Commands);
				FSceneViewFamily Family;
				Family.Scene = Scene.Get();
				Family.bCaptureGraph = true;
				Family.Options.bEnableWaterReflections = false;
				for (uint32 Eye = 0; Eye < 2; ++Eye)
				{
					auto EyeView = View;
					EyeView.ViewFamily = &Family;
					EyeView.UnconstrainedViewRect = {Eye * 86, 0, 86, 64};
					EyeView.MaterialTimeSeconds = Eye == FrameIndex ? .7 : 0.;
					AddSceneView(std::move(EyeView));
				}
				const auto Output = Renderer.RenderViewFamily_RenderThread(Commands, Family, Split);
				ASSERT_EQ(Output.Result, ERenderViewResult::Success);
				ASSERT_TRUE(Output.GraphCapture);
				const auto& Passes = Output.GraphCapture->Passes;
				for (const auto* Name : {"Water.NearestDepth", "Water.Shading"})
					EXPECT_EQ(std::ranges::count_if(Passes, [&](const auto& Pass) { return Pass.Name.ends_with(Name); }), 2);
				FByteBuffer Pixels;
				ReadWaterPixels(Commands, Split, Pixels);
				ASSERT_EQ(Pixels.size(), 172u * 64 * 4);
				for (uint32 Eye = 0; Eye < 2; ++Eye)
				{
					const auto& Expected = Eye == FrameIndex ? Out.Pixels : Zero;
					for (uint32 Row = 0; Row < 64; ++Row)
					{
						const auto Start = (Row * 172 + Eye * 86) * 4;
						ASSERT_TRUE(std::ranges::equal(std::span(Pixels).subspan(Start, 86 * 4),
							std::span(Expected).subspan(Row * 86 * 4, 86 * 4))) << Eye << " row " << Row;
					}
				}
			}
		});
		FlushRenderingCommands();
	};
	{
		FCapture BedOnly, NoWater, Front, Back, HoleAtFront, Swapped, PostOnly, PostAndWater;
		FCapture SkyOnly, SkyWithOverlay, SkyThroughWater;
		Render({.bSky = true}, SkyOnly);
		Render({.bOverlay = true, .bSky = true}, SkyWithOverlay);
		Render({.bOverlay = true, .bFront = true, .bSky = true}, SkyThroughWater);
		ASSERT_FALSE(HasFailure());
		EXPECT_NE(SkyOnly.Pixels, SkyWithOverlay.Pixels);
		EXPECT_EQ(SkyThroughWater.Pixels, SkyOnly.Pixels);
		const bool PreviousSampling = IsRHIGPUTimingSamplingEnabled();
		SetRHIGPUTimingSamplingEnabled(true);
		auto Timing = RendererSamples::SortedTranslucency.Observe(+[](const FGPUTimingQueryRHIRef& Query) { EXPECT_TRUE(Query); });
		Render({}, BedOnly, true);
		Timing.Stop();
		const bool Sampled = ShouldSampleRHIGPUTiming();
		SetRHIGPUTimingSamplingEnabled(PreviousSampling);
		const auto EmptyTranslucency = std::ranges::find(BedOnly.Graph.Passes, "Scene.Color", &FRDGPassCapture::Name);
		ASSERT_NE(EmptyTranslucency, BedOnly.Graph.Passes.end());
		if (Sampled)
		{
			EXPECT_LT(std::ranges::find(BedOnly.Graph.Passes, "Scene.Color.BeginTiming", &FRDGPassCapture::Name), EmptyTranslucency);
			const auto End = std::ranges::find(BedOnly.Graph.Passes, "Scene.Color.EndTiming", &FRDGPassCapture::Name);
			EXPECT_NE(End, BedOnly.Graph.Passes.end());
			EXPECT_LT(EmptyTranslucency, End);
		}
		for (const auto Access : {ERHIAccess::ColorAttachmentReadWrite, ERHIAccess::DepthStencilReadWrite})
			EXPECT_TRUE(std::ranges::any_of(BedOnly.Graph.Parameters, [&](const auto& Parameter) {
				return Parameter.PassDeclarationIndex == EmptyTranslucency->DeclarationIndex
					&& Parameter.Access == Access && !Parameter.bDiscard && Parameter.bStore;
			}));
		// Withhold fragment variants independently to exercise rejection in the two dynamic processors.
		for (const auto [Depth, Shading] : {std::pair{false, false}, {true, false}, {false, true}})
		{
			SCOPED_TRACE(std::format("depth={} shading={}", Depth, Shading));
			auto Partial = std::make_shared<FMaterialShaderMap>(*AnimatedProgram);
			auto& Entries = Partial->CompilationOutput.Entries;
			for (size_t Index = Entries.size(); Index-- > 0;)
			{
				const auto& Name = Entries[Index].Shader.EntryPoint;
				if ((!Depth && Name == "SingleLayerWaterDepthFragmentMain") || (!Shading && Name == "SingleLayerWaterFragmentMain"))
				{
					std::erase(Partial->RequiredEntries, Entries[Index].GetVariant());
					Entries.erase(Entries.begin() + Index);
					Partial->CompiledShaders.erase(Partial->CompiledShaders.begin() + Index);
				}
			}
			ASSERT_TRUE(Partial->FinalizeContent());
			ASSERT_TRUE(Partial->IsComplete(Partial->RequiredEntries));
			auto Proxy = FMaterialRenderProxy::Create();
			Testing::QueueTestShaderMap(*Proxy, Partial, AnimatedInput.StaticProperties);
			FCapture Capture;
			static FViewRenderTelemetry Observed;
			Observed = {};
			EnqueueRenderCommand("ObserveWater", [](FRHICommandListImmediate&) {
				SetViewRenderTelemetrySink(+[](const FViewRenderTelemetry& Value) { Observed = Value; });
			});
			Render({.bFront = true, .bDynamicWater = true}, Capture, true, Proxy.get());
			EnqueueRenderCommand("StopObservingWater", [](FRHICommandListImmediate&) { SetViewRenderTelemetrySink(nullptr); });
			FlushRenderingCommands();
			EXPECT_EQ(Observed.Deferred.HybridDeferredEnabledViews, 1u);
			EXPECT_EQ(Observed.StaticMesh.ReceiverDynamicBuilds, Depth + Shading);
			EXPECT_EQ(Observed.StaticMesh.StaticMeshResourceRejectedDraws, !Depth && !Shading ? 1u : 0u);
			for (const auto* Name : {"Water.Snapshot", "Water.NearestDepth", "Water.Shading"})
				EXPECT_EQ(std::ranges::find(Capture.Graph.Passes, Name, &FRDGPassCapture::Name) != Capture.Graph.Passes.end(),
					Depth || Shading) << Name;
			if (!Depth && !Shading)
			{
				EXPECT_EQ(Capture.Pixels, BedOnly.Pixels);
				EXPECT_FALSE(std::ranges::any_of(Capture.Graph.Resources, [](const auto& R) { return R.Name.starts_with("Water."); }));
			}
		}
		Render({.bOverlay = true}, NoWater, true);
		Render({.bOverlay = true, .bFront = true, .bBack = true}, Front, true);
		Render({.bOverlay = true, .bBack = true}, Back);
		Render({.bOverlay = true, .bFront = true, .bBack = true, .bHole = true}, HoleAtFront);
		Render({.bOverlay = true, .bFront = true, .bBack = true, .bSwap = true}, Swapped);
		Render({.bOverlay = true, .bPost = true}, PostOnly);
		Render({.bOverlay = true, .bFront = true, .bPost = true}, PostAndWater);
		ASSERT_FALSE(HasFailure());
		EXPECT_EQ(Front.Pixels, BedOnly.Pixels);
		EXPECT_EQ(Swapped.Pixels, Front.Pixels);
		EXPECT_EQ(Back.Pixels, NoWater.Pixels);
		const auto Pixel = [](const FCapture& Image, uint32 X) { return std::span(Image.Pixels).subspan((32 * 86 + X) * 4, 4); };
		EXPECT_TRUE(std::ranges::equal(Pixel(HoleAtFront, 24), Pixel(NoWater, 24)));
		EXPECT_TRUE(std::ranges::equal(Pixel(HoleAtFront, 62), Pixel(BedOnly, 62)));
		EXPECT_EQ(PostAndWater.Pixels, PostOnly.Pixels);
		EXPECT_FALSE(std::ranges::equal(Pixel(PostAndWater, 43), Pixel(PostAndWater, 24)));
		EXPECT_NE(Front.Pixels, NoWater.Pixels);
		EXPECT_FALSE(std::ranges::any_of(NoWater.Graph.Resources, [](const auto& Resource) { return Resource.Name.starts_with("Water."); }));
		EXPECT_FALSE(std::ranges::any_of(NoWater.Graph.Passes, [](const auto& Pass) { return Pass.Name.starts_with("Water."); }));
		const auto Pass = [&](std::string_view Name) { return std::ranges::find(Front.Graph.Passes, Name, &FRDGPassCapture::Name); };
		const auto Snapshot = Pass("Water.Snapshot");
		ASSERT_NE(Snapshot, Front.Graph.Passes.end());
		const std::array SnapshotInputs{
			std::pair{"SceneColor", ERHITextureAspect::Color},
			std::pair{"WaterSnapshotDepth", ERHITextureAspect::Depth}};
		for (const auto& [Name, Aspect] : SnapshotInputs)
		{
			EXPECT_EQ(std::ranges::count_if(Front.Graph.Parameters, [&](const auto& Use) {
				return Use.PassDeclarationIndex == Snapshot->DeclarationIndex
					&& Use.ShaderBindingName == Name && Use.ShaderBindingType == ERHIBindingType::Texture
					&& Use.Use == ERDGUse::Read && Use.Access == ERHIAccess::GraphicsShaderRead
					&& Use.TextureRange == FRHITextureSubresourceRange{Aspect, 0, 1, 0, 1};
			}), 1) << Name;
		}
		ASSERT_NE(Pass("Water.NearestDepth"), Front.Graph.Passes.end());
		ASSERT_NE(Pass("Water.Shading"), Front.Graph.Passes.end());
		ASSERT_NE(Pass("Scene.Color"), Front.Graph.Passes.end());
		const auto WaterData = std::ranges::find(Front.Graph.Resources, "Scene.EmptyWaterData", &FRDGResourceCapture::Name);
		ASSERT_NE(WaterData, Front.Graph.Resources.end());
		for (const auto* Name : {"Water.NearestDepth", "Water.Shading"})
		{
			EXPECT_EQ(std::ranges::count_if(Front.Graph.Parameters, [&](const auto& Use) {
				return Use.PassDeclarationIndex == Pass(Name)->DeclarationIndex && Use.ResourceId == WaterData->ResourceId
					&& Use.FieldPath.ends_with(".View.WaterData") && Use.Access == ERHIAccess::GraphicsShaderRead;
			}), 1) << Name;
		}
		EXPECT_LT(Snapshot, Pass("Water.NearestDepth"));
		EXPECT_LT(Pass("Water.NearestDepth"), Pass("Water.Shading"));
		EXPECT_LT(Pass("Water.Shading"), Pass("Scene.Color"));
		const auto ExpectAttachment = [&](const char* PassName, const char* Slot, const char* ResourceName,
			ERHIAccess Access, bool bDiscard) {
			const auto Resource = std::ranges::find(Front.Graph.Resources, ResourceName, &FRDGResourceCapture::Name);
			ASSERT_NE(Resource, Front.Graph.Resources.end()) << ResourceName;
			const auto Declaration = Pass(PassName)->DeclarationIndex;
			const auto Use = std::ranges::find_if(Front.Graph.Parameters, [&](const auto& Entry) {
				return Entry.PassDeclarationIndex == Declaration && Entry.FieldPath.ends_with(Slot);
			});
			ASSERT_NE(Use, Front.Graph.Parameters.end()) << PassName << " " << Slot;
			EXPECT_EQ(Use->ResourceId, Resource->ResourceId) << Slot;
			EXPECT_EQ(Use->Access, Access);
			EXPECT_EQ(Use->bDiscard, bDiscard);
			EXPECT_TRUE(Use->bStore);
		};
		ExpectAttachment("Water.Snapshot", ".RenderTargets.Output[0]", "Water.BackgroundColor", ERHIAccess::ColorAttachmentReadWrite, true);
		ExpectAttachment("Water.Snapshot", ".RenderTargets.Output[1]", "Water.BackgroundDeviceZ", ERHIAccess::ColorAttachmentReadWrite, true);
		ExpectAttachment("Water.NearestDepth", ".RenderTargets.Output[0]", "Water.Coverage", ERHIAccess::ColorAttachmentReadWrite, true);
		ExpectAttachment("Water.NearestDepth", ".RenderTargets.DepthStencil", "Scene.Depth", ERHIAccess::DepthStencilReadWrite, false);
		ExpectAttachment("Water.Shading", ".RenderTargets.Output[0]", "Scene.Color", ERHIAccess::ColorAttachmentReadWrite, false);
		ExpectAttachment("Water.Shading", ".RenderTargets.Output[1]", "Water.NormalRoughness", ERHIAccess::ColorAttachmentReadWrite, true);
		ExpectAttachment("Water.Shading", ".RenderTargets.Output[2]", "Water.SpecularF0", ERHIAccess::ColorAttachmentReadWrite, true);
		ExpectAttachment("Water.Shading", ".RenderTargets.DepthStencil", "Scene.Depth", ERHIAccess::DepthStencilReadWrite, false);
		const std::array ShadingInputs{
			std::pair{"Water.BackgroundColor", "WaterBackgroundColor"},
			std::pair{"Water.BackgroundDeviceZ", "WaterBackgroundDepth"},
			std::pair{"Water.Coverage", "WaterCoverage"}};
		for (const auto& [Name, Binding] : ShadingInputs)
		{
			const auto Texture = std::ranges::find(Front.Graph.Resources, Name, &FRDGResourceCapture::Name);
			ASSERT_NE(Texture, Front.Graph.Resources.end());
			auto Uses = Front.Graph.Parameters | std::views::filter([&](const auto& Use) {
				return Use.PassDeclarationIndex == Pass("Water.Shading")->DeclarationIndex && Use.ResourceId == Texture->ResourceId;
			});
			ASSERT_EQ(std::ranges::distance(Uses), 1) << Name;
			const auto& Use = *Uses.begin();
			EXPECT_EQ(Use.ShaderBindingName, Binding);
			EXPECT_EQ(Use.ShaderBindingType, ERHIBindingType::Texture);
			EXPECT_EQ(Use.Use, ERDGUse::Read);
			EXPECT_EQ(Use.Access, ERHIAccess::GraphicsShaderRead);
			EXPECT_EQ(Use.TextureRange, (FRHITextureSubresourceRange{ERHITextureAspect::Color, 0, 1, 0, 1}));
		}
		const FVariant Mixed{.bOverlay = true, .bFront = true, .bPost = true, .bMixedDepth = true};
		FCapture Flat, GPUDisplaced, CPUDisplaced;
		Render(Mixed, Flat);
		auto Split = Mixed;
		Split.bSplit = true;
		Render(Split, GPUDisplaced, false, Animated.get());
		ASSERT_FALSE(HasFailure());
		FCapture Dynamic;
		Split.bDynamicWater = true;
		Render(Split, Dynamic, false, Animated.get());
		ASSERT_EQ(Dynamic.Pixels, GPUDisplaced.Pixels);
		Render(Mixed, CPUDisplaced, false, Water.get(), DisplacedGrid.get());
		ASSERT_FALSE(HasFailure());
		ASSERT_EQ(GPUDisplaced.Pixels.size(), CPUDisplaced.Pixels.size());
		uint32 Different = 0;
		for (size_t Offset = 0; Offset < GPUDisplaced.Pixels.size(); Offset += 4)
			Different += !std::ranges::equal(std::span(GPUDisplaced.Pixels).subspan(Offset, 4),
				std::span(CPUDisplaced.Pixels).subspan(Offset, 4));
		EXPECT_LT(Different, 86u * 64u / 100u);
		EXPECT_NE(Flat.Pixels, GPUDisplaced.Pixels);
	}
}

TEST_F(FWaterRenderingPathVulkanTests, WaterVolumeMatchesThreeLinearHDRBedProbes)
{
	using namespace Durin;
	using namespace Durin::Tests;
	using P = EMaterialProperty;
	auto& Renderer = Rendering->GetRenderer();

	FMaterialCompilerEnvironment Environment;
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Environment, VulkanShaderTarget));
	Environment.FeatureLevel = FSceneInterface::GetDefaultFeatureLevel();
	Environment.Quality = GetMaterialQualityLevel();
	MIR::FCompilerInput Input{{.StaticProperties = {.ShadingModel = EMaterialShadingModel::Unlit, .bTwoSided = true}}, Environment};
	Input.IR.GetAttribute(P::MP_EmissiveColor).Literal = {1, 1, 1};
	const auto BedProgram = Testing::CompileMaterial(Input);
	ASSERT_TRUE(BedProgram);
	auto Bed = FMaterialRenderProxy::Create();
	Durin::Testing::QueueTestShaderMap(*Bed, BedProgram, Input.StaticProperties);

	Input.StaticProperties.ShadingModel = EMaterialShadingModel::SingleLayerWater;
	Input.StaticProperties.RefractionMethod = EMaterialRefractionMethod::IndexOfRefractionFromF0;
	Input.IR.GetAttribute(P::MP_EmissiveColor).Literal = {};
	Input.IR.GetAttribute(P::MP_Specular).Literal = {.25f};
	Input.IR.GetAttribute(P::MP_Roughness).Literal = {.1f};
	Input.IR.GetAttribute(P::MP_Opacity).Literal = {};
	Input.IR.GetCustomOutput(SingleLayerWater::Absorption).Literal = {1.f, 1.f, 1.f};
	auto Water = FMaterialRenderProxy::Create();
	const auto PublishWater = [&] {
		const auto Program = Testing::CompileMaterial(Input);
		ASSERT_TRUE(Program);
		Durin::Testing::QueueTestShaderMap(*Water, Program, Input.StaticProperties);
	};
	PublishWater();
	ASSERT_FALSE(HasFailure());

	auto Grid = MakeWaterPathGrid();
	const std::shared_ptr<void> Release(nullptr, [&](void*) {
		EnqueueRenderCommand("ReleaseWaterVolumeFixture", [&](FRHICommandListImmediate&) { Grid->ReleaseResources(); });
		FlushRenderingCommands();
	});
	EnqueueRenderCommand("InitializeWaterVolumeFixture", [&](FRHICommandListImmediate& Commands) {
		ASSERT_TRUE(Grid->InitResources(Commands));
	});
	FlushRenderingCommands();
	ASSERT_FALSE(HasFailure());
	auto Foreground = FMaterialRenderProxy::Create();
	FSceneTestOwner Scene;
	const auto Add = [&](uint32 Id, double CenterX, double Height, double Width, double Length,
		FMaterialRenderProxy* Proxy, double CenterY = 0.0) {
		FMatrix Transform(1.0);
		Transform[0][0] = Width / 1.6;
		Transform[1][1] = Length / 1.4;
		Transform[3] = FVector4(CenterX, CenterY, Height - .5, 1.0);
		FSceneInterfaceTestAccess::AddPrimitiveProxy(*Scene, FPrimitiveComponentId(Id),
			std::make_unique<FStaticMeshSceneProxy>(Grid.get(), std::vector{Proxy}), Transform);
	};
	Add(710, -1.0, -.25, 1.0, 6.0, Bed.get());
	Add(711, 0.0, -1.0, 1.0, 6.0, Bed.get());
	Add(712, 1.0, -2.0, 1.0, 6.0, Bed.get());
	Add(713, 0.0, 0.0, 6.0, 6.0, Water.get());
	Add(714, 0.0, -.1, 1.0, 1.0, Water.get());
	FSceneViewInitOptions View;
	View.UnconstrainedViewRect.Width = 320; View.UnconstrainedViewRect.Height = 240;
	View.ViewLocation = {0, 0, 3};
	View.ViewMatrix = FMatrix(0.0);
	View.ViewMatrix[2][0] = -1.0;
	View.ViewMatrix[1][1] = 1.0;
	View.ViewMatrix[0][2] = 1.0;
	View.ViewMatrix[3] = FVector4(3, 0, 0, 1);
	View.Settings.Mode.RenderMode = ERenderMode::Lit;
	View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
	View.Settings.Mode.bEnableSpecularAA = false;
	View.Settings.AmbientOcclusion.bEnabled = false;
	View.Settings.PostProcess.bEnableFXAA = false;
	constexpr double Aspect = 320.0 / 240.0;
	const double VerticalFov = 2.0 * std::atan(std::tan(Math::DegreesToRadians(30.0)) / Aspect)
		* (180.0 / std::numbers::pi);
	const auto CaptureHDR = [&](FByteBuffer& HDR) {
		const auto Target = FRHITextureCreateDesc::Create2D("WaterVolumeHDR", View.UnconstrainedViewRect.Width, View.UnconstrainedViewRect.Height, EPixelFormat::SRGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy);
		auto Reads = std::make_shared<Durin::Tests::FPassCapture>();
		Reads->PreDisplay = [&HDR](auto& Graph, const auto& Inputs) {
			return AddPreDisplayReadbackPass(Graph, Inputs, &HDR);
		};
		const auto Result = RenderPreparedGeometryView(Renderer, *Scene, View, Target, {}, {}, {}, nullptr, Reads);
		ASSERT_EQ(Result, ERenderViewResult::Success);
		ASSERT_EQ(HDR.size(), View.UnconstrainedViewRect.Width * View.UnconstrainedViewRect.Height * 8u);
	};
	const auto ReadChannel = [&](const FByteBuffer& HDR, uint32 X, uint32 Y, uint32 Channel) -> float {
		uint16 Half = 0;
		std::memcpy(&Half, HDR.data() + (Y * View.UnconstrainedViewRect.Width + X) * 8 + Channel * 2, sizeof(Half));
		return glm::unpackHalf2x16(Half).x;
	};
	const auto CheckColor = [&](const FByteBuffer& HDR, uint32 X, uint32 Y, FVector3f Expected) {
		for (uint32 Channel = 0; Channel < 3; ++Channel)
			EXPECT_NEAR(ReadChannel(HDR, X, Y, Channel), Expected[Channel], std::max(.002f, std::abs(Expected[Channel]) * .01f))
				<< "pixel " << X << ", " << Y << ", channel " << Channel;
	};
	{
		ASSERT_TRUE(SceneViewProjection::BuildPerspectiveProjection(VerticalFov, Aspect, .1, 100.0, View.ProjectionMatrix));
		FByteBuffer HDR;
		CaptureHDR(HDR);
		ASSERT_FALSE(HasFailure());
		for (const auto& [Y, DepthMeters] : std::array{std::pair{195u, .25f}, std::pair{120u, 1.0f}, std::pair{45u, 2.0f}})
		{
			const float Transmission = std::exp(-DepthMeters);
			const float Expected = Transmission * Transmission;
			CheckColor(HDR, 160, Y, FVector3f(Expected));
		}
	}

	// Keep the same bed geometry and vary one material input at a time.
	Input.StaticProperties.RefractionMethod = EMaterialRefractionMethod::None;
	Input.IR.GetCustomOutput(SingleLayerWater::Absorption).Literal = {};
	PublishWater();
	FByteBuffer HDR;
	CaptureHDR(HDR);
	ASSERT_FALSE(HasFailure());
	CheckColor(HDR, 160, 195, FVector3f(1.0f));
	Input.IR.GetCustomOutput(SingleLayerWater::Absorption).Literal = {1.f, .5f, 0.0f};
	View.ClearColor = {.2f, .4f, .6f, 1.0f};
	PublishWater();
	CaptureHDR(HDR);
	ASSERT_FALSE(HasFailure());
	CheckColor(HDR, 160, 195, {std::exp(-.5f), std::exp(-.25f), 1.0f});
	CheckColor(HDR, 160, 5, {0.0f, 0.0f, .6f});
	Input.IR.GetAttribute(P::MP_Opacity).Literal = {1.0f};
	PublishWater();
	CaptureHDR(HDR);
	ASSERT_FALSE(HasFailure());
	CheckColor(HDR, 160, 195, FVector3f(0.0f));
	Input.IR.GetAttribute(P::MP_Opacity).Literal = {};
	Input.IR.GetCustomOutput(SingleLayerWater::Absorption).Literal = {};
	Input.IR.GetCustomOutput(SingleLayerWater::ColorScale).Literal = {.5f, .5f, .5f};
	PublishWater();
	CaptureHDR(HDR);
	ASSERT_FALSE(HasFailure());
	CheckColor(HDR, 160, 195, FVector3f(.75f));
	Input.IR.GetCustomOutput(SingleLayerWater::ColorScale).Literal = {1.0f, 1.0f, 1.0f};
	Input.IR.GetCustomOutput(SingleLayerWater::Absorption).Literal = {1.f, 1.f, 1.f};
	Add(715, 0.0, -.00005, .12, 1.0, Bed.get());
	PublishWater();
	CaptureHDR(HDR);
	ASSERT_FALSE(HasFailure());
	CheckColor(HDR, 160, 120, FVector3f(1.0f));
	FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Scene, FPrimitiveComponentId(715));

	Input.StaticProperties.RefractionMethod = EMaterialRefractionMethod::IndexOfRefractionFromF0;
	Input.IR.GetAttribute(P::MP_Normal).Literal = {0, .5f, .8660254f};
	Input.IR.GetCustomOutput(SingleLayerWater::Absorption).Literal = {};
	// Expected native-resolution distortion for the half-strength normal at IOR 1.329431.
	constexpr float Offset = 26.8772f;
	MIR::FCompilerInput ForegroundInput{{.StaticProperties = {.ShadingModel = EMaterialShadingModel::Unlit, .bTwoSided = true}}, Environment};
	ForegroundInput.IR.GetAttribute(P::MP_EmissiveColor).Literal = {0, 1, 0};
	const auto ForegroundProgram = Testing::CompileMaterial(ForegroundInput);
	ASSERT_TRUE(ForegroundProgram);
	Durin::Testing::QueueTestShaderMap(*Foreground, ForegroundProgram, ForegroundInput.StaticProperties);
	const double PostY = double(Offset) * (2.0 / 320.0) * 2.8 / std::sqrt(3.0);
	Add(716, 0.0, .2, .16, .15, Foreground.get(), PostY);
	PublishWater();
	CaptureHDR(HDR);
	ASSERT_FALSE(HasFailure());
	CheckColor(HDR, 160, 120, FVector3f(1.0f));
	CheckColor(HDR, static_cast<uint32>(std::round(160.0f + Offset)), 120, {0.0f, 1.0f, 0.0f});
	CheckColor(HDR, 319u, 120, FVector3f(1.0f));
	FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Scene, FPrimitiveComponentId(716));

	// The right-hand tap sees a green 0.25 m bed; the left sees the white 1 m bed.
	// The same bilinear weights must select both radiance and optical thickness.
	const double PixelAtBed = 2.0 * 3.25 / (320.0 * std::sqrt(3.0));
	Add(717, 0.0, -.25, .16, .9 * PixelAtBed, Foreground.get(), 27.5 * PixelAtBed);
	CaptureHDR(HDR);
	constexpr float GreenWeight = Offset - 26.0f;
	CheckColor(HDR, 160, 120, {1.0f - GreenWeight, 1.0f, 1.0f - GreenWeight});
	FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Scene, FPrimitiveComponentId(717));

	// Track an actual underwater landmark in the shaded HDR image with the camera locked.
	Add(718, 0.0, -.999, 1.0, .18, Foreground.get());
	for (uint32 Scale : {1u, 2u})
	{
		View.UnconstrainedViewRect.Width = 320 * Scale;
		View.UnconstrainedViewRect.Height = 240 * Scale;
		std::array<float, 2> StripeCenter{};
		for (uint32 Enabled : {0u, 1u})
		{
			Input.StaticProperties.RefractionMethod = Enabled ? EMaterialRefractionMethod::IndexOfRefractionFromF0
				: EMaterialRefractionMethod::None;
			PublishWater();
			CaptureHDR(HDR);
			ASSERT_FALSE(HasFailure());
			uint32 Count = 0;
			for (uint32 X = 0; X < View.UnconstrainedViewRect.Width; ++X)
			{
				const auto Y = View.UnconstrainedViewRect.Height / 2;
				if (ReadChannel(HDR, X, Y, 1) - ReadChannel(HDR, X, Y, 0) > .5f)
				{
					StripeCenter[Enabled] += float(X) + .5f;
					++Count;
				}
			}
			ASSERT_GT(Count, 0u);
			StripeCenter[Enabled] /= float(Count);
		}
		EXPECT_NEAR((StripeCenter[0] - StripeCenter[1]) / float(Scale * Scale), Offset, 1.0f);
	}
	View.UnconstrainedViewRect.Width = 320;
	View.UnconstrainedViewRect.Height = 240;
	FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Scene, FPrimitiveComponentId(718));

	Input.StaticProperties.RefractionMethod = EMaterialRefractionMethod::None;
	Input.IR.GetAttribute(P::MP_Normal).Literal = {0, 0, 1};
	Input.IR.GetAttribute(P::MP_Specular).Literal = {};
	Input.IR.GetCustomOutput(SingleLayerWater::Absorption).Literal = {.5f, .5f, .5f};
	Input.IR.GetCustomOutput(SingleLayerWater::Scattering).Literal = {.5f, .5f, .5f};
	FDirectionalLightSceneData Sun;
	Sun.Direction = {std::sqrt(.75), 0.0, -.5};
	Sun.Intensity = 1.0f;
	Sun.bCastShadows = false;
	Sun.ForwardShadingPriority = 1;
	ASSERT_NE(PublishLightForTest<FDirectionalLightSceneProxy>(*Scene, FLightComponentId(717), Sun), nullptr);
	// A brighter secondary sun must not affect the single-layer water scattering or highlight.
	auto Secondary = Sun;
	Secondary.ForwardShadingPriority = 0;
	Secondary.Intensity = 8.0f;
	ASSERT_NE(PublishLightForTest<FDirectionalLightSceneProxy>(*Scene, FLightComponentId(719), Secondary), nullptr);
	for (const auto& [Phase, Expected] : std::array{std::pair{-.5f, .095317f}, std::pair{0.0f, .079577f}, std::pair{.5f, .021784f}})
	{
		Input.IR.GetCustomOutput(SingleLayerWater::PhaseG).Literal = {Phase};
		PublishWater();
		CaptureHDR(HDR);
		ASSERT_FALSE(HasFailure());
		CheckColor(HDR, 160, 120, FVector3f(.135335f + .316060f * Expected));
	}
	Input.IR.GetCustomOutput(SingleLayerWater::Absorption).Literal = {};
	Input.IR.GetCustomOutput(SingleLayerWater::Scattering).Literal = {1.f, 1.f, 1.f};
	Input.IR.GetCustomOutput(SingleLayerWater::PhaseG).Literal = {};
	PublishWater();
	CaptureHDR(HDR);
	ASSERT_FALSE(HasFailure());
	CheckColor(HDR, 160, 120, FVector3f(.135335f + .632121f * .079577f));

	// Transparent water retains the dielectric highlight without adding diffuse base color.
	Input.IR.GetCustomOutput(SingleLayerWater::Scattering).Literal = {};
	Input.IR.GetCustomOutput(SingleLayerWater::Absorption).Literal = {100.f, 100.f, 100.f};
	Input.IR.GetAttribute(P::MP_Specular).Literal = {.5f};
	Input.IR.GetAttribute(P::MP_Roughness).Literal = {.5f};
	Input.IR.GetAttribute(P::MP_BaseColor).Literal = {};
	PublishWater();
	CaptureHDR(HDR);
	ASSERT_FALSE(HasFailure());
	const float Highlight = ReadChannel(HDR, 160, 120, 0);
	EXPECT_GT(Highlight, 0.0f);
	Input.IR.GetAttribute(P::MP_BaseColor).Literal = {1, 0, 0};
	PublishWater();
	CaptureHDR(HDR);
	ASSERT_FALSE(HasFailure());
	for (uint32 Channel = 0; Channel < 3; ++Channel)
		EXPECT_FLOAT_EQ(ReadChannel(HDR, 160, 120, Channel), Highlight);
	Input.IR.GetAttribute(P::MP_Opacity).Literal = {1};
	PublishWater();
	CaptureHDR(HDR);
	ASSERT_FALSE(HasFailure());
	EXPECT_GT(ReadChannel(HDR, 160, 120, 0), Highlight + .1f);
	EXPECT_FLOAT_EQ(ReadChannel(HDR, 160, 120, 1), Highlight);

	Input.IR.GetAttribute(P::MP_Opacity).Literal = {};
	Input.IR.GetAttribute(P::MP_BaseColor).Literal = {};
	Input.IR.GetAttribute(P::MP_Specular).Literal = {};
	Input.IR.GetCustomOutput(SingleLayerWater::Scattering).Literal = {20.f, 20.f, 20.f};
	Input.IR.GetCustomOutput(SingleLayerWater::Absorption).Literal = {};
	for (float Phase : {-1.f, -.97f, .97f, 1.f})
	{
		Input.IR.GetCustomOutput(SingleLayerWater::PhaseG).Literal = {Phase};
		PublishWater();
		CaptureHDR(HDR);
		ASSERT_FALSE(HasFailure());
		const float Scattered = ReadChannel(HDR, 160, 120, 0);
		EXPECT_GT(Scattered, 0.0f) << Phase;
		EXPECT_TRUE(std::isfinite(Scattered)) << Phase;
	}
}

TEST_F(FWaterRenderingPathVulkanTests, WaterSkyReflectionCompositesOnlyTheNearestCoveredSurface)
{
	using namespace Durin;
	using namespace Durin::Tests;
	using P = EMaterialProperty;
	auto& Renderer = Rendering->GetRenderer();
	TStrongObjectPtr<DTextureCube> Cube(NewObject<DTextureCube>());
	auto CubeData = std::make_unique<FTextureCubePlatformData>();
	CubeData->PixelFormat = EPixelFormat::RGBA32_FLOAT;
	for (uint32 Side = 0; Side < CubeData->Faces.size(); ++Side)
	{
		auto& Face = CubeData->Faces[Side];
		Face.PixelFormat = CubeData->PixelFormat;
		const std::array<float, 4> Color{.25f + .1f * Side, .5f, .75f, 1.f};
		FByteBuffer Bytes(sizeof(Color));
		std::memcpy(Bytes.data(), Color.data(), sizeof(Color));
		Face.Mips.push_back({FSharedByteBuffer::Take(std::move(Bytes)), 1, 1, sizeof(Color)});
	}
	Cube->SetPlatformData(std::move(CubeData));
	Cube->UpdateResource();
	FlushRenderingCommands();
	const std::shared_ptr<void> ReleaseCube(nullptr, [&](void*) {
		auto* Texture = Cube.Get();
		Cube.Reset();
		MarkAsGarbage(Texture);
		CollectGarbage(EObjectFlags::Standalone);
		FlushRenderingCommands();
	});
	auto Sky = std::make_shared<FSkyLightSceneProxy>();
	Sky->PersistentId = FGuid::NewGuid();
	Sky->SelectionKey = "WaterReflectionSky";
	Sky->InstanceId = 1;
	Sky->SourceEpoch = 1;
	Sky->RequestSerial = 1;
	Sky->bEligible = true;
	Sky->bAutomaticRefresh = false;
	Sky->Texture = Cube->GetTextureReferenceRHI();
	Sky->UpdateStatus = std::make_shared<FSkyLightUpdateStatus>();
	ASSERT_TRUE(Sky->Texture);
	FMaterialCompilerEnvironment Environment;
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Environment, VulkanShaderTarget));
	Environment.FeatureLevel = FSceneInterface::GetDefaultFeatureLevel();
	Environment.Quality = GetMaterialQualityLevel();
	auto Water = FMaterialRenderProxy::Create();
	const auto PublishWater = [&](float Roughness, bool bMasked = false) {
		MIR::FCompilerInput Input{{.StaticProperties = {
			.BlendMode = bMasked ? EMaterialBlendMode::Masked : EMaterialBlendMode::Opaque,
			.ShadingModel = EMaterialShadingModel::SingleLayerWater, .bTwoSided = true}}, Environment};
		Input.IR.GetAttribute(P::MP_Roughness).Literal = {Roughness};
		Input.IR.GetAttribute(P::MP_Specular).Literal = {.25f};
		if (bMasked) Input.IR.GetAttribute(P::MP_OpacityMask).Literal = {};
		const auto Program = Testing::CompileMaterial(Input);
		ASSERT_TRUE(Program);
		Durin::Testing::QueueTestShaderMap(*Water, Program, Input.StaticProperties);
	};
	PublishWater(.1f);
	ASSERT_FALSE(HasFailure());
	auto Grid = MakeWaterPathGrid();
	const std::shared_ptr<void> Release(nullptr, [&](void*) {
		EnqueueRenderCommand("ReleaseWaterReflectionFixture", [&](FRHICommandListImmediate&) { Grid->ReleaseResources(); });
		FlushRenderingCommands();
	});
	EnqueueRenderCommand("InitializeWaterReflectionFixture", [&](FRHICommandListImmediate& Commands) {
		ASSERT_TRUE(Grid->InitResources(Commands));
	});
	FlushRenderingCommands();
	ASSERT_FALSE(HasFailure());
	auto ForegroundMaterial = FMaterialRenderProxy::Create();
	FSceneTestOwner Scene;
	FSceneInterfaceTestAccess::AddSkyLightProxy(*Scene, Sky);
	const auto Surface = [&](uint32 Id, double Height) {
		FMatrix Transform(1.0);
		Transform[0][0] = Transform[1][1] = 3.0;
		Transform[3][2] = Height - .5;
		FSceneInterfaceTestAccess::AddPrimitiveProxy(*Scene, FPrimitiveComponentId(Id),
			std::make_unique<FStaticMeshSceneProxy>(Grid.get(), std::vector{Water.get()}), Transform);
	};
	Surface(720, 0.0);
	FSceneViewInitOptions View;
	View.UnconstrainedViewRect.Width = 96; View.UnconstrainedViewRect.Height = 96;
	View.Settings.Mode.RenderMode = ERenderMode::Lit;
	View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
	View.Settings.Mode.bEnableSpecularAA = false;
	View.Settings.AmbientOcclusion.bEnabled = false;
	View.ClearColor = {.05f, .05f, .05f, .7f};
	ASSERT_TRUE(SceneViewProjection::BuildPerspectiveProjection(60.0, 1.0, .1, 100.0,
		View.ProjectionMatrix));
	const auto Aim = [&](FVector3 Position) {
		const FVector3 Forward = Math::Normalize(-Position);
		const FVector3 Right = Math::Normalize(Math::Cross(FVector3(1, 0, 0), Forward));
		const FVector3 Up = Math::Cross(Forward, Right);
		View.ViewLocation = Position;
		for (uint32 Axis = 0; Axis < 3; ++Axis)
			View.ViewMatrix[Axis] = FVector4(Forward[Axis], Right[Axis], Up[Axis], 0.0);
		View.ViewMatrix[3] = FVector4(-Math::Dot(Forward, Position), -Math::Dot(Right, Position), -Math::Dot(Up, Position), 1.0);
	};
	Aim({0, 0, 3});
	const auto Target = FRHITextureCreateDesc::Create2D("WaterReflectionHDR", 96, 96, EPixelFormat::SRGBA8_UNORM)
		.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy);
	struct FCapture { FByteBuffer HDR; FRDGCapture Graph; };
	const auto Capture = [&](bool bDisable, FCapture& Out, bool bCaptureGraph = false) {
		auto Reads = std::make_shared<Durin::Tests::FPassCapture>();
		Reads->PreDisplay = [&Out](auto& Graph, const auto& Inputs) {
			return AddPreDisplayReadbackPass(Graph, Inputs, &Out.HDR);
		};
		ASSERT_EQ(RenderPreparedGeometryView(Renderer, *Scene, View, Target, {}, {}, {.bEnableWaterReflections = !bDisable},
			bCaptureGraph ? &Out.Graph : nullptr, Reads), ERenderViewResult::Success);
		ASSERT_EQ(Out.HDR.size(), 96u * 96u * 8u);
	};
	const auto ReflectionPasses = [](const FCapture& Capture) {
		return std::ranges::count(Capture.Graph.Passes, "Water.SkyReflection", &FRDGPassCapture::Name);
	};
	FCapture Normal;
	const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
	do
	{
		Capture(false, Normal, true);
		ASSERT_FALSE(HasFailure());
		if (ReflectionPasses(Normal) != 0) break;
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	} while (std::chrono::steady_clock::now() < Deadline);
	ASSERT_EQ(ReflectionPasses(Normal), 1);
	const auto Reflection = std::ranges::find(Normal.Graph.Passes, "Water.SkyReflection", &FRDGPassCapture::Name);
	const auto SceneColor = std::ranges::find(Normal.Graph.Resources, "Scene.Color", &FRDGResourceCapture::Name);
	ASSERT_NE(SceneColor, Normal.Graph.Resources.end());
	EXPECT_EQ(std::ranges::count_if(Normal.Graph.Parameters, [&](const auto& Use) {
		return Use.PassDeclarationIndex == Reflection->DeclarationIndex && Use.ResourceId == SceneColor->ResourceId
			&& Use.FieldPath.ends_with(".RenderTargets.Output[0]") && Use.Access == ERHIAccess::ColorAttachmentReadWrite
			&& Use.Use == ERDGUse::ReadWrite && !Use.bDiscard && Use.bStore;
	}), 1);
	const auto ExpectEnvironmentRead = [&](std::string_view PassName, std::string_view ResourceName) {
		const auto& Graph = Normal.Graph;
		const auto Pass = std::ranges::find(Graph.Passes, PassName, &FRDGPassCapture::Name);
		const auto Resource = std::ranges::find(Graph.Resources, ResourceName, &FRDGResourceCapture::Name);
		ASSERT_NE(Pass, Graph.Passes.end()) << PassName;
		ASSERT_NE(Resource, Graph.Resources.end()) << ResourceName;
		const FRHITextureSubresourceRange FullRange{ERHITextureAspect::Color, 0, Resource->TextureMips, 0, Resource->TextureArraySize};
		EXPECT_EQ(std::ranges::count_if(Graph.Parameters, [&](const FRDGParameterCapture& Parameter) {
			return Parameter.bPresent && Parameter.PassDeclarationIndex == Pass->DeclarationIndex
				&& Parameter.ResourceId == Resource->ResourceId && Parameter.Access == ERHIAccess::GraphicsShaderRead
				&& (Resource->Kind == ERDGResourceKind::Buffer
					? Parameter.Kind == ERDGParameterMemberKind::BufferSRV && Parameter.BufferSize == Resource->BufferSize
					: Parameter.TextureRange == FullRange);
		}), 1) << PassName << " / " << ResourceName;
	};
	ExpectEnvironmentRead("Water.Shading", "Scene.Environment.SkyIrradianceSH");
	ExpectEnvironmentRead("Water.Shading", "Scene.Environment.BrdfLut");
	ExpectEnvironmentRead("Water.SkyReflection", "Scene.Environment.Prefiltered");
	ExpectEnvironmentRead("Water.SkyReflection", "Scene.Environment.BrdfLut");
	FCapture Disabled, Rear, Rough, Grazing, Masked, MaskedDisabled;
	const auto Perspective = View.ProjectionMatrix;
	{
		View.ProjectionMatrix = FMatrix(0.0);
		View.ProjectionMatrix[1][0] = .5;
		View.ProjectionMatrix[2][1] = -.5;
		View.ProjectionMatrix[0][2] = -.01;
		View.ProjectionMatrix[3][2] = 1.0;
		View.ProjectionMatrix[3][3] = 1.0;
		Aim({0, 0, 3});
		FCapture Ortho, OrthoDisabled;
		Capture(false, Ortho);
		Capture(true, OrthoDisabled);
		ASSERT_FALSE(HasFatalFailure());
		const auto Pixel = [](const FCapture& Frame, size_t X) {
			return std::span(Frame.HDR).subspan((48 * 96 + X) * 8, 6);
		};
		EXPECT_FALSE(std::ranges::equal(Pixel(Ortho, 48), Pixel(OrthoDisabled, 48)));
		EXPECT_TRUE(std::ranges::equal(Pixel(Ortho, 48), Pixel(Ortho, 80)));
	}
	View.ProjectionMatrix = Perspective;
	Aim({0, 0, 3});
	Capture(true, Disabled, true);
	EXPECT_EQ(std::ranges::count(Disabled.Graph.Passes, "Water.Shading", &FRDGPassCapture::Name), 1);
	EXPECT_NE(Disabled.HDR, Normal.HDR);
	Surface(721, -.1);
	Capture(false, Rear);
	PublishWater(.7f);
	Capture(false, Rough);
	PublishWater(.1f);
	Aim({0, 3.7, .6});
	Capture(false, Grazing);
	PublishWater(.1f, true);
	Capture(false, Masked);
	Capture(true, MaskedDisabled);
	PublishWater(.1f);
	Aim({0, 0, 3});
	MIR::FCompilerInput ForegroundInput{{.StaticProperties = {
		.ShadingModel = EMaterialShadingModel::Unlit, .bTwoSided = true}}, Environment};
	ForegroundInput.IR.GetAttribute(P::MP_EmissiveColor).Literal = {.3f, .2f, .1f};
	const auto ForegroundProgram = Testing::CompileMaterial(ForegroundInput);
	ASSERT_TRUE(ForegroundProgram);
	Durin::Testing::QueueTestShaderMap(*ForegroundMaterial, ForegroundProgram, ForegroundInput.StaticProperties);
	FMatrix ForegroundTransform(1.0);
	ForegroundTransform[3][2] = .2;
	FSceneInterfaceTestAccess::AddPrimitiveProxy(*Scene, FPrimitiveComponentId(722),
		std::make_unique<FStaticMeshSceneProxy>(Grid.get(), std::vector{ForegroundMaterial.get()}), ForegroundTransform);
	FCapture Foreground, ForegroundDisabled;
	Capture(false, Foreground);
	Capture(true, ForegroundDisabled);
	ASSERT_FALSE(HasFailure());
	EXPECT_EQ(ReflectionPasses(Disabled), 0);
	EXPECT_EQ(Rear.HDR, Normal.HDR);
	EXPECT_EQ(Masked.HDR, MaskedDisabled.HDR);
	const auto Center = [](const FCapture& Capture, uint32 Channel) {
		uint16 Half = 0;
		std::memcpy(&Half, Capture.HDR.data() + (48 * 96 + 48) * 8 + Channel * 2, sizeof(Half));
		return glm::unpackHalf2x16(Half).x;
	};
	EXPECT_GT(Center(Normal, 0), Center(Disabled, 0));
	EXPECT_NE(Center(Normal, 0), Center(Rough, 0));
	EXPECT_NE(Center(Normal, 0), Center(Grazing, 0));
	EXPECT_EQ(Center(Normal, 3), Center(Disabled, 3));
	for (uint32 Channel = 0; Channel < 4; ++Channel)
		EXPECT_EQ(Center(Foreground, Channel), Center(ForegroundDisabled, Channel));
	EXPECT_NE(Foreground.HDR, ForegroundDisabled.HDR);
}
