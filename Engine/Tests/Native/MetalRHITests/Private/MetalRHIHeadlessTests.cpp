#include "NativeRHIEnvironment.h"
#include "NativeTestEnvironmentVariable.h"
#include "NativeRHIExecutionTestSupport.h"
#include "ShaderFormat.h"
#include "RHITransition.h"
#include "MetalShaderFixture.h"
#include "MetalBuffer.h"
#include "MetalShaderStatistics.h"
#include "DynamicRHI.h"
#include "RHICommandList.h"
#include "RHIGlobals.h"
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#if DURIN_WITH_EDITOR
#include "RDG/RDG.h"
#include "RDG/RDGParameterStruct.h"
#include "Shader/Shader.h"
#include "Shader/IShaderBuildModule.h"
#include "Shader/ShaderData.h"
#include "Shader/ShaderCompilingManager.h"
#include "Modules/ModuleManager.h"
#endif

#include <gtest/gtest.h>

namespace
{
	using Durin::Testing::FScopedEnvironmentVariable;
	using namespace Durin;

	auto AttachmentShader(const char* Entry, EShaderFrequency Stage, uint32 Textures = 0)
	{
		constexpr std::string_view Source = R"(
			#include <metal_stdlib>
			using namespace metal;
			float4 point(uint i, float z, float edge) {
				float2 p[3] = {float2(-1,-1), float2(edge,-1), float2(-1,edge)};
				return float4(p[i], z, 1);
			}
			vertex float4 full(uint i [[vertex_id]]) { return point(i, 0.25, 3); }
			vertex float4 farDepth(uint i [[vertex_id]]) { return point(i, 0.75, 3); }
			vertex float4 wireTriangle(uint i [[vertex_id]]) { return point(i, 0.25, 1); }
			vertex float4 outside(uint i [[vertex_id]]) { return point(i, 1.5, 3); }
			vertex float4 halfScreen(uint i [[vertex_id]]) {
				// The vertical edge bisects column 3 even for a diagonal two-sample pattern.
				float2 p[3] = {float2(-1,-1), float2(-0.125,-1), float2(-0.125,3)};
				return float4(p[i], 0.25, 1);
			}
			fragment float4 white() { return 1.0; }
			fragment float4 planes(float4 p [[position]], depth2d<float, access::read> d [[texture(0)]],
				texture2d<uint, access::read> s [[texture(1)]]) {
				return float4(d.read(uint2(p.xy)), float(s.read(uint2(p.xy)).x)/255.0, 0, 1);
			}
			fragment float4 copyColor(float4 p [[position]], texture2d<float, access::read> c [[texture(0)]]) {
				return c.read(uint2(p.xy));
			})";
		auto Desc = FMetalShaderFixture::Create(Entry, Stage, std::as_bytes(std::span(Source)), FXxHash128::HashBuffer(Source));
		Desc.Target = MetalShaderTarget;
		Desc.CodeFormat = EShaderCodeFormat::MslSource;
		Desc.SetEntryPoint(Entry);
		for (uint32 i = 0; i < Textures; ++i) Desc.Bindings.push_back({0, i, ERHIBindingType::Texture, i, 1});
		Desc.RemapIdentity = ComputeMetalBindingRemapIdentity(Stage, Desc.Bindings);
		return GDynamicRHI->RHICreateShader(FinalizeMetalFixture(Desc));
	}
}

#if DURIN_WITH_EDITOR
static auto QualifyImGuiShaderBuild(const Durin::FShaderTargetIdentity& MetalTarget) -> void
{
	FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
	if (!Durin::GIsGameThreadIdInitialized)
	{
		Durin::GGameThreadId = Durin::FPlatformLTS::GetCurrentThreadId();
		Durin::GIsGameThreadIdInitialized = true;
	}
	ASSERT_TRUE(Durin::FModuleManager::Get().LoadModule("ShaderBuild"));
	auto* Builder = Durin::IShaderBuildModule::Get();
	ASSERT_NE(Builder, nullptr);
	Durin::FShaderCompileOptions Options(MetalTarget);
	Options.EntryPoints = {"VertexMain", "FragmentMain"};
	Options.Frequencies = {Durin::EShaderFrequency::Vertex,
		Durin::EShaderFrequency::Fragment};
    Durin::FShaderType Policy("ImGuiHeadlessPolicy", "/Engine/ImGui", Durin::EShaderFrequency::Vertex, "VertexMain");
    Policy.ApplyParameterCompilationEnvironment(Options);
	const auto MetalCompiled = Durin::FShaderCompilingManager::Get().CompileMountedSync("/Engine/ImGui", Options);
	ASSERT_TRUE(MetalCompiled) << Durin::FormatShaderCompilerErrors(MetalCompiled.Errors);
	ASSERT_EQ(MetalCompiled.CompiledShaders.size(), 2u);
	Options.Target = Durin::VulkanShaderTarget;
	const auto VulkanCompiled = Durin::FShaderCompilingManager::Get().CompileMountedSync("/Engine/ImGui", Options);
	ASSERT_TRUE(VulkanCompiled) << Durin::FormatShaderCompilerErrors(VulkanCompiled.Errors);
	ASSERT_EQ(VulkanCompiled.CompiledShaders.size(), 2u);
	std::array<Durin::FByteBuffer, 2> MetalPixels;
	for (const char* BackendName : {"metal", "vulkan"})
	{
		FScopedEnvironmentVariable SelectedBackend("DURIN_RHI_BACKEND", BackendName);
		const auto& Compiled = std::string_view(BackendName) == "metal"
			? MetalCompiled : VulkanCompiled;
		for (size_t ModeIndex = 0; ModeIndex < 2; ++ModeIndex)
		{
			const char* Mode = ModeIndex == 0 ? "inline" : "threaded";
			SCOPED_TRACE(BackendName);
			SCOPED_TRACE(Mode);
			FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", Mode);
			Durin::Testing::FScopedRHIEnvironment DeviceScope(Durin::ERHIInitializationMode::Headless);
			::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
				auto& Commands = Durin::FRHICommandListImmediate::Get();
				const auto ShaderStatsBefore = Durin::GetMetalShaderCreationStatistics();
				auto Vertex = Durin::GDynamicRHI->RHICreateShader(
					Durin::MakeShaderCreateDesc(Compiled.CompiledShaders[0]));
				auto Fragment = Durin::GDynamicRHI->RHICreateShader(
					Durin::MakeShaderCreateDesc(Compiled.CompiledShaders[1]));
				ASSERT_TRUE(Vertex);
				ASSERT_TRUE(Fragment);
				if (std::string_view(BackendName) == "metal" && MetalTarget == Durin::MetalLibraryShaderTarget)
				{
					const auto After = Durin::GetMetalShaderCreationStatistics();
					EXPECT_EQ(After.SourceCompileAttempts, ShaderStatsBefore.SourceCompileAttempts);
					EXPECT_EQ(After.BinaryLoadAttempts - ShaderStatsBefore.BinaryLoadAttempts, 2u);
					EXPECT_EQ(After.FunctionsCreated - ShaderStatsBefore.FunctionsCreated, 2u);
					auto MissingEntry = Compiled.CompiledShaders[0];
					MissingEntry.BinaryEntryPoint = "MissingBinaryEntry";
					MissingEntry.ShaderIdentity = Durin::ShaderFormat::ComputeShaderIdentity(MissingEntry);
					EXPECT_DEATH((void)(Durin::GDynamicRHI->RHICreateShader(Durin::MakeShaderCreateDesc(MissingEntry))), "RHI terminal failure");
					auto InvalidLibrary = Compiled.CompiledShaders[0];
					Durin::FByteBuffer Envelope(88);
					Envelope[0] = std::byte{'M'}; Envelope[1] = std::byte{'T'};
					Envelope[2] = std::byte{'L'}; Envelope[3] = std::byte{'B'}; Envelope[16] = std::byte{88};
					InvalidLibrary.Code = Durin::FSharedByteBuffer::Take(std::move(Envelope));
					InvalidLibrary.CodeHash = Durin::FXxHash128::HashBuffer(InvalidLibrary.Code);
					InvalidLibrary.ShaderIdentity = Durin::ShaderFormat::ComputeShaderIdentity(InvalidLibrary);
					ASSERT_TRUE(Durin::ShaderFormat::ValidateShaderCode(InvalidLibrary));
					EXPECT_DEATH((void)(Durin::GDynamicRHI->RHICreateShader(Durin::MakeShaderCreateDesc(InvalidLibrary))), "RHI terminal failure");
					EXPECT_EQ(Durin::GetMetalShaderCreationStatistics().SourceCompileAttempts, ShaderStatsBefore.SourceCompileAttempts);
				}
				struct FImGuiVertex
				{
					float Position[2];
					float UV[2];
					float Color[4];
				};
				// Top-half UI rectangle: asymmetric coverage exposes clip-space Y inversion.
				const FImGuiVertex Vertices[6] = {
					{{0, 0}, {0.5f, 0.5f}, {0.5f, 1, 1, 0.5f}},
					{{4, 0}, {0.5f, 0.5f}, {0.5f, 1, 1, 0.5f}},
					{{0, 2}, {0.5f, 0.5f}, {0.5f, 1, 1, 0.5f}},
					{{4, 0}, {0.5f, 0.5f}, {0.5f, 1, 1, 0.5f}},
					{{4, 2}, {0.5f, 0.5f}, {0.5f, 1, 1, 0.5f}},
					{{0, 2}, {0.5f, 0.5f}, {0.5f, 1, 1, 0.5f}}};
				auto VertexDesc = Durin::FRHIBufferCreateDesc::Create(
					"Authored ImGui vertices", sizeof(Vertices), sizeof(FImGuiVertex),
					Durin::EBufferUsageFlags::VertexBuffer);
				VertexDesc.InitialData = {.Data = Vertices, .Size = sizeof(Vertices)};
				auto VertexResult = Durin::GDynamicRHI->RHICreateBuffer(
					Commands, VertexDesc);
				ASSERT_TRUE(VertexResult);
				auto VertexBuffer = std::move(VertexResult);
				Durin::FVertexDeclarationElementList Elements{};
				Elements[0] = {0, 0, Durin::EVertexElementType::Float2, 0,
					sizeof(FImGuiVertex)};
				Elements[1] = {0, 8, Durin::EVertexElementType::Float2, 1,
					sizeof(FImGuiVertex)};
				Elements[2] = {0, 16, Durin::EVertexElementType::Float4, 2,
					sizeof(FImGuiVertex)};
				auto Declaration = Durin::GDynamicRHI->RHICreateVertexDeclaration(Elements);
				ASSERT_TRUE(Declaration);
				const std::array<uint8_t, 4> FontPixel{128, 64, 255, 255};
				auto FontDesc = Durin::FRHITextureCreateDesc::Create2D(
					"Authored ImGui font", 1, 1, Durin::EPixelFormat::RGBA8_UNORM);
				FontDesc.SetFlags(Durin::ETextureCreateFlags::ShaderResource);
				auto FontResult = Durin::GDynamicRHI->RHICreateTexture(Commands, FontDesc);
				ASSERT_TRUE(FontResult);
				auto Font = std::move(FontResult);
				Commands.UpdateTexture2D(Font.GetReference(),
					0, 0, Durin::FUpdateTextureRegion2D(0, 0, 0, 0, 1, 1), 4,
					std::as_bytes(std::span(FontPixel)));
				Commands.Transition({Font.GetReference(), {Durin::ERHITextureAspect::Color, 0, 1, 0, 1},
					Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::GraphicsShaderRead});
				auto FontView = Commands.CreateShaderResourceView(Font.GetReference(), Durin::FRHIViewDesc::CreateTextureSRV());
				auto Sampler = Durin::GDynamicRHI->RHICreateSampler(
					Durin::FRHISamplerDesc::PointClamp());
				ASSERT_TRUE(FontView);
				ASSERT_TRUE(Sampler);
				const float Projection[4] = {0.5f, 0.5f, -1, -1};
				auto UniformDesc = Durin::FRHIBufferCreateDesc::Create(
					"Authored ImGui projection", sizeof(Projection), sizeof(Projection),
					Durin::EBufferUsageFlags::UniformBuffer);
				UniformDesc.InitialData = {.Data = Projection, .Size = sizeof(Projection)};
				auto UniformResult = Durin::GDynamicRHI->RHICreateBuffer(
					Commands, UniformDesc);
				ASSERT_TRUE(UniformResult);
				auto Uniform = std::move(UniformResult);
				auto UniformView = Durin::GDynamicRHI->RHICreateUniformBufferView(
					Uniform.GetReference(), {.Offset = 0, .Size = sizeof(Projection),
						.Type = Durin::ERHIBufferViewType::Uniform});
				ASSERT_TRUE(UniformView);
				auto ColorDesc = Durin::FRHITextureCreateDesc::Create2D(
					"Authored ImGui target", 4, 4, Durin::EPixelFormat::RGBA8_UNORM);
				ColorDesc.SetFlags(Durin::ETextureCreateFlags::RenderTargetable
					| Durin::ETextureCreateFlags::CPUReadback);
				auto ColorResult = Durin::GDynamicRHI->RHICreateTexture(
					Commands, ColorDesc);
				ASSERT_TRUE(ColorResult);
				auto Color = std::move(ColorResult);
				Durin::FRHIRenderPassInfo Pass;
				Pass.RenderTargetLayout.NumColorRenderTargets = 1;
				Pass.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format =
					Durin::EPixelFormat::RGBA8_UNORM;
				Pass.ColorRenderTargets[0] = Color.GetReference();
				Pass.ColorClearValues[0] = Durin::FClearValueBinding(0, 0, 1, 1);
				Durin::FGraphicsPipelineStateInitializer Initializer;
				Initializer.BoundShaders = {Vertex.GetReference(), Fragment.GetReference()};
				Initializer.VertexDeclaration = Declaration.GetReference();
				Initializer.RenderTargetLayout = Pass.RenderTargetLayout;
				Initializer.RasterizerState = Durin::RHICreateRasterizerState({.CullMode = Durin::ERHICullMode::None});
				Initializer.BlendState = Durin::RHICreateBlendState({Durin::FRHIColorBlendState::StraightAlpha()});
				auto Pipeline = Durin::GDynamicRHI->RHICreateGraphicsPipelineState(
					"AuthoredImGui", Initializer);
				ASSERT_TRUE(Pipeline);
				// A cached PSO can retain a different shader object with the same compiled identity.
				auto EquivalentVertex = Durin::GDynamicRHI->RHICreateShader(
					Durin::MakeShaderCreateDesc(Compiled.CompiledShaders[0]));
				ASSERT_TRUE(EquivalentVertex);
				ASSERT_NE(EquivalentVertex.GetReference(), Vertex.GetReference());
                const auto Bind = [&](size_t Stage, std::string_view Name, Durin::FRHIResource* Resource) {
                    const auto& Bindings = Compiled.CompiledShaders[Stage].Reflection.ResourceBindings;
                    const auto Found = std::ranges::find(Bindings, Name, &Durin::FShaderResourceBinding::Name);
                    requiref(Found != Bindings.end(), "Missing ImGui resource");
                    return Durin::FRHIShaderParameterResource{.Resource = Resource, .SetIndex = Found->SetIndex,
                        .BindingIndex = Found->BindingIndex, .Type = Found->Type};
                };
                const std::array VertexParameters{Bind(0, "Projection", UniformView.GetReference())};
                const std::array FragmentParameters{Bind(1, "FontTexture", FontView.GetReference()),
                    Bind(1, "FontSampler", Sampler.GetReference())};
				const auto Signal = Commands.BeginGPUSubmission(
					{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
				Commands.Transition({Pass.ColorRenderTargets[0],
					Durin::ERHIAccess::Discard, Durin::ERHIAccess::ColorAttachmentReadWrite});
				Commands.BeginRenderPass(Pass, "AuthoredImGui");
				Commands.SetGraphicsPipelineState(*Pipeline);
				Commands.SetViewport(0, 0, 0, 4, 4, 1);
				Commands.SetScissor(1, 0, 2, 3);
				Commands.BindVertexBuffer(0, VertexBuffer.GetReference(), 0);
				Commands.SetShaderParameters(EquivalentVertex.GetReference(), VertexParameters);
				Commands.SetShaderParameters(Fragment.GetReference(), FragmentParameters);
				Commands.Draw({.VertexCount = 6});
				Commands.EndRenderPass();
				Commands.EndGPUSubmission();
				Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
					Durin::ERHISubmitFlags::SubmitToGPU);
				Durin::FByteBuffer Pixels;
				ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
					Commands, Color.GetReference(), 0, 0, Pixels));
				EXPECT_EQ(Signal.GetState(), Durin::ERHIGPUSubmissionState::Complete);
				ASSERT_EQ(Pixels.size(), 4u * 4u * 4u);
				for (size_t Y = 0; Y < 4; ++Y)
				for (size_t X = 0; X < 4; ++X)
				{
					const size_t Index = (Y * 4 + X) * 4;
					const bool bClipped = X < 1 || X >= 3 || Y >= 2;
					const int Expected = bClipped ? 0 : 32;
					EXPECT_LE(std::abs(int(Pixels[Index]) - Expected), 1);
					EXPECT_LE(std::abs(int(Pixels[Index + 1]) - Expected), 1);
					EXPECT_EQ(Pixels[Index + 2], std::byte{255});
					EXPECT_EQ(Pixels[Index + 3], std::byte{255});
				}
				if (std::string_view(BackendName) == "metal")
					MetalPixels[ModeIndex] = Pixels;
				else
				{
					ASSERT_EQ(Pixels.size(), MetalPixels[ModeIndex].size());
					for (size_t Index = 0; Index < Pixels.size(); ++Index)
						EXPECT_LE(std::abs(int(Pixels[Index])
							- int(MetalPixels[ModeIndex][Index])), 1);
				}
			});
		}
	}
}

TEST(FMetalRHIHeadlessTests, AuthoredImGuiShaderBuildMatchesVulkanThroughProductionRHI)
{
	QualifyImGuiShaderBuild(Durin::MetalShaderTarget);
}

TEST(FMetalRHIHeadlessTests, BinaryImGuiShaderBuildMatchesVulkanThroughProductionRHI)
{
	QualifyImGuiShaderBuild(Durin::MetalLibraryShaderTarget);
}

