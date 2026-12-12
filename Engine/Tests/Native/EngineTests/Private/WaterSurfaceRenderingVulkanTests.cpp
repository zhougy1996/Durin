#include "PreDisplayReadbackTestSupport.h"
#include "TextureCopyReadbackTestSupport.h"
#include "Materials/MaterialExpressionSingleLayerWaterOutput.h"
#include "MaterialRenderProxyUpdateTestSupport.h"
#include "WaterRenderingTestSupport.h"
#include "CoreMinimal.h"
#include "Materials/MaterialExpression.h"
#include "CoreGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "DynamicRHI.h"
#include "Materials/MaterialExpressionBuild.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/MaterialShaderMap.h"
#include "Modules/ModuleManager.h"
#include "Modules/ModuleTestSupport.h"
#include "Rendering/StaticMeshSceneProxy.h"
#include "StaticMesh/StaticMeshResources.h"
#include "Texture/TextureCube.h"
#include "RendererModule.h"
#include "RenderResourcePreparation.h"
#include "Renderers/MeshPipelineDescription.h"
#include "Renderers/SceneRendererProfiling.h"
#include "RDG/RDGDiagnostics.h"
#include "SceneViewProjection.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "LightSceneTestSupport.h"
#include "VulkanEngineTestSupport.h"
#include "NativeDObjectTestSupport.h"
#include "EngineTestSupport.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Shader/IShaderBuildModule.h"
#include "Shader/ShaderData.h"
#include <gtest/gtest.h>
#include <glm/gtc/packing.hpp>

using namespace Durin::Tests::Water;

namespace
{
	// Stage 0 water fixture: the UV stream retains the undisplaced XY position.
	// Keep the proof independent of plugin code and renderer extensions.
#if DURIN_WITH_EDITOR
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
#endif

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


#if DURIN_WITH_EDITOR
TEST(FWaterRenderingPathVulkanTests, FiniteGerstnerGridMatchesCPUAndRemainsSelectable)
{
	using namespace Durin;
	using namespace Durin::Tests;
	InitializeDObjectSystem();
	FModuleManager::Get().LoadModule("RenderCore");
	RHIInit(GetVulkanEngineTestInitializationContext());
	ASSERT_NE(GDynamicRHI, nullptr);
	InitRenderingThread();
	FRendererModule Renderer;
	FModuleTestHarness Lifecycle("WaterRenderingPath");
	Lifecycle.Start(Renderer);
	FGeometryRendererCleanup Cleanup(Lifecycle);
	{
		auto AnimatedInput = MakeWaterPathInput(true), ReferenceInput = MakeWaterPathInput(false);
		ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(AnimatedInput.Environment));
		AnimatedInput.Environment.FeatureLevel = FSceneInterface::GetDefaultFeatureLevel();
		AnimatedInput.Environment.Quality = GetMaterialQualityLevel();
		ReferenceInput.Environment = AnimatedInput.Environment;
		const auto AnimatedResult = MIR::Compile(AnimatedInput);
		const auto ReferenceResult = MIR::Compile(ReferenceInput);
		ASSERT_TRUE(AnimatedResult) << FormatMaterialProgramDiagnostics(AnimatedResult.Diagnostics);
		ASSERT_TRUE(ReferenceResult) << FormatMaterialProgramDiagnostics(ReferenceResult.Diagnostics);
		const auto Animated = AnimatedResult.ShaderMap;
		const auto Reference = ReferenceResult.ShaderMap;
		const auto AnimatedProperties = AnimatedInput.StaticProperties, ReferenceProperties = ReferenceInput.StaticProperties;
		ASSERT_TRUE(ValidateMaterialShaderMap(*Animated));
		ASSERT_TRUE(ValidateMaterialShaderMap(*Reference));
		auto AnimatedProxy = MakeRefCount<FMaterialRenderProxy>(), ReferenceProxy = MakeRefCount<FMaterialRenderProxy>();
		Durin::Testing::QueueMaterialTestState(*AnimatedProxy, {.StaticProperties = AnimatedProperties, .ShaderMap = Animated});
		Durin::Testing::QueueMaterialTestState(*ReferenceProxy, {.StaticProperties = ReferenceProperties, .ShaderMap = Reference});
		const std::array<double, 3> Times{0., .7, 0.};
		auto Grid = MakeWaterPathGrid();
		std::array<std::unique_ptr<FStaticMeshRenderData>, 3> CPUGrids;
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
			std::make_unique<FStaticMeshSceneProxy>(Grid.get(), std::vector{AnimatedProxy}), FMatrix(1));
		FDirectionalLightSceneData Light; Light.Intensity = 3.f;
		ASSERT_NE(PublishLightForTest<FDirectionalLightSceneProxy>(*Water, FLightComponentId(740), Light), nullptr);
		std::array<FByteBuffer, 3> Pixels;
		for (size_t I = 0; I < Times.size(); ++I)
		{
			FSceneTestOwner CPU;
			FSceneInterfaceTestAccess::AddPrimitiveProxy(*CPU, FPrimitiveComponentId(741),
				std::make_unique<FStaticMeshSceneProxy>(CPUGrids[I].get(), std::vector{ReferenceProxy}), FMatrix(1));
			ASSERT_NE(PublishLightForTest<FDirectionalLightSceneProxy>(*CPU, FLightComponentId(741), Light), nullptr);
			FSceneViewInitOptions View;
			View.UnconstrainedViewRect.Width = 192; View.UnconstrainedViewRect.Height = 108;
			View.MaterialTimeSeconds = Times[I];
			View.Settings.Mode.RenderMode = ERenderMode::Lit;
			View.Settings.Mode.VisibilityMode = EViewVisibilityMode::Normal;
			FByteBuffer Expected;
			const auto Target = FRHITextureCreateDesc::Create2D("WaterPath", 192, 108, EPixelFormat::SRGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy);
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
#if DURIN_WITH_EDITOR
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
#endif
		}
		EXPECT_NE(Pixels[0], Pixels[1]);
		EXPECT_EQ(Pixels[0], Pixels[2]);
		Water.Reset();
		FlushRenderingCommands();
	}
}

