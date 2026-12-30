#include "../../MaterialTestGraph.h"
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "InstanceUniformShaderParameters.h"
#include "PrimitiveSceneShaderData.h"
#include "ShaderCore.h"
#include "Materials/MaterialShaderMap.h"
#include "Shader/Shader.h"
#include "Materials/MaterialParameterValues.h"
#include "Materials/MaterialRenderTypes.h"
#include "MetalShaderFormat.h"
#include "Renderers/ViewUniformBuffer.h"

#include <gtest/gtest.h>

namespace
{
	auto CompileTestMaterial(bool bTextured, Durin::EMaterialShadingModel ShadingModel)
		-> std::shared_ptr<const Durin::FMaterialShaderMap>
	{
		using namespace Durin;
		Testing::FMaterialTestGraph Graph;
		Graph.Config.Properties.ShadingModel = ShadingModel;
		auto& Color = Graph.Outputs.Get(ShadingModel == EMaterialShadingModel::Unlit
			? EMaterialProperty::MP_EmissiveColor : EMaterialProperty::MP_BaseColor);
		if (!bTextured) Color.SetConstant({.5f, .5f, .5f});
		else
		{
			Graph.Config.Properties.BlendMode = EMaterialBlendMode::Masked;
			Color.Connection = {Testing::AddTintedTexture(Graph)};
			Graph.Outputs.Get(EMaterialProperty::MP_OpacityMask).Connection = {Graph.Parameter("mask")};
		}
		return Graph.Compile();
	}

	auto LoadFunction(id<MTLDevice> Device, const Durin::FShaderCode& Shader) -> id<MTLFunction>
	{
		EXPECT_EQ(Shader.GetTarget(), Durin::MetalShaderTarget);
		NSString* Source = [[NSString alloc] initWithBytes:Shader.GetCode().data()
			length:Shader.GetCode().size() encoding:NSUTF8StringEncoding];
		if (!Source) return nil;
		NSError* Error = nil;
		id<MTLLibrary> Library = [Device newLibraryWithSource:Source options:nil error:&Error];
		if (!Library) ADD_FAILURE() << [[Error description] UTF8String];
		return [Library newFunctionWithName:[NSString stringWithUTF8String:Shader->BinaryEntryPoint.c_str()]];
	}
}

TEST(FMetalMaterialQualificationTests, ProductionMaterialMslLoadsEveryStage)
{
	@autoreleasepool
	{
		id<MTLDevice> Device = MTLCreateSystemDefaultDevice();
		ASSERT_NE(Device, nil);
		for (const bool bTextured : {false, true})
		{
			const auto Compiled = CompileTestMaterial(bTextured, bTextured
				? Durin::EMaterialShadingModel::DefaultLit : Durin::EMaterialShadingModel::Unlit);
			ASSERT_TRUE(Compiled);
			const auto Stages = Compiled->GetResource()->GetStages();
			ASSERT_FALSE(Stages.empty());
			for (const auto& Shader : Stages)
			{
				SCOPED_TRACE(Shader->SourceEntryPoint);
				id<MTLFunction> Function = LoadFunction(Device, Shader);
				ASSERT_NE(Function, nil);
				EXPECT_EQ(Function.functionType,
					Shader->Frequency == Durin::EShaderFrequency::Vertex
						? MTLFunctionTypeVertex : MTLFunctionTypeFragment);
			}
		}
	}
}