TEST(FMetalRHIHeadlessTests, BinaryComputeWritesStorageInBothExecutionModes)
{
	using namespace Durin;
	FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
	if (!GIsGameThreadIdInitialized)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId(); GIsGameThreadIdInitialized = true;
	}
	ASSERT_TRUE(FModuleManager::Get().LoadModule("ShaderBuild"));
	auto* Builder = IShaderBuildModule::Get();
	ASSERT_TRUE(Builder);
	FGeneratedShaderCompileRequest Request;
	Request.Target = MetalLibraryShaderTarget;
	Request.VirtualPath = "/Generated/MetalBinaryComputeQualification";
	Request.Source = "RWStructuredBuffer<uint> Result; [shader(\"compute\")][numthreads(1,1,1)] void ComputeMain(uint3 id : SV_DispatchThreadID) { Result[id.x] = 0x12345678u; }";
	Request.EntryPoints = {"ComputeMain"}; Request.Frequencies = {EShaderFrequency::Compute};
	const auto Built = Durin::FShaderCompilingManager::Get().CompileGeneratedSync(Request);
	ASSERT_TRUE(Built) << Durin::FormatShaderCompilerErrors(Built.Errors);
	ASSERT_EQ(Built.CompiledShaders.size(), 1u);
	for (const char* Mode : {"inline", "threaded"})
	{
		SCOPED_TRACE(Mode);
		FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", Mode);
		Durin::Testing::FScopedRHIEnvironment DeviceScope(Durin::ERHIInitializationMode::Headless);
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Commands = FRHICommandListImmediate::Get();
			const auto Before = GetMetalShaderCreationStatistics();
			auto Shader = GDynamicRHI->RHICreateShader(MakeShaderCreateDesc(Built.CompiledShaders[0]));
			ASSERT_TRUE(Shader);
			FComputePipelineStateInitializer Initializer;
			Initializer.ComputeShader = Shader.GetReference();
			auto Pipeline = GDynamicRHI->RHICreateComputePipelineState("BinaryComputeQualification", Initializer);
			ASSERT_TRUE(Pipeline);
			auto EquivalentShader = GDynamicRHI->RHICreateShader(MakeShaderCreateDesc(Built.CompiledShaders[0]));
			ASSERT_TRUE(EquivalentShader);
			ASSERT_NE(EquivalentShader.GetReference(), Shader.GetReference());
			auto Buffer = GDynamicRHI->RHICreateBuffer(Commands, FRHIBufferCreateDesc::Create("BinaryComputeResult", 4, 4,
				EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::KeepCPUAccessible));
			ASSERT_TRUE(Buffer);
			auto View = Commands.CreateUnorderedAccessView(Buffer.GetReference(), FRHIViewDesc::CreateBufferUAV());
			ASSERT_TRUE(View);
            const auto& Binding = Built.CompiledShaders[0].Reflection.ResourceBindings.front();
            const FRHIShaderParameterResource Parameter{.Resource = View.GetReference(), .SetIndex = Binding.SetIndex,
                .BindingIndex = Binding.BindingIndex, .Type = Binding.Type};
			const auto Signal = Commands.BeginGPUSubmission({.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics});
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			Commands.TransitionInternal({Buffer.GetReference(),
				Durin::ERHIAccess::Discard, Durin::ERHIAccess::ComputeShaderReadWrite});
			Commands.SetComputePipelineState(*Pipeline);
			Commands.SetShaderParameters(EquivalentShader.GetReference(), std::span(&Parameter, 1));
			Commands.Dispatch(1, 1, 1);
			Commands.EndGPUSubmission();
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);
			ASSERT_EQ(GDynamicRHI->RHIWaitForCompletion(Signal, 1'000'000'000), ERHIGPUWaitResult::Complete);
			const auto* Data = static_cast<FMetalBuffer*>(Buffer.GetReference())->GetHandle()->contents();
			ASSERT_TRUE(Data);
			uint32 Value = 0; std::memcpy(&Value, Data, sizeof(Value));
			EXPECT_EQ(Value, 0x12345678u);
			const auto After = GetMetalShaderCreationStatistics();
			EXPECT_EQ(After.SourceCompileAttempts, Before.SourceCompileAttempts);
			EXPECT_EQ(After.BinaryLoadAttempts - Before.BinaryLoadAttempts, 2u);
			EXPECT_EQ(After.ComputePipelinesCreated - Before.ComputePipelinesCreated, 1u);
		});
	}
}

TEST(FMetalRHIHeadlessTests, TypedBuffersAndLayeredMipsRoundTripThroughCompiledShaders)
{
	using namespace Durin;
	FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
	if (!GIsGameThreadIdInitialized)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		GIsGameThreadIdInitialized = true;
	}
	ASSERT_TRUE(FModuleManager::Get().LoadModule("ShaderBuild"));
	FGeneratedShaderCompileRequest Write;
	Write.VirtualPath = "/Generated/MetalLayeredWrite";
	Write.Source = R"(
		Buffer<uint> InputWords;
		RWBuffer<uint> OutputWords;
		RWTexture2DArray<float4> Faces;
		RWTexture3D<float4> Volume;
		[shader("compute")] [numthreads(1,1,1)]
		void WriteMain(uint3 id : SV_DispatchThreadID)
		{
			uint i = id.x;
			OutputWords[i] = InputWords[i] ^ 0x5a5aa5a5u;
			Faces[uint3(0, 0, i)] = float4(float(i + 1) / 255.0, 0, 0, 1);
			if (i < 2) Volume[uint3(0, 0, i)] = float4(0.25 + 0.5 * i, 0, 0, 1);
		})";
	Write.EntryPoints = {"WriteMain"};
	Write.Frequencies = {EShaderFrequency::Compute};
	FGeneratedShaderCompileRequest Read;
	Read.VirtualPath = "/Generated/MetalLayeredRead";
	Read.Source = R"(
		Texture2DArray<float4> Faces;
		TextureCubeArray<float4> Cubes;
		SamplerState PointSampler;
		Texture3D<float4> Volume;
		RWBuffer<float> Samples;
		[shader("compute")] [numthreads(1,1,1)]
		void ReadMain(uint3 id : SV_DispatchThreadID)
		{
			uint i = id.x;
			float3 dir = i == 0 ? float3(1,0,0) : float3(0,0,-1);
			Samples[i] = Cubes.SampleLevel(PointSampler, float4(dir,0), 0).x + Faces.Load(int4(0, 0, i * 5, 0)).x + Volume.Load(int4(0, 0, i, 0)).x;
		})";
	Read.EntryPoints = {"ReadMain"};
	Read.Frequencies = {EShaderFrequency::Compute};
	for (const auto& Target : {MetalShaderTarget, MetalLibraryShaderTarget})
	{
		Write.Target = Read.Target = Target;
		const auto Writer = FShaderCompilingManager::Get().CompileGeneratedSync(Write);
		ASSERT_TRUE(Writer) << FormatShaderCompilerErrors(Writer.Errors);
		const auto Reader = FShaderCompilingManager::Get().CompileGeneratedSync(Read);
		ASSERT_TRUE(Reader) << FormatShaderCompilerErrors(Reader.Errors);
		for (const char* Mode : {"inline", "threaded"})
		{
			SCOPED_TRACE(Mode);
			FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", Mode);
			Testing::FScopedRHIEnvironment DeviceScope(ERHIInitializationMode::Headless);
			Testing::RunOnRHIRenderingThreadForTests([&] {
				auto& Commands = FRHICommandListImmediate::Get();
				constexpr uint32 Offset = 256;
				constexpr uint32 First = Offset / sizeof(uint32);
				std::array<uint32, 2 * First> Words;
				Words.fill(0x12345678u);
				for (uint32 i = 0; i < 6; ++i) Words[First + i] = 0xfedc0000u + i;
				const auto MakeBuffer = [&](const char* Name, EBufferUsageFlags Usage) {
					auto Desc = FRHIBufferCreateDesc::Create(Name, sizeof(Words), sizeof(uint32),
						Usage | EBufferUsageFlags::FormattedBuffer | EBufferUsageFlags::KeepCPUAccessible);
					Desc.InitialData = {.Data = Words.data(), .Size = sizeof(Words)};
					return GDynamicRHI->RHICreateBuffer(Commands, Desc);
				};
				auto Input = MakeBuffer("Input", EBufferUsageFlags::ShaderResource);
				auto Output = MakeBuffer("Output", EBufferUsageFlags::UnorderedAccess);
				auto Samples = MakeBuffer("Samples", EBufferUsageFlags::UnorderedAccess);
				const auto InputDesc = FRHIViewDesc::CreateBufferSRV().SetType(FRHIViewDesc::EBufferType::Typed)
					.SetOffsetInBytes(Offset).SetNumElements(6).SetFormat(EPixelFormat::R32_UINT);
				const auto OutputDesc = FRHIViewDesc::CreateBufferUAV().SetType(FRHIViewDesc::EBufferType::Typed)
					.SetOffsetInBytes(Offset).SetNumElements(6).SetFormat(EPixelFormat::R32_UINT);
				const auto SampleDesc = FRHIViewDesc(OutputDesc).SetNumElements(2).SetFormat(EPixelFormat::R32_FLOAT);
				ASSERT_TRUE(GDynamicRHI->RHIIsTypedBufferViewSupported(Input, InputDesc));
				ASSERT_TRUE(GDynamicRHI->RHIIsTypedBufferViewSupported(Output, OutputDesc));
				ASSERT_TRUE(GDynamicRHI->RHIIsTypedBufferViewSupported(Samples, SampleDesc));
				auto InputView = Commands.CreateShaderResourceView(Input, InputDesc);
				auto OutputView = Commands.CreateUnorderedAccessView(Output, OutputDesc);
				auto SampleView = Commands.CreateUnorderedAccessView(Samples, SampleDesc);
				constexpr auto Flags = ETextureCreateFlags::Storage | ETextureCreateFlags::ShaderResource;
				const auto CubeDesc = FRHITextureCreateDesc::CreateCubeArray("Two cubes").SetExtent(2).SetArraySize(12)
					.SetNumMips(2).SetFormat(EPixelFormat::RGBA8_UNORM).SetFlags(Flags | ETextureCreateFlags::CPUReadback);
				const auto VolumeDesc = FRHITextureCreateDesc::Create3D("Two slices").SetExtent(2).SetDepth(4)
					.SetNumMips(2).SetFormat(EPixelFormat::RGBA16_FLOAT).SetFlags(Flags);
				ASSERT_TRUE(GDynamicRHI->RHIIsTextureSupported(CubeDesc));
				ASSERT_TRUE(GDynamicRHI->RHIIsTextureSupported(VolumeDesc));
				auto Cubes = GDynamicRHI->RHICreateTexture(Commands, CubeDesc);
				auto Volume = GDynamicRHI->RHICreateTexture(Commands, VolumeDesc);
				auto CubeArray = Commands.CreateShaderResourceView(Cubes, FRHIViewDesc::CreateTextureSRV().SetMipRange(1, 1).SetArrayRange(1, 1));
				ASSERT_TRUE(CubeArray);
				auto Sampler = GDynamicRHI->RHICreateSampler(FRHISamplerDesc::PointClamp());
				auto FaceWrite = Commands.CreateUnorderedAccessView(Cubes, FRHIViewDesc::CreateTextureUAV().SetMipLevel(1).SetArrayRange(6, 6));
				auto FaceRead = Commands.CreateShaderResourceView(Cubes, FRHIViewDesc::CreateTextureSRV()
					.SetDimension(ERHITextureViewDimension::Texture2DArray).SetMipRange(1, 1).SetArrayRange(6, 6));
				auto VolumeWrite = Commands.CreateUnorderedAccessView(Volume, FRHIViewDesc::CreateTextureUAV().SetMipLevel(1));
				auto VolumeRead = Commands.CreateShaderResourceView(Volume, FRHIViewDesc::CreateTextureSRV().SetMipRange(1, 1));
				const auto Dispatch = [](FRHICommandList& List, const FShaderCode& Code, uint32 Count,
					std::initializer_list<std::pair<std::string_view, FRHIResource*>> Views) {
					auto Shader = GDynamicRHI->RHICreateShader(MakeShaderCreateDesc(Code));
					FComputePipelineStateInitializer Init;
					Init.ComputeShader = Shader;
					auto Pipeline = GDynamicRHI->RHICreateComputePipelineState("Layered", Init);
					std::vector<FRHIShaderParameterResource> Parameters;
					for (const auto& [Name, View] : Views)
					{
						const auto& Bindings = Code.Reflection.ResourceBindings;
						const auto It = std::ranges::find(Bindings, Name, &FShaderResourceBinding::Name);
						ASSERT_NE(It, Bindings.end());
						Parameters.push_back({.Resource = View, .SetIndex = It->SetIndex, .BindingIndex = It->BindingIndex, .Type = It->Type});
					}
					List.SetComputePipelineState(*Pipeline);
					List.SetShaderParameters(Shader, Parameters);
					List.Dispatch(Count, 1, 1);
				};
				const std::initializer_list<std::pair<std::string_view, FRHIResource*>> WriteViews{
					{"InputWords", InputView}, {"OutputWords", OutputView}, {"Faces", FaceWrite}, {"Volume", VolumeWrite}};
				const auto References = InputView->GetRefCount();
				{
					auto Recording = FRHICommandList::CreateRecording();
					auto& List = Recording.second.Get();
					List.SwitchPipeline(ERHIPipeline::Graphics);
					Dispatch(List, Writer.CompiledShaders.front(), 6, WriteViews);
					EXPECT_GT(InputView->GetRefCount(), References);
				}
				EXPECT_EQ(InputView->GetRefCount(), References);
				const auto Signal = Commands.BeginGPUSubmission({.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics});
				Commands.SwitchPipeline(ERHIPipeline::Graphics);
				const std::array Sentinel{std::byte{71}, std::byte{82}, std::byte{93}, std::byte{104}};
				Commands.UpdateTexture2D(Cubes, 1, 5, {0, 0, 0, 0, 1, 1}, 4, std::span(Sentinel));
				const auto FaceRange = FaceWrite->GetDesc().Texture.Range;
				const auto VolumeRange = VolumeWrite->GetDesc().Texture.Range;
				constexpr auto ReadAccess = ERHIAccess::ComputeShaderRead;
				constexpr auto WriteAccess = ERHIAccess::ComputeShaderReadWrite;
				Commands.TransitionInternal({Input.GetReference(), ERHIAccess::GraphicsShaderRead, ReadAccess});
				Commands.TransitionInternal({Output.GetReference(), ERHIAccess::GraphicsShaderReadWrite, WriteAccess});
				Commands.TransitionInternal({Samples.GetReference(), ERHIAccess::GraphicsShaderReadWrite, WriteAccess});
				Commands.TransitionInternal({Cubes.GetReference(), FaceRange, ERHIAccess::Discard, WriteAccess});
				Commands.TransitionInternal({Volume.GetReference(), VolumeRange, ERHIAccess::Discard, WriteAccess});
				Dispatch(Commands, Writer.CompiledShaders.front(), 6, WriteViews);
				// A replacement binding must not redirect a dispatch already recorded.
				auto Replacement = GDynamicRHI->RHICreateBuffer(Commands, FRHIBufferCreateDesc::Create("Replacement",
					sizeof(Words), 4, EBufferUsageFlags::ShaderResource | EBufferUsageFlags::FormattedBuffer));
				InputView = Commands.CreateShaderResourceView(Replacement, InputDesc);
				Input = nullptr;
				OutputView = nullptr;
				Commands.TransitionInternal({Cubes.GetReference(), FaceRange, WriteAccess, ReadAccess});
				Commands.TransitionInternal({Volume.GetReference(), VolumeRange, WriteAccess, ReadAccess});
				Dispatch(Commands, Reader.CompiledShaders.front(), 2, {{"Faces", FaceRead}, {"Cubes", CubeArray},
					{"PointSampler", Sampler}, {"Volume", VolumeRead}, {"Samples", SampleView}});
				Commands.EndGPUSubmission();
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);
				ASSERT_EQ(GDynamicRHI->RHIWaitForCompletion(Signal, 5'000'000'000), ERHIGPUWaitResult::Complete);
				const auto* Results = static_cast<const uint32*>(static_cast<FMetalBuffer*>(Output.GetReference())->GetHandle()->contents());
				for (uint32 i = 0; i < Words.size(); ++i)
					EXPECT_EQ(Results[i], Words[i] ^ (i >= First && i < First + 6 ? 0x5a5aa5a5u : 0u));
				const auto* Values = static_cast<const float*>(static_cast<FMetalBuffer*>(Samples.GetReference())->GetHandle()->contents());
				EXPECT_NEAR(Values[First], 0.25f + 2.f / 255.f, 1.e-5f);
				EXPECT_NEAR(Values[First + 1], 0.75f + 12.f / 255.f, 1.e-5f);
				FByteBuffer Neighbor;
				ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Cubes, 1, 5, Neighbor));
				EXPECT_TRUE(std::ranges::equal(Neighbor, Sentinel));
				for (uint32 Face = 6; Face < 12; ++Face)
				{
					FByteBuffer Pixel;
					ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Cubes, 1, Face, Pixel));
					ASSERT_EQ(Pixel.size(), 4u);
					EXPECT_EQ(Pixel[0], std::byte(Face - 5));
					EXPECT_EQ(Pixel[3], std::byte{255});
				}
			});
		}
	}
}

