#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeTaskEnvironment.h"
#include "NativeAssetEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "NativeTestSupport.h"
#include "Shader/ShaderCompilingManager.h"
#include "Shader/Shader.h"
#include "MetalShaderFormat.h"
#include <gtest/gtest.h>

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, FProductionTaskEnvironment, FAssetEnvironment, FAuthoredShaderEnvironment> Environments;
}

namespace
{
	using namespace Durin;

	// Variant 0 removes only the order constraint from the actual emitted stage.
	// Both variants keep the translator's precise remainder and binding remap.
	struct FStage
	{
		std::array<id<MTLFunction>, 2> Functions{};
		std::map<std::string, NSUInteger> Slots;
	};

	void Compile(id<MTLDevice> Device, const char* Path, const char* Entry, EShaderFrequency Frequency, FStage& Stage)
	{
		FShaderCompileOptions Options(MetalShaderTarget);
		Options.EntryPoints = {Entry};
		Options.Frequencies = {Frequency};
		FShaderType Policy(std::string("Reassociation") + Entry, Path, Frequency, Entry);
		Policy.ApplyParameterCompilationEnvironment(Options);
		Options.VirtualShaderPath = Path;
		const auto Output = FShaderCompilingManager::Get().CompileMountedSync(Options);
		ASSERT_TRUE(Output) << FormatShaderCompilerErrors(Output.Errors);
		ASSERT_EQ(Output.CompiledShaders.size(), 1u);
		const auto& Code = Output.CompiledShaders.front().GetShaderCode();
		const auto Map = ShaderFormat::DecodeMetalMetadata(Frequency, Code->PlatformData.GetBytes());
		ASSERT_TRUE(Map);
		const auto& Parameters = Output.CompiledShaders.front().GetParameterMap();
		Parameters.ForEachParameter([&](const auto& Name, const FParameterAllocation& Resource) {
			const auto Binding = std::ranges::find_if(Map->Bindings, [&](const auto& Item) {
				return Item.SetIndex == Resource.SetIndex && Item.BindingIndex == Resource.BaseIndex;
			});
			ASSERT_NE(Binding, Map->Bindings.end());
			Stage.Slots.emplace(Name, Binding->Slot);
		});
		const std::string Source(reinterpret_cast<const char*>(Code.GetCode().data()), Code.GetCode().size());
		constexpr std::string_view Order = "#pragma clang fp reassociate(off)";
		const auto Offset = Source.find(Order);
		ASSERT_NE(Offset, std::string::npos);
		ASSERT_EQ(Source.find(Order, Offset + Order.size()), std::string::npos);
		auto Settings = [MTLCompileOptions new];
		Settings.languageVersion = MTLLanguageVersion2_0;
		for (int Variant : {0, 1})
		{
			auto Text = Source;
			if (Variant == 0) Text.erase(Offset, Order.size());
			NSError* Error = nil;
			auto Library = [Device newLibraryWithSource:[NSString stringWithUTF8String:Text.c_str()] options:Settings error:&Error];
			ASSERT_NE(Library, nil) << Error.localizedDescription.UTF8String;
			Stage.Functions[Variant] = [Library newFunctionWithName:[NSString stringWithUTF8String:Code->BinaryEntryPoint.c_str()]];
			ASSERT_NE(Stage.Functions[Variant], nil);
		}
	}

