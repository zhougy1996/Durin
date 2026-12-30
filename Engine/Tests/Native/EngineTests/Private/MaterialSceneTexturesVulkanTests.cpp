#include "Shader/MaterialShader.h"
#include "../../MaterialTestGraph.h"
#include "Materials/MaterialExpressionScene.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionVector.h"
#include "NativeAssetEnvironment.h"
#include "Shader/Shader.h"
#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeRenderingEnvironment.h"
#include "RHIGlobals.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Tasks/TaskScheduler.h"
#include "Renderers/MaterialSceneTextures.h"
#include "Renderers/PostProcessMaterial.h"
#include "Renderers/PostProcessMaterialInputs.h"
#include "Renderers/PostProcessPasses.h"
#include "SceneView.h"
#include "RDG/RDGParameterStruct.h"
#include "Renderers/RendererRDGAllocator.h"
#include "Renderers/SceneViewPreparation.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialRenderTypes.h"
#include "Materials/MaterialParameterValues.h"
#include "Shader/GlobalShader.h"
#include "Shader/ShaderMapPreparation.h"
#include "Resources/FullscreenGeometryResources.h"
#include "Shader/ShaderCompilerCore.h"
#include "RHITransition.h"
#include "ShaderCore.h"
#include <glm/gtc/packing.hpp>
#include <gtest/gtest.h>

#include "CoreGlobals.h"
#include "DynamicRHI.h"
#include "HAL/PlatformLTS.h"
#include "Modules/ModuleManager.h"
#include "Modules/ModuleTestSupport.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "RendererModule.h"
#include "Rendering/SceneInterface.h"

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, FAssetEnvironment> Environments;
}

namespace Durin
{
	BEGIN_RDG_PARAMETERS(FMaterialTestParameters)
		RDG_PARAMETER_FIELD(Scene, (FMaterialSceneTexturePassParameters), MakeRDGNestedFieldMetadata)
		RDG_PARAMETER_FIELD(RenderTargets, (FRenderTargetBindingSlots), MakeRDGNestedFieldMetadata)
	END_RDG_PARAMETERS();
	DEFINE_RDG_PARAMETERS(FMaterialTestParameters)
	#undef DURIN_MATERIAL_TEST_PARAMETERS