TEST(FMetalRHIHeadlessTests, AuthoredHitProxyIdsMatchVulkanThroughProductionRHI)
{
	FScopedEnvironmentVariable DefaultBackend("DURIN_RHI_BACKEND", "metal");
	if (!Durin::GIsGameThreadIdInitialized)
	{
		Durin::GGameThreadId = Durin::FPlatformLTS::GetCurrentThreadId();
		Durin::GIsGameThreadIdInitialized = true;
	}
	ASSERT_TRUE(Durin::FModuleManager::Get().LoadModule("ShaderBuild"));
	auto* Builder = Durin::IShaderBuildModule::Get();
	ASSERT_NE(Builder, nullptr);
	Durin::FShaderCompileOptions Options(Durin::MetalShaderTarget);
	Options.EntryPoints = {"VertexMain", "FragmentMain"};
	Options.Frequencies = {Durin::EShaderFrequency::Vertex,
		Durin::EShaderFrequency::Fragment};
    Durin::FShaderType Policy("HitProxyHeadlessPolicy", "/Engine/HitProxyOverlay", Durin::EShaderFrequency::Vertex, "VertexMain");
    Policy.ApplyParameterCompilationEnvironment(Options);
	const auto MetalCompiled = Durin::FShaderCompilingManager::Get().CompileMountedSync("/Engine/HitProxyOverlay", Options);
	ASSERT_TRUE(MetalCompiled) << Durin::FormatShaderCompilerErrors(MetalCompiled.Errors);
	ASSERT_EQ(MetalCompiled.CompiledShaders.size(), 2u);
	Options.Target = Durin::VulkanShaderTarget;
	const auto VulkanCompiled = Durin::FShaderCompilingManager::Get().CompileMountedSync("/Engine/HitProxyOverlay", Options);
	ASSERT_TRUE(VulkanCompiled) << Durin::FormatShaderCompilerErrors(VulkanCompiled.Errors);
	ASSERT_EQ(VulkanCompiled.CompiledShaders.size(), 2u);
	std::array<Durin::FByteBuffer, 2> MetalPixels;
	for (const char* BackendName : {"metal", "vulkan"})
	{
		FScopedEnvironmentVariable SelectedBackend("DURIN_RHI_BACKEND", BackendName);
		const auto& Compiled = std::string_view(BackendName) == "metal"
			? MetalCompiled : VulkanCompiled;
		for (size_t ModeIndex = 0; ModeIndex < 2; ++ModeIndex)
		{
			FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION",
				ModeIndex == 0 ? "inline" : "threaded");
			SCOPED_TRACE(BackendName);
			SCOPED_TRACE(ModeIndex);
			Durin::Testing::FScopedRHIEnvironment DeviceScope(Durin::ERHIInitializationMode::Headless);
			::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
				auto& Commands = Durin::FRHICommandListImmediate::Get();
				auto Vertex = Durin::GDynamicRHI->RHICreateShader(
					Durin::MakeShaderCreateDesc(Compiled.CompiledShaders[0]));
				auto Fragment = Durin::GDynamicRHI->RHICreateShader(
					Durin::MakeShaderCreateDesc(Compiled.CompiledShaders[1]));
				ASSERT_TRUE(Vertex);
				ASSERT_TRUE(Fragment);
				struct FHitVertex { float Position[4]; float Distance; };
				const FHitVertex Vertices[3] = {
					{{-1, -1, 0, 1}, 0.25f},
					{{3, -1, 0, 1}, 0.25f},
					{{-1, 3, 0, 1}, 0.25f}};
				auto VertexDesc = Durin::FRHIBufferCreateDesc::Create(
					"Authored hit-proxy vertices", sizeof(Vertices), sizeof(FHitVertex),
					Durin::EBufferUsageFlags::VertexBuffer);
				VertexDesc.InitialData = {.Data = Vertices, .Size = sizeof(Vertices)};
				auto VertexResult = Durin::GDynamicRHI->RHICreateBuffer(
					Commands, VertexDesc);
				ASSERT_TRUE(VertexResult);
				auto VertexBuffer = std::move(VertexResult);
				Durin::FVertexDeclarationElementList Elements{};
				Elements[0] = {0, 0, Durin::EVertexElementType::Float4, 0,
					sizeof(FHitVertex)};
				Elements[1] = {0, 16, Durin::EVertexElementType::Float1, 1,
					sizeof(FHitVertex)};
				auto Declaration = Durin::GDynamicRHI->RHICreateVertexDeclaration(Elements);
				ASSERT_TRUE(Declaration);
				const uint32_t HitId[4] = {0x12345678u, 0, 0, 0};
				auto UniformDesc = Durin::FRHIBufferCreateDesc::Create(
					"Authored hit-proxy ID", sizeof(HitId), sizeof(HitId),
					Durin::EBufferUsageFlags::UniformBuffer);
				UniformDesc.InitialData = {.Data = HitId, .Size = sizeof(HitId)};
				auto UniformResult = Durin::GDynamicRHI->RHICreateBuffer(
					Commands, UniformDesc);
				ASSERT_TRUE(UniformResult);
				auto Uniform = std::move(UniformResult);
				auto UniformView = Durin::GDynamicRHI->RHICreateUniformBufferView(
					Uniform.GetReference(), {.Offset = 0, .Size = sizeof(HitId),
						.Type = Durin::ERHIBufferViewType::Uniform});
				ASSERT_TRUE(UniformView);
				auto ColorDesc = Durin::FRHITextureCreateDesc::Create2D(
					"Authored hit-proxy target", 4, 4, Durin::EPixelFormat::RG32_UINT);
				ColorDesc.SetFlags(Durin::ETextureCreateFlags::RenderTargetable
					| Durin::ETextureCreateFlags::CPUReadback);
				auto ColorResult = Durin::GDynamicRHI->RHICreateTexture(
					Commands, ColorDesc);
				ASSERT_TRUE(ColorResult);
				auto Color = std::move(ColorResult);
				Durin::FRHIRenderPassInfo Pass;
				Pass.RenderTargetLayout.NumColorRenderTargets = 1;
				Pass.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format =
					Durin::EPixelFormat::RG32_UINT;
				Pass.ColorRenderTargets[0] = Color.GetReference();
				Pass.ColorClearValues[0] = Durin::FClearValueBinding(0, 0, 0, 0);
				Durin::FGraphicsPipelineStateInitializer Initializer;
				Initializer.BoundShaders = {Vertex.GetReference(), Fragment.GetReference()};
				Initializer.VertexDeclaration = Declaration.GetReference();
				Initializer.RenderTargetLayout = Pass.RenderTargetLayout;
				Initializer.RasterizerState = Durin::RHICreateRasterizerState({.CullMode = Durin::ERHICullMode::None});
				auto Pipeline = Durin::GDynamicRHI->RHICreateGraphicsPipelineState(
					"AuthoredHitProxy", Initializer);
				ASSERT_TRUE(Pipeline);
				const std::array Parameters{Durin::FRHIShaderParameterResource{
					.Resource = UniformView.GetReference(),
                    .SetIndex = Compiled.CompiledShaders[1].Reflection.ResourceBindings.front().SetIndex,
                    .BindingIndex = Compiled.CompiledShaders[1].Reflection.ResourceBindings.front().BindingIndex,
                    .Type = Durin::ERHIBindingType::UniformBuffer}};
				const auto Signal = Commands.BeginGPUSubmission(
					{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
				Commands.Transition({Pass.ColorRenderTargets[0],
					Durin::ERHIAccess::Discard, Durin::ERHIAccess::ColorAttachmentReadWrite});
				Commands.BeginRenderPass(Pass, "AuthoredHitProxy");
				Commands.SetGraphicsPipelineState(*Pipeline);
				Commands.SetViewport(0, 0, 0, 4, 4, 1);
				Commands.SetScissor(1, 1, 2, 2);
				Commands.BindVertexBuffer(0, VertexBuffer.GetReference(), 0);
				Commands.SetShaderParameters(Fragment.GetReference(), Parameters);
				Commands.Draw({.VertexCount = 3});
				Commands.EndRenderPass();
				Commands.EndGPUSubmission();
				Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
					Durin::ERHISubmitFlags::SubmitToGPU);
				Durin::FByteBuffer Pixels;
				ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
					Commands, Color.GetReference(), 0, 0, Pixels));
				EXPECT_EQ(Signal.GetState(), Durin::ERHIGPUSubmissionState::Complete);
				ASSERT_EQ(Pixels.size(), 4u * 4u * 2u * sizeof(uint32_t));
				for (size_t Y = 0; Y < 4; ++Y)
				for (size_t X = 0; X < 4; ++X)
				{
					const size_t Offset = (Y * 4 + X) * 2u * sizeof(uint32_t);
					uint32_t Id = 0, Distance = 0;
					std::memcpy(&Id, Pixels.data() + Offset, sizeof(Id));
					std::memcpy(&Distance, Pixels.data() + Offset + sizeof(Id),
						sizeof(Distance));
					const bool bCovered = X >= 1 && X < 3 && Y >= 1 && Y < 3;
					EXPECT_EQ(Id, bCovered ? HitId[0] : 0u);
					EXPECT_EQ(Distance, bCovered ? 0x3e800000u : 0u);
				}
				if (std::string_view(BackendName) == "metal")
					MetalPixels[ModeIndex] = Pixels;
				else EXPECT_EQ(Pixels, MetalPixels[ModeIndex]);
			});
		}
	}
}
#endif

TEST(FMetalRHIHeadlessTests, DeviceAndSingleQueueInitializeInBothExecutionModes)
{
	FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
	for (const char* Mode : {"inline", "threaded"})
	{
		SCOPED_TRACE(Mode);
		FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", Mode);
		std::optional<Durin::Testing::FScopedRHIEnvironment> DeviceScope(std::in_place, Durin::ERHIInitializationMode::Headless);
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			ASSERT_NE(Durin::GDynamicRHI, nullptr);
			const auto* Capabilities = Durin::GDynamicRHI->RHIGetCapabilities();
			ASSERT_NE(Capabilities, nullptr);
			EXPECT_EQ(Capabilities->MaxColorAttachments, Durin::MaxSimultaneousRenderTargets);
			EXPECT_TRUE(Capabilities->bSupportsIndirectDraw);
			EXPECT_TRUE(Capabilities->bSupportsIndirectDispatch);
			EXPECT_FALSE(Capabilities->bSupportsSynchronization2);
			const auto* HeapMode = std::getenv("DURIN_METAL_HEAPS");
			EXPECT_EQ(Durin::GDynamicRHI->RHISupportsTransientAliasing(),
				!DURIN_BUILD_SHIPPING && HeapMode && std::string_view(HeapMode) == "placement");
			const auto& Queues = Durin::GDynamicRHI->RHIGetQueueCapabilities();
			ASSERT_EQ(Queues.Queues.size(), 1u);
			EXPECT_EQ(Queues.Graphics, Queues.Compute);
			EXPECT_FALSE(Queues.bIndependentCompute);
			auto& Commands = Durin::FRHICommandListImmediate::Get();
			const auto Edge = Durin::GDynamicRHI->RHICreateTransition(
				{Durin::ERHIPipeline::Graphics, Durin::ERHIPipeline::AsyncCompute, {}});
			ASSERT_TRUE(Edge);
			EXPECT_EQ(Edge->GetDstPipelines(), Durin::ERHIPipeline::Graphics);
			Commands.SwitchPipeline(Durin::ERHIPipeline::Graphics);
			const auto First = Commands.BeginGPUSubmission({.Queue = Queues.Graphics});
			Commands.BeginDiagnosticRegion("Metal optional diagnostics");
			Commands.BeginDiagnosticRegion("Nested region");
			Commands.EndDiagnosticRegion();
			Commands.EndDiagnosticRegion();
			Commands.BeginTransition(Edge);
			Commands.EndGPUSubmission();
			const auto Second = Commands.BeginGPUSubmission({.Queue = Queues.Graphics});
			Commands.EndTransition(Edge);
			Commands.EndGPUSubmission();
			EXPECT_EQ(First.GetState(), Durin::ERHIGPUSubmissionState::Pending);
			Commands.GetExecutor().Submit(Durin::ERHISubmitFlags::FlushRHIThread);
			EXPECT_EQ(First.GetState(), Durin::ERHIGPUSubmissionState::Pending);
			EXPECT_EQ(Second.GetState(), Durin::ERHIGPUSubmissionState::Pending);
			EXPECT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(Second, 0),
				Durin::ERHIGPUWaitResult::Pending);
			Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
				Durin::ERHISubmitFlags::SubmitToGPU);
			EXPECT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(Second, 1'000'000'000),
				Durin::ERHIGPUWaitResult::Complete);
			EXPECT_EQ(First.GetState(), Durin::ERHIGPUSubmissionState::Complete);
			EXPECT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(First, 0), Durin::ERHIGPUWaitResult::Complete);
			EXPECT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(Second, 0), Durin::ERHIGPUWaitResult::Complete);
			EXPECT_TRUE(First.IsRetirementEligible());
			EXPECT_TRUE(Second.IsRetirementEligible());
		});
		DeviceScope.reset();
		EXPECT_EQ(Durin::GDynamicRHI, nullptr);
	}
}

TEST(FMetalRHIHeadlessTests, ShutdownDrainsReplayedWork)
{
	FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
	FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", "inline");
	std::optional<Durin::Testing::FScopedRHIEnvironment> DeviceScope(std::in_place, Durin::ERHIInitializationMode::Headless);
	Durin::FRHIGPUSyncPointRef Signal;
	::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
		auto& Commands = Durin::FRHICommandListImmediate::Get();
		Signal = Commands.BeginGPUSubmission(
			{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
		Commands.EndGPUSubmission();
		Commands.GetExecutor().Submit(Durin::ERHISubmitFlags::FlushRHIThread);
		EXPECT_EQ(Signal.GetState(), Durin::ERHIGPUSubmissionState::Pending);
	});
	DeviceScope.reset();
	EXPECT_EQ(Signal.GetState(), Durin::ERHIGPUSubmissionState::Complete);
	EXPECT_TRUE(Signal.IsRetirementEligible());
}

TEST(FMetalRHIHeadlessTests, FrameEndSubmitsPendingGPUWorkInBothExecutionModes)
{
	FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
	for (const char* Mode : {"inline", "threaded"})
	{
		SCOPED_TRACE(Mode);
		FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", Mode);
		Durin::Testing::FScopedRHIEnvironment DeviceScope(Durin::ERHIInitializationMode::Headless);
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Commands = Durin::FRHICommandListImmediate::Get();
			for (uint32_t Frame = 0; Frame < 3; ++Frame)
			{
				Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
					Durin::ERHISubmitFlags::BeginFrame);
				const auto Signal = Commands.BeginGPUSubmission(
					{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
				Commands.EndGPUSubmission();
				Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
					Durin::ERHISubmitFlags::EndFrame);
				EXPECT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(Signal, 1'000'000'000),
					Durin::ERHIGPUWaitResult::Complete);
			}
		});
	}
}

TEST(FMetalRHIHeadlessTests, ShaderCreationValidatesTargetEntryAndNativeBindingMap)
{
	FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
	FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", "inline");
	Durin::Testing::FScopedRHIEnvironment DeviceScope(Durin::ERHIInitializationMode::Headless);
	::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
		const std::string Source = "#include <metal_stdlib>\n"
			"using namespace metal;\n"
			"vertex float4 vertexMain(uint vertexID [[vertex_id]]) { return float4(0, 0, 0, 1); }\n"
			"fragment float4 fragmentMain() { return float4(1, 0, 0, 1); }\n"
			"kernel void computeMain(device uint* result [[buffer(0)]], uint id [[thread_position_in_grid]]) { result[id] = id; }\n";
		Durin::FByteBuffer Code;
		for (char Character : Source) Code.push_back(std::byte(Character));
		for (const auto [Frequency, Entry] : {
			std::pair{Durin::EShaderFrequency::Vertex, "vertexMain"},
			std::pair{Durin::EShaderFrequency::Fragment, "fragmentMain"},
			std::pair{Durin::EShaderFrequency::Compute, "computeMain"}})
		{
			SCOPED_TRACE(Entry);
			auto Desc = Durin::FMetalShaderFixture::Create(
				Entry, Frequency, Code, Durin::FXxHash128::HashBuffer(Code));
			Desc.Target = Durin::MetalShaderTarget;
			Desc.CodeFormat = Durin::EShaderCodeFormat::MslSource;
			if (Frequency == Durin::EShaderFrequency::Compute)
				Desc.ComputeThreadGroupSize = {1, 1, 1};
			Desc.SetEntryPoint(Entry);
			if (Frequency == Durin::EShaderFrequency::Compute)
				Desc.Bindings.push_back({0, 0,
					Durin::ERHIBindingType::BufferUAV, 0, 1});
			Desc.RemapIdentity = Durin::ComputeMetalBindingRemapIdentity(
				Frequency, Desc.Bindings);
			const auto Shader = Durin::GDynamicRHI->RHICreateShader(Durin::FinalizeMetalFixture(Desc));
			ASSERT_TRUE(Shader);
			EXPECT_EQ(Shader->GetTarget(), Durin::MetalShaderTarget);
			EXPECT_EQ(Shader->GetEntryPoint(), Entry);
			EXPECT_EQ(Durin::ShaderFormat::DecodeMetalMetadata(Frequency, FinalizeMetalFixture(Desc).CodeOwner->PlatformData)->Bindings.size(), Desc.Bindings.size());
			if (Frequency == Durin::EShaderFrequency::Compute)
			{
				Durin::FComputePipelineStateInitializer Pipeline;
				Pipeline.ComputeShader = Shader.GetReference();
				EXPECT_TRUE(Durin::GDynamicRHI->RHICreateComputePipelineState(
					"MetalCompute", Pipeline));
			}
			// Native function stage mismatch must reject the candidate library/function.
			Desc.SetEntryPoint(Frequency == Durin::EShaderFrequency::Vertex
				? "fragmentMain" : "vertexMain");
			EXPECT_DEATH((void)(Durin::GDynamicRHI->RHICreateShader(Durin::FinalizeMetalFixture(Desc))), "RHI terminal failure");
			Desc.SetEntryPoint(Entry);
			Desc.RemapIdentity.HashLow ^= 1;
			EXPECT_DEATH((void)(Durin::GDynamicRHI->RHICreateShader(Durin::FinalizeMetalFixture(Desc))), "RHI terminal failure");
			Desc.RemapIdentity.HashLow ^= 1;
			if (!Desc.Bindings.empty())
			{
				Desc.Bindings.front().Slot = 1;
				Desc.RemapIdentity = Durin::ComputeMetalBindingRemapIdentity(
					Frequency, Desc.Bindings);
				EXPECT_DEATH((void)(Durin::GDynamicRHI->RHICreateShader(Durin::FinalizeMetalFixture(Desc))), "RHI terminal failure");
				Desc.Bindings.front().Slot = 0;
				Desc.RemapIdentity = Durin::ComputeMetalBindingRemapIdentity(
					Frequency, Desc.Bindings);
			}
			Desc.CodeFormat = Durin::EShaderCodeFormat::Spirv15;
			EXPECT_DEATH((void)(Durin::GDynamicRHI->RHICreateShader(Durin::FinalizeMetalFixture(Desc))), "RHI terminal failure");
			Desc.CodeFormat = Durin::EShaderCodeFormat::MslSource;
			Desc.Target = Durin::VulkanShaderTarget;
			EXPECT_DEATH((void)(Durin::GDynamicRHI->RHICreateShader(Durin::FinalizeMetalFixture(Desc))), "RHI terminal failure");
			Desc.Target = Durin::MetalShaderTarget;
			Desc.SetEntryPoint("missingEntry");
			EXPECT_DEATH((void)(Durin::GDynamicRHI->RHICreateShader(Durin::FinalizeMetalFixture(Desc))), "RHI terminal failure");
		}
		const std::string InvalidSource = "#include <metal_stdlib>\nusing namespace metal;\nkernel void broken() { invalid_msl; }\n";
		Durin::FByteBuffer InvalidCode;
		for (char Character : InvalidSource) InvalidCode.push_back(std::byte(Character));
		auto Invalid = Durin::FMetalShaderFixture::Create("compiler failure",
			Durin::EShaderFrequency::Compute, InvalidCode, Durin::FXxHash128::HashBuffer(InvalidCode));
		Invalid.Target = Durin::MetalShaderTarget;
		Invalid.CodeFormat = Durin::EShaderCodeFormat::MslSource;
		Invalid.ComputeThreadGroupSize = {1, 1, 1};
		Invalid.SetEntryPoint("broken");
		Invalid.RemapIdentity = Durin::ComputeMetalBindingRemapIdentity(
			Invalid.Frequency, Invalid.Bindings);
		GTEST_FLAG_SET(death_test_style, "threadsafe");
		EXPECT_DEATH((void)(Durin::GDynamicRHI->RHICreateShader(Durin::FinalizeMetalFixture(Invalid))), "RHI terminal failure");
		// Valid source formatting is decided by the MSL compiler, not a textual prefix.
		for (const auto& Variant : {std::string("/*") + std::string(512, 'x') + "*/\n" + Source,
			std::string("#include<metal_stdlib>\n") + Source.substr(Source.find('\n') + 1),
			std::string("kernel void shortMain(){}")})
		{
			const bool Short = Variant.size() < 32;
			Durin::FByteBuffer VariantCode;
			for (char Character : Variant) VariantCode.push_back(std::byte(Character));
			auto Desc = Durin::FMetalShaderFixture::Create("source formatting",
				Durin::EShaderFrequency::Compute, VariantCode, Durin::FXxHash128::HashBuffer(VariantCode));
			Desc.Target = Durin::MetalShaderTarget;
			Desc.CodeFormat = Durin::EShaderCodeFormat::MslSource;
			Desc.ComputeThreadGroupSize = {1, 1, 1};
			Desc.SetEntryPoint(Short ? "shortMain" : "computeMain");
			if (!Short) Desc.Bindings.push_back({0, 0, Durin::ERHIBindingType::BufferUAV, 0, 1});
			Desc.RemapIdentity = Durin::ComputeMetalBindingRemapIdentity(
				Desc.Frequency, Desc.Bindings);
			EXPECT_TRUE(Durin::GDynamicRHI->RHICreateShader(Durin::FinalizeMetalFixture(Desc)));
		}
	});
}