	auto MakeTexture(id<MTLDevice> Device, NSUInteger W, NSUInteger H, bool Cube, MTLTextureUsage Usage) -> id<MTLTexture>
	{
		auto Desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float width:W height:H mipmapped:Cube];
		if (Cube) Desc.textureType = MTLTextureTypeCube;
		Desc.storageMode = MTLStorageModeShared;
		Desc.usage = Usage;
		auto Texture = [Device newTextureWithDescriptor:Desc];
		if (Usage == MTLTextureUsageShaderRead)
		{
			std::vector<_Float16> Data(W * H * 4);
			for (NSUInteger Face = 0; Face < (Cube ? 6u : 1u); ++Face)
			{
				for (NSUInteger Y = 0; Y < H; ++Y)
					for (NSUInteger X = 0; X < W; ++X)
					{
						auto* Pixel = Data.data() + (Y * W + X) * 4;
						Pixel[0] = float(X) / W * 3.f;
						Pixel[1] = float(Y) / H + Face * .25f;
						Pixel[2] = ((X / 13 + Y / 9) & 1) ? 4.f : .01f;
						Pixel[3] = 1;
					}
				[Texture replaceRegion:MTLRegionMake2D(0, 0, W, H) mipmapLevel:0 slice:Face withBytes:Data.data()
					bytesPerRow:W * 8 bytesPerImage:W * H * 8];
			}
		}
		return Texture;
	}

	void ReadTarget(id<MTLTexture> Target, std::vector<_Float16>& Image)
	{
		for (NSUInteger Mip = 0; Mip < Target.mipmapLevelCount; ++Mip)
		{
			const auto W = Target.width >> Mip, H = Target.height >> Mip;
			for (NSUInteger Face = 0; Face < (Target.textureType == MTLTextureTypeCube ? 6u : 1u); ++Face)
			{
				const auto Offset = Image.size();
				Image.resize(Offset + W * H * 4);
				[Target getBytes:Image.data() + Offset bytesPerRow:W * 8 bytesPerImage:W * H * 8
					fromRegion:MTLRegionMake2D(0, 0, W, H) mipmapLevel:Mip slice:Face];
			}
		}
	}

	void CompareOutput(const char* Name, const std::filesystem::path& Path,
		std::span<const _Float16> Reference, std::span<const _Float16> Pixels)
	{
		float MaxError = 0, Min = INFINITY, Max = -INFINITY, OrderedMin = INFINITY, OrderedMax = -INFINITY;
		ASSERT_EQ(Reference.size(), Pixels.size());
		size_t Changed = 0;
		for (size_t I = 0; I < Pixels.size(); ++I)
		{
			const float A = Reference[I], B = Pixels[I];
			if (!std::isfinite(A) || !std::isfinite(B)) FAIL() << "Nonfinite channel " << I;
			if (I % 4 == 0)
			{
				Min = std::min(Min, A);
				Max = std::max(Max, A);
				OrderedMin = std::min(OrderedMin, B);
				OrderedMax = std::max(OrderedMax, B);
			}
			MaxError = std::max(MaxError, std::abs(A - B));
			Changed += A != B;
		}
		EXPECT_GT(Max, Min);
		EXPECT_GT(OrderedMax, OrderedMin);
		std::ofstream Stats(Path / "output.csv");
		Stats << "channels,changed,max_abs\n" << Pixels.size() << ',' << Changed << ',' << MaxError << '\n';
		std::cout << std::format("[Metal] {} changed {}/{} channels, max absolute error {}\n", Name, Changed, Pixels.size(), MaxError);
		Stats.close();
		ASSERT_TRUE(Stats);
	}

	template<typename TEncode>
	void Measure(id<MTLCommandQueue> Queue, const char* Name, id<MTLTexture> Target, TEncode Encode)
	{
		const auto Path = Testing::CreateTestFixtureDirectory(Name);
		std::ofstream CSV(Path / "pairs.csv");
		ASSERT_TRUE(CSV);
		CSV.precision(12);
		CSV << "round,pair,first_ordered,default_us,ordered_us\n";
		std::vector<_Float16> Reference, Pixels;
		constexpr int Warmup = 30, Samples = 120;
		for (int Round = 0; Round < 3; ++Round)
		{
			std::array<double, Samples> Default{}, Ordered{}, Delta{};
			const auto FirstVariant = [Round](int Pair) { return int((Round + Pair) % 2 != 0); };
			for (int Pair = -Warmup; Pair < Samples; ++Pair)
			{
				const int First = FirstVariant(Pair);
				double Times[2]{};
				for (int Variant : {First, 1 - First})
				{
					@autoreleasepool
					{
						auto Command = [Queue commandBuffer];
						Encode(Command, Variant);
						[Command commit];
						[Command waitUntilCompleted];
						ASSERT_EQ(Command.status, MTLCommandBufferStatusCompleted) << Command.error.localizedDescription.UTF8String;
						ASSERT_GT(Command.GPUStartTime, 0.0);
						ASSERT_GT(Command.GPUEndTime, Command.GPUStartTime);
						Times[Variant] = (Command.GPUEndTime - Command.GPUStartTime) * 1.e6;
						if (Round == 0 && Pair == -Warmup)
							ReadTarget(Target, Variant ? Pixels : Reference);
					}
				}
				if (Pair < 0) continue;
				Default[Pair] = Times[0];
				Ordered[Pair] = Times[1];
				Delta[Pair] = (Times[1] / Times[0] - 1) * 100;
			}
			for (int Pair = 0; Pair < Samples; ++Pair)
				CSV << Round << ',' << Pair << ',' << FirstVariant(Pair) << ',' << Default[Pair] << ',' << Ordered[Pair] << '\n';
			for (auto* Values : {&Default, &Ordered, &Delta}) std::ranges::sort(*Values);
			constexpr int Median = Samples / 2 - 1, P95 = Samples * 95 / 100 - 1;
			std::cout << std::format("[Metal] {} round {} GPU us median/p95 default {:.2f}/{:.2f} ordered {:.2f}/{:.2f} paired median {:+.2f}%\n",
				Name, Round, Default[Median], Default[P95], Ordered[Median], Ordered[P95], Delta[Median]);
		}
		CSV.close();
		ASSERT_TRUE(CSV);
		CompareOutput(Name, Path, Reference, Pixels);
	}

	TEST(FMetalShaderTranslationTests, PostProcessFiniteChecksCompileAlongsideMetalBuiltins)
	{
		@autoreleasepool
		{
			auto Device = MTLCreateSystemDefaultDevice();
			ASSERT_NE(Device, nil);
			// Display mapping and alpha use scalar isfinite, bloom uses float3.
			for (const auto* Entry : {"FXAAFragmentMain", "CopyFragmentMain", "BloomFragmentMain"})
			{
				SCOPED_TRACE(Entry);
				FStage Fragment;
				Compile(Device, "/Engine/PostProcess", Entry, EShaderFrequency::Fragment, Fragment);
			}
		}
	}

	TEST(FMetalReassociationTests, PostProcess)
	{
		@autoreleasepool
		{
			auto Device = MTLCreateSystemDefaultDevice();
			ASSERT_NE(Device, nil);
			auto Queue = [Device newCommandQueue];
			constexpr NSUInteger W = 1920, H = 1080;
			auto Scene = MakeTexture(Device, W, H, false, MTLTextureUsageShaderRead);
			auto Target = MakeTexture(Device, W, H, false, MTLTextureUsageRenderTarget);
			ASSERT_TRUE(Scene && Target && Queue);
			auto Desc = [MTLSamplerDescriptor new];
			Desc.minFilter = Desc.magFilter = MTLSamplerMinMagFilterLinear;
			auto Sampler = [Device newSamplerStateWithDescriptor:Desc];
			ASSERT_NE(Sampler, nil);
			const float View[] = {1.f / W, 1.f / H, 1, 0, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 0};
			const float Triangle[] = {-1, -1, 0, 0, 3, -1, 2, 0, -1, 3, 0, 2};
			auto Layout = [MTLVertexDescriptor vertexDescriptor];
			for (NSUInteger I = 0; I < 2; ++I)
			{
				Layout.attributes[I].format = MTLVertexFormatFloat2;
				Layout.attributes[I].offset = I * 8;
				Layout.attributes[I].bufferIndex = 0;
			}
			Layout.layouts[0].stride = 16;
			auto Pass = [MTLRenderPassDescriptor renderPassDescriptor];
			Pass.colorAttachments[0].texture = Target;
			Pass.colorAttachments[0].loadAction = MTLLoadActionDontCare;
			Pass.colorAttachments[0].storeAction = MTLStoreActionStore;
			FStage Vertex;
			ASSERT_NO_FATAL_FAILURE(Compile(Device, "/Engine/PostProcess", "VertexMain", EShaderFrequency::Vertex, Vertex));
			for (const auto* Entry : {"CopyFragmentMain", "FXAAFragmentMain"})
			{
				FStage Fragment;
				ASSERT_NO_FATAL_FAILURE(Compile(Device, "/Engine/PostProcess", Entry, EShaderFrequency::Fragment, Fragment));
				std::array<id<MTLRenderPipelineState>, 2> Pipelines{};
				for (int I : {0, 1})
				{
					auto PSO = [MTLRenderPipelineDescriptor new];
					PSO.vertexDescriptor = Layout;
					PSO.vertexFunction = Vertex.Functions[I];
					PSO.fragmentFunction = Fragment.Functions[I];
					PSO.colorAttachments[0].pixelFormat = Target.pixelFormat;
					NSError* Error = nil;
					Pipelines[I] = [Device newRenderPipelineStateWithDescriptor:PSO error:&Error];
					ASSERT_NE(Pipelines[I], nil) << Error.localizedDescription.UTF8String;
				}
				Measure(Queue, Entry, Target, [&](id<MTLCommandBuffer> Command, int I) {
					auto Encoder = [Command renderCommandEncoderWithDescriptor:Pass];
					[Encoder setRenderPipelineState:Pipelines[I]];
					[Encoder setVertexBytes:Triangle length:sizeof(Triangle) atIndex:0];
					[Encoder setFragmentBytes:View length:sizeof(View) atIndex:Fragment.Slots.at("View")];
					[Encoder setFragmentTexture:Scene atIndex:Fragment.Slots.at("SceneColor")];
					[Encoder setFragmentTexture:Scene atIndex:Fragment.Slots.at("Bloom")];
					[Encoder setFragmentSamplerState:Sampler atIndex:Fragment.Slots.at("SceneColorSampler")];
					[Encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
					[Encoder endEncoding];
				});
			}
		}
	}

	TEST(FMetalReassociationTests, SkyLighting)
	{
		@autoreleasepool
		{
			auto Device = MTLCreateSystemDefaultDevice();
			ASSERT_NE(Device, nil);
			auto Queue = [Device newCommandQueue];
			constexpr NSUInteger Size = 128;
			auto Source = MakeTexture(Device, Size, Size, true, MTLTextureUsageShaderRead);
			ASSERT_TRUE(Source && Queue);
			auto Upload = [Queue commandBuffer];
			auto Blit = [Upload blitCommandEncoder];
			[Blit generateMipmapsForTexture:Source];
			[Blit endEncoding];
			[Upload commit];
			[Upload waitUntilCompleted];
			ASSERT_EQ(Upload.status, MTLCommandBufferStatusCompleted);
			auto Desc = [MTLSamplerDescriptor new];
			Desc.minFilter = Desc.magFilter = MTLSamplerMinMagFilterLinear;
			Desc.mipFilter = MTLSamplerMipFilterLinear;
			auto Sampler = [Device newSamplerStateWithDescriptor:Desc];
			ASSERT_NE(Sampler, nil);
			for (bool Cube : {true, false})
			{
				FStage Compute;
				ASSERT_NO_FATAL_FAILURE(Compile(Device, "/Engine/SkyLighting", Cube ? "ComputeMain" : "IntegrateBrdf",
					EShaderFrequency::Compute, Compute));
				std::array<id<MTLComputePipelineState>, 2> Pipelines{};
				for (int I : {0, 1})
				{
					NSError* Error = nil;
					Pipelines[I] = [Device newComputePipelineStateWithFunction:Compute.Functions[I] error:&Error];
					ASSERT_NE(Pipelines[I], nil) << Error.localizedDescription.UTF8String;
				}
				auto Target = MakeTexture(Device, Size, Size, Cube, MTLTextureUsageShaderWrite);
				ASSERT_NE(Target, nil);
				struct FDispatch
				{
					id<MTLTexture> Output;
					struct { uint32 Dispatch[4]; float Filter[4]; } Params;
				};
				std::vector<FDispatch> Passes;
				for (uint32 Mip = 0; Mip < Target.mipmapLevelCount; ++Mip)
				for (uint32 Face = 0; Face < (Cube ? 6u : 1u); ++Face)
				{
					auto View = Cube ? [Target newTextureViewWithPixelFormat:Target.pixelFormat textureType:MTLTextureType2D
						levels:NSMakeRange(Mip, 1) slices:NSMakeRange(Face, 1)] : Target;
					ASSERT_NE(View, nil);
					Passes.push_back({View, {{1u, Face, uint32(Size >> Mip), 128u},
						{Cube ? float(Mip) / float(Target.mipmapLevelCount - 1) : 0.f, Size, float(Source.mipmapLevelCount), 0}}});
				}
				Measure(Queue, Cube ? "SpecularPrefilter" : "BrdfIntegration", Target,
					[&](id<MTLCommandBuffer> Command, int I) {
						auto Encoder = [Command computeCommandEncoder];
						[Encoder setComputePipelineState:Pipelines[I]];
						if (Cube)
						{
							[Encoder setTexture:Source atIndex:Compute.Slots.at("Source")];
							[Encoder setSamplerState:Sampler atIndex:Compute.Slots.at("SourceSampler")];
						}
						for (const auto& Pass : Passes)
						{
							[Encoder setTexture:Pass.Output atIndex:Compute.Slots.at("Output")];
							if (Cube) [Encoder setBytes:&Pass.Params length:sizeof(Pass.Params) atIndex:Compute.Slots.at("Params")];
							const auto Groups = (Pass.Output.width + 7) / 8;
							[Encoder dispatchThreadgroups:MTLSizeMake(Groups, Groups, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
						}
						[Encoder endEncoding];
					});
			}
		}
	}

	// A compute-stage exemption must also preserve large-world visibility.
	TEST(FMetalReassociationTests, SplitOriginCulling)
	{
		@autoreleasepool
		{
			auto Device = MTLCreateSystemDefaultDevice();
			ASSERT_NE(Device, nil);
			auto Queue = [Device newCommandQueue];
			ASSERT_NE(Queue, nil);
			FStage Stage;
			ASSERT_NO_FATAL_FAILURE(Compile(Device, "/Engine/InstanceCulling", "CullMain", EShaderFrequency::Compute, Stage));
			// Two instances share the high part. Only the first is inside x <= 4.
			constexpr float High = 1207959552.f;
			const uint32 Batch[2] = {1, 0}, Item[2] = {2, 0}, Dispatch[4] = {1};
			const struct { float Planes[6][4], Origin[4], Low[4]; uint32 Counts[4]; } View{
				{{-1, 0, 0, 4}}, {High, 0, 0, 1.e-9f}, {2, 0, 0, 1}, {0, 1, 0, 0}};
			float Instances[2][18][4]{};
			for (int Index : {0, 1})
			{
				Instances[Index][12][0] = High;
				Instances[Index][13][0] = Index ? 18.f : 2.f;
				Instances[Index][14][0] = -.25f;
				Instances[Index][14][3] = 1;
				Instances[Index][15][0] = .25f;
			}
			for (int I : {0, 1})
			{
				NSError* Error = nil;
				auto Pipeline = [Device newComputePipelineStateWithFunction:Stage.Functions[I] error:&Error];
				ASSERT_NE(Pipeline, nil) << Error.localizedDescription.UTF8String;
				const uint32 Args[5] = {3};
				auto Indirect = [Device newBufferWithBytes:Args length:sizeof(Args) options:MTLResourceStorageModeShared];
				const uint32 Empty[2] = {UINT32_MAX, UINT32_MAX};
				auto Visible = [Device newBufferWithBytes:Empty length:sizeof(Empty) options:MTLResourceStorageModeShared];
				ASSERT_TRUE(Indirect && Visible);
				auto Command = [Queue commandBuffer];
				auto Encoder = [Command computeCommandEncoder];
				[Encoder setComputePipelineState:Pipeline];
				const auto Bind = [&](const char* Name, const auto& Data) {
					auto Buffer = [Device newBufferWithBytes:&Data length:sizeof(Data) options:MTLResourceStorageModeShared];
					ASSERT_NE(Buffer, nil);
					[Encoder setBuffer:Buffer offset:0 atIndex:Stage.Slots.at(Name)];
				};
				ASSERT_NO_FATAL_FAILURE(Bind("BatchBuffer", Batch));
				ASSERT_NO_FATAL_FAILURE(Bind("ItemBuffer", Item));
				ASSERT_NO_FATAL_FAILURE(Bind("Dispatch", Dispatch));
				ASSERT_NO_FATAL_FAILURE(Bind("CullingViews", View));
				ASSERT_NO_FATAL_FAILURE(Bind("InstanceSceneData", Instances));
				[Encoder setBuffer:Indirect offset:0 atIndex:Stage.Slots.at("IndirectArguments")];
				[Encoder setBuffer:Visible offset:0 atIndex:Stage.Slots.at("VisibleInstances")];
				[Encoder dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
				[Encoder endEncoding];
				[Command commit];
				[Command waitUntilCompleted];
				ASSERT_EQ(Command.status, MTLCommandBufferStatusCompleted) << Command.error.localizedDescription.UTF8String;
				const auto Count = static_cast<const uint32*>(Indirect.contents)[1];
				const auto First = static_cast<const uint32*>(Visible.contents)[0];
				std::cout << "[Metal] culling ordered=" << I << " visible=" << Count << " first=" << First << '\n';
				if (I == 1)
				{
					ASSERT_EQ(Count, 1u);
					EXPECT_EQ(First, 0u);
				}
			}
		}
	}
}