	auto MakeMaterialTestParameters(FRDGBuilder& Graph)
	{
		const auto Output = Graph.CreateTexture({.Texture = FRHITextureCreateDesc::Create2D(
			"MaterialTestOutput", 4, 4, EPixelFormat::RGBA16_FLOAT)
			.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::SourceCopy)}, "MaterialTestOutput");
		auto Parameters = Graph.AllocParameters<FMaterialTestParameters>();
		Parameters->RenderTargets[0] = {Output, {ERHITextureAspect::Color, 0, 1, 0, 1}, ERHIRenderTargetLoadAction::DontCare};
		return Parameters;
	}

	class FMaterialSceneInputVertexShader final : public FGlobalShader
	{
	public:
		DURIN_DECLARE_GLOBAL_SHADER(FMaterialSceneInputVertexShader, FGlobalShader, "/Engine/PostProcess", EShaderFrequency::Vertex, "VertexMain");
	};
	DURIN_IMPLEMENT_GLOBAL_SHADER(FMaterialSceneInputVertexShader);
}
TEST(FMaterialSceneTextureVulkanTests, SourceFreeInputsOwnRDGLifetimesAcrossFilteringSubrectResizeAndReversedDepth)
{
	using namespace Durin;
	Testing::FScopedTaskEnvironment Workers;
	FModuleManager::Get().LoadModuleChecked("ShaderBuild");
	FShaderMapBase VertexMap;
	const std::array<const FShaderType*,1> VertexTypes{&FMaterialSceneInputVertexShader::StaticType()};
	ASSERT_TRUE(InitializeShaderMapFromTypesSync(VertexMap, VertexTypes, FShaderCompileOptions(VulkanShaderTarget)));
	constexpr uint32 Raw = 6, Linear = 7;
	using IdType = EMaterialSceneTextureId;
	constexpr std::array Channels{IdType::BaseColor, IdType::MaterialAO, IdType::Metallic, IdType::Specular,
		IdType::Roughness, IdType::WorldNormal, IdType::GeometricNormal, IdType::ShadingModelID, IdType::AmbientOcclusion};
	constexpr uint32 Numeric = Linear + 1, Reduction = Numeric + 1, Packed = Reduction + 1;
	constexpr uint32 ScalarBlend = Packed + 1, VectorBlend = ScalarBlend + 1, Math = VectorBlend + 1;
	constexpr uint32 MixedWidth = Math + 1, Swizzle = MixedWidth + 1, FirstChannel = Swizzle + 1;
	std::array<std::shared_ptr<const FMaterialShaderMap>, FirstChannel + Channels.size()> Programs;
	for (uint32 Mode = 0; Mode < Programs.size(); ++Mode)
	{
		const bool Depth = Mode == 1 || Mode == 5;
		const auto Id = Mode >= FirstChannel ? Channels[Mode - FirstChannel] : Mode == Raw ? EMaterialSceneTextureId::DeviceDepth
			: Depth || Mode == Linear ? EMaterialSceneTextureId::SceneDepth : EMaterialSceneTextureId::PostProcessInput0;
		SCOPED_TRACE(Mode);
		Testing::FMaterialTestGraph Graph;
		Graph.Config.Domain = EMaterialDomain::PostProcess;
		Graph.Config.Properties.ShadingModel = EMaterialShadingModel::Unlit;
		const auto SetUV = [&](FMaterialNumericInput& Coordinates) {
			if (Mode >= 2 && Mode <= 5)
				Coordinates.SetConstant({Mode == 4 ? -1.f : .5f, Mode == 4 ? 2.f : .5f});
		};
		DMaterialExpression* Color;
		if (Depth)
		{
			auto* Read = Graph.Add<DMaterialExpressionSceneDepth>();
			SetUV(Read->Coordinates);
			Color = Read;
		}
		else
		{
			auto* Read = Graph.Add<DMaterialExpressionSceneTexture>();
			Read->SceneTextureId = Id;
			Read->bFiltered = Id == IdType::PostProcessInput0 && Mode != 2;
			SetUV(Read->Coordinates);
			auto* RGB = Graph.Add<DMaterialExpressionComponentMask>();
			RGB->G = RGB->B = true;
			RGB->Input = {Read};
			Color = RGB;
		}
		if (Id == IdType::WorldNormal || Id == IdType::GeometricNormal)
		{
			auto* Shift = Graph.Add<DMaterialExpressionScalarConstant>();
			Shift->Value = 1.f;
			Color = Graph.Binary<DMaterialExpressionAdd>(Color, Shift);
		}
		if (Mode >= Numeric && Mode < FirstChannel)
		{
			auto* Tint = Graph.Parameter("Tint");
			auto* Gain = Graph.Parameter("Gain");
			auto* Bias = Graph.Parameter("Bias");
			const auto Vector = [&](auto* X, auto* Y, auto* Z) {
				auto* Value = Graph.Add<DMaterialExpressionMakeVector3>();
				Value->X.Connection = {X};
				Value->Y.Connection = {Y};
				Value->Z.Connection = {Z};
				return Value;
			};
			DMaterialExpression* Scale;
			if (Mode == Swizzle)
			{
				auto* Source = Vector(Tint, Gain, Bias);
				auto* RedGreen = Graph.Add<DMaterialExpressionComponentMask>();
				RedGreen->Input = {Source};
				RedGreen->SetChannels({true, true, false, false});
				auto* Blue = Graph.Add<DMaterialExpressionComponentMask>();
				Blue->Input = {Source};
				Blue->SetChannels({false, false, true, false});
				auto* Append = Graph.Add<DMaterialExpressionAppendVector>();
				Append->A = {Blue};
				Append->B = {RedGreen};
				Scale = Append;
			}
			else if (Mode == MixedWidth)
			{
				auto* Pair = Graph.Add<DMaterialExpressionMakeVector2>();
				Pair->X.Connection = {Tint};
				Pair->Y.Connection = {Gain};
				auto* Triple = Graph.Add<DMaterialExpressionMakeVector3>();
				Triple->X.SetConstant({2.f});
				Triple->Y.SetConstant({1.f});
				Triple->Z.Connection = {Bias};
				auto* Power = Graph.Add<DMaterialExpressionPow>();
				Power->Base = {Pair};
				Power->Exponent = {Triple};
				auto* Remainder = Graph.Binary<DMaterialExpressionFmod>(Pair, Triple);
				auto* Step = Graph.Add<DMaterialExpressionStep>();
				Step->Y = {Pair};
				Step->X = {Triple};
				auto* Sum = Graph.Binary<DMaterialExpressionAdd>(Power, Remainder);
				auto* Distance = Graph.Binary<DMaterialExpressionDistance>(Pair, Triple);
				Scale = Graph.Binary<DMaterialExpressionAdd>(Graph.Binary<DMaterialExpressionAdd>(Sum, Step), Distance);
			}
			else if (Mode == Math)
			{
				auto* Sine = Graph.Add<DMaterialExpressionSine>();
				Sine->Input = {Tint};
				auto* Cosine = Graph.Add<DMaterialExpressionCosine>();
				Cosine->Input = {Tint};
				Cosine->Period = 4.f;
				auto* Clamp = Graph.Add<DMaterialExpressionClamp>();
				Clamp->Input = {Graph.Binary<DMaterialExpressionDivide>(Tint, Gain)};
				Clamp->Min = {Bias};
				Clamp->MaxDefault = .25f;
				Scale = Vector(Sine, Cosine, Clamp);
			}
			else if (Mode == ScalarBlend || Mode == VectorBlend)
			{
				auto* Negative = Graph.Add<DMaterialExpressionNegate>();
				Negative->Input.Connection = {Tint};
				auto* Magnitude = Graph.Add<DMaterialExpressionAbsolute>();
				Magnitude->Input = {Negative};
				auto* Inverse = Graph.Add<DMaterialExpressionOneMinus>();
				Inverse->Input = {Magnitude};
				auto* Low = Graph.Binary<DMaterialExpressionMinimum>(Magnitude, Inverse);
				auto* High = Graph.Binary<DMaterialExpressionMaximum>(Magnitude, Inverse);
				auto* Clamped = Graph.Add<DMaterialExpressionSaturate>();
				Clamped->Input = {Graph.Binary<DMaterialExpressionSubtract>(Gain, Bias)};
				auto* Weights = Vector(High, Low, Clamped);
				auto* Blend = Graph.Add<DMaterialExpressionLerp>();
				if (Mode == ScalarBlend)
				{
					Blend->A = {Weights};
					Blend->B = {Tint};
					Blend->Alpha = {Bias};
				}
				else
				{
					Blend->A = {Tint};
					Blend->B = {Gain};
					Blend->Alpha = {Weights};
				}
				Scale = Blend;
			}
			else if (Mode == Reduction)
			{
				auto* Y = Graph.Add<DMaterialExpressionVector3Constant>();
				auto* Z = Graph.Add<DMaterialExpressionVector3Constant>();
				Y->Value = {0, 1, 0};
				Z->Value = {0, 0, 1};
				auto* Cross = Graph.Binary<DMaterialExpressionCross>(Vector(Tint, Gain, Bias), Y);
				Scale = Graph.Binary<DMaterialExpressionDot>(Cross, Z);
			}
			else Scale = Graph.Binary<DMaterialExpressionAdd>(Graph.Binary<DMaterialExpressionMultiply>(Tint, Gain), Bias);
			if (Mode == Packed)
			{
				auto* Blend = Graph.Binary<DMaterialExpressionLerp>(Color, Scale);
				Blend->Alpha = {Bias};
				Color = Blend;
			}
			else Color = Graph.Binary<DMaterialExpressionMultiply>(Color, Scale);
		}
		Graph.Outputs.Get(EMaterialProperty::MP_EmissiveColor).Connection = {Color};
		const auto Compiled = Graph.Compile();
		ASSERT_TRUE(Compiled);
		Programs[Mode] = Compiled;
	}
	FModuleManager::Get().UnloadModule("ShaderBuild", true); // GPU execution consumes cooked metadata and code only.
	Durin::Testing::FScopedRenderingEnvironment Rendering;
	EnqueueRenderCommand("MaterialSceneInputsRDG", [&](FRHICommandListImmediate& Commands) {
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		FRendererRDGAllocator Allocator;
		FFullscreenGeometryResources Geometry;
		Geometry.EnsureResources_RenderThread(Commands);
		for (const uint32 Extent : {8u, 12u})
		for (uint32 MaterialMode = 0; MaterialMode < Programs.size(); ++MaterialMode)
		for (const bool Clear : {false, true})
		{
			const bool HasNumericInputs = MaterialMode >= Numeric && MaterialMode < FirstChannel;
			const bool GenericDepth = MaterialMode == Raw || MaterialMode == Linear;
			const bool ChannelRead = MaterialMode >= FirstChannel;
			const auto Id = ChannelRead ? Channels[MaterialMode - FirstChannel] : IdType::PostProcessInput0;
			const bool Depth = MaterialMode == 1 || MaterialMode == 5 || GenericDepth;
			SCOPED_TRACE(std::format("extent {} mode {} clear {}", Extent, MaterialMode, Clear));
			++GRenderFrameCounterRenderThread; Commands.GetExecutor().SubmitBeginFrame();
			const auto Input0 = GDynamicRHI->RHICreateTexture(Commands, FRHITextureCreateDesc::Create2D("MaterialInput0", Extent, Extent, EPixelFormat::RGBA16_FLOAT)
				.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::DestinationCopy | ETextureCreateFlags::SourceCopy)); ASSERT_TRUE(Input0);
			std::vector<uint16> Pixels(Extent*Extent*4);
			for (uint32 Y=0; Y<Extent; ++Y) for (uint32 X=0; X<Extent; ++X)
			{
				const auto Pack = [&](uint32 C, float V) { Pixels[(Y*Extent+X)*4+C] = uint16(glm::packHalf2x16(FVector2f(V,0))); };
				Pack(0,float(X)/Extent); Pack(1,float(Y)/Extent); Pack(2,.25f); Pack(3,.5f);
			}
			Commands.UpdateTexture2D(Input0,0,0,{0,0,0,0,Extent,Extent},Extent*8,std::as_bytes(std::span(Pixels)));
			Commands.Transition({Input0,{ERHITextureAspect::Color,0,1,0,1},ERHIAccess::TransferWrite,ERHIAccess::GraphicsShaderRead});
			const auto DepthTexture = GDynamicRHI->RHICreateTexture(Commands, FRHITextureCreateDesc::Create2D("MaterialDepth",Extent,Extent,EPixelFormat::D32)
				.SetFlags(ETextureCreateFlags::DepthStencilTargetable | ETextureCreateFlags::ShaderResource)); ASSERT_TRUE(DepthTexture);
			// Two reversed-Z projections of the same plane at view Z = 4.
			const float Offset = Extent == 8 ? 1.f : 2.f;
			const float Device = Clear ? 0.f : GenericDepth ? Offset / 4.f - .1f : .25f;
			FRHIRenderPassInfo DepthPass; DepthPass.RenderTargetLayout.bHasDepthStencil = true;
			DepthPass.RenderTargetLayout.DepthStencilAttachment.Format = EPixelFormat::D32;
			DepthPass.DepthStencilRenderTarget = DepthTexture; DepthPass.DepthStencilClearValue = FClearValueBinding(Device,0u);
			Commands.Transition({DepthPass.DepthStencilRenderTarget,
				ERHIAccess::Discard, ERHIAccess::DepthStencilReadWrite});
			Commands.BeginRenderPass(DepthPass,"MaterialDepthClear"); Commands.EndRenderPass();
			Commands.Transition({DepthPass.DepthStencilRenderTarget,
				ERHIAccess::DepthStencilReadWrite, ERHIAccess::GraphicsShaderRead});
			FRDGBuilder Graph;
			Graph.BeginCapture();
			const auto ColorHandle = Graph.RegisterExternalTexture(Input0,"Scene.Input0",ERHIAccess::GraphicsShaderRead,ERHIAccess::GraphicsShaderRead);
			const auto DepthHandle = Graph.RegisterExternalTexture(DepthTexture,"Scene.Depth",ERHIAccess::GraphicsShaderRead,ERHIAccess::GraphicsShaderRead);
			FMaterialSceneTextureInputs Inputs;
			Inputs.PostProcessInput0 = FScreenPassTexture{ColorHandle,{2,1},{4,4}};
			Inputs.SceneDepth = FScreenPassTexture{DepthHandle,{1,2},{4,4}};
			std::vector<FTextureRHIRef> Records;
			if (ChannelRead)
			{
				const auto Upload = [&](const char* Name, std::array<uint8,4> Record, bool Scalar = false) {
					const uint32 Stride = Scalar ? 1u : 4u;
					const auto Format = Scalar ? EPixelFormat::R8_UNORM : EPixelFormat::RGBA8_UNORM;
					auto Texture = GDynamicRHI->RHICreateTexture(Commands, FRHITextureCreateDesc::Create2D(Name, Extent, Extent, Format)
						.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::DestinationCopy));
					std::vector<uint8> Data(Extent * Extent * Stride);
					// The adjacent half of the same target contains a different view.
					const uint32 Start = Extent == 8 ? 0u : 4u;
					for (uint32 Y = 1; Y < 5; ++Y) for (uint32 X = Start; X < Start + 4; ++X)
						std::copy_n(Record.begin(), Stride, Data.begin() + (Y * Extent + X) * Stride);
					Commands.UpdateTexture2D(Texture, 0, 0, {0,0,0,0,Extent,Extent}, Extent * Stride, std::as_bytes(std::span(Data)));
					Commands.Transition({Texture,{ERHITextureAspect::Color,0,1,0,1},ERHIAccess::TransferWrite,ERHIAccess::GraphicsShaderRead});
					Records.push_back(Texture);
					return FScreenPassTexture{Graph.RegisterExternalTexture(Texture, Name, ERHIAccess::GraphicsShaderRead,
						ERHIAccess::GraphicsShaderRead), {int32(Start), 1}, {4,4}};
				};
				const auto Flags = static_cast<uint8>(Clear ? 0 : Extent == 8 ? 1 : 130);
				Inputs.GBufferSurface = Upload("Surface", {51, 204, 102, Flags});
				Inputs.GBufferMaterial = Upload("Material", {51, 102, 153, 204});
				Inputs.GBufferNormals = Upload("Normals", {255, 128, 0, 128});
				Inputs.AmbientOcclusion = Upload("AO", {153, 0, 0, 0}, true);
			}
			Inputs.ProjectionRows = {FVector4f(1,0,0,0),FVector4f(0,1,0,0),FVector4f(.1f,0,.1f,1.1f),FVector4f(0,0,-1,0)};
			if (GenericDepth) Inputs.ProjectionRows[2] = FVector4f(0, 0, .1f, Offset);
			const auto& Program = *Programs[MaterialMode]; const auto& Entry = Program.GetCompilationOutput().Entries[0];
			const auto& Types = FShaderType::GetTypeList();
			const auto Found = std::ranges::find(Types, Entry.Shader.ShaderType, &FShaderType::GetName);
			ASSERT_NE(Found, Types.end());
			FMaterialShaderTypes Selection;
			Selection.AddShaderType(*Found, Entry.Shader.PermutationId);
			FMaterialShaders Shaders;
			ASSERT_TRUE(Program.TryGetShaders(Selection, nullptr, Shaders));
			const auto& Layout = Shaders.GetShader(EShaderFrequency::Fragment)->GetMaterialBindingLayout();
			auto Parameters = MakeMaterialTestParameters(Graph);
			auto Missing = Inputs; Missing.PostProcessInput0.reset(); EXPECT_FALSE(TryFillMaterialSceneTextureParameters(Graph, Layout, Missing, Parameters->Scene));
			Missing = Inputs; Missing.SceneDepth.reset(); if (Depth) EXPECT_FALSE(TryFillMaterialSceneTextureParameters(Graph, Layout, Missing, Parameters->Scene));
			Missing = Inputs; Missing.PostProcessInput0->ViewSize = {0,4}; EXPECT_FALSE(TryFillMaterialSceneTextureParameters(Graph, Layout, Missing, Parameters->Scene));
			FRDGBuilder Other; Missing = Inputs; Missing.PostProcessInput0->Texture = Other.CreateTexture({.Texture=FRHITextureCreateDesc::Create2D("Foreign",8,8,EPixelFormat::RGBA16_FLOAT)},"Foreign");
			EXPECT_FALSE(TryFillMaterialSceneTextureParameters(Graph, Layout, Missing, Parameters->Scene));
			if (ChannelRead)
			{
				Missing = Inputs;
				if (Id == IdType::AmbientOcclusion) Missing.AmbientOcclusion.reset();
				else Missing.GBufferSurface.reset();
				EXPECT_FALSE(TryFillMaterialSceneTextureParameters(Graph, Layout, Missing, Parameters->Scene));
			}
			ASSERT_TRUE(TryFillMaterialSceneTextureParameters(Graph, Layout, Inputs, Parameters->Scene));
			EXPECT_EQ(bool(Parameters->Scene.MaterialGBufferMaterial), Id == IdType::BaseColor || Id == IdType::MaterialAO);
			EXPECT_EQ(bool(Parameters->Scene.MaterialGBufferNormals), Id == IdType::WorldNormal || Id == IdType::GeometricNormal);
			EXPECT_EQ(bool(Parameters->Scene.MaterialGBufferSurface), ChannelRead && Id != IdType::AmbientOcclusion);
			EXPECT_EQ(bool(Parameters->Scene.MaterialAmbientOcclusion), Id == IdType::AmbientOcclusion);
			ASSERT_TRUE(Parameters->Scene.PostProcessInput0);
			EXPECT_EQ(Parameters->Scene.PostProcessInput0->Texture, ColorHandle);
			ASSERT_EQ(bool(Parameters->Scene.MaterialSceneDepth), Depth);
			if (Depth) EXPECT_EQ(Parameters->Scene.MaterialSceneDepth->Texture, DepthHandle);
			const auto OutputHandle = Parameters->RenderTargets[0].Texture;
			const FShaderRHIRef Vertex(VertexMap.GetShader(VertexTypes[0])->GetOrCreateRHIShader());
			const auto Fragment = GDynamicRHI->RHICreateShader(Program.CompiledShaders[Entry.ResourceIndex]);
			ASSERT_TRUE(Vertex); ASSERT_TRUE(Fragment);
			FGraphicsPipelineStateInitializer Init; Init.BoundShaders={Vertex,Fragment};
			Init.VertexDeclaration=Geometry.GetVertexDeclaration_RenderThread();
			Init.RasterizerState = Durin::RHICreateRasterizerState({.CullMode = ERHICullMode::None});
			Init.RenderTargetLayout.NumColorRenderTargets=1;
			Init.RenderTargetLayout.ColorAttachments[0].RenderTarget=MakeRDGAttachmentLayout(EPixelFormat::RGBA16_FLOAT,ERHIAccess::ColorAttachmentReadWrite,ERHIRenderTargetLoadAction::DontCare);
			const auto Pipeline=GDynamicRHI->RHICreateGraphicsPipelineState("MaterialSceneInput",Init); ASSERT_TRUE(Pipeline);
			const auto& Accepted = Layout.GetEntries();
			using Storage = FMaterialShaderBindingLayout::EStorage;
			FTextureRHIRef Independent, FloatOutput, Passthrough;
			FSceneView View;
			if (MaterialMode == 0 && !Clear)
			{
				FPostProcessMaterialInputs Request;
				Request.SetInput(EPostProcessMaterialInput::SceneColor, *Inputs.PostProcessInput0);
				EXPECT_TRUE(Request.Validate(Graph));
				EXPECT_EQ(Request.ReturnUntouchedSceneColorForPostProcessing(Graph).Texture, ColorHandle);
				Request.OverrideOutput = {*Inputs.PostProcessInput0};
				EXPECT_FALSE(Request.Validate(Graph));
				Request.OverrideOutput = {};
				Request.SetInput(EPostProcessMaterialInput::PreTonemapHDRColor, *Inputs.PostProcessInput0);
				EXPECT_FALSE(Request.Validate(Graph));
				Request.Context = EPostProcessMaterialInputContext::AfterTonemap;
				EXPECT_TRUE(Request.Validate(Graph));
				auto Prepared = std::make_shared<FPreparedPostProcessMaterial>();
				Prepared->ShaderMap = Programs[MaterialMode];
				Prepared->Layout = &Layout;
				const auto Screen = RendererPrivate::FScreenPassViewInfo::Prepare(Commands, Geometry);
				Prepared->Vertex = Vertex;
				Prepared->Fragment = Fragment;
				RendererPrivate::FMaterialViewUniform Uniform;
				Uniform.Viewport = {2,1,4,4};
				Uniform.ReciprocalViewport = {.25f,.25f,0,0};
				const auto Buffer = Commands.CreateUniformBufferRange(&Uniform, sizeof(Uniform));
				const auto Binding = std::ranges::find(Accepted, Storage::View, &FMaterialShaderBindingLayout::FEntry::Storage);
				ASSERT_NE(Binding, Accepted.end());
				Prepared->Bindings.push_back({.Resource=Buffer.Buffer,.SetIndex=Binding->SetIndex,.BindingIndex=Binding->BindingIndex,
					.Type=Binding->Type,.Offset=Buffer.Offset,.Size=Buffer.Size});
				Prepared->Resources.emplace_back(Buffer.Buffer);
				View.ViewRect = {2,1,4,4};
				EXPECT_FALSE(AddPostProcessMaterialPass(Graph, Commands, Screen, View, Request, {}));
				auto A = AddPostProcessMaterialPass(Graph, Commands, Screen, View, Request, Prepared);
				ASSERT_TRUE(A) << A.error();
				Request.OutputFormat = EPixelFormat::RGBA32_FLOAT;
				auto B = AddPostProcessMaterialPass(Graph, Commands, Screen, View, Request, Prepared);
				ASSERT_TRUE(B) << B.error();
				EXPECT_NE(A->Texture, B->Texture);
				EXPECT_NE(A->Texture, ColorHandle);
				EXPECT_EQ(B->Texture->Desc.Format, EPixelFormat::RGBA32_FLOAT);
				Graph.QueueTextureExtraction(A->Texture, &Independent, ERHIAccess::TransferRead);
				Graph.QueueTextureExtraction(B->Texture, &FloatOutput, ERHIAccess::TransferRead);
				Request.OverrideOutput = {*Inputs.PostProcessInput0};
				Request.OverrideOutput.Texture = Graph.CreateTexture({.Texture = FRHITextureCreateDesc::Create2D(
					"CopyTarget", Extent, Extent, EPixelFormat::RGBA16_FLOAT).SetFlags(ETextureCreateFlags::RenderTargetable
						| ETextureCreateFlags::DestinationCopy | ETextureCreateFlags::SourceCopy)}, "CopyTarget");
				EXPECT_FALSE(Request.Validate(Graph));
				Request.OutputFormat = EPixelFormat::Unknown;
				const auto Copy = Request.ReturnUntouchedSceneColorForPostProcessing(Graph);
				ASSERT_EQ(Copy.Texture, Request.OverrideOutput.Texture);
				Graph.QueueTextureExtraction(Copy.Texture, &Passthrough, ERHIAccess::TransferRead);
			}
			auto SceneBindings = PrepareMaterialSceneTextureBindings(Commands, Layout, Parameters->Scene);
			ASSERT_TRUE(SceneBindings) << SceneBindings.error();
			auto MissingProvider = Parameters->Scene;
			MissingProvider.PostProcessInput0 = {};
			EXPECT_FALSE(PrepareMaterialSceneTextureBindings(Commands, Layout, MissingProvider));
			if (Depth)
			{
				MissingProvider = Parameters->Scene;
				MissingProvider.MaterialSceneDepth = {};
				EXPECT_FALSE(PrepareMaterialSceneTextureBindings(Commands, Layout, MissingProvider));
			}
			FMaterialRenderRepresentation Representation;
			std::array<float, 3> NumericReference{};
			if (HasNumericInputs)
			{
				FMaterialUniformInputs Values(Program.GetUniformProgram());
				ASSERT_TRUE(Values.SetParameter(Program.FindParameterInput(EMaterialParameterType::Scalar, {.Name = "Tint"}).value(), Clear ? .25f : .5f));
				ASSERT_TRUE(Values.SetParameter(Program.FindParameterInput(EMaterialParameterType::Scalar, {.Name = "Gain"}).value(), 1.5f));
				ASSERT_TRUE(Values.SetParameter(Program.FindParameterInput(EMaterialParameterType::Scalar, {.Name = "Bias"}).value(), .125f));
				const bool Valid = FUniformExpressionSet::Evaluate(
					Program.GetUniformProgram(), Values, Representation);
				ASSERT_TRUE(Valid);
				if (MaterialMode == Swizzle)
					NumericReference = {.125f, Clear ? .25f : .5f, 1.5f};
				else if (MaterialMode == MixedWidth)
				{
					// The missing third component of (Tint, Gain) is zero.
					const float Tint = Clear ? .25f : .5f;
					const float Distance = std::sqrt((2.f - Tint) * (2.f - Tint) + .5f * .5f + .125f * .125f);
					NumericReference = {Tint * Tint + Tint + 1.f + Distance, 2.f + Distance, 1.f + Distance};
				}
				else if (MaterialMode == Math)
					NumericReference = Clear ? std::array{1.f, .9238795f, 1.f / 6.f} : std::array{0.f, .7071068f, .25f};
				else if (MaterialMode == ScalarBlend)
					NumericReference = Clear ? std::array{.6875f, .25f, .90625f} : std::array{.5f, .5f, .9375f};
				else if (MaterialMode == VectorBlend)
					NumericReference = Clear ? std::array{1.1875f, .5625f, 1.5f} : std::array{1.f, 1.f, 1.5f};
				else
				{
					const float Scale = MaterialMode == Reduction ? (Clear ? .25f : .5f) : (Clear ? .5f : .875f);
					NumericReference = {Scale, Scale, Scale};
				}
			}
			Graph.AddPass("Material.SceneTextures", Parameters, ERDGPassFlags::Raster | ERDGPassFlags::NeverCull, [&](FRHICommandListImmediate& Cmd,const FMaterialTestParameters& P) {
				RendererPrivate::FMaterialViewUniform View; View.Viewport={0,0,4,4}; View.ReciprocalViewport={.25f,.25f,0,0};
				const auto ViewBuffer=Cmd.CreateUniformBufferRange(&View,sizeof(View));
				std::vector<FRHIShaderParameterResource> Bindings;
				ResolveMaterialSceneTextureViews(*SceneBindings, P.Scene, Bindings);
				const auto ViewBinding = std::ranges::find(Accepted, Storage::View, &FMaterialShaderBindingLayout::FEntry::Storage);
				if (ViewBinding != Accepted.end())
					Bindings.push_back({.Resource=ViewBuffer.Buffer,.SetIndex=ViewBinding->SetIndex,.BindingIndex=ViewBinding->BindingIndex,.Type=ViewBinding->Type,.Offset=ViewBuffer.Offset,.Size=ViewBuffer.Size});
				FRHIUniformBufferRange Range;
				if (HasNumericInputs)
				{
					const auto Binding = std::ranges::find(Accepted, Storage::Material, &FMaterialShaderBindingLayout::FEntry::Storage);
					ASSERT_NE(Binding, Accepted.end());
					const auto Payload = Representation.GetUniformPayload();
					Range = Cmd.CreateUniformBufferRange(Payload.data(), static_cast<uint32>(Payload.size()));
					Bindings.push_back({.Resource=Range.Buffer, .SetIndex=Binding->SetIndex, .BindingIndex=Binding->BindingIndex,
						.Type=Binding->Type, .Offset=Range.Offset, .Size=Range.Size});
				}
				Cmd.SetGraphicsPipelineState(*Pipeline); Cmd.SetViewport(0,0,0,4,4,1); Cmd.SetScissor(0,0,4,4); Cmd.SetShaderParameters(Fragment,Bindings); Cmd.BindVertexBuffer(0,Geometry.GetVertexBuffer_RenderThread(),0); Cmd.BindIndexBuffer(Geometry.GetIndexBuffer_RenderThread(),0); Cmd.DrawIndexed(3,0,0);
			});
			FTextureRHIRef Output; Graph.QueueTextureExtraction(OutputHandle,&Output,ERHIAccess::TransferRead);
			Graph.Execute(Commands, &Allocator);
			if (MaterialMode == 0 && !Clear)
			{
				ASSERT_TRUE(Independent && FloatOutput && Passthrough);
				for (const auto& Image : {Independent, Passthrough, FloatOutput})
				{
					const bool Wide = Image == FloatOutput;
					const auto Target = GDynamicRHI->RHICreateTexture(Commands, FRHITextureCreateDesc::Create2D(
						"IndependentReadback", 4, 4, Wide ? EPixelFormat::RGBA32_FLOAT : EPixelFormat::RGBA16_FLOAT)
						.SetFlags(ETextureCreateFlags::CPUReadback | ETextureCreateFlags::DestinationCopy));
					Commands.Transition({Target,{ERHITextureAspect::Color,0,1,0,1},ERHIAccess::Discard,ERHIAccess::TransferWrite});
					FRHITextureCopyRegion Region;
					Region.SourceOffset = {2,1,0};
					Region.Extent = {4,4,1};
					Commands.CopyTexture(Image, Target, std::array{Region});
					FByteBuffer Bytes;
					ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Target, 0, 0, Bytes));
					ASSERT_EQ(Bytes.size(), Wide ? 256u : 128u);
					for (uint32 I = 0; I < 64; ++I)
					{
						const auto Half = Pixels[((I / 16 + 1) * Extent + I / 4 % 4 + 2) * 4 + I % 4];
						if (Wide)
						{
							float Value;
							std::memcpy(&Value, Bytes.data() + I * 4, 4);
							EXPECT_NEAR(Value, glm::unpackHalf2x16(Half).x, .001f);
						}
						else EXPECT_EQ(std::memcmp(&Half, Bytes.data() + I * 2, 2), 0);
					}
				}
			}
			const auto Capture = Graph.Capture();
			for (const auto Name : {"PostProcessInput0", "MaterialSceneDepth"})
			{
				const auto Field = std::ranges::find(Capture.Parameters, Name, &FRDGParameterCapture::ShaderBindingName);
				ASSERT_NE(Field, Capture.Parameters.end());
				EXPECT_EQ(Field->Kind, ERDGParameterMemberKind::TextureSRV);
				EXPECT_EQ(Field->ShaderBindingType, ERHIBindingType::Texture);
				const bool bDepth = std::string_view(Name) == "MaterialSceneDepth";
				EXPECT_EQ(Field->bPresent, !bDepth || Depth);
				if (Field->bPresent)
					EXPECT_EQ(Field->TextureRange, (FRHITextureSubresourceRange{
						bDepth ? ERHITextureAspect::Depth : ERHITextureAspect::Color, 0, 1, 0, 1}));
			}
			ASSERT_TRUE(Output);
			const auto Readback=GDynamicRHI->RHICreateTexture(Commands,FRHITextureCreateDesc::Create2D("SceneInputReadback",4,4,EPixelFormat::RGBA16_FLOAT).SetFlags(ETextureCreateFlags::CPUReadback|ETextureCreateFlags::DestinationCopy));
			Commands.Transition({Readback,{ERHITextureAspect::Color,0,1,0,1},ERHIAccess::Discard,ERHIAccess::TransferWrite});
			FRHITextureCopyRegion Copy; Copy.Extent={4,4,1}; Commands.CopyTexture(Output,Readback,std::array{Copy});
			FByteBuffer Result; ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands,Readback,0,0,Result)); ASSERT_EQ(Result.size(),128u);
			for(uint32 Y=0;Y<4;++Y) for(uint32 X=0;X<4;++X) {
				std::array<uint16,4> Value; std::memcpy(Value.data(),Result.data()+(Y*4+X)*8,8);
				const auto Channel=[&](uint32 C) { return glm::unpackHalf2x16(Value[C]).x; };
				if (ChannelRead)
				{
					FVector3f Expected(0);
					if (Id == IdType::AmbientOcclusion) Expected = FVector3f(.6f);
					else if (!Clear)
					{
						switch (Id)
						{
						case IdType::BaseColor: Expected = {.2f,.4f,.6f}; break;
						case IdType::MaterialAO: Expected = FVector3f(.8f); break;
						case IdType::Metallic: Expected = FVector3f(.2f); break;
						case IdType::Specular: Expected = FVector3f(Extent == 8 ? .5f : .8f); break;
						case IdType::Roughness: Expected = FVector3f(.4f); break;
						case IdType::WorldNormal: Expected = {1,0,-1.f/254}; break;
						case IdType::GeometricNormal: Expected = {-1,0,-1.f/254}; break;
						case IdType::ShadingModelID: Expected.x = Extent == 8 ? 1.f : 2.f; break;
						default: FAIL() << "Missing reference pixel";
						}
					}
					if (Id == IdType::WorldNormal || Id == IdType::GeometricNormal) Expected += FVector3f(1);
					for (uint32 C = 0; C < 3; ++C) EXPECT_NEAR(Channel(C), Expected[C], .002f);
					EXPECT_NEAR(Channel(3), .5f, .002f);
					continue;
				}
				if (HasNumericInputs)
				{
					const std::array Scene{float(X + 2) / Extent, float(Y + 1) / Extent, .25f};
					for (uint32 C = 0; C < 3; ++C)
					{
						const float Expected = MaterialMode == Packed
							? Scene[C] + .125f * (NumericReference[C] - Scene[C])
							: NumericReference[C] * Scene[C];
						EXPECT_NEAR(Channel(C), Expected, .002f);
					}
					EXPECT_NEAR(Channel(3), .5f, .002f);
					continue;
				}
				if (GenericDepth)
				{
					const float Expected = MaterialMode == Raw ? Device : Clear ? 0.f : 4.f;
					for (uint32 C = 0; C < 3; ++C) EXPECT_NEAR(Channel(C), Expected, .002f);
					EXPECT_NEAR(Channel(3), .5f, .002f);
					continue;
				}
				EXPECT_NEAR(Channel(0),Depth ? Device : (MaterialMode == 2 ? 4.f : MaterialMode == 3 ? 3.5f : MaterialMode == 4 ? 2.f : float(X+2))/Extent,.002f);
				EXPECT_NEAR(Channel(1),Depth ? (Clear ? 0.f : 1.1f/(.35f+(-.1f)*(MaterialMode == 5 ? .25f : (float(X)+.5f)/2.f-1.f))) : (MaterialMode == 2 ? 3.f : MaterialMode == 3 ? 2.5f : MaterialMode == 4 ? 4.f : float(Y+1))/Extent,.01f);
				EXPECT_NEAR(Channel(2),Depth ? (Clear ? 0.f : 1.f) : .25f,.002f); EXPECT_NEAR(Channel(3),.5f,.002f); }
			Commands.GetExecutor().SubmitEndFrame();
		}
		Allocator.Release_RenderThread(); Geometry.ReleaseResources_RenderThread();
	}); FlushRenderingCommands();
}