TEST(FMetalRHIHeadlessTests, RecordedTriangleDrawFillsColorTargetInBothExecutionModes)
{
	FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
	for (const char* Mode : {"inline", "threaded"})
	{
		SCOPED_TRACE(Mode);
		FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", Mode);
		Durin::Testing::FScopedRHIEnvironment DeviceScope(Durin::ERHIInitializationMode::Headless);
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			auto& Commands = Durin::FRHICommandListImmediate::Get();
			const std::string Source = "#include <metal_stdlib>\nusing namespace metal;\n"
				"struct VertexInput { float2 position [[attribute(0)]]; };\n"
				"vertex float4 vertexMain(VertexInput input [[stage_in]]) { "
				"return float4(input.position, 0, 1); }\n"
				"fragment float4 fragmentMain() { return float4(0, 1, 0, 1); }\n"
				"fragment float4 opaqueRed() { return float4(1, 0, 0, 1); }\n"
				"fragment uint2 idsMain() { return uint2(0x12345678u, 0x9abcdef0u); }\n"
				"fragment float4 blendMain() { return float4(1, 0, 0, 0.5); }\n"
				"struct MRTOutput { float4 a [[color(0)]]; float4 b [[color(1)]]; "
				"float4 c [[color(2)]]; float4 d [[color(3)]]; float4 e [[color(4)]]; };\n"
				"fragment MRTOutput mrtMain() { MRTOutput o; "
				"o.a=float4(1,0,0,1); o.b=float4(0,1,0,1); "
				"o.c=float4(0,0,1,1); o.d=float4(1,0,0,1); o.e=float4(1,1,0,1); return o; }\n"
				"kernel void writeArgs(device uint* args [[buffer(0)]]) { "
				"args[0]=3; args[1]=1; args[2]=1; args[3]=0; args[4]=0; }\n";
			Durin::FByteBuffer Code;
			for (char Character : Source) Code.push_back(std::byte(Character));
			auto MakeShader = [&](const char* Entry,
				Durin::EShaderFrequency Frequency) {
				auto Desc = Durin::FMetalShaderFixture::Create(Entry,
					Frequency, Code, Durin::FXxHash128::HashBuffer(Code));
				Desc.Target = Durin::MetalShaderTarget;
				Desc.CodeFormat = Durin::EShaderCodeFormat::MslSource;
				Desc.SetEntryPoint(Entry);
				if (Frequency == Durin::EShaderFrequency::Compute)
				{
					Desc.ComputeThreadGroupSize = {1, 1, 1};
					Desc.Bindings.push_back({0, 0,
						Durin::ERHIBindingType::BufferUAV, 0, 1});
				}
				Desc.RemapIdentity = Durin::ComputeMetalBindingRemapIdentity(
					Frequency, Desc.Bindings);
				return Durin::GDynamicRHI->RHICreateShader(Durin::FinalizeMetalFixture(Desc));
			};
			auto Vertex = MakeShader("vertexMain", Durin::EShaderFrequency::Vertex);
			auto Fragment = MakeShader("fragmentMain", Durin::EShaderFrequency::Fragment);
			ASSERT_TRUE(Vertex);
			ASSERT_TRUE(Fragment);
			Durin::FVertexDeclarationElementList Elements{};
			Elements[0] = {0, 0, Durin::EVertexElementType::Float2, 0, 8};
			auto Declaration = Durin::GDynamicRHI->RHICreateVertexDeclaration(Elements);
			ASSERT_TRUE(Declaration);
			const float Positions[6] = {-1.0f, -1.0f, 3.0f, -1.0f,
				-1.0f, 3.0f};
			auto VertexBufferDesc = Durin::FRHIBufferCreateDesc::Create(
				"Metal triangle vertices", sizeof(Positions), sizeof(float) * 2,
				Durin::EBufferUsageFlags::VertexBuffer | Durin::EBufferUsageFlags::DestinationCopy);
			VertexBufferDesc.InitialData = {.Data = Positions,
				.Size = sizeof(Positions)};
			auto VertexBufferResult = Durin::GDynamicRHI->RHICreateBuffer(
				Commands, VertexBufferDesc);
			ASSERT_TRUE(VertexBufferResult);
			auto VertexBuffer = std::move(VertexBufferResult);
			// Exercise an upload recorded before any explicit GPU submission.
			Commands.WriteBuffer(VertexBuffer.GetReference(), Positions,
				sizeof(Positions), 0);
			Commands.Transition({VertexBuffer.GetReference(),
				Durin::ERHIAccess::TransferWrite, Durin::ERHIAccess::VertexBufferRead});
			auto TextureDesc = Durin::FRHITextureCreateDesc::Create2D(
				"Metal triangle target", 8, 8, Durin::EPixelFormat::RGBA8_UNORM);
			TextureDesc.SetFlags(Durin::ETextureCreateFlags::RenderTargetable
				| Durin::ETextureCreateFlags::CPUReadback);
			auto Created = Durin::GDynamicRHI->RHICreateTexture(Commands, TextureDesc);
			ASSERT_TRUE(Created);
			auto Texture = std::move(Created);
			Durin::FRHIRenderPassInfo Pass;
			Pass.RenderTargetLayout.NumColorRenderTargets = 1;
			Pass.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format =
				Durin::EPixelFormat::RGBA8_UNORM;
			Pass.ColorRenderTargets[0] = Texture.GetReference();
			Pass.ColorClearValues[0] = Durin::FClearValueBinding(1.0f, 0.0f, 0.0f, 1.0f);
			ASSERT_TRUE(Pass.RenderTargetLayout.IsValid());
			Durin::FGraphicsPipelineStateInitializer Initializer;
			Initializer.BoundShaders = {Vertex.GetReference(), Fragment.GetReference()};
			Initializer.VertexDeclaration = Declaration.GetReference();
			Initializer.RenderTargetLayout = Pass.RenderTargetLayout;
			Initializer.RasterizerState = Durin::RHICreateRasterizerState({.CullMode = Durin::ERHICullMode::None});
			auto Pipeline = Durin::GDynamicRHI->RHICreateGraphicsPipelineState(
				"MetalTriangle", Initializer);
			ASSERT_TRUE(Pipeline);
			const auto Signal = Commands.BeginGPUSubmission(
				{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
			Commands.SwitchPipeline(Durin::ERHIPipeline::Graphics);
			Commands.Transition({Pass.ColorRenderTargets[0],
				Durin::ERHIAccess::Discard, Durin::ERHIAccess::ColorAttachmentReadWrite});
			Commands.BeginRenderPass(Pass, "MetalTriangle");
			Commands.BindVertexBuffer(0, VertexBuffer.GetReference(), 0);
			Commands.SetGraphicsPipelineState(*Pipeline);
			Commands.Draw({.VertexCount = 3});
			Commands.EndRenderPass();
			Commands.EndGPUSubmission();
			Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
				Durin::ERHISubmitFlags::SubmitToGPU);
			ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(Signal, 1'000'000'000),
				Durin::ERHIGPUWaitResult::Complete);
			Durin::FByteBuffer Pixels;
			ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
				Commands, Texture.GetReference(), 0, 0, Pixels));
			ASSERT_EQ(Pixels.size(), 8u * 8u * 4u);
			for (size_t Index = 0; Index < Pixels.size(); Index += 4)
			{
				EXPECT_EQ(Pixels[Index], std::byte{0});
				EXPECT_EQ(Pixels[Index + 1], std::byte{255});
				EXPECT_EQ(Pixels[Index + 2], std::byte{0});
				EXPECT_EQ(Pixels[Index + 3], std::byte{255});
			}
			const float LinePositions[4] = {-1.0f, 0.0f, 1.0f, 0.0f};
			auto LineBufferDesc = Durin::FRHIBufferCreateDesc::Create(
				"Metal line vertices", sizeof(LinePositions), sizeof(float) * 2,
				Durin::EBufferUsageFlags::VertexBuffer);
			LineBufferDesc.InitialData = {.Data = LinePositions,
				.Size = sizeof(LinePositions)};
			auto LineBufferResult = Durin::GDynamicRHI->RHICreateBuffer(
				Commands, LineBufferDesc);
			ASSERT_TRUE(LineBufferResult);
			auto LineBuffer = std::move(LineBufferResult);
			auto LineInitializer = Initializer;
			LineInitializer.PrimitiveTopology =
				Durin::FGraphicsPipelineStateInitializer::EPrimitiveTopology::LineList;
			auto LinePipeline = Durin::GDynamicRHI->RHICreateGraphicsPipelineState(
				"MetalLine", LineInitializer);
			ASSERT_TRUE(LinePipeline);
			const auto LineSignal = Commands.BeginGPUSubmission(
				{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
			Commands.BeginRenderPass(Pass, "MetalLine");
			Commands.SetGraphicsPipelineState(*LinePipeline);
			Commands.BindVertexBuffer(0, LineBuffer.GetReference(), 0);
			Commands.Draw({.VertexCount = 2});
			Commands.EndRenderPass();
			Commands.EndGPUSubmission();
			Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
				Durin::ERHISubmitFlags::SubmitToGPU);
			ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(
				LineSignal, 1'000'000'000), Durin::ERHIGPUWaitResult::Complete);
			Pixels.clear();
			ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
				Commands, Texture.GetReference(), 0, 0, Pixels));
			ASSERT_EQ(Pixels.size(), 8u * 8u * 4u);
			size_t GreenPixels = 0;
			for (size_t Index = 0; Index < Pixels.size(); Index += 4)
				if (Pixels[Index] == std::byte{0}
					&& Pixels[Index + 1] == std::byte{255}) ++GreenPixels;
			EXPECT_GT(GreenPixels, 0u);
			EXPECT_LT(GreenPixels, 64u);
			const auto ClippedSignal = Commands.BeginGPUSubmission(
				{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
			Commands.BeginRenderPass(Pass, "MetalClippedTriangle");
			Commands.SetGraphicsPipelineState(*Pipeline);
			Commands.BindVertexBuffer(0, VertexBuffer.GetReference(), 0);
			Commands.SetViewport(0, 0, 0, 4, 8, 1);
			Commands.SetScissor(1, 2, 2, 4);
			Commands.Draw({.VertexCount = 3});
			Commands.EndRenderPass();
			Commands.EndGPUSubmission();
			Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
				Durin::ERHISubmitFlags::SubmitToGPU);
			ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(
				ClippedSignal, 1'000'000'000), Durin::ERHIGPUWaitResult::Complete);
			Pixels.clear();
			ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
				Commands, Texture.GetReference(), 0, 0, Pixels));
			ASSERT_EQ(Pixels.size(), 8u * 8u * 4u);
			for (uint32_t Y = 0; Y < 8; ++Y)
				for (uint32_t X = 0; X < 8; ++X)
				{
					const size_t Offset = (Y * 8 + X) * 4;
					const bool bDrawn = X >= 1 && X < 3 && Y >= 2 && Y < 6;
					EXPECT_EQ(Pixels[Offset], bDrawn ? std::byte{0} : std::byte{255});
					EXPECT_EQ(Pixels[Offset + 1], bDrawn ? std::byte{255} : std::byte{0});
					EXPECT_EQ(Pixels[Offset + 2], std::byte{0});
					EXPECT_EQ(Pixels[Offset + 3], std::byte{255});
				}
			// Direct draws skip both sentinels with the binding offset; indirect draws
			// combine a one-index binding offset with FirstIndex = 1.
			const uint16_t Indices[5] = {9, 9, 0, 1, 2};
			auto IndexDesc = Durin::FRHIBufferCreateDesc::Create(
				"Metal triangle indices", sizeof(Indices), sizeof(uint16_t),
				Durin::EBufferUsageFlags::IndexBuffer);
			IndexDesc.InitialData = {.Data = Indices, .Size = sizeof(Indices)};
			auto IndexResult = Durin::GDynamicRHI->RHICreateBuffer(
				Commands, IndexDesc);
			ASSERT_TRUE(IndexResult);
			auto IndexBuffer = std::move(IndexResult);
			const auto IndexedSignal = Commands.BeginGPUSubmission(
				{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
			Commands.BeginRenderPass(Pass, "MetalIndexedTriangle");
			Commands.SetGraphicsPipelineState(*Pipeline);
			Commands.BindVertexBuffer(0, VertexBuffer.GetReference(), 0);
			Commands.BindIndexBuffer(IndexBuffer.GetReference(), 2 * sizeof(uint16_t));
			Commands.DrawIndexed({.IndexCount = 3});
			Commands.EndRenderPass();
			Commands.EndGPUSubmission();
			Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
				Durin::ERHISubmitFlags::SubmitToGPU);
			ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(
				IndexedSignal, 1'000'000'000), Durin::ERHIGPUWaitResult::Complete);
			Pixels.clear();
			ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
				Commands, Texture.GetReference(), 0, 0, Pixels));
			ASSERT_EQ(Pixels.size(), 8u * 8u * 4u);
			for (size_t Index = 0; Index < Pixels.size(); Index += 4)
			{
				EXPECT_EQ(Pixels[Index], std::byte{0});
				EXPECT_EQ(Pixels[Index + 1], std::byte{255});
				EXPECT_EQ(Pixels[Index + 2], std::byte{0});
				EXPECT_EQ(Pixels[Index + 3], std::byte{255});
			}
			ASSERT_NE(Durin::GDynamicRHI->RHIGetCapabilities(), nullptr);
			EXPECT_TRUE(Durin::GDynamicRHI->RHIGetCapabilities()->bSupportsIndirectDraw);
			const Durin::FRHIDrawIndirectArguments DrawArgs{3, 1, 0, 0};
			auto DrawArgsDesc = Durin::FRHIBufferCreateDesc::Create(
				"Metal indirect draw arguments", sizeof(DrawArgs), sizeof(uint32_t),
				Durin::EBufferUsageFlags::DrawIndirect);
			DrawArgsDesc.InitialData = {.Data = &DrawArgs, .Size = sizeof(DrawArgs)};
			auto DrawArgsResult = Durin::GDynamicRHI->RHICreateBuffer(
				Commands, DrawArgsDesc);
			ASSERT_TRUE(DrawArgsResult);
			auto DrawArgsBuffer = std::move(DrawArgsResult);
			const auto IndirectSignal = Commands.BeginGPUSubmission(
				{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
			Commands.BeginRenderPass(Pass, "MetalIndirectTriangle");
			Commands.SetGraphicsPipelineState(*Pipeline);
			Commands.BindVertexBuffer(0, VertexBuffer.GetReference(), 0);
			Commands.DrawIndirect(DrawArgsBuffer.GetReference(), 0);
			Commands.EndRenderPass();
			Commands.EndGPUSubmission();
			Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
				Durin::ERHISubmitFlags::SubmitToGPU);
			ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(
				IndirectSignal, 1'000'000'000), Durin::ERHIGPUWaitResult::Complete);
			Pixels.clear();
			ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
				Commands, Texture.GetReference(), 0, 0, Pixels));
			ASSERT_EQ(Pixels.size(), 8u * 8u * 4u);
			for (size_t Index = 0; Index < Pixels.size(); Index += 4)
			{
				EXPECT_EQ(Pixels[Index], std::byte{0});
				EXPECT_EQ(Pixels[Index + 1], std::byte{255});
				EXPECT_EQ(Pixels[Index + 2], std::byte{0});
				EXPECT_EQ(Pixels[Index + 3], std::byte{255});
			}
			const Durin::FRHIDrawIndexedIndirectArguments IndexedArgs{3, 1, 1, 0, 0};
			auto IndexedArgsDesc = Durin::FRHIBufferCreateDesc::Create(
				"Metal indexed indirect arguments", sizeof(IndexedArgs),
				sizeof(uint32_t), Durin::EBufferUsageFlags::DrawIndirect);
			IndexedArgsDesc.InitialData = {.Data = &IndexedArgs,
				.Size = sizeof(IndexedArgs)};
			auto IndexedArgsResult = Durin::GDynamicRHI->RHICreateBuffer(
				Commands, IndexedArgsDesc);
			ASSERT_TRUE(IndexedArgsResult);
			auto IndexedArgsBuffer = std::move(IndexedArgsResult);
			const auto IndexedIndirectSignal = Commands.BeginGPUSubmission(
				{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
			Commands.BeginRenderPass(Pass, "MetalIndexedIndirectTriangle");
			Commands.SetGraphicsPipelineState(*Pipeline);
			Commands.BindVertexBuffer(0, VertexBuffer.GetReference(), 0);
			Commands.BindIndexBuffer(IndexBuffer.GetReference(), sizeof(uint16_t));
			Commands.DrawIndexedIndirect(IndexedArgsBuffer.GetReference(), 0);
			Commands.EndRenderPass();
			Commands.EndGPUSubmission();
			Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
				Durin::ERHISubmitFlags::SubmitToGPU);
			ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(
				IndexedIndirectSignal, 1'000'000'000),
				Durin::ERHIGPUWaitResult::Complete);
			Pixels.clear();
			ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
				Commands, Texture.GetReference(), 0, 0, Pixels));
			ASSERT_EQ(Pixels.size(), 8u * 8u * 4u);
			for (size_t Index = 0; Index < Pixels.size(); Index += 4)
			{
				EXPECT_EQ(Pixels[Index], std::byte{0});
				EXPECT_EQ(Pixels[Index + 1], std::byte{255});
				EXPECT_EQ(Pixels[Index + 2], std::byte{0});
				EXPECT_EQ(Pixels[Index + 3], std::byte{255});
			}
			auto ArgsShader = MakeShader("writeArgs", Durin::EShaderFrequency::Compute);
			ASSERT_TRUE(ArgsShader);
			Durin::FComputePipelineStateInitializer ArgsPipelineDesc;
			ArgsPipelineDesc.ComputeShader = ArgsShader.GetReference();
			auto ArgsPipeline = Durin::GDynamicRHI->RHICreateComputePipelineState(
				"MetalWriteIndirectArgs", ArgsPipelineDesc);
			ASSERT_TRUE(ArgsPipeline);
			auto GpuArgsDesc = Durin::FRHIBufferCreateDesc::Create(
				"Metal GPU authored indexed draw", sizeof(IndexedArgs),
				sizeof(uint32_t), Durin::EBufferUsageFlags::DrawIndirect
					| Durin::EBufferUsageFlags::StructuredBuffer
					| Durin::EBufferUsageFlags::UnorderedAccess);
			auto GpuArgsResult = Durin::GDynamicRHI->RHICreateBuffer(
				Commands, GpuArgsDesc);
			ASSERT_TRUE(GpuArgsResult);
			auto GpuArgs = std::move(GpuArgsResult);
			auto GpuArgsView = Commands.CreateUnorderedAccessView(GpuArgs.GetReference(), Durin::FRHIViewDesc::CreateBufferUAV());
			ASSERT_TRUE(GpuArgsView);
			const Durin::FRHIShaderParameterResource GpuArgsParameter{
				.Resource = GpuArgsView.GetReference(), .SetIndex = 0,
				.BindingIndex = 0, .Type = Durin::ERHIBindingType::BufferUAV};
			const auto GpuIndirectSignal = Commands.BeginGPUSubmission(
				{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
			Commands.SwitchPipeline(Durin::ERHIPipeline::Graphics);
			Commands.TransitionInternal({GpuArgs.GetReference(),
				Durin::ERHIAccess::Discard, Durin::ERHIAccess::ComputeShaderReadWrite});
			Commands.SetComputePipelineState(*ArgsPipeline);
			Commands.SetShaderParameters(ArgsShader.GetReference(),
				std::span(&GpuArgsParameter, 1));
			Commands.Dispatch(1, 1, 1);
			Commands.SwitchPipeline(Durin::ERHIPipeline::Graphics);
			Commands.TransitionInternal({GpuArgs.GetReference(),
				Durin::ERHIAccess::ComputeShaderReadWrite, Durin::ERHIAccess::IndirectArgumentRead});
			Commands.BeginRenderPass(Pass, "MetalGpuAuthoredIndirectTriangle");
			Commands.SetGraphicsPipelineState(*Pipeline);
			Commands.BindVertexBuffer(0, VertexBuffer.GetReference(), 0);
			Commands.BindIndexBuffer(IndexBuffer.GetReference(), sizeof(uint16_t));
			Commands.DrawIndexedIndirect(GpuArgs.GetReference(), 0);
			Commands.EndRenderPass();
			Commands.EndGPUSubmission();
			Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
				Durin::ERHISubmitFlags::SubmitToGPU);
			ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(
				GpuIndirectSignal, 1'000'000'000),
				Durin::ERHIGPUWaitResult::Complete);
			Pixels.clear();
			ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
				Commands, Texture.GetReference(), 0, 0, Pixels));
			ASSERT_EQ(Pixels.size(), 8u * 8u * 4u);
			for (size_t Index = 0; Index < Pixels.size(); Index += 4)
			{
				EXPECT_EQ(Pixels[Index], std::byte{0});
				EXPECT_EQ(Pixels[Index + 1], std::byte{255});
				EXPECT_EQ(Pixels[Index + 2], std::byte{0});
				EXPECT_EQ(Pixels[Index + 3], std::byte{255});
			}
			auto BlendFragment = MakeShader("blendMain", Durin::EShaderFrequency::Fragment);
			ASSERT_TRUE(BlendFragment);
			auto BlendInitializer = Initializer;
			BlendInitializer.BoundShaders.FragmentShader = BlendFragment.GetReference();
			BlendInitializer.BlendState = Durin::RHICreateBlendState({Durin::FRHIColorBlendState::StraightAlpha()});
			auto BlendPipeline = Durin::GDynamicRHI->RHICreateGraphicsPipelineState(
				"MetalAlphaBlend", BlendInitializer);
			ASSERT_TRUE(BlendPipeline);
			auto BlendPass = Pass;
			BlendPass.ColorClearValues[0] = Durin::FClearValueBinding(0.0f, 0.0f, 1.0f, 1.0f);
			const auto BlendSignal = Commands.BeginGPUSubmission(
				{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
			Commands.BeginRenderPass(BlendPass, "MetalAlphaBlend");
			Commands.SetGraphicsPipelineState(*BlendPipeline);
			Commands.BindVertexBuffer(0, VertexBuffer.GetReference(), 0);
			Commands.Draw({.VertexCount = 3});
			Commands.EndRenderPass();
			Commands.EndGPUSubmission();
			Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
				Durin::ERHISubmitFlags::SubmitToGPU);
			ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(
				BlendSignal, 1'000'000'000), Durin::ERHIGPUWaitResult::Complete);
			Pixels.clear();
			ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
				Commands, Texture.GetReference(), 0, 0, Pixels));
			ASSERT_EQ(Pixels.size(), 8u * 8u * 4u);
			for (size_t Index = 0; Index < Pixels.size(); Index += 4)
			{
				EXPECT_EQ(Pixels[Index], std::byte{128});
				EXPECT_EQ(Pixels[Index + 1], std::byte{0});
				EXPECT_EQ(Pixels[Index + 2], std::byte{128});
				EXPECT_EQ(Pixels[Index + 3], std::byte{255});
			}
			auto CheckBlendFactors = [&](const char* Name,
				const Durin::FRHIColorBlendState& BlendState,
				std::byte Red, std::byte Blue, std::byte Alpha) {
				auto BlendFactorInitializer = BlendInitializer;
				{
					auto StateDesc = BlendFactorInitializer.BlendState->GetInitializer();
					StateDesc[0] = BlendState;
					BlendFactorInitializer.BlendState = Durin::RHICreateBlendState(StateDesc);
				}
				auto Pipeline = Durin::GDynamicRHI->RHICreateGraphicsPipelineState(
					Name, BlendFactorInitializer);
				EXPECT_TRUE(Pipeline);
				if (!Pipeline) return;
				const auto Signal = Commands.BeginGPUSubmission(
					{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
				Commands.BeginRenderPass(BlendPass, Name);
				Commands.SetGraphicsPipelineState(*Pipeline);
				Commands.BindVertexBuffer(0, VertexBuffer.GetReference(), 0);
				Commands.Draw({.VertexCount = 3});
				Commands.EndRenderPass();
				Commands.EndGPUSubmission();
				Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
					Durin::ERHISubmitFlags::SubmitToGPU);
				EXPECT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(
					Signal, 1'000'000'000), Durin::ERHIGPUWaitResult::Complete);
				Pixels.clear();
				EXPECT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
					Commands, Texture.GetReference(), 0, 0, Pixels));
				EXPECT_EQ(Pixels.size(), 8u * 8u * 4u);
				for (size_t Index = 0; Index + 3 < Pixels.size(); Index += 4)
				{
					EXPECT_EQ(Pixels[Index], Red);
					EXPECT_EQ(Pixels[Index + 1], std::byte{0});
					EXPECT_EQ(Pixels[Index + 2], Blue);
					EXPECT_EQ(Pixels[Index + 3], Alpha);
				}
			};
			auto ConstantBlend = BlendInitializer.BlendState->GetInitializer()[0];
			ConstantBlend.SrcColorFactor = Durin::ERHIBlendFactor::OneMinusConstantColor;
			ConstantBlend.DstColorFactor = Durin::ERHIBlendFactor::ConstantColor;
			ConstantBlend.SrcAlphaFactor = Durin::ERHIBlendFactor::OneMinusConstantAlpha;
			ConstantBlend.DstAlphaFactor = Durin::ERHIBlendFactor::ConstantAlpha;
			CheckBlendFactors("MetalConstantBlend", ConstantBlend,
				std::byte{255}, std::byte{0}, std::byte{128});
			auto SaturatedBlend = BlendInitializer.BlendState->GetInitializer()[0];
			SaturatedBlend.SrcColorFactor = Durin::ERHIBlendFactor::SrcAlphaSaturate;
			SaturatedBlend.DstColorFactor = Durin::ERHIBlendFactor::One;
			CheckBlendFactors("MetalSaturatedBlend", SaturatedBlend,
				std::byte{0}, std::byte{255}, std::byte{255});
			auto MaskInitializer = BlendInitializer;
			{
				auto StateDesc = MaskInitializer.BlendState->GetInitializer();
				StateDesc[0] = {};
				StateDesc[0].ColorWriteMask = Durin::ERHIColorWriteMask::Red;
				MaskInitializer.BlendState = Durin::RHICreateBlendState(StateDesc);
			}
			auto MaskPipeline = Durin::GDynamicRHI->RHICreateGraphicsPipelineState(
				"MetalRedOnly", MaskInitializer);
			ASSERT_TRUE(MaskPipeline);
			const auto MaskSignal = Commands.BeginGPUSubmission(
				{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
			Commands.BeginRenderPass(BlendPass, "MetalRedOnly");
			Commands.SetGraphicsPipelineState(*MaskPipeline);
			Commands.BindVertexBuffer(0, VertexBuffer.GetReference(), 0);
			Commands.Draw({.VertexCount = 3});
			Commands.EndRenderPass();
			Commands.EndGPUSubmission();
			Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
				Durin::ERHISubmitFlags::SubmitToGPU);
			ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(
				MaskSignal, 1'000'000'000), Durin::ERHIGPUWaitResult::Complete);
			Pixels.clear();
			ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
				Commands, Texture.GetReference(), 0, 0, Pixels));
			ASSERT_EQ(Pixels.size(), 8u * 8u * 4u);
			for (size_t Index = 0; Index < Pixels.size(); Index += 4)
			{
				EXPECT_EQ(Pixels[Index], std::byte{255});
				EXPECT_EQ(Pixels[Index + 1], std::byte{0});
				EXPECT_EQ(Pixels[Index + 2], std::byte{255});
				EXPECT_EQ(Pixels[Index + 3], std::byte{255});
			}
			auto MrtFragment = MakeShader("mrtMain", Durin::EShaderFrequency::Fragment);
			ASSERT_TRUE(MrtFragment);
			auto SecondTextureResult = Durin::GDynamicRHI->RHICreateTexture(
				Commands, TextureDesc);
			auto ThirdTextureResult = Durin::GDynamicRHI->RHICreateTexture(
				Commands, TextureDesc);
			auto CustomData = Durin::GDynamicRHI->RHICreateTexture(Commands, TextureDesc);
			ASSERT_TRUE(CustomData);
			auto EmissiveDesc = TextureDesc;
			EmissiveDesc.Format = Durin::EPixelFormat::R11G11B10_FLOAT;
			auto EmissiveResult = Durin::GDynamicRHI->RHICreateTexture(
				Commands, EmissiveDesc);
			auto GBufferDepthDesc = Durin::FRHITextureCreateDesc::Create2D(
				"Metal GBuffer depth", 8, 8, Durin::EPixelFormat::D32);
			GBufferDepthDesc.SetFlags(Durin::ETextureCreateFlags::DepthStencilTargetable
				| Durin::ETextureCreateFlags::CPUReadback);
			auto GBufferDepthResult = Durin::GDynamicRHI->RHICreateTexture(
				Commands, GBufferDepthDesc);
			ASSERT_TRUE(SecondTextureResult);
			ASSERT_TRUE(ThirdTextureResult);
			ASSERT_TRUE(EmissiveResult);
			ASSERT_TRUE(GBufferDepthResult);
			auto SecondTexture = std::move(SecondTextureResult);
			auto ThirdTexture = std::move(ThirdTextureResult);
			auto Emissive = std::move(EmissiveResult);
			auto GBufferDepth = std::move(GBufferDepthResult);
			auto MrtPass = Pass;
			MrtPass.RenderTargetLayout.NumColorRenderTargets = 5;
			for (uint32_t Index = 1; Index < MrtPass.RenderTargetLayout.NumColorRenderTargets; ++Index)
				MrtPass.RenderTargetLayout.ColorAttachments[Index] =
					MrtPass.RenderTargetLayout.ColorAttachments[0];
			MrtPass.RenderTargetLayout.ColorAttachments[3].RenderTarget.Format =
				Durin::EPixelFormat::R11G11B10_FLOAT;
			MrtPass.ColorRenderTargets[1] = SecondTexture.GetReference();
			MrtPass.ColorRenderTargets[2] = ThirdTexture.GetReference();
			MrtPass.ColorRenderTargets[3] = Emissive.GetReference();
			MrtPass.ColorRenderTargets[4] = CustomData.GetReference();
			MrtPass.ColorClearValues[4] = Durin::FClearValueBinding(0.0f, 0.0f, 0.0f, 1.0f);
			MrtPass.ColorClearValues[1] = Durin::FClearValueBinding(0.0f, 0.0f, 1.0f, 1.0f);
			MrtPass.ColorClearValues[2] = Durin::FClearValueBinding(0.0f, 0.0f, 0.0f, 1.0f);
			MrtPass.ColorClearValues[3] = Durin::FClearValueBinding(0.0f, 0.0f, 0.0f, 1.0f);
			MrtPass.RenderTargetLayout.bHasDepthStencil = true;
			MrtPass.RenderTargetLayout.DepthStencilAttachment.Format =
				Durin::EPixelFormat::D32;
			MrtPass.DepthStencilRenderTarget = GBufferDepth.GetReference();
			MrtPass.DepthStencilClearValue = Durin::FClearValueBinding(1.0f, 0u);
			ASSERT_TRUE(MrtPass.RenderTargetLayout.IsValid());
			auto MrtInitializer = Initializer;
			MrtInitializer.BoundShaders.FragmentShader = MrtFragment.GetReference();
			MrtInitializer.RenderTargetLayout = MrtPass.RenderTargetLayout;
			{
				auto StateDesc = MrtInitializer.DepthStencilState->GetInitializer();
				StateDesc.bEnableTest = true;
				StateDesc.bEnableWrite = true;
				StateDesc.CompareOp = Durin::ERHIDepthCompareOp::Less;
				MrtInitializer.DepthStencilState = Durin::RHICreateDepthStencilState(StateDesc);
			}
			auto MrtPipeline = Durin::GDynamicRHI->RHICreateGraphicsPipelineState(
				"MetalFiveColorTargets", MrtInitializer);
			ASSERT_TRUE(MrtPipeline);
			const auto MrtSignal = Commands.BeginGPUSubmission(
				{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
			Commands.Transition(std::array{
				Durin::FRHITransitionInfo::Whole(MrtPass.ColorRenderTargets[1], Durin::ERHIAccess::Discard, Durin::ERHIAccess::ColorAttachmentReadWrite),
				Durin::FRHITransitionInfo::Whole(MrtPass.ColorRenderTargets[2], Durin::ERHIAccess::Discard, Durin::ERHIAccess::ColorAttachmentReadWrite),
				Durin::FRHITransitionInfo::Whole(MrtPass.ColorRenderTargets[3], Durin::ERHIAccess::Discard, Durin::ERHIAccess::ColorAttachmentReadWrite),
				Durin::FRHITransitionInfo::Whole(MrtPass.ColorRenderTargets[4], Durin::ERHIAccess::Discard, Durin::ERHIAccess::ColorAttachmentReadWrite),
				Durin::FRHITransitionInfo::Whole(MrtPass.DepthStencilRenderTarget, Durin::ERHIAccess::Discard, Durin::ERHIAccess::DepthStencilReadWrite)});
			Commands.BeginRenderPass(MrtPass, "MetalFiveColorTargets");
			Commands.SetGraphicsPipelineState(*MrtPipeline);
			Commands.BindVertexBuffer(0, VertexBuffer.GetReference(), 0);
			Commands.Draw({.VertexCount = 3});
			Commands.EndRenderPass();
			Commands.EndGPUSubmission();
			Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
				Durin::ERHISubmitFlags::SubmitToGPU);
			ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(
				MrtSignal, 1'000'000'000), Durin::ERHIGPUWaitResult::Complete);
			for (auto* Target : {Texture.GetReference(), SecondTexture.GetReference(),
				ThirdTexture.GetReference(), CustomData.GetReference()})
			{
				Pixels.clear();
				ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
					Commands, Target, 0, 0, Pixels));
				ASSERT_EQ(Pixels.size(), 8u * 8u * 4u);
				const bool bFirst = Target == Texture.GetReference();
				const bool bThird = Target == ThirdTexture.GetReference();
				for (size_t Index = 0; Index < Pixels.size(); Index += 4)
				{
					EXPECT_EQ(Pixels[Index], (bFirst || Target == CustomData.GetReference()) ? std::byte{255} : std::byte{0});
					EXPECT_EQ(Pixels[Index + 1], (!bFirst && !bThird)
						? std::byte{255} : std::byte{0});
					EXPECT_EQ(Pixels[Index + 2], bThird ? std::byte{255} : std::byte{0});
					EXPECT_EQ(Pixels[Index + 3], std::byte{255});
				}
			}
			Pixels.clear();
			ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
				Commands, Emissive.GetReference(), 0, 0, Pixels));
			ASSERT_EQ(Pixels.size(), 8u * 8u * 4u);
			for (size_t Index = 0; Index < Pixels.size(); Index += 4)
			{
				EXPECT_EQ(Pixels[Index], std::byte{0xc0});
				EXPECT_EQ(Pixels[Index + 1], std::byte{0x03});
				EXPECT_EQ(Pixels[Index + 2], std::byte{0});
				EXPECT_EQ(Pixels[Index + 3], std::byte{0});
			}
			Pixels.clear();
			ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
				Commands, GBufferDepth.GetReference(), 0, 0, Pixels));
			ASSERT_EQ(Pixels.size(), 8u * 8u * sizeof(float));
			for (size_t Index = 0; Index < Pixels.size(); Index += sizeof(float))
			{
				float Depth = 1.0f;
				std::memcpy(&Depth, Pixels.data() + Index, sizeof(Depth));
				EXPECT_FLOAT_EQ(Depth, 0.0f);
			}
			auto RedFragment = MakeShader("opaqueRed", Durin::EShaderFrequency::Fragment);
			auto IdFragment = MakeShader("idsMain", Durin::EShaderFrequency::Fragment);
			ASSERT_TRUE(RedFragment);
			ASSERT_TRUE(IdFragment);
			for (const auto Format : {Durin::EPixelFormat::R8_UNORM,
				Durin::EPixelFormat::BGRA8_UNORM,
				Durin::EPixelFormat::SBGRA8_UNORM,
				Durin::EPixelFormat::SRGBA8_UNORM,
				Durin::EPixelFormat::RGBA16_FLOAT,
				Durin::EPixelFormat::RG32_UINT})
			{
				SCOPED_TRACE(static_cast<int>(Format));
				auto FormatDesc = TextureDesc;
				FormatDesc.Format = Format;
				ASSERT_TRUE(Durin::GDynamicRHI->RHIIsTextureSupported(FormatDesc));
				auto FormatTargetResult = Durin::GDynamicRHI->RHICreateTexture(
					Commands, FormatDesc);
				ASSERT_TRUE(FormatTargetResult);
				auto FormatTarget = std::move(FormatTargetResult);
				auto FormatPass = Pass;
				FormatPass.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format = Format;
				FormatPass.ColorRenderTargets[0] = FormatTarget.GetReference();
				auto FormatInitializer = Initializer;
				FormatInitializer.BoundShaders.FragmentShader =
					Format == Durin::EPixelFormat::RG32_UINT
						? IdFragment.GetReference() : RedFragment.GetReference();
				FormatInitializer.RenderTargetLayout = FormatPass.RenderTargetLayout;
				auto FormatPipeline = Durin::GDynamicRHI->RHICreateGraphicsPipelineState(
					"MetalColorFormat", FormatInitializer);
				ASSERT_TRUE(FormatPipeline);
				const auto FormatSignal = Commands.BeginGPUSubmission(
					{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
				Commands.Transition({FormatPass.ColorRenderTargets[0],
					Durin::ERHIAccess::Discard, Durin::ERHIAccess::ColorAttachmentReadWrite});
				Commands.BeginRenderPass(FormatPass, "MetalColorFormat");
				Commands.SetGraphicsPipelineState(*FormatPipeline);
				Commands.BindVertexBuffer(0, VertexBuffer.GetReference(), 0);
				Commands.Draw({.VertexCount = 3});
				Commands.EndRenderPass();
				Commands.EndGPUSubmission();
				Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
					Durin::ERHISubmitFlags::SubmitToGPU);
				ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(
					FormatSignal, 1'000'000'000), Durin::ERHIGPUWaitResult::Complete);
				Pixels.clear();
				ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
					Commands, FormatTarget.GetReference(), 0, 0, Pixels));
				const bool bHalf = Format == Durin::EPixelFormat::RGBA16_FLOAT;
				const bool bIds = Format == Durin::EPixelFormat::RG32_UINT;
				const bool bRedOnly = Format == Durin::EPixelFormat::R8_UNORM;
				const size_t Stride = bHalf || bIds ? 8 : bRedOnly ? 1 : 4;
				ASSERT_EQ(Pixels.size(), 8u * 8u * Stride);
				const bool bBgra = Format == Durin::EPixelFormat::BGRA8_UNORM
					|| Format == Durin::EPixelFormat::SBGRA8_UNORM;
				for (size_t Index = 0; Index < Pixels.size(); Index += Stride)
				{
					if (bRedOnly)
					{
						EXPECT_EQ(Pixels[Index], std::byte{255});
					}
					else if (bIds)
					{
						const std::array<std::byte, 8> Expected{
							std::byte{0x78}, std::byte{0x56}, std::byte{0x34},
							std::byte{0x12}, std::byte{0xf0}, std::byte{0xde},
							std::byte{0xbc}, std::byte{0x9a}};
						for (size_t Byte = 0; Byte < Expected.size(); ++Byte)
							EXPECT_EQ(Pixels[Index + Byte], Expected[Byte]);
					}
					else if (bHalf)
					{
						EXPECT_EQ(Pixels[Index], std::byte{0});
						EXPECT_EQ(Pixels[Index + 1], std::byte{0x3c});
						EXPECT_EQ(Pixels[Index + 2], std::byte{0});
						EXPECT_EQ(Pixels[Index + 3], std::byte{0});
						EXPECT_EQ(Pixels[Index + 4], std::byte{0});
						EXPECT_EQ(Pixels[Index + 5], std::byte{0});
						EXPECT_EQ(Pixels[Index + 6], std::byte{0});
						EXPECT_EQ(Pixels[Index + 7], std::byte{0x3c});
					}
					else
					{
						EXPECT_EQ(Pixels[Index], bBgra ? std::byte{0} : std::byte{255});
						EXPECT_EQ(Pixels[Index + 1], std::byte{0});
						EXPECT_EQ(Pixels[Index + 2], bBgra ? std::byte{255} : std::byte{0});
						EXPECT_EQ(Pixels[Index + 3], std::byte{255});
					}
				}
			}
		});
	}
}