TEST(FWaterRenderingPathVulkanTests, SingleLayerWaterSnapshotsAndKeepsNearestDepth)
{
	using namespace Durin;
	using namespace Durin::Tests;
	using P = EMaterialProperty;
	EXPECT_FALSE(FModuleManager::Get().IsModuleLoaded("Water"));
	InitializeDObjectSystem();
	FModuleManager::Get().LoadModule("RenderCore");
	RHIInit(GetVulkanEngineTestInitializationContext());
	ASSERT_NE(GDynamicRHI, nullptr);
	InitRenderingThread();
	FRendererModule Renderer;
	FModuleTestHarness Lifecycle("SingleLayerWater");
	Lifecycle.Start(Renderer);
	FGeometryRendererCleanup Cleanup(Lifecycle);

	FMaterialCompilerEnvironment Environment;
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Environment, VulkanShaderTarget));
	Environment.FeatureLevel = FSceneInterface::GetDefaultFeatureLevel();
	Environment.Quality = GetMaterialQualityLevel();
	const auto Material = [&](FMaterialStaticProperties Properties, FMaterialProgramLiteral Emissive, bool bMaskHole = false) {
		MIR::FCompilerInput Input{.StaticProperties = Properties, .Environment = Environment};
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
		const auto Compiled = MIR::Compile(Input);
		EXPECT_TRUE(Compiled) << FormatMaterialProgramDiagnostics(Compiled.Diagnostics);
		auto Proxy = MakeRefCount<FMaterialRenderProxy>();
		if (Compiled) Durin::Testing::QueueMaterialTestState(*Proxy, {
			.StaticProperties = Properties, .ShaderMap = Compiled.ShaderMap});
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
	const auto AnimatedProgram = MIR::Compile(AnimatedInput);
	ASSERT_TRUE(AnimatedProgram) << FormatMaterialProgramDiagnostics(AnimatedProgram.Diagnostics);
	auto Animated = MakeRefCount<FMaterialRenderProxy>();
	Durin::Testing::QueueMaterialTestState(*Animated, {.StaticProperties = AnimatedInput.StaticProperties,
		.ShaderMap = AnimatedProgram.ShaderMap});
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
		bool bSecondOverlay = false;
		bool bForward = false;
		std::optional<uint64> RejectOverlay;
	};
	const auto Render = [&](bool bReversed, FVariant Variant, FCapture& Out, bool bCaptureGraph = false,
		const FMaterialRenderProxyRef& FrontWater = {}, FStaticMeshRenderData* FrontGrid = nullptr) {
		SCOPED_TRACE(std::format("overlay={} front={} back={} hole={} swap={} post={}", Variant.bOverlay,
			Variant.bFront, Variant.bBack, Variant.bHole, Variant.bSwap, Variant.bPost));
		FSceneTestOwner Scene;
		const auto Add = [&](uint32 Id, double Z, const FMaterialRenderProxyRef& Proxy,
			double ScaleX = 1.0, FStaticMeshRenderData* Mesh = nullptr, double OffsetX = 0.0) {
			FMatrix Transform(1);
			Transform[0][0] = ScaleX;
			Transform[3][0] = OffsetX;
			Transform[3][2] = Z - .5;
			FSceneInterfaceTestAccess::AddPrimitiveProxy(*Scene, FPrimitiveComponentId(Id),
				std::make_unique<FStaticMeshSceneProxy>(Mesh ? Mesh : Grid.get(), std::vector{Proxy}), Transform);
		};
		Add(700, .8, Variant.bSky ? Sky : Bed);
		if (Variant.bOverlay) Add(701, Variant.bMixedDepth ? .36 : Variant.bPost ? .25 : .5, Overlay);
		if (Variant.bSecondOverlay) Add(705, .4, Overlay, .5, nullptr, .65);
		if (Variant.bFront)
			Add(Variant.bSwap ? 703 : 702, .35, FrontWater ? FrontWater : (Variant.bHole ? Hole : Water), 1.0, FrontGrid);
		if (Variant.bBack) Add(Variant.bSwap ? 702 : 703, .65, Water);
		if (Variant.bPost) Add(704, Variant.bMixedDepth ? .33 : .15, Post, .18);
		FSceneViewInitOptions View;
		View.UnconstrainedViewRect.Width = 86;
		View.UnconstrainedViewRect.Height = 64;
		View.AspectRatioConstraint = 2.0;
		View.MaterialTimeSeconds = .7;
		View.Settings.Mode.RenderMode = Variant.bForward ? ERenderMode::Unlit : ERenderMode::Lit;
		View.Settings.Mode.VisibilityMode = EViewVisibilityMode::FrustumCullingDisabled;
		View.Settings.AmbientOcclusion.bEnabled = false;
		if (bReversed)
		{
			View.DepthConvention = ESceneDepthConvention::ReversedZ;
			View.ProjectionMatrix[2][2] = -1;
			View.ProjectionMatrix[3][2] = 1;
		}
		const auto Target = FRHITextureCreateDesc::Create2D("SingleLayerWaterFixture", 86, 64, EPixelFormat::SRGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy);
		const auto Result = RenderPreparedGeometryView(Renderer, *Scene, View, Target, {},
			[&](FRHICommandListImmediate& Commands, FRHITexture* Texture) { ReadWaterPixels(Commands, Texture, Out.Pixels); },
			{}, {.Faults = {.RejectDraw = {Variant.bForward ? RendererPrivate::EMeshPipelinePass::Forward
				: RendererPrivate::EMeshPipelinePass::SortedTranslucency, Variant.RejectOverlay}}}, bCaptureGraph ? &Out.Graph : nullptr);
		EXPECT_EQ(Result, ERenderViewResult::Success);
	};
	for (bool bForward : {false, true})
	{
		SCOPED_TRACE(bForward ? "forward translucency" : "deferred translucency");
		FCapture First, Second, Both, RejectFirst, RejectSecond;
		Render(false, {.bOverlay = true, .bForward = bForward}, First);
		Render(false, {.bSecondOverlay = true, .bForward = bForward}, Second);
		Render(false, {.bOverlay = true, .bSecondOverlay = true, .bForward = bForward}, Both, !bForward);
		Render(false, {.bOverlay = true, .bSecondOverlay = true, .bForward = bForward, .RejectOverlay = 701}, RejectFirst, true);
		Render(false, {.bOverlay = true, .bSecondOverlay = true, .bForward = bForward, .RejectOverlay = 705}, RejectSecond, true);
		ASSERT_NE(Both.Pixels, First.Pixels);
		ASSERT_NE(Both.Pixels, Second.Pixels);
		EXPECT_EQ(RejectFirst.Pixels, Second.Pixels);
		EXPECT_EQ(RejectSecond.Pixels, First.Pixels);
		for (const auto* Frame : {&RejectFirst, &RejectSecond})
			EXPECT_EQ(std::ranges::count(Frame->Graph.Passes, "Scene.PostProcess", &FRDGPassCapture::Name), 1);
		if (!bForward)
		{
			FCapture Empty, RejectedOnly, Measured;
			Render(false, {}, Empty, true);
			Render(false, {.bOverlay = true, .RejectOverlay = 701}, RejectedOnly, true);
			ASSERT_FALSE(Empty.Pixels.empty());
			EXPECT_EQ(RejectedOnly.Pixels, Empty.Pixels);
			EXPECT_NE(First.Pixels, Empty.Pixels);

			static FGPUTimingQueryRHIRef Query;
			auto SortedTranslucencySampling = RendererSamples::SortedTranslucency.Observe(+[](const FGPUTimingQueryRHIRef& Sample) { Query = Sample; });
			Render(false, {.bOverlay = true, .bSecondOverlay = true}, Measured, true);
			SortedTranslucencySampling.Stop();
			EXPECT_EQ(Measured.Pixels, Both.Pixels);
			if (ShouldSampleRHIGPUTiming())
			{
				EXPECT_TRUE(Query);
				if (Query) EXPECT_EQ(Query->GetResult().State, ERHIGPUTimingResultState::Ready);
			}
			Query = nullptr;
			for (const auto* Frame : {&Both, &Empty, &RejectFirst, &RejectSecond, &RejectedOnly, &Measured})
			{
				const auto& Graph = Frame->Graph;
				const auto Color = std::ranges::find(Graph.Passes, "Scene.Color", &FRDGPassCapture::Name);
				ASSERT_NE(Color, Graph.Passes.end());
				EXPECT_TRUE(Color->bRaster);
				for (const auto Kind : {ERDGParameterMemberKind::ColorAttachmentBinding, ERDGParameterMemberKind::DepthStencilAttachmentBinding})
					EXPECT_EQ(std::ranges::count_if(Graph.Parameters, [&](const FRDGParameterCapture& P) {
						return P.PassDeclarationIndex == Color->DeclarationIndex && P.bPresent && P.Kind == Kind
							&& P.LoadAction == ERHIRenderTargetLoadAction::Load && P.StoreAction == ERHIRenderTargetStoreAction::Store;
					}), 1);
			}
		}
	}
	for (bool bReversed : {false, true})
	{
		SCOPED_TRACE(bReversed);
		FCapture BedOnly, NoWater, Front, Back, HoleAtFront, Swapped, PostOnly, PostAndWater;
		FCapture SkyOnly, SkyWithOverlay, SkyThroughWater;
		Render(bReversed, {.bSky = true}, SkyOnly);
		Render(bReversed, {.bOverlay = true, .bSky = true}, SkyWithOverlay);
		Render(bReversed, {.bOverlay = true, .bFront = true, .bSky = true}, SkyThroughWater);
		ASSERT_FALSE(HasFailure());
		EXPECT_NE(SkyOnly.Pixels, SkyWithOverlay.Pixels);
		EXPECT_EQ(SkyThroughWater.Pixels, SkyOnly.Pixels);
		Render(bReversed, {}, BedOnly);
		Render(bReversed, {.bOverlay = true}, NoWater, true);
		Render(bReversed, {.bOverlay = true, .bFront = true, .bBack = true}, Front, true);
		Render(bReversed, {.bOverlay = true, .bBack = true}, Back);
		Render(bReversed, {.bOverlay = true, .bFront = true, .bBack = true, .bHole = true}, HoleAtFront);
		Render(bReversed, {.bOverlay = true, .bFront = true, .bBack = true, .bSwap = true}, Swapped);
		Render(bReversed, {.bOverlay = true, .bPost = true}, PostOnly);
		Render(bReversed, {.bOverlay = true, .bFront = true, .bPost = true}, PostAndWater);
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
		EXPECT_EQ(std::ranges::find(Front.Graph.Resources, "Water.SnapshotResult", &FRDGResourceCapture::Name), Front.Graph.Resources.end());
		ASSERT_NE(Pass("Water.NearestDepth"), Front.Graph.Passes.end());
		ASSERT_NE(Pass("Water.Shading"), Front.Graph.Passes.end());
		ASSERT_NE(Pass("Scene.Color"), Front.Graph.Passes.end());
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
		const auto Evidence = std::filesystem::path(FPaths::RootDir()) / "Build/SingleLayerWater/Stage2";
		std::filesystem::create_directories(Evidence);
		const auto Name = bReversed ? "ReversedZ" : "ForwardZ";
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(Front.Pixels, Evidence / (std::string(Name) + ".rgba8")));

		const FVariant Mixed{.bOverlay = true, .bFront = true, .bPost = true, .bMixedDepth = true};
		FCapture Flat, GPUDisplaced, CPUDisplaced;
		Render(bReversed, Mixed, Flat);
		Render(bReversed, Mixed, GPUDisplaced, false, Animated);
		Render(bReversed, Mixed, CPUDisplaced, false, Water, DisplacedGrid.get());
		ASSERT_FALSE(HasFailure());
		ASSERT_EQ(GPUDisplaced.Pixels.size(), CPUDisplaced.Pixels.size());
		uint32 Different = 0;
		for (size_t Offset = 0; Offset < GPUDisplaced.Pixels.size(); Offset += 4)
			Different += !std::ranges::equal(std::span(GPUDisplaced.Pixels).subspan(Offset, 4),
				std::span(CPUDisplaced.Pixels).subspan(Offset, 4));
		EXPECT_LT(Different, 86u * 64u / 100u);
		EXPECT_NE(Flat.Pixels, GPUDisplaced.Pixels);
		const auto Integration = Evidence.parent_path() / "Stage5";
		std::filesystem::create_directories(Integration);
		EXPECT_TRUE(FFileHelper::SaveArrayToFile(GPUDisplaced.Pixels, Integration / (std::string(Name) + "-displaced.rgba8")));
		EXPECT_TRUE(FFileHelper::SaveArrayToFile(CPUDisplaced.Pixels, Integration / (std::string(Name) + "-cpu-displaced.rgba8")));
		EXPECT_TRUE(FFileHelper::SaveArrayToFile(Flat.Pixels, Integration / (std::string(Name) + "-flat.rgba8")));
	}
}