TEST(FMetalMaterialQualificationTests, ProductionLitAndUnlitMaterialDrawProduceCheckedPixels)
{
	@autoreleasepool
	{
		for (const bool bLit : {false, true})
		{
			SCOPED_TRACE(bLit ? "lit GBuffer" : "unlit color");
			const auto Compiled = CompileTestMaterial(false, bLit
				? Durin::EMaterialShadingModel::DefaultLit : Durin::EMaterialShadingModel::Unlit);
			ASSERT_TRUE(Compiled);
			const auto Stages = Compiled->GetResource()->GetStages();
			id<MTLDevice> Device = MTLCreateSystemDefaultDevice();
			ASSERT_NE(Device, nil);
			const auto Find = [&](std::string_view Entry) {
				return std::ranges::find(Stages, Entry, [](const auto& Product) { return Product->SourceEntryPoint; });
			};
			const auto VertexStage = Find("VertexMain");
			const auto FragmentStage = Find(bLit ? "GeometryFragmentMain" : "FragmentMain");
			ASSERT_NE(VertexStage, Stages.end());
			ASSERT_NE(FragmentStage, Stages.end());
			id<MTLFunction> VertexFunction = LoadFunction(Device, *VertexStage);
			id<MTLFunction> FragmentFunction = LoadFunction(Device, *FragmentStage);
			ASSERT_NE(VertexFunction, nil);
			ASSERT_NE(FragmentFunction, nil);

			MTLVertexDescriptor* VertexDesc = [MTLVertexDescriptor vertexDescriptor];
			const NSUInteger Offsets[8] = {0, 16, 32, 48, 56, 64, 72, 80};
			const MTLVertexFormat Formats[8] = {MTLVertexFormatFloat3,
				MTLVertexFormatFloat4, MTLVertexFormatFloat4,
				MTLVertexFormatFloat2, MTLVertexFormatFloat2,
				MTLVertexFormatFloat2, MTLVertexFormatFloat2,
				MTLVertexFormatFloat4};
			for (NSUInteger Index = 0; Index < 8; ++Index)
			{
				VertexDesc.attributes[Index].format = Formats[Index];
				VertexDesc.attributes[Index].offset = Offsets[Index];
				VertexDesc.attributes[Index].bufferIndex = 2;
			}
			VertexDesc.attributes[8].format = MTLVertexFormatUInt;
			VertexDesc.attributes[8].bufferIndex = 5;
			VertexDesc.layouts[5].stride = sizeof(uint32_t);
			VertexDesc.layouts[5].stepFunction = MTLVertexStepFunctionPerInstance;
			VertexDesc.layouts[5].stepRate = 1;
			VertexDesc.layouts[2].stride = 96;
			VertexDesc.layouts[2].stepFunction = MTLVertexStepFunctionPerVertex;
			MTLRenderPipelineDescriptor* PipelineDesc = [MTLRenderPipelineDescriptor new];
			PipelineDesc.vertexFunction = VertexFunction;
			PipelineDesc.fragmentFunction = FragmentFunction;
			PipelineDesc.vertexDescriptor = VertexDesc;
			for (NSUInteger Index = 0; Index < (bLit ? 4u : 1u); ++Index)
				PipelineDesc.colorAttachments[Index].pixelFormat = MTLPixelFormatRGBA8Unorm;
			NSError* Error = nil;
			id<MTLRenderPipelineState> Pipeline = [Device
				newRenderPipelineStateWithDescriptor:PipelineDesc error:&Error];
			ASSERT_NE(Pipeline, nil) << [[Error description] UTF8String];

			struct FVertex
			{
				float Position[3], Padding;
				float Normal[4], Tangent[4], UV[4][2], Color[4];
			};
			static_assert(sizeof(FVertex) == 96);
			FVertex Vertices[3] = {};
			Vertices[0].Position[0] = -1; Vertices[0].Position[1] = -1;
			Vertices[1].Position[0] = 3; Vertices[1].Position[1] = -1;
			Vertices[2].Position[0] = -1; Vertices[2].Position[1] = 3;
			for (auto& Vertex : Vertices)
			{
				Vertex.Normal[2] = 1;
				Vertex.Tangent[0] = 1;
				Vertex.Tangent[3] = 1;
				Vertex.Color[0] = Vertex.Color[1] = Vertex.Color[2] = Vertex.Color[3] = 1;
			}
			const auto Primitive = Durin::FPrimitiveUniformShaderParametersBuilder()
				.InstanceSceneData(0, 1).Build(Durin::FMatrix(1.0));
			ASSERT_TRUE(Primitive);
			const auto Instance = Durin::FInstanceSceneShaderData::FromPrimitive(*Primitive, 0, 0);
			const Durin::FPrimitiveCustomData Payload{};
			const uint32_t InstanceId = 0;
			id<MTLBuffer> VertexBuffer = [Device newBufferWithBytes:Vertices
				length:sizeof(Vertices) options:MTLResourceStorageModeShared];
			ASSERT_NE(VertexBuffer, nil);
			MTLTextureDescriptor* TargetDesc = [MTLTextureDescriptor
				texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
				width:1 height:1 mipmapped:NO];
			TargetDesc.storageMode = MTLStorageModeShared;
			TargetDesc.usage = MTLTextureUsageRenderTarget;
			std::array<id<MTLTexture>, 4> Targets{};
			for (NSUInteger Index = 0; Index < (bLit ? 4u : 1u); ++Index)
			{
				Targets[Index] = [Device newTextureWithDescriptor:TargetDesc];
				ASSERT_NE(Targets[Index], nil);
			}
			MTLRenderPassDescriptor* Pass = [MTLRenderPassDescriptor renderPassDescriptor];
			for (NSUInteger Index = 0; Index < (bLit ? 4u : 1u); ++Index)
			{
				Pass.colorAttachments[Index].texture = Targets[Index];
				Pass.colorAttachments[Index].loadAction = MTLLoadActionClear;
				Pass.colorAttachments[Index].storeAction = MTLStoreActionStore;
				Pass.colorAttachments[Index].clearColor = MTLClearColorMake(0, 0, 0, 0);
			}
			const Durin::RendererPrivate::FMaterialViewUniform ViewUniform{};
			id<MTLBuffer> ViewBuffer = [Device newBufferWithBytes:&ViewUniform
				length:sizeof(ViewUniform) options:MTLResourceStorageModeShared];
			ASSERT_NE(ViewBuffer, nil);
			id<MTLCommandQueue> Queue = [Device newCommandQueue];
			ASSERT_NE(Queue, nil);
			id<MTLCommandBuffer> Command = [Queue commandBuffer];
			id<MTLRenderCommandEncoder> Encoder = [Command renderCommandEncoderWithDescriptor:Pass];
			ASSERT_NE(Encoder, nil);
			[Encoder setRenderPipelineState:Pipeline];
			[Encoder setFrontFacingWinding:MTLWindingCounterClockwise];
			[Encoder setVertexBuffer:VertexBuffer offset:0 atIndex:2];
			[Encoder setVertexBytes:&InstanceId length:sizeof(InstanceId) atIndex:5];
			for (const auto& Stage : {*VertexStage, *FragmentStage})
			{
				const auto Map = Durin::ShaderFormat::DecodeMetalMetadata(Stage->Frequency, Stage->PlatformData.GetBytes());
				ASSERT_TRUE(Map);
				for (const auto& Binding : Map->Bindings)
				{
					const auto Resource = std::ranges::find_if(Stage->Descriptors, [&](const auto& D) {
						return D.SetIndex == Binding.SetIndex && D.BindingIndex == Binding.BindingIndex;
					});
					ASSERT_NE(Resource, Stage->Descriptors.end());
					if (Resource->Name == "MaterialView")
					{
						if (Stage->Frequency == Durin::EShaderFrequency::Vertex)
							[Encoder setVertexBuffer:ViewBuffer offset:0 atIndex:Binding.Slot];
						else [Encoder setFragmentBuffer:ViewBuffer offset:0 atIndex:Binding.Slot];
					}
					else if (Resource->Name == "GPUScenePrimitiveSceneData")
						[Encoder setVertexBytes:&*Primitive length:sizeof(*Primitive) atIndex:Binding.Slot];
					else if (Resource->Name == "GPUSceneInstanceSceneData")
						[Encoder setVertexBytes:&Instance length:sizeof(Instance) atIndex:Binding.Slot];
					else if (Resource->Name == "GPUSceneInstancePayloadData")
						[Encoder setVertexBytes:&Payload length:sizeof(Payload) atIndex:Binding.Slot];
					else FAIL() << Resource->Name;
				}
			}
			[Encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
			[Encoder endEncoding];
			[Command commit];
			[Command waitUntilCompleted];
			ASSERT_EQ(Command.status, MTLCommandBufferStatusCompleted)
				<< [[Command.error description] UTF8String];
			uint8_t Pixel[4] = {};
			[Targets[0] getBytes:Pixel bytesPerRow:sizeof(Pixel)
				fromRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0];
			EXPECT_NEAR(Pixel[0], 128, 1);
			EXPECT_NEAR(Pixel[1], 128, 1);
			EXPECT_NEAR(Pixel[2], 128, 1);
			EXPECT_EQ(Pixel[3], 255);
			if (bLit)
			{
				const std::array<std::array<int, 4>, 3> Expected{{
					{{128, 128, 128, 128}}, {{0, 128, 128, 1}}, {{0, 0, 0, 255}}}};
				for (NSUInteger TargetIndex = 1; TargetIndex < 4; ++TargetIndex)
				{
					[Targets[TargetIndex] getBytes:Pixel bytesPerRow:sizeof(Pixel)
						fromRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0];
					for (int Channel = 0; Channel < 4; ++Channel)
						EXPECT_NEAR(Pixel[Channel], Expected[TargetIndex - 1][Channel], 1)
							<< "GBuffer target " << TargetIndex << " channel " << Channel;
				}
			}
		}
	}
}

TEST(FMetalMaterialQualificationTests, MaskedMaterialSamplesTextureAndDiscardsBelowThreshold)
{
	@autoreleasepool
	{
		const auto Compiled = CompileTestMaterial(true, Durin::EMaterialShadingModel::Unlit);
		ASSERT_TRUE(Compiled);
		const auto Stages = Compiled->GetResource()->GetStages();
		const auto Stage = std::ranges::find(Stages, "FragmentMain", [](const auto& Product) { return Product->SourceEntryPoint; });
		ASSERT_NE(Stage, Stages.end());
		const auto& Shader = *Stage;
		const auto Map = Durin::ShaderFormat::DecodeMetalMetadata(Shader->Frequency, Shader->PlatformData.GetBytes());
		ASSERT_TRUE(Map);
		NSString* VertexSource = @"#include <metal_stdlib>\n"
			"using namespace metal;\n"
			"vertex float4 main0(uint index [[vertex_id]]) {\n"
			"  float2 positions[3] = {float2(-1,-1), float2(3,-1), float2(-1,3)};\n"
			"  return float4(positions[index], 0, 1);\n"
			"}\n";
		id<MTLDevice> Device = MTLCreateSystemDefaultDevice();
		ASSERT_NE(Device, nil);
		NSError* Error = nil;
		id<MTLLibrary> VertexLibrary = [Device newLibraryWithSource:VertexSource
			options:nil error:&Error];
		ASSERT_NE(VertexLibrary, nil) << [[Error description] UTF8String];
		MTLRenderPipelineDescriptor* PipelineDesc = [MTLRenderPipelineDescriptor new];
		PipelineDesc.vertexFunction = [VertexLibrary newFunctionWithName:@"main0"];
		PipelineDesc.fragmentFunction = LoadFunction(Device, Shader);
		ASSERT_NE(PipelineDesc.vertexFunction, nil);
		ASSERT_NE(PipelineDesc.fragmentFunction, nil);
		PipelineDesc.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
		id<MTLRenderPipelineState> Pipeline = [Device
			newRenderPipelineStateWithDescriptor:PipelineDesc error:&Error];
		ASSERT_NE(Pipeline, nil) << [[Error description] UTF8String];
		MTLTextureDescriptor* SampleDesc = [MTLTextureDescriptor
			texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
			width:1 height:1 mipmapped:NO];
		SampleDesc.storageMode = MTLStorageModeShared;
		SampleDesc.usage = MTLTextureUsageShaderRead;
		id<MTLTexture> Sample = [Device newTextureWithDescriptor:SampleDesc];
		ASSERT_NE(Sample, nil);
		const uint8_t Texel[4] = {128, 64, 255, 255};
		[Sample replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0
			withBytes:Texel bytesPerRow:sizeof(Texel)];
		MTLSamplerDescriptor* SamplerDesc = [MTLSamplerDescriptor new];
		SamplerDesc.minFilter = MTLSamplerMinMagFilterNearest;
		SamplerDesc.magFilter = MTLSamplerMinMagFilterNearest;
		id<MTLSamplerState> Sampler = [Device newSamplerStateWithDescriptor:SamplerDesc];
		ASSERT_NE(Sampler, nil);
		MTLTextureDescriptor* TargetDesc = [MTLTextureDescriptor
			texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
			width:1 height:1 mipmapped:NO];
		TargetDesc.storageMode = MTLStorageModeShared;
		TargetDesc.usage = MTLTextureUsageRenderTarget;
		id<MTLTexture> Target = [Device newTextureWithDescriptor:TargetDesc];
		ASSERT_NE(Target, nil);
		id<MTLCommandQueue> Queue = [Device newCommandQueue];
		ASSERT_NE(Queue, nil);
		for (const bool bDiscard : {false, true})
		{
			SCOPED_TRACE(bDiscard ? "masked fragment discarded" : "textured fragment retained");
			Durin::FMaterialUniformInputs Values(Compiled->GetUniformProgram());
			ASSERT_TRUE(Values.SetParameter(Compiled->FindParameterInput(Durin::EMaterialParameterType::Vector4, {.Name = "tint"}).value(), Durin::FMaterialParameterValue::MakeVector4({1, .5, .25, 1})));
			ASSERT_TRUE(Values.SetParameter(Compiled->FindParameterInput(Durin::EMaterialParameterType::Vector4, {.Name = "uv"}).value(), Durin::FMaterialParameterValue::MakeVector4({.5, .5, 0, 0})));
			ASSERT_TRUE(Values.SetParameter(Compiled->FindParameterInput(Durin::EMaterialParameterType::Scalar, {.Name = "mask"}).value(), bDiscard ? 0.f : 1.f));
			Durin::FMaterialRenderRepresentation Result;
			ASSERT_TRUE(Durin::FUniformExpressionSet::Evaluate(Compiled->GetUniformProgram(), Values, Result));
			const auto Uniform = Result.GetUniformPayload();
			id<MTLBuffer> UniformBuffer = [Device newBufferWithBytes:Uniform.data()
				length:Uniform.size() options:MTLResourceStorageModeShared];
			ASSERT_NE(UniformBuffer, nil);
			MTLRenderPassDescriptor* Pass = [MTLRenderPassDescriptor renderPassDescriptor];
			Pass.colorAttachments[0].texture = Target;
			Pass.colorAttachments[0].loadAction = MTLLoadActionClear;
			Pass.colorAttachments[0].storeAction = MTLStoreActionStore;
			Pass.colorAttachments[0].clearColor = MTLClearColorMake(0.1, 0.2, 0.3, 1);
			id<MTLCommandBuffer> Command = [Queue commandBuffer];
			id<MTLRenderCommandEncoder> Encoder = [Command renderCommandEncoderWithDescriptor:Pass];
			ASSERT_NE(Encoder, nil);
			[Encoder setRenderPipelineState:Pipeline];
			for (const auto& Binding : Map->Bindings)
			{
				switch (Binding.Type)
				{
				case Durin::ERHIBindingType::UniformBuffer: [Encoder setFragmentBuffer:UniformBuffer offset:0 atIndex:Binding.Slot]; break;
				case Durin::ERHIBindingType::Texture: [Encoder setFragmentTexture:Sample atIndex:Binding.Slot]; break;
				case Durin::ERHIBindingType::Sampler: [Encoder setFragmentSamplerState:Sampler atIndex:Binding.Slot]; break;
				default: FAIL() << "Unexpected masked material resource";
				}
			}
			[Encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
			[Encoder endEncoding];
			[Command commit];
			[Command waitUntilCompleted];
			ASSERT_EQ(Command.status, MTLCommandBufferStatusCompleted)
				<< [[Command.error description] UTF8String];
			uint8_t Pixel[4] = {};
			[Target getBytes:Pixel bytesPerRow:sizeof(Pixel)
				fromRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0];
			const int Expected[4] = {bDiscard ? 26 : 128, bDiscard ? 51 : 32,
				bDiscard ? 77 : 64, 255};
			for (int Index = 0; Index < 4; ++Index)
				EXPECT_NEAR(Pixel[Index], Expected[Index], 1);
		}
	}
}