TEST(FMetalRHIHeadlessTests, SparseDynamicArraysFanOutAcrossGraphicsStages)
{
	FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
	FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", "threaded");
	Durin::Testing::FScopedRHIEnvironment DeviceScope(Durin::ERHIInitializationMode::Headless);
	::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
		auto& Commands = Durin::FRHICommandListImmediate::Get();
		const std::string Source = "#include <metal_stdlib>\nusing namespace metal;\n"
			"struct V { float4 position [[position]]; float2 value; };\n"
			"vertex V vertexMain(uint id [[vertex_id]], constant float4& a [[buffer(16)]], "
			"constant float4& b [[buffer(17)]]) { "
			"float2 p[3]={float2(-1,-1),float2(3,-1),float2(-1,3)}; "
			"V o; o.position=float4(p[id],0,1); o.value=float2(a.x,b.y); return o; }\n"
			"fragment float4 fragmentMain(V in [[stage_in]], constant float4& a [[buffer(0)]], "
			"constant float4& b [[buffer(1)]]) { return float4(in.value.x,a.y,in.value.y*b.z,1); }\n";
		Durin::FByteBuffer Code;
		for (char Character : Source) Code.push_back(std::byte(Character));
		auto MakeShader = [&](const char* Entry, Durin::EShaderFrequency Frequency, uint32_t Slot) {
			auto Desc = Durin::FMetalShaderFixture::Create(Entry, Frequency, Code, Durin::FXxHash128::HashBuffer(Code));
			Desc.Target = Durin::MetalShaderTarget;
			Desc.CodeFormat = Durin::EShaderCodeFormat::MslSource;
			Desc.SetEntryPoint(Entry);
			Desc.Bindings = {{7, 65000, Durin::ERHIBindingType::UniformBuffer, Slot, 2}};
			Desc.RemapIdentity = Durin::ComputeMetalBindingRemapIdentity(Frequency, Desc.Bindings);
			return Durin::GDynamicRHI->RHICreateShader(Durin::FinalizeMetalFixture(Desc));
		};
		auto Vertex = MakeShader("vertexMain", Durin::EShaderFrequency::Vertex, 16);
		auto Fragment = MakeShader("fragmentMain", Durin::EShaderFrequency::Fragment, 0);
		ASSERT_TRUE(Vertex);
		ASSERT_TRUE(Fragment);
		auto Declaration = Durin::GDynamicRHI->RHICreateVertexDeclaration({});
		ASSERT_TRUE(Declaration);
		std::array<float, 256> Values{};
		// Red, cyan and blue at three distinct aligned dynamic offsets.
		Values[64] = 1.0f;
		Values[129] = 1.0f;
		Values[130] = 1.0f;
		Values[194] = 1.0f;
		auto UniformDesc = Durin::FRHIBufferCreateDesc::Create("Shared sparse colors", sizeof(Values), 0,
			Durin::EBufferUsageFlags::UniformBuffer);
		UniformDesc.InitialData = {.Data = Values.data(), .Size = sizeof(Values)};
		auto Uniform = Durin::GDynamicRHI->RHICreateBuffer(Commands, UniformDesc);
		ASSERT_TRUE(Uniform);
		auto View = Durin::GDynamicRHI->RHICreateUniformBufferView(Uniform.GetReference(),
			{.Offset = 0, .Size = 16, .Type = Durin::ERHIBufferViewType::Uniform});
		ASSERT_TRUE(View);
		std::array<Durin::FRHIShaderParameterResource, 2> Parameters{{
			{.Resource = View.GetReference(), .SetIndex = 7, .BindingIndex = 65000, .ArrayElement = 0,
				.Type = Durin::ERHIBindingType::UniformBuffer, .Offset = 256, .Size = 16},
			{.Resource = View.GetReference(), .SetIndex = 7, .BindingIndex = 65000, .ArrayElement = 1,
				.Type = Durin::ERHIBindingType::UniformBuffer, .Offset = 512, .Size = 16}}};
		auto ColorDesc = Durin::FRHITextureCreateDesc::Create2D("Shared sparse pixels", 3, 1, Durin::EPixelFormat::RGBA8_UNORM);
		ColorDesc.SetFlags(Durin::ETextureCreateFlags::RenderTargetable | Durin::ETextureCreateFlags::CPUReadback);
		auto Color = Durin::GDynamicRHI->RHICreateTexture(Commands, ColorDesc);
		ASSERT_TRUE(Color);
		Durin::FRHIRenderPassInfo Pass;
		Pass.RenderTargetLayout.NumColorRenderTargets = 1;
		Pass.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format = Durin::EPixelFormat::RGBA8_UNORM;
		Pass.ColorRenderTargets[0] = Color.GetReference();
		Pass.ColorClearValues[0] = Durin::FClearValueBinding(0, 0, 0, 1);
		Durin::FGraphicsPipelineStateInitializer Initializer;
		Initializer.VertexDeclaration = Declaration.GetReference();
		Initializer.BoundShaders = {Vertex.GetReference(), Fragment.GetReference()};
		Initializer.RenderTargetLayout = Pass.RenderTargetLayout;
		Initializer.RasterizerState = Durin::RHICreateRasterizerState({.CullMode = Durin::ERHICullMode::None});
		auto Pipeline = Durin::GDynamicRHI->RHICreateGraphicsPipelineState("Sparse stage fanout", Initializer);
		ASSERT_TRUE(Pipeline);
		const auto Signal = Commands.BeginGPUSubmission(
			{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
		Commands.SwitchPipeline(Durin::ERHIPipeline::Graphics);
		Commands.Transition({Pass.ColorRenderTargets[0],
			Durin::ERHIAccess::Discard, Durin::ERHIAccess::ColorAttachmentReadWrite});
		Commands.BeginRenderPass(Pass, "SparseStageFanout");
		Commands.SetGraphicsPipelineState(*Pipeline);
		// A single vertex-stage update must reach both stages at their different native slots.
		Commands.SetShaderParameters(Vertex.GetReference(), Parameters);
		Commands.SetViewport(0, 0, 0, 1, 1, 1);
		Commands.Draw({.VertexCount = 3});
		Parameters[1].Offset = 768;
		Commands.SetShaderParameters(Fragment.GetReference(), std::span(Parameters).subspan(1, 1));
		Commands.SetViewport(1, 0, 0, 2, 1, 1);
		Commands.Draw({.VertexCount = 3});
		Commands.EndRenderPass();
		Commands.EndGPUSubmission();
		Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread, Durin::ERHISubmitFlags::SubmitToGPU);
		ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(Signal, 1'000'000'000), Durin::ERHIGPUWaitResult::Complete);
		Durin::FByteBuffer Pixels;
		ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(Commands, Color.GetReference(), 0, 0, Pixels));
		ASSERT_EQ(Pixels.size(), 12u);
		const std::array<uint8_t, 12> Expected{255, 0, 255, 255, 255, 0, 0, 255, 0, 0, 0, 255};
		for (size_t Byte = 0; Byte < Expected.size(); ++Byte)
			EXPECT_EQ(std::to_integer<uint8_t>(Pixels[Byte]), Expected[Byte]) << Byte;
	});
}