TEST(FWaterRenderingPathVulkanTests, WaterVolumeMatchesThreeLinearHDRBedProbes)
{
	using namespace Durin;
	using namespace Durin::Tests;
	using P = EMaterialProperty;
	InitializeDObjectSystem();
	FModuleManager::Get().LoadModule("RenderCore");
	RHIInit(GetVulkanEngineTestInitializationContext());
	ASSERT_NE(GDynamicRHI, nullptr);
	InitRenderingThread();
	FRendererModule Renderer;
	FModuleTestHarness Lifecycle("WaterVolume");
	Lifecycle.Start(Renderer);
	FGeometryRendererCleanup Cleanup(Lifecycle);

	FMaterialCompilerEnvironment Environment;
	ASSERT_TRUE(BuildDefaultMaterialCompilerEnvironment(Environment, VulkanShaderTarget));
	Environment.FeatureLevel = FSceneInterface::GetDefaultFeatureLevel();
	Environment.Quality = GetMaterialQualityLevel();
	MIR::FCompilerInput Input{.StaticProperties = {.ShadingModel = EMaterialShadingModel::Unlit, .bTwoSided = true},
		.Environment = Environment};
	Input.IR.GetAttribute(P::MP_EmissiveColor).Literal = {1, 1, 1};
	const auto BedProgram = MIR::Compile(Input);
	ASSERT_TRUE(BedProgram) << FormatMaterialProgramDiagnostics(BedProgram.Diagnostics);
	auto Bed = MakeRefCount<FMaterialRenderProxy>();
	Durin::Testing::QueueMaterialTestState(*Bed, {.StaticProperties = Input.StaticProperties,
		.ShaderMap = BedProgram.ShaderMap});

	Input.StaticProperties.ShadingModel = EMaterialShadingModel::SingleLayerWater;
	Input.StaticProperties.RefractionMethod = EMaterialRefractionMethod::IndexOfRefractionFromF0;
	Input.IR.GetAttribute(P::MP_EmissiveColor).Literal = {};
	Input.IR.GetAttribute(P::MP_Specular).Literal = {.25f};
	Input.IR.GetAttribute(P::MP_Roughness).Literal = {.1f};
	Input.IR.GetAttribute(P::MP_Opacity).Literal = {};
	Input.IR.GetCustomOutput(SingleLayerWater::Absorption).Literal = {1.f, 1.f, 1.f};
	auto Water = MakeRefCount<FMaterialRenderProxy>();
	const auto PublishWater = [&] {
		const auto Program = MIR::Compile(Input);
		ASSERT_TRUE(Program) << FormatMaterialProgramDiagnostics(Program.Diagnostics);
		Durin::Testing::QueueMaterialTestState(*Water, {.StaticProperties = Input.StaticProperties,
			.ShaderMap = Program.ShaderMap});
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
	FSceneTestOwner Scene;
	const auto Add = [&](uint32 Id, double CenterX, double Height, double Width, double Length,
		const FMaterialRenderProxyRef& Proxy, double CenterY = 0.0) {
		FMatrix Transform(1.0);
		Transform[0][0] = Width / 1.6;
		Transform[1][1] = Length / 1.4;
		Transform[3] = FVector4(CenterX, CenterY, Height - .5, 1.0);
		FSceneInterfaceTestAccess::AddPrimitiveProxy(*Scene, FPrimitiveComponentId(Id),
			std::make_unique<FStaticMeshSceneProxy>(Grid.get(), std::vector{Proxy}), Transform);
	};
	Add(710, -1.0, -.25, 1.0, 6.0, Bed);
	Add(711, 0.0, -1.0, 1.0, 6.0, Bed);
	Add(712, 1.0, -2.0, 1.0, 6.0, Bed);
	Add(713, 0.0, 0.0, 6.0, 6.0, Water);
	Add(714, 0.0, -.1, 1.0, 1.0, Water);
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
	const auto Evidence = std::filesystem::path(FPaths::RootDir()) / "Build/SingleLayerWater/Stage3";
	std::filesystem::create_directories(Evidence);
	const auto CaptureHDR = [&](FByteBuffer& HDR, EWaterVolumeReadback Readback = EWaterVolumeReadback::None) {
		const auto Target = FRHITextureCreateDesc::Create2D("WaterVolumeHDR", View.UnconstrainedViewRect.Width, View.UnconstrainedViewRect.Height, EPixelFormat::SRGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy);
		auto Reads = std::make_shared<Durin::Tests::FPassCapture>();
		Reads->PreDisplay = [&HDR](auto& Graph, const auto& Inputs) {
			return AddPreDisplayReadbackPass(Graph, Inputs, &HDR);
		};
		const auto Result = RenderPreparedGeometryView(Renderer, *Scene, View, Target, {}, {}, {}, {.WaterVolumeReadback = Readback}, nullptr, Reads);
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
	std::string Measurements = "depth_convention,x,y,expected,red,green,blue,view_transmission,bed_transmission\n";
	for (auto Depth : {ESceneDepthConvention::ForwardZ, ESceneDepthConvention::ReversedZ})
	{
		View.DepthConvention = Depth;
		ASSERT_TRUE(SceneViewProjection::BuildPerspectiveProjection(VerticalFov, Aspect, .1, 100.0, Depth, View.ProjectionMatrix));
		FByteBuffer HDR, ViewTransmission, BedTransmission;
		CaptureHDR(HDR);
		CaptureHDR(ViewTransmission, EWaterVolumeReadback::ViewTransmission);
		CaptureHDR(BedTransmission, EWaterVolumeReadback::BedTransmission);
		ASSERT_FALSE(HasFailure());
		const auto Name = Depth == ESceneDepthConvention::ForwardZ ? "ForwardZ" : "ReversedZ";
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(HDR, Evidence / (std::string(Name) + ".rgba16f")));
		for (const auto& [Y, DepthMeters] : std::array{std::pair{195u, .25f}, std::pair{120u, 1.0f}, std::pair{45u, 2.0f}})
		{
			const float Transmission = std::exp(-DepthMeters);
			const float Expected = Transmission * Transmission;
			CheckColor(HDR, 160, Y, FVector3f(Expected));
			CheckColor(ViewTransmission, 160, Y, FVector3f(Transmission));
			CheckColor(BedTransmission, 160, Y, FVector3f(Transmission));
			Measurements += std::format("{},160,{},{},{},{},{},{},{}\n", Name, Y, Expected,
				ReadChannel(HDR, 160, Y, 0), ReadChannel(HDR, 160, Y, 1), ReadChannel(HDR, 160, Y, 2),
				ReadChannel(ViewTransmission, 160, Y, 0), ReadChannel(BedTransmission, 160, Y, 0));
		}
	}
	ASSERT_TRUE(FFileHelper::SaveArrayToFile(std::as_bytes(std::span(Measurements)), Evidence / "absorption.csv"));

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
	Add(715, 0.0, -.00005, .12, 1.0, Bed);
	PublishWater();
	CaptureHDR(HDR);
	ASSERT_FALSE(HasFailure());
	CheckColor(HDR, 160, 120, FVector3f(1.0f));
	FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Scene, FPrimitiveComponentId(715));

	Input.StaticProperties.RefractionMethod = EMaterialRefractionMethod::IndexOfRefractionFromF0;
	Input.IR.GetAttribute(P::MP_Normal).Literal = {0, .5f, .8660254f};
	Input.IR.GetCustomOutput(SingleLayerWater::Absorption).Literal = {};
	PublishWater();
	FByteBuffer Refraction;
	CaptureHDR(Refraction, EWaterVolumeReadback::RefractionOffset);
	ASSERT_FALSE(HasFailure());
	const float Offset = ReadChannel(Refraction, 160, 120, 0);
	// At native 320x240, FromF0 gives IOR 1.329431. For a half-strength
	// right-facing normal the UE mono distortion is 26.877 pixels.
	EXPECT_NEAR(Offset, 26.8772f, .05f);
	EXPECT_NEAR(ReadChannel(Refraction, 160, 195, 0), Offset * .25f / .30f, .1f);
	EXPECT_NEAR(ReadChannel(Refraction, 315, 120, 0), 3.95f, .05f);
	Input.StaticProperties.RefractionDepthBias = .1f;
	PublishWater();
	CaptureHDR(Refraction, EWaterVolumeReadback::RefractionOffset);
	ASSERT_FALSE(HasFailure());
	// A 0.1 m bias gives a 0.05 m fade width and a threshold of ten widths.
	EXPECT_FLOAT_EQ(ReadChannel(Refraction, 160, 195, 0), 0.f);
	EXPECT_NEAR(ReadChannel(Refraction, 160, 120, 0), Offset, .05f);
	Input.StaticProperties.RefractionDepthBias = 0.f;
	PublishWater();
	// Both lookups reach the same submerged bed. The second footprint falls
	// outside the water strip and remains a valid background sample.
	FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Scene, FPrimitiveComponentId(713));
	FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Scene, FPrimitiveComponentId(714));
	Add(713, 0.0, 0.0, 6.0, .4, Water);
	CaptureHDR(Refraction, EWaterVolumeReadback::RefractionOffset);
	ASSERT_FALSE(HasFailure());
	EXPECT_NEAR(ReadChannel(Refraction, 147, 120, 0), Offset, .05f);
	EXPECT_NEAR(ReadChannel(Refraction, 160, 120, 0), Offset, .05f);
	View.Settings.Mode.bEnableWaterRefractionMask = true;
	CaptureHDR(Refraction, EWaterVolumeReadback::RefractionOffset);
	ASSERT_FALSE(HasFailure());
	EXPECT_NEAR(ReadChannel(Refraction, 147, 120, 0), Offset, .05f);
	EXPECT_FLOAT_EQ(ReadChannel(Refraction, 160, 120, 0), 0.0f);
	View.Settings.Mode.bEnableWaterRefractionMask = false;
	FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Scene, FPrimitiveComponentId(713));
	Add(713, 0.0, 0.0, 6.0, 6.0, Water);
	Add(714, 0.0, -.1, 1.0, 1.0, Water);
	Input.IR.GetAttribute(P::MP_Normal).Literal = {.5f, 0, .8660254f};
	PublishWater();
	CaptureHDR(Refraction, EWaterVolumeReadback::RefractionOffset);
	EXPECT_NEAR(ReadChannel(Refraction, 160, 120, 1), -26.8772f * 240.f / 320.f, .05f);
	Input.IR.GetAttribute(P::MP_Normal).Literal = {0, .5f, .8660254f};
	Input.StaticProperties.RefractionMethod = EMaterialRefractionMethod::IndexOfRefraction;
	Input.IR.GetAttribute(P::MP_Refraction).Literal = {1.0f};
	PublishWater();
	CaptureHDR(Refraction, EWaterVolumeReadback::RefractionOffset);
	ASSERT_FALSE(HasFailure());
	EXPECT_FLOAT_EQ(ReadChannel(Refraction, 160, 120, 0), 0.0f);

	Input.StaticProperties.RefractionMethod = EMaterialRefractionMethod::PixelNormalOffset;
	Input.IR.GetAttribute(P::MP_Refraction).Literal = {1.329431f};
	PublishWater();
	CaptureHDR(Refraction, EWaterVolumeReadback::RefractionOffset);
	ASSERT_FALSE(HasFailure());
	EXPECT_NEAR(ReadChannel(Refraction, 160, 120, 0), -Offset, .05f);

	// Aim an oblique camera at the same point on the flat bed.
	const FSceneViewInitOptions TopDownView = View;
	View.ViewLocation = {-1.8, 0, 2.4};
	View.ViewMatrix[0][0] = .6;
	View.ViewMatrix[2][0] = -.8;
	View.ViewMatrix[0][2] = .8;
	View.ViewMatrix[2][2] = .6;
	Input.IR.GetAttribute(P::MP_Normal).Literal = {0, 0, 1};
	PublishWater();
	CaptureHDR(Refraction, EWaterVolumeReadback::RefractionOffset);
	ASSERT_FALSE(HasFailure());
	EXPECT_NEAR(ReadChannel(Refraction, 160, 120, 0), 0.f, .01f);
	EXPECT_NEAR(ReadChannel(Refraction, 160, 120, 1), 0.f, .01f);
	Input.StaticProperties.RefractionMethod = EMaterialRefractionMethod::IndexOfRefractionFromF0;
	PublishWater();
	CaptureHDR(Refraction, EWaterVolumeReadback::RefractionOffset);
	ASSERT_FALSE(HasFailure());
	EXPECT_GT(std::abs(ReadChannel(Refraction, 160, 120, 1)), 1.f);
	View = TopDownView;
	Input.IR.GetAttribute(P::MP_Normal).Literal = {0, .5f, .8660254f};

	Input.StaticProperties.RefractionMethod = EMaterialRefractionMethod::IndexOfRefractionFromF0;
	MIR::FCompilerInput ForegroundInput{.StaticProperties = {.ShadingModel = EMaterialShadingModel::Unlit, .bTwoSided = true},
		.Environment = Environment};
	ForegroundInput.IR.GetAttribute(P::MP_EmissiveColor).Literal = {0, 1, 0};
	const auto ForegroundProgram = MIR::Compile(ForegroundInput);
	ASSERT_TRUE(ForegroundProgram) << FormatMaterialProgramDiagnostics(ForegroundProgram.Diagnostics);
	auto Foreground = MakeRefCount<FMaterialRenderProxy>();
	Durin::Testing::QueueMaterialTestState(*Foreground, {.StaticProperties = ForegroundInput.StaticProperties,
		.ShaderMap = ForegroundProgram.ShaderMap});
	const double PostY = double(Offset) * (2.0 / 320.0) * 2.8 / std::sqrt(3.0);
	Add(716, 0.0, .2, .16, .15, Foreground, PostY);
	PublishWater();
	CaptureHDR(HDR);
	ASSERT_FALSE(HasFailure());
	CheckColor(HDR, 160, 120, FVector3f(1.0f));
	CheckColor(HDR, static_cast<uint32>(std::round(160.0f + Offset)), 120, {0.0f, 1.0f, 0.0f});
	CheckColor(HDR, Offset > 0 ? 319u : 0u, 120, FVector3f(1.0f));
	CaptureHDR(Refraction, EWaterVolumeReadback::RefractionOffset);
	EXPECT_FLOAT_EQ(ReadChannel(Refraction, 160, 120, 0), 0.0f);
	FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Scene, FPrimitiveComponentId(716));

	// The right-hand tap sees a green 0.25 m bed; the left sees the white 1 m bed.
	// The same bilinear weights must select both radiance and optical thickness.
	const double PixelAtBed = 2.0 * 3.25 / (320.0 * std::sqrt(3.0));
	Add(717, 0.0, -.25, .16, .9 * PixelAtBed, Foreground, 27.5 * PixelAtBed);
	CaptureHDR(HDR);
	constexpr float GreenWeight = 26.8772f - 26.0f;
	CheckColor(HDR, 160, 120, {1.0f - GreenWeight, 1.0f, 1.0f - GreenWeight});
	Input.IR.GetCustomOutput(SingleLayerWater::Absorption).Literal = {1.f, 1.f, 1.f};
	PublishWater();
	CaptureHDR(HDR, EWaterVolumeReadback::ViewTransmission);
	CheckColor(HDR, 160, 120, FVector3f(std::exp(-(1.0f - .75f * GreenWeight))));
	Input.IR.GetCustomOutput(SingleLayerWater::Absorption).Literal = {};
	FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Scene, FPrimitiveComponentId(717));

	// Track an actual underwater landmark in the shaded HDR image with the camera locked.
	Add(718, 0.0, -.999, 1.0, .18, Foreground);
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
			const auto File = std::format("refraction-{}x{}-{}.rgba16f", View.UnconstrainedViewRect.Width, View.UnconstrainedViewRect.Height, Enabled);
			ASSERT_TRUE(FFileHelper::SaveArrayToFile(HDR, Evidence / File));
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
	ASSERT_NE(PublishLightForTest<FDirectionalLightSceneProxy>(*Scene, FLightComponentId(717), Sun), nullptr);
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