TEST(FMetalRHIHeadlessTests, D32DepthRejectsFarDraw)
{
	FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
	FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", "threaded");
	Durin::Testing::FScopedRHIEnvironment DeviceScope(Durin::ERHIInitializationMode::Headless);
	::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
		auto& Commands = Durin::FRHICommandListImmediate::Get();
		const std::string Source = "#include <metal_stdlib>\nusing namespace metal;\n"
			"vertex float4 nearMain(uint id [[vertex_id]]) { "
			"float2 p[3]={float2(-1,-1),float2(3,-1),float2(-1,3)}; "
			"return float4(p[id],0.25,1); }\n"
			"vertex float4 farMain(uint id [[vertex_id]]) { "
			"float2 p[3]={float2(-1,-1),float2(3,-1),float2(-1,3)}; "
			"return float4(p[id],0.75,1); }\n"
			"fragment float4 greenMain() { return float4(0,1,0,1); }\n"
			"fragment float4 redMain() { return float4(1,0,0,1); }\n";
		Durin::FByteBuffer Code;
		for (char Character : Source) Code.push_back(std::byte(Character));
		auto MakeShader = [&](const char* Entry,
			Durin::EShaderFrequency Frequency) {
			auto Desc = Durin::FMetalShaderFixture::Create(Entry,
				Frequency, Code, Durin::FXxHash128::HashBuffer(Code));
			Desc.Target = Durin::MetalShaderTarget;
			Desc.CodeFormat = Durin::EShaderCodeFormat::MslSource;
			Desc.SetEntryPoint(Entry);
			Desc.RemapIdentity = Durin::ComputeMetalBindingRemapIdentity(
				Frequency, Desc.Bindings);
			return Durin::GDynamicRHI->RHICreateShader(Durin::FinalizeMetalFixture(Desc));
		};
		auto Near = MakeShader("nearMain", Durin::EShaderFrequency::Vertex);
		auto Far = MakeShader("farMain", Durin::EShaderFrequency::Vertex);
		auto Green = MakeShader("greenMain", Durin::EShaderFrequency::Fragment);
		auto Red = MakeShader("redMain", Durin::EShaderFrequency::Fragment);
		ASSERT_TRUE(Near);
		ASSERT_TRUE(Far);
		ASSERT_TRUE(Green);
		ASSERT_TRUE(Red);
		auto Declaration = Durin::GDynamicRHI->RHICreateVertexDeclaration({});
		ASSERT_TRUE(Declaration);
		auto ColorDesc = Durin::FRHITextureCreateDesc::Create2D(
			"Metal depth color", 8, 8, Durin::EPixelFormat::RGBA8_UNORM);
		ColorDesc.SetFlags(Durin::ETextureCreateFlags::RenderTargetable
			| Durin::ETextureCreateFlags::CPUReadback);
		auto DepthDesc = Durin::FRHITextureCreateDesc::Create2D(
			"Metal D32 depth", 8, 8, Durin::EPixelFormat::D32);
		DepthDesc.SetFlags(Durin::ETextureCreateFlags::DepthStencilTargetable
			| Durin::ETextureCreateFlags::CPUReadback);
		ASSERT_TRUE(Durin::GDynamicRHI->RHIIsTextureSupported(DepthDesc));
		auto ColorResult = Durin::GDynamicRHI->RHICreateTexture(
			Commands, ColorDesc);
		auto DepthResult = Durin::GDynamicRHI->RHICreateTexture(
			Commands, DepthDesc);
		ASSERT_TRUE(ColorResult);
		ASSERT_TRUE(DepthResult);
		auto Color = std::move(ColorResult);
		auto Depth = std::move(DepthResult);
		Durin::FRHIRenderPassInfo Pass;
		Pass.RenderTargetLayout.NumColorRenderTargets = 1;
		Pass.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format =
			Durin::EPixelFormat::RGBA8_UNORM;
		Pass.RenderTargetLayout.bHasDepthStencil = true;
		Pass.RenderTargetLayout.DepthStencilAttachment.Format =
			Durin::EPixelFormat::D32;
		Pass.ColorRenderTargets[0] = Color.GetReference();
		Pass.DepthStencilRenderTarget = Depth.GetReference();
		Pass.ColorClearValues[0] = Durin::FClearValueBinding(0, 0, 0, 1);
		Pass.DepthStencilClearValue = Durin::FClearValueBinding(1.0f, 0u);
		ASSERT_TRUE(Pass.RenderTargetLayout.IsValid());
		Durin::FGraphicsPipelineStateInitializer Initializer;
		Initializer.VertexDeclaration = Declaration.GetReference();
		Initializer.RenderTargetLayout = Pass.RenderTargetLayout;
		Initializer.RasterizerState = Durin::RHICreateRasterizerState({.CullMode = Durin::ERHICullMode::None});
		{
			auto StateDesc = Initializer.DepthStencilState->GetInitializer();
			StateDesc.bEnableTest = true;
			StateDesc.bEnableWrite = true;
			StateDesc.CompareOp = Durin::ERHIDepthCompareOp::Less;
			Initializer.DepthStencilState = Durin::RHICreateDepthStencilState(StateDesc);
		}
		Initializer.BoundShaders = {Near.GetReference(), Green.GetReference()};
		auto NearPipeline = Durin::GDynamicRHI->RHICreateGraphicsPipelineState(
			"MetalNearDepth", Initializer);
		Initializer.BoundShaders = {Far.GetReference(), Red.GetReference()};
		auto FarPipeline = Durin::GDynamicRHI->RHICreateGraphicsPipelineState(
			"MetalFarDepth", Initializer);
		ASSERT_TRUE(NearPipeline);
		ASSERT_TRUE(FarPipeline);
		const auto Signal = Commands.BeginGPUSubmission(
			{.Queue = Durin::GDynamicRHI->RHIGetQueueCapabilities().Graphics});
		Commands.SwitchPipeline(Durin::ERHIPipeline::Graphics);
		Commands.Transition({Pass.ColorRenderTargets[0],
			Durin::ERHIAccess::Discard, Durin::ERHIAccess::ColorAttachmentReadWrite});
		Commands.Transition({Pass.DepthStencilRenderTarget,
			Durin::ERHIAccess::Discard, Durin::ERHIAccess::DepthStencilReadWrite});
		Commands.BeginRenderPass(Pass, "MetalD32Occlusion");
		Commands.SetGraphicsPipelineState(*NearPipeline);
		Commands.Draw({.VertexCount = 3});
		Commands.SetGraphicsPipelineState(*FarPipeline);
		Commands.Draw({.VertexCount = 3});
		Commands.EndRenderPass();
		Commands.EndGPUSubmission();
		Commands.ImmediateFlush(Durin::EImmediateFlushType::FlushRHIThread,
			Durin::ERHISubmitFlags::SubmitToGPU);
		ASSERT_EQ(Durin::GDynamicRHI->RHIWaitForCompletion(Signal, 1'000'000'000),
			Durin::ERHIGPUWaitResult::Complete);
		Durin::FByteBuffer Pixels;
		ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
			Commands, Color.GetReference(), 0, 0, Pixels));
		ASSERT_EQ(Pixels.size(), 8u * 8u * 4u);
		for (size_t Index = 0; Index < Pixels.size(); Index += 4)
		{
			EXPECT_EQ(Pixels[Index], std::byte{0});
			EXPECT_EQ(Pixels[Index + 1], std::byte{255});
			EXPECT_EQ(Pixels[Index + 2], std::byte{0});
			EXPECT_EQ(Pixels[Index + 3], std::byte{255});
		}
		Durin::FByteBuffer DepthBytes;
		ASSERT_TRUE(Durin::GDynamicRHI->RHIReadTexture2D(
			Commands, Depth.GetReference(), 0, 0, DepthBytes));
		ASSERT_EQ(DepthBytes.size(), 8u * 8u * sizeof(float));
		for (size_t Offset = 0; Offset < DepthBytes.size(); Offset += sizeof(float))
		{
			float Value = 0;
			std::memcpy(&Value, DepthBytes.data() + Offset, sizeof(Value));
			EXPECT_FLOAT_EQ(Value, 0.25f);
		}
	});
}

TEST(FMetalRHIHeadlessTests, GPUTimingAcrossSubmissionsIsReusableAndDrainsAtShutdown)
{
	using namespace Durin;
	FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
	for (const char* Mode : {"inline", "threaded"})
	{
		SCOPED_TRACE(Mode);
		FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", Mode);
		std::optional<Durin::Testing::FScopedRHIEnvironment> DeviceScope(std::in_place, Durin::ERHIInitializationMode::Headless);
		FGPUTimingQueryRHIRef Query;
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			ASSERT_TRUE(GDynamicRHI->RHIGetCapabilities()->bSupportsGPUTimestamps);
			EXPECT_GT(GDynamicRHI->RHIGetCapabilities()->GPUTimestampNanosecondsPerTick, 0.0);
			Query = GDynamicRHI->RHICreateGPUTimingQuery();
			auto Nested = GDynamicRHI->RHICreateGPUTimingQuery();
			ASSERT_TRUE(Query); ASSERT_TRUE(Nested);
			auto& Commands = FRHICommandListImmediate::Get();
			const auto Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics;
			for (uint32 Iteration = 0; Iteration < 3; ++Iteration)
			{
				Commands.BeginGPUTimingQuery(Query);
				Commands.BeginGPUSubmission({.Queue=Queue});
				Commands.BeginGPUTimingQuery(Nested);
				Commands.EndGPUTimingQuery(Nested);
				Commands.EndGPUSubmission();
				Commands.EndGPUTimingQuery(Query);
				const auto Signal = Commands.BeginGPUSubmission({.Queue=Queue});
				Commands.EndGPUSubmission();
				Commands.GetExecutor().Submit(ERHISubmitFlags::FlushRHIThread);
				EXPECT_EQ(GDynamicRHI->RHIGetGPUTimingResult(Query).State, ERHIGPUTimingResultState::Pending);
				EXPECT_FALSE(Query->TryReserveRecording());
				Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);
				ASSERT_EQ(GDynamicRHI->RHIWaitForCompletion(Signal, 1'000'000'000), ERHIGPUWaitResult::Complete);
				const auto Result = GDynamicRHI->RHIGetGPUTimingResult(Query);
				EXPECT_EQ(Result.State, ERHIGPUTimingResultState::Ready);
				EXPECT_GT(Result.DurationNanoseconds, 0u);
				const auto Inner = GDynamicRHI->RHIGetGPUTimingResult(Nested);
				EXPECT_EQ(Inner.State, ERHIGPUTimingResultState::Ready);
				EXPECT_LE(Inner.DurationNanoseconds, Result.DurationNanoseconds);
			}
			std::vector<FGPUTimingQueryRHIRef> Slots;
			for (uint32 Index = 0; Index < 254; ++Index)
			{
				auto Slot = GDynamicRHI->RHICreateGPUTimingQuery();
				ASSERT_TRUE(Slot);
				Slots.push_back(std::move(Slot));
			}
			auto Overflow = GDynamicRHI->RHICreateGPUTimingQuery();
			ASSERT_TRUE(Overflow);
			GDynamicRHI->RHIResetDiagnosticStatistics();
			Commands.BeginDiagnosticRegion("Outer");
			Commands.BeginDiagnosticRegion("Page2");
			Commands.BeginGPUTimingQuery(Overflow);
			Commands.EndGPUTimingQuery(Overflow);
			Commands.EndDiagnosticRegion();
			Commands.EndDiagnosticRegion();
			const auto Fence = Commands.BeginGPUSubmission({.Queue=Queue});
			Commands.EndGPUSubmission();
			Commands.GetExecutor().Submit(ERHISubmitFlags::FlushRHIThread);
			const auto Pending = GDynamicRHI->RHIGetDiagnosticSnapshot();
			const bool Enabled = IsRHICommandDiagnosticsEnabled();
			EXPECT_EQ(Pending.Availability.bDebugUtilsActive, Enabled);
			EXPECT_EQ(Pending.Timing.PendingIntervals, Enabled ? 1u : 0u);
			EXPECT_EQ(Pending.Naming.LabelBegins, Enabled ? 4u : 0u);
			EXPECT_EQ(Pending.Naming.LabelEnds, Pending.Naming.LabelBegins);
			EXPECT_EQ(Pending.Naming.RegionHighWater, Enabled ? 2u : 0u);
			EXPECT_EQ(Pending.Naming.ActiveRegionDepth, 0u);
			EXPECT_EQ(Pending.Completion.PendingSubmissions, 0u);
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);
			ASSERT_EQ(GDynamicRHI->RHIWaitForCompletion(Fence, 1'000'000'000), ERHIGPUWaitResult::Complete);
			const auto Ready = GDynamicRHI->RHIGetGPUTimingResult(Overflow);
			ASSERT_EQ(Ready.State, ERHIGPUTimingResultState::Ready);
			EXPECT_EQ(GDynamicRHI->RHIGetGPUTimingResult(Overflow).DurationNanoseconds, Ready.DurationNanoseconds);
			const auto Done = GDynamicRHI->RHIGetDiagnosticSnapshot();
			EXPECT_EQ(Done.Timing.AllocatedPages, Enabled ? 2u : 0u);
			EXPECT_EQ(Done.Timing.LiveIntervals, Enabled ? 257u : 0u);
			EXPECT_EQ(Done.Timing.PendingIntervals, 0u);
			EXPECT_EQ(Done.Timing.ReadyIntervals, Enabled ? 3u : 0u);
			EXPECT_EQ(Done.Timing.ReadyResultCount, Enabled ? 2u : 0u);
			EXPECT_EQ(Done.Completion.LastSubmittedToken, Done.Completion.CompletedToken);
			EXPECT_EQ(Done.Completion.PendingSubmissions, 0u);
			EXPECT_EQ(Done.Completion.CompletedCommandBuffers, Enabled ? 3u : 0u);
			EXPECT_EQ(Done.Completion.FailedCommandBuffers, 0u);
			EXPECT_EQ(Done.Completion.MaxCompletionLatencyNanoseconds > 0, Enabled);
			EXPECT_GE(Done.Completion.CompletionLatencyNanoseconds, Done.Completion.MaxCompletionLatencyNanoseconds);
			GDynamicRHI->RHIResetDiagnosticStatistics();
			const auto Reset = GDynamicRHI->RHIGetDiagnosticSnapshot();
			EXPECT_EQ(Reset.Timing.LiveIntervals, Done.Timing.LiveIntervals);
			EXPECT_EQ(Reset.Completion.LastSubmittedToken, Done.Completion.LastSubmittedToken);
			EXPECT_EQ(Reset.Completion.CompletedCommandBuffers, 0u);
			EXPECT_EQ(Reset.Naming.LabelBegins, 0u);
			Slots.clear();
			Nested = nullptr;
			Overflow = nullptr;
			Query = nullptr;
			Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
			const auto Released = GDynamicRHI->RHIGetDiagnosticSnapshot();
			EXPECT_EQ(Released.Timing.LiveIntervals, 0u);
			EXPECT_EQ(Released.Timing.ReadyIntervals, 0u);
			EXPECT_EQ(Released.Memory.RetirementPendingCount, 0u);
			Query = GDynamicRHI->RHICreateGPUTimingQuery();
			EXPECT_EQ(GDynamicRHI->RHIGetDiagnosticSnapshot().Timing.ReuseCount, Enabled ? 1u : 0u);
			Commands.BeginGPUTimingQuery(Query);
			Commands.EndGPUTimingQuery(Query);
			Commands.GetExecutor().Submit(ERHISubmitFlags::FlushRHIThread);
		});
		DeviceScope.reset();
		EXPECT_EQ(Query->GetResult().State, ERHIGPUTimingResultState::Ready);
	}
}

TEST(FMetalRHIHeadlessTests, UnsetBackendDefaultsToMetal)
{
	using namespace Durin;
	FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", nullptr);
	FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", "threaded");
	std::optional<Durin::Testing::FScopedRHIEnvironment> DeviceScope(std::in_place, Durin::ERHIInitializationMode::Headless);
	::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
		EXPECT_EQ(GetActiveRHIBackend(), ERHIBackend::Metal);
	});
	DeviceScope.reset();
	EXPECT_FALSE(GetActiveRHIBackend());
}

namespace
{
	using namespace Durin;

	auto AttachmentPass(FRHITexture* Color, FRHITexture* Depth = nullptr) -> FRHIRenderPassInfo
	{
		FRHIRenderPassInfo Pass;
		Pass.ColorRenderTargets[0] = Color;
		Pass.ColorClearValues[0] = FClearValueBinding(0, 0, 0, 1);
		auto& Layout = Pass.RenderTargetLayout;
		Layout.NumColorRenderTargets = 1;
		Layout.ColorAttachments[0].RenderTarget.Format = Color->GetFormat();
		Layout.ColorAttachments[0].RenderTarget.NumSamples = Color->GetNumSamples();
		if (Depth)
		{
			Pass.DepthStencilRenderTarget = Depth;
			Layout.bHasDepthStencil = true;
			Layout.DepthStencilAttachment.Format = Depth->GetFormat();
			Layout.DepthStencilAttachment.NumSamples = Depth->GetNumSamples();
		}
		return Pass;
	}

	auto AttachmentPipeline(const FRHIRenderPassInfo& Pass, const char* VertexName, FRHIShader* Fragment,
		FDepthStencilStateInitializerRHI Depth = {}, FRasterizerStateInitializerRHI Raster = {.CullMode = ERHICullMode::None})
	{
		auto Vertex = AttachmentShader(VertexName, EShaderFrequency::Vertex);
		auto Declaration = GDynamicRHI->RHICreateVertexDeclaration({});
		FGraphicsPipelineStateInitializer Init;
		Init.VertexDeclaration = Declaration;
		Init.BoundShaders = {Vertex.GetReference(), Fragment};
		Init.RenderTargetLayout = Pass.RenderTargetLayout;
		Init.MultisampleState.RasterSamples = Pass.ColorRenderTargets[0]->GetNumSamples();
		Init.DepthStencilState = RHICreateDepthStencilState(Depth);
		Init.RasterizerState = RHICreateRasterizerState(Raster);
		return GDynamicRHI->RHICreateGraphicsPipelineState("Metal attachment", Init);
	}

	auto InspectAttachment(FRHICommandListImmediate& Commands, FRHITexture* Target, const char* Entry,
		std::initializer_list<FRHIShaderResourceView*> Views) -> void
	{
		auto Pass = AttachmentPass(Target);
		auto Shader = AttachmentShader(Entry, EShaderFrequency::Fragment, Views.size());
		auto Pipeline = AttachmentPipeline(Pass, "full", Shader);
		Commands.Transition({Target, ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite});
		Commands.BeginRenderPass(Pass, "Inspect attachment");
		Commands.SetGraphicsPipelineState(*Pipeline);
		std::vector<FRHIShaderParameterResource> Bindings;
		for (auto* View : Views)
			Bindings.push_back({.Resource = View, .BindingIndex = uint32(Bindings.size()), .Type = ERHIBindingType::Texture});
		Commands.SetShaderParameters(Shader, Bindings);
		Commands.Draw({.VertexCount = 3});
		Commands.EndRenderPass();
	}

	auto AttachmentOutput(FRHICommandListImmediate& Commands)
	{
		return GDynamicRHI->RHICreateTexture(Commands, FRHITextureCreateDesc::Create2D("Inspection", 8, 8,
			EPixelFormat::RGBA8_UNORM).SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::CPUReadback));
	}

	auto FinishAttachmentPass(FRHICommandListImmediate& Commands, const FRHIGPUSyncPointRef& Signal) -> void
	{
		Commands.EndGPUSubmission();
		Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);
		ASSERT_EQ(GDynamicRHI->RHIWaitForCompletion(Signal, 5'000'000'000), ERHIGPUWaitResult::Complete);
	}

	template<class F>
	auto QualifyAttachments(F CheckPass) -> void
	{
		FScopedEnvironmentVariable Backend("DURIN_RHI_BACKEND", "metal");
		for (const char* Mode : {"inline", "threaded"})
		{
			SCOPED_TRACE(Mode);
			FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", Mode);
			Testing::FScopedRHIEnvironment Device(ERHIInitializationMode::Headless);
			Testing::RunOnRHIRenderingThreadForTests([&] { CheckPass(FRHICommandListImmediate::Get()); });
		}
	}
}

#if DURIN_WITH_EDITOR
TEST(FMetalRHIHeadlessTests, GraphResolvesStencilTestAfterIndependentDepthClear)
{
	using namespace Durin;
	QualifyAttachments([](FRHICommandListImmediate& Commands) {
		const auto Counts = GDynamicRHI->RHIGetCapabilities()->ColorSampleCounts;
		const uint8 Samples = EnumHasAnyFlags(Counts, ERHISampleCountFlags::Samples4) ? 4 : 2;
		auto MS = GDynamicRHI->RHICreateTexture(Commands, FRHITextureCreateDesc::Create2D("MS", 8, 8,
			EPixelFormat::RGBA8_UNORM).SetNumSamples(Samples).SetFlags(ETextureCreateFlags::RenderTargetable));
		auto Depth = GDynamicRHI->RHICreateTexture(Commands, FRHITextureCreateDesc::Create2D("Planes", 8, 8,
			EPixelFormat::D32S8).SetNumSamples(Samples).SetFlags(ETextureCreateFlags::DepthStencilTargetable));
		auto Output = GDynamicRHI->RHICreateTexture(Commands, FRHITextureCreateDesc::Create2D("Resolved", 8, 8,
			EPixelFormat::RGBA8_UNORM).SetFlags(ETextureCreateFlags::ResolveTargetable
				| ETextureCreateFlags::ShaderResource | ETextureCreateFlags::CPUReadback));
		FRDGBuilder Graph;
		auto Source = Graph.RegisterExternalTexture(MS, "MS", ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite);
		auto Planes = Graph.RegisterExternalTexture(Depth, "Planes", ERHIAccess::Discard, ERHIAccess::DepthStencilReadWrite);
		auto Target = Graph.RegisterExternalTexture(Output, "Resolved", ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead);
		using Load = ERHIRenderTargetLoadAction;
		using Store = ERHIRenderTargetStoreAction;
		auto First = Graph.AllocParameters<FRenderTargetBindingSlots>();
		First->DepthStencil = {Planes, {ERHITextureAspect::Depth | ERHITextureAspect::Stencil, 0, 1, 0, 1},
			Load::Clear, Store::DontCare, ERHIAccess::DepthStencilReadWrite, Load::Clear, Store::Store};
		auto Next = Graph.AllocParameters<FRenderTargetBindingSlots>();
		Next->DepthStencil = First->DepthStencil;
		Graph.AddRasterPass("WriteStencil", First, [](FRHICommandListImmediate&) {},
			{.DepthStencilClearValue = FClearValueBinding(0.f, 0xa5u)});
		Next->DepthStencil.StencilLoadAction = Load::Load;
		Next->DepthStencil.StoreAction = Store::Store;
		const FRHITextureSubresourceRange Color{ERHITextureAspect::Color, 0, 1, 0, 1};
		Next->Output[0] = {Source, Color, Load::Clear, Store::DontCare, {Target, Color}};
		auto Pass = AttachmentPass(MS, Depth);
		auto& Slot = Pass.RenderTargetLayout.ColorAttachments[0];
		Slot.bHasResolveTarget = true;
		Slot.ResolveTarget.Format = Output->GetFormat();
		FDepthStencilStateInitializerRHI State;
		State.bEnableStencil = true;
		State.StencilReference = 0xa5;
		State.StencilWriteMask = 0;
		State.FrontFace.CompareOp = State.BackFace.CompareOp = ERHIDepthCompareOp::Equal;
		auto White = AttachmentShader("white", EShaderFrequency::Fragment);
		auto Pipeline = AttachmentPipeline(Pass, "full", White, State);
		Graph.AddRasterPass("ResolveStencilMask", Next, [Pipeline](FRHICommandListImmediate& List) {
			List.SetGraphicsPipelineState(*Pipeline);
			List.Draw({.VertexCount = 3});
		});
		Graph.Execute(Commands);
		Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);
		FByteBuffer Mask;
		ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Output, 0, 0, Mask));
		ASSERT_EQ(Mask.size(), 256u);
		for (auto Byte : Mask) ASSERT_EQ(Byte, std::byte{255});
		const auto Snapshot = GDynamicRHI->RHIGetDiagnosticSnapshot();
		EXPECT_EQ(Snapshot.Naming.LabelBegins >= 2, IsRHICommandDiagnosticsEnabled());
		EXPECT_EQ(Snapshot.Naming.LabelBegins, Snapshot.Naming.LabelEnds);
		EXPECT_EQ(Snapshot.Naming.ActiveRegionDepth, 0u);
		EXPECT_EQ(Snapshot.Memory.Heaps[0].UsageBytes > 0, IsRHICommandDiagnosticsEnabled());
		EXPECT_EQ(Snapshot.Memory.ReadbackBytes >= Mask.size(), IsRHICommandDiagnosticsEnabled());
		const auto& Reads = Snapshot.Memory.Classes[static_cast<uint32>(ERHIMemoryAllocationClass::TransferReadback)];
		EXPECT_EQ(Reads.AllocationCount > 0, IsRHICommandDiagnosticsEnabled());
	});
}
#endif