TEST(FWaterRenderingPathVulkanTests, WaterSkyReflectionCompositesOnlyTheNearestCoveredSurface)
{
	using namespace Durin;
	using namespace Durin::Tests;
	using P = EMaterialProperty;
	InitializeDObjectSystem();
	FModuleManager::Get().LoadModule("RenderCore");
	RHIInit(GetVulkanEngineTestInitializationContext());
	ASSERT_NE(GDynamicRHI, nullptr);
	InitRenderingThread();
	FRendererModule Renderer;
	FModuleTestHarness Lifecycle("WaterReflection");
	Lifecycle.Start(Renderer);
	FGeometryRendererCleanup Cleanup(Lifecycle);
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
	auto Water = MakeRefCount<FMaterialRenderProxy>();
	const auto PublishWater = [&](float Roughness, bool bMasked = false) {
		MIR::FCompilerInput Input{.StaticProperties = {
			.BlendMode = bMasked ? EMaterialBlendMode::Masked : EMaterialBlendMode::Opaque,
			.ShadingModel = EMaterialShadingModel::SingleLayerWater, .bTwoSided = true}, .Environment = Environment};
		Input.IR.GetAttribute(P::MP_Roughness).Literal = {Roughness};
		Input.IR.GetAttribute(P::MP_Specular).Literal = {.25f};
		if (bMasked) Input.IR.GetAttribute(P::MP_OpacityMask).Literal = {};
		const auto Program = MIR::Compile(Input);
		ASSERT_TRUE(Program) << FormatMaterialProgramDiagnostics(Program.Diagnostics);
		Durin::Testing::QueueMaterialTestState(*Water, {.StaticProperties = Input.StaticProperties,
			.ShaderMap = Program.ShaderMap});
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
	FSceneTestOwner Scene;
	FSceneInterfaceTestAccess::AddSkyLightProxy(*Scene, Sky);
	const auto Surface = [&](uint32 Id, double Height, double OffsetY = 0.0, double Scale = 3.0) {
		FMatrix Transform(1.0);
		Transform[0][0] = Scale;
		Transform[1][1] = Scale;
		Transform[3][1] = OffsetY;
		Transform[3][2] = Height - .5;
		FSceneInterfaceTestAccess::AddPrimitiveProxy(*Scene, FPrimitiveComponentId(Id),
			std::make_unique<FStaticMeshSceneProxy>(Grid.get(), std::vector{Water}), Transform);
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
		View.DepthConvention, View.ProjectionMatrix));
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
	const auto Render = [&](FRendererQualificationPolicy Policy, FCapture& Out, bool bCaptureGraph) {
		auto Reads = std::make_shared<Durin::Tests::FPassCapture>();
		Reads->PreDisplay = [&Out](auto& Graph, const auto& Inputs) {
			return AddPreDisplayReadbackPass(Graph, Inputs, &Out.HDR);
		};
		return RenderPreparedGeometryView(Renderer, *Scene, View, Target, {}, {}, {}, Policy, bCaptureGraph ? &Out.Graph : nullptr, Reads);
	};
	const auto Capture = [&](bool bDisable, FCapture& Out, bool bCaptureGraph = false) {
		ASSERT_EQ(Render({.Comparison = {.bDisableWaterReflections = bDisable}}, Out, bCaptureGraph), ERenderViewResult::Success);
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
	const auto ExpectEnvironmentRead = [&](std::string_view PassName, std::string_view TextureName) {
		const auto& Graph = Normal.Graph;
		const auto Pass = std::ranges::find(Graph.Passes, PassName, &FRDGPassCapture::Name);
		const auto Texture = std::ranges::find(Graph.Resources, TextureName, &FRDGResourceCapture::Name);
		ASSERT_NE(Pass, Graph.Passes.end()) << PassName;
		ASSERT_NE(Texture, Graph.Resources.end()) << TextureName;
		const FRHITextureSubresourceRange FullRange{ERHITextureAspect::Color, 0, Texture->TextureMips, 0, Texture->TextureArraySize};
		EXPECT_EQ(std::ranges::count_if(Graph.Parameters, [&](const FRDGParameterCapture& Parameter) {
			return Parameter.bPresent && Parameter.PassDeclarationIndex == Pass->DeclarationIndex
				&& Parameter.ResourceId == Texture->ResourceId && Parameter.Access == ERHIAccess::GraphicsShaderRead
				&& Parameter.TextureRange == FullRange;
		}), 1) << PassName << " / " << TextureName;
	};
	ExpectEnvironmentRead("Water.Shading", "Scene.Environment.Irradiance");
	ExpectEnvironmentRead("Water.Shading", "Scene.Environment.BrdfLut");
	ExpectEnvironmentRead("Water.SkyReflection", "Scene.Environment.Prefiltered");
	ExpectEnvironmentRead("Water.SkyReflection", "Scene.Environment.BrdfLut");
	FCapture Disabled, Rear, Rough, Grazing, Masked, MaskedDisabled;
	const auto Perspective = View.ProjectionMatrix;
	for (auto Depth : {ESceneDepthConvention::ForwardZ, ESceneDepthConvention::ReversedZ})
	{
		const auto SavedDepth = View.DepthConvention;
		View.DepthConvention = Depth;
		View.ProjectionMatrix = FMatrix(0.0);
		View.ProjectionMatrix[1][0] = .5;
		View.ProjectionMatrix[2][1] = -.5;
		View.ProjectionMatrix[0][2] = Depth == ESceneDepthConvention::ForwardZ ? .01 : -.01;
		View.ProjectionMatrix[3][2] = Depth == ESceneDepthConvention::ForwardZ ? 0.0 : 1.0;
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
		View.DepthConvention = SavedDepth;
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
	auto ForegroundMaterial = MakeRefCount<FMaterialRenderProxy>();
	MIR::FCompilerInput ForegroundInput{.StaticProperties = {
		.ShadingModel = EMaterialShadingModel::Unlit, .bTwoSided = true}, .Environment = Environment};
	ForegroundInput.IR.GetAttribute(P::MP_EmissiveColor).Literal = {.3f, .2f, .1f};
	const auto ForegroundProgram = MIR::Compile(ForegroundInput);
	ASSERT_TRUE(ForegroundProgram) << FormatMaterialProgramDiagnostics(ForegroundProgram.Diagnostics);
	Durin::Testing::QueueMaterialTestState(*ForegroundMaterial, {.StaticProperties = ForegroundInput.StaticProperties,
		.ShaderMap = ForegroundProgram.ShaderMap});
	FMatrix ForegroundTransform(1.0);
	ForegroundTransform[3][2] = .2;
	FSceneInterfaceTestAccess::AddPrimitiveProxy(*Scene, FPrimitiveComponentId(722),
		std::make_unique<FStaticMeshSceneProxy>(Grid.get(), std::vector{ForegroundMaterial}), ForegroundTransform);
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
	// Disjoint surfaces make a rejected draw and its surviving neighbour independently observable.
	for (uint32 Id : {720u, 721u, 722u})
		FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Scene, FPrimitiveComponentId(Id));
	FCapture Empty, Left, Right, Both, RejectLeft, RejectRight, RejectLeftDepth, RejectRightDepth;
	Capture(false, Empty);
	Surface(723, 0.0, -.85, .8);
	Capture(false, Left);
	Surface(724, 0.0, .85, .8);
	Capture(false, Both);
	ASSERT_EQ(Render({.Faults = {.RejectDraw = {RendererPrivate::EMeshPipelinePass::SingleLayerWater, 723}}}, RejectLeft, true), ERenderViewResult::Success);
	ASSERT_EQ(Render({.Faults = {.RejectDraw = {RendererPrivate::EMeshPipelinePass::SingleLayerWater, 724}}}, RejectRight, true), ERenderViewResult::Success);
	ASSERT_EQ(Render({.Faults = {.RejectDraw = {RendererPrivate::EMeshPipelinePass::SingleLayerWaterDepth, 723}}}, RejectLeftDepth, true), ERenderViewResult::Success);
	ASSERT_EQ(Render({.Faults = {.RejectDraw = {RendererPrivate::EMeshPipelinePass::SingleLayerWaterDepth, 724}}}, RejectRightDepth, true), ERenderViewResult::Success);
	FSceneInterfaceTestAccess::RemovePrimitiveProxy(*Scene, FPrimitiveComponentId(723));
	Capture(false, Right);
	ASSERT_FALSE(HasFailure());
	EXPECT_NE(Left.HDR, Empty.HDR);
	EXPECT_NE(Right.HDR, Empty.HDR);
	EXPECT_NE(Both.HDR, Left.HDR);
	EXPECT_NE(Both.HDR, Right.HDR);
	EXPECT_EQ(RejectLeft.HDR, Right.HDR);
	EXPECT_EQ(RejectRight.HDR, Left.HDR);
	EXPECT_EQ(RejectLeftDepth.HDR, Right.HDR);
	EXPECT_EQ(RejectRightDepth.HDR, Left.HDR);
	for (const auto* Frame : {&RejectLeft, &RejectRight, &RejectLeftDepth, &RejectRightDepth})
	{
		EXPECT_EQ(ReflectionPasses(*Frame), 1);
		for (const auto* Name : {"Water.DepthResult", "Water.ShadingResult"})
			EXPECT_EQ(std::ranges::count(Frame->Graph.Resources, Name, &FRDGResourceCapture::Name), 0);
	}
	const auto Evidence = std::filesystem::path(FPaths::RootDir()) / "Build/SingleLayerWater/Stage4";
	std::filesystem::create_directories(Evidence);
	for (const auto& [Name, Capture] : std::array{std::pair{"normal", &Normal}, std::pair{"rough", &Rough},
		std::pair{"grazing", &Grazing}, std::pair{"disabled", &Disabled}})
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(Capture->HDR, Evidence / (std::string(Name) + ".rgba16f")));
}
#endif