TEST(FMetalRHIHeadlessTests, ColorResolvePreservesSelectedMipLayerAndCoverage)
{
	using namespace Durin;
	QualifyAttachments([](FRHICommandListImmediate& Commands) {
		const auto Counts = GDynamicRHI->RHIGetCapabilities()->ColorSampleCounts;
		auto White = AttachmentShader("white", EShaderFrequency::Fragment);
		ASSERT_TRUE(EnumHasAnyFlags(Counts, ERHISampleCountFlags::Samples2 | ERHISampleCountFlags::Samples4));
		for (uint8 Count : {2, 4})
		{
			SCOPED_TRACE(uint32(Count));
			auto Desc = FRHITextureCreateDesc::Create2D("MSAA", 8, 8, EPixelFormat::RGBA8_UNORM)
				.SetNumSamples(Count).SetFlags(ETextureCreateFlags::RenderTargetable);
			const bool Supported = EnumHasAnyFlags(Counts, static_cast<ERHISampleCountFlags>(Count));
			ASSERT_EQ(GDynamicRHI->RHIIsTextureSupported(Desc), Supported);
			if (!Supported) continue;
			auto MS = GDynamicRHI->RHICreateTexture(Commands, Desc);
			auto Depth = GDynamicRHI->RHICreateTexture(Commands, FRHITextureCreateDesc::Create2D("MS depth", 8, 8,
				EPixelFormat::D32).SetNumSamples(Count).SetFlags(ETextureCreateFlags::DepthStencilTargetable));
			auto Destination = GDynamicRHI->RHICreateTexture(Commands, FRHITextureCreateDesc::Create2DArray("Resolve")
				.SetExtent(16).SetArraySize(2).SetNumMips(2).SetFormat(EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::ResolveTargetable | ETextureCreateFlags::ShaderResource
					| ETextureCreateFlags::CPUReadback | ETextureCreateFlags::DestinationCopy));
			auto View = Commands.CreateShaderResourceView(Destination, FRHIViewDesc::CreateTextureSRV()
				.SetDimension(ERHITextureViewDimension::Texture2D).SetMipRange(1, 1).SetArrayRange(1, 1));
			auto Output = AttachmentOutput(Commands);
			auto Pass = AttachmentPass(MS, Depth);
			auto& Color = Pass.RenderTargetLayout.ColorAttachments[0];
			Color.bHasResolveTarget = true;
			Color.ResolveTarget.Format = EPixelFormat::RGBA8_UNORM;
			Pass.ColorResolveTargets[0] = Destination;
			const FRHITextureSubresourceRange Range{ERHITextureAspect::Color, 1, 1, 1, 1};
			Pass.ColorResolveTargetRanges[0] = Range;
			auto Pipeline = AttachmentPipeline(Pass, "halfScreen", White);
			const auto Signal = Commands.BeginGPUSubmission({.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics});
			Commands.SwitchPipeline(ERHIPipeline::Graphics);
			const std::array Marker{std::byte{71}, std::byte{81}, std::byte{91}, std::byte{101}};
			Commands.UpdateTexture2D(Destination, 1, 0, {0, 0, 0, 0, 1, 1}, 4, std::span(Marker));
			constexpr auto Write = ERHIAccess::ColorAttachmentReadWrite;
			Commands.Transition({MS.GetReference(), ERHIAccess::Discard, Write});
			Commands.Transition({Depth.GetReference(), ERHIAccess::Discard, ERHIAccess::DepthStencilReadWrite});
			Commands.TransitionInternal({Destination.GetReference(), Range, ERHIAccess::Discard, Write});
			Commands.BeginRenderPass(Pass, "Store and resolve");
			Commands.SetGraphicsPipelineState(*Pipeline);
			Commands.Draw({.VertexCount = 3});
			Commands.EndRenderPass();
			Color.RenderTarget.LoadAction = ERHIRenderTargetLoadAction::Load;
			Color.RenderTarget.StoreAction = ERHIRenderTargetStoreAction::DontCare;
			Commands.BeginRenderPass(Pass, "Load and resolve");
			Commands.SetGraphicsPipelineState(*Pipeline);
			Commands.EndRenderPass();
			Commands.TransitionInternal({Destination.GetReference(), Range, Write, ERHIAccess::GraphicsShaderRead});
			InspectAttachment(Commands, Output, "copyColor", {View});
			ASSERT_NO_FATAL_FAILURE(FinishAttachmentPass(Commands, Signal));
			FByteBuffer Pixels, Neighbor;
			ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Output, 0, 0, Pixels));
			ASSERT_EQ(Pixels.size(), 256u);
			uint32 Full = 0, Partial = 0, Empty = 0;
			for (uint32 i = 0; i < 256; i += 4)
			{
				const auto Value = std::to_integer<uint32>(Pixels[i]);
				if (Value == 255) ++Full;
				else if (!Value) ++Empty;
				else ++Partial;
			}
			EXPECT_GT(Full, 0u);
			EXPECT_GT(Empty, 0u);
			EXPECT_GT(Partial, 0u);
			ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Destination, 1, 0, Neighbor));
			ASSERT_GE(Neighbor.size(), Marker.size());
			EXPECT_TRUE(std::ranges::equal(std::span(Neighbor).first(4), Marker));
		}
	});
}

TEST(FMetalRHIHeadlessTests, StencilPlanesPreserveMaskedFacesAcrossDepthClearAndReadOnlyPass)
{
	using namespace Durin;
	QualifyAttachments([](FRHICommandListImmediate& Commands) {
		auto Color = AttachmentOutput(Commands);
		auto Output = AttachmentOutput(Commands);
		auto Depth = GDynamicRHI->RHICreateTexture(Commands, FRHITextureCreateDesc::Create2D("Depth stencil", 8, 8,
			EPixelFormat::D32S8).SetFlags(ETextureCreateFlags::DepthStencilTargetable | ETextureCreateFlags::ShaderResource));
		auto Z = Commands.CreateShaderResourceView(Depth, FRHIViewDesc::CreateTextureSRV().SetPlane(ERHITextureAspect::Depth));
		auto S = Commands.CreateShaderResourceView(Depth, FRHIViewDesc::CreateTextureSRV().SetPlane(ERHITextureAspect::Stencil));
		auto Pass = AttachmentPass(Color, Depth);
		auto& Layout = Pass.RenderTargetLayout;
		auto& DS = Layout.DepthStencilAttachment;
		DS.StencilLoadAction = ERHIRenderTargetLoadAction::Clear;
		DS.StencilStoreAction = ERHIRenderTargetStoreAction::Store;
		Pass.DepthStencilClearValue = FClearValueBinding(1.f, 0xa2u);
		auto White = AttachmentShader("white", EShaderFrequency::Fragment);
		FDepthStencilStateInitializerRHI State;
		State.bEnableTest = State.bEnableWrite = State.bEnableStencil = true;
		State.FrontFace.CompareOp = State.BackFace.CompareOp = ERHIDepthCompareOp::Always;
		State.FrontFace.PassOp = ERHIStencilOp::Replace;
		State.BackFace.PassOp = ERHIStencilOp::IncrementClamp;
		State.StencilWriteMask = 0xf;
		State.StencilReference = 0x15;
		// The full-screen triangle is counterclockwise in clip space.
		auto Front = AttachmentPipeline(Pass, "full", White, State,
			{.CullMode = ERHICullMode::None, .FrontFace = ERHIFrontFace::CounterClockwise});
		auto Back = AttachmentPipeline(Pass, "full", White, State,
			{.CullMode = ERHICullMode::None, .FrontFace = ERHIFrontFace::Clockwise});
		const auto Signal = Commands.BeginGPUSubmission({.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics});
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		Commands.Transition({Color.GetReference(), ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite});
		Commands.Transition({Depth.GetReference(), ERHIAccess::Discard, ERHIAccess::DepthStencilReadWrite});
		Commands.BeginRenderPass(Pass, "Stencil faces");
		Commands.SetGraphicsPipelineState(*Front);
		Commands.SetViewport(0, 0, 0, 4, 8, 1);
		Commands.Draw({.VertexCount = 3});
		Commands.SetGraphicsPipelineState(*Back);
		Commands.SetViewport(4, 0, 0, 8, 8, 1);
		Commands.Draw({.VertexCount = 3});
		Commands.EndRenderPass();
		Pass.DepthStencilClearValue = FClearValueBinding(0.5f, 0u);
		Pass.DepthStencilRange = FRHITextureSubresourceRange{ERHITextureAspect::Depth, 0, 1, 0, 1};
		DS.StencilLoadAction = ERHIRenderTargetLoadAction::DontCare;
		DS.StencilStoreAction = ERHIRenderTargetStoreAction::DontCare;
		Commands.BeginRenderPass(Pass, "Clear depth only");
		Commands.EndRenderPass();
		Pass.DepthStencilRange.reset();
		DS.StencilLoadAction = ERHIRenderTargetLoadAction::Load;
		DS.StencilStoreAction = ERHIRenderTargetStoreAction::Store;
		DS.LoadAction = ERHIRenderTargetLoadAction::Load;
		Layout.DepthStencilAccess = ERHIAccess::DepthStencilRead;
		State.bEnableWrite = false;
		State.StencilWriteMask = 0;
		State.StencilCompareMask = 0xf;
		State.FrontFace.CompareOp = State.BackFace.CompareOp = ERHIDepthCompareOp::Equal;
		State.FrontFace.PassOp = State.BackFace.PassOp = ERHIStencilOp::Keep;
		auto ReadOnly = AttachmentPipeline(Pass, "full", White, State);
		Commands.Transition({Depth.GetReference(), ERHIAccess::DepthStencilReadWrite, ERHIAccess::DepthStencilRead});
		Commands.BeginRenderPass(Pass, "Read-only stencil");
		Commands.SetGraphicsPipelineState(*ReadOnly);
		Commands.Draw({.VertexCount = 3});
		Commands.EndRenderPass();
		Commands.Transition({Depth.GetReference(), ERHIAccess::DepthStencilRead, ERHIAccess::GraphicsShaderRead});
		InspectAttachment(Commands, Output, "planes", {Z, S});
		ASSERT_NO_FATAL_FAILURE(FinishAttachmentPass(Commands, Signal));
		FByteBuffer Planes, Mask;
		ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Output, 0, 0, Planes));
		ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Color, 0, 0, Mask));
		ASSERT_EQ(Planes.size(), 256u);
		ASSERT_EQ(Mask.size(), 256u);
		for (uint32 i = 0; i < 64; ++i)
		{
			EXPECT_EQ(Planes[4*i], std::byte{128});
			EXPECT_EQ(Planes[4*i+1], std::byte(i % 8 < 4 ? 0xa5 : 0xa3));
			EXPECT_EQ(Mask[4*i], std::byte(i % 8 < 4 ? 255 : 0));
		}
	});
}

TEST(FMetalRHIHeadlessTests, DepthAtlasLoadsPreserveEarlierCascadeAndRejectFarFragments)
{
	using namespace Durin;
	QualifyAttachments([](FRHICommandListImmediate& Commands) {
		auto Color = AttachmentOutput(Commands);
		auto Depth = GDynamicRHI->RHICreateTexture(Commands, FRHITextureCreateDesc::Create2D("Cascade atlas", 8, 8,
			EPixelFormat::D32).SetFlags(ETextureCreateFlags::DepthStencilTargetable | ETextureCreateFlags::CPUReadback));
		auto Pass = AttachmentPass(Color, Depth);
		auto White = AttachmentShader("white", EShaderFrequency::Fragment);
		FDepthStencilStateInitializerRHI State;
		State.bEnableTest = State.bEnableWrite = true;
		auto Near = AttachmentPipeline(Pass, "full", White, State);
		auto Far = AttachmentPipeline(Pass, "farDepth", White, State);
		const auto Signal = Commands.BeginGPUSubmission({.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics});
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		Commands.Transition({Color.GetReference(), ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite});
		Commands.Transition({Depth.GetReference(), ERHIAccess::Discard, ERHIAccess::DepthStencilReadWrite});
		Commands.BeginRenderPass(Pass, "First cascade");
		Commands.SetGraphicsPipelineState(*Near);
		Commands.SetScissor(0, 0, 4, 8);
		Commands.Draw({.VertexCount = 3});
		Commands.EndRenderPass();
		Pass.RenderTargetLayout.DepthStencilAttachment.LoadAction = ERHIRenderTargetLoadAction::Load;
		Commands.BeginRenderPass(Pass, "Second cascade and overlap");
		Commands.SetGraphicsPipelineState(*Far);
		Commands.SetScissor(2, 0, 5, 8);
		Commands.Draw({.VertexCount = 3});
		Commands.EndRenderPass();
		ASSERT_NO_FATAL_FAILURE(FinishAttachmentPass(Commands, Signal));
		FByteBuffer Pixels;
		ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Depth, 0, 0, Pixels));
		ASSERT_EQ(Pixels.size(), 64 * sizeof(float));
		for (uint32 i = 0; i < 64; ++i)
		{
			float Value;
			std::memcpy(&Value, Pixels.data() + i * sizeof(float), sizeof(float));
			EXPECT_EQ(Value, i % 8 < 4 ? 0.25f : i % 8 < 7 ? 0.75f : 1.f);
		}
	});
}

TEST(FMetalRHIHeadlessTests, RasterModesResetBetweenPipelinesAndEncoders)
{
	using namespace Durin;
	QualifyAttachments([](FRHICommandListImmediate& Commands) {
		auto Color = AttachmentOutput(Commands);
		auto Pass = AttachmentPass(Color);
		auto White = AttachmentShader("white", EShaderFrequency::Fragment);
		auto Wire = AttachmentPipeline(Pass, "wireTriangle", White, {},
			{.PolygonMode = ERHIPolygonMode::Line, .CullMode = ERHICullMode::None});
		auto Fill = AttachmentPipeline(Pass, "full", White);
		auto Clamp = AttachmentPipeline(Pass, "outside", White, {}, {.CullMode = ERHICullMode::None, .bEnableDepthClamp = true});
		auto Clip = AttachmentPipeline(Pass, "outside", White);
		const auto Signal = Commands.BeginGPUSubmission({.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics});
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		Commands.Transition({Color.GetReference(), ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite});
		const auto Draw = [&](FRHIGraphicsPipelineState& Pipeline, uint32 X, uint32 Y) {
			Commands.SetGraphicsPipelineState(Pipeline);
			Commands.SetViewport(X, Y, 0, X + 4, Y + 4, 1);
			Commands.Draw({.VertexCount = 3});
		};
		Commands.BeginRenderPass(Pass, "Wireframe then fill");
		Draw(*Wire, 0, 0);
		Draw(*Fill, 4, 0);
		Draw(*Clamp, 0, 4);
		Commands.EndRenderPass();
		Pass.RenderTargetLayout.ColorAttachments[0].RenderTarget.LoadAction = ERHIRenderTargetLoadAction::Load;
		Commands.BeginRenderPass(Pass, "Restore depth clipping");
		Draw(*Clip, 4, 4);
		Commands.EndRenderPass();
		ASSERT_NO_FATAL_FAILURE(FinishAttachmentPass(Commands, Signal));
		FByteBuffer Pixels;
		ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Color, 0, 0, Pixels));
		ASSERT_EQ(Pixels.size(), 256u);
		std::array<uint32, 4> Lit{};
		for (uint32 i = 0; i < 64; ++i)
			if (Pixels[4*i] == std::byte{255}) ++Lit[(i / 32) * 2 + (i % 8) / 4];
		// A fill would cover this interior pixel, away from all three edges.
		EXPECT_EQ(Pixels[4 * (2 * 8 + 1)], std::byte{0});
		EXPECT_GT(Lit[0], 0u);
		EXPECT_LT(Lit[0], 16u);
		EXPECT_EQ(Lit[1], 16u);
		EXPECT_EQ(Lit[2], 16u);
		EXPECT_EQ(Lit[3], 0u);
	});
}
