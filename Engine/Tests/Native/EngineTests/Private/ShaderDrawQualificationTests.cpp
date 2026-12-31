#include "NativeRHIEnvironment.h"
#include "NativeRHIExecutionTestSupport.h"
#include "NativeTaskEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeAuthoredShaderEnvironment.h"
#include "DynamicRHI.h"
#include "RHITransition.h"
#if defined(__APPLE__)
#include "MetalShaderStatistics.h"
#endif
#include "RHICommandList.h"
#include "Shader/Shader.h"
#include "Shader/ShaderData.h"
#include "Shader/ShaderCompilingManager.h"
#include <gtest/gtest.h>

namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment, FGameThreadTaskEnvironment, FAuthoredShaderEnvironment> Environments;

	static auto DrawTexturedQuad(const FShaderCompilerResult& Compiled) -> void
	{
		auto& Commands = FRHICommandListImmediate::Get();
		auto Vertex = GDynamicRHI->RHICreateShader(
			Compiled.CompiledShaders[0].GetShaderCode());
		auto Fragment = GDynamicRHI->RHICreateShader(
			Compiled.CompiledShaders[1].GetShaderCode());
		ASSERT_TRUE(Vertex);
		ASSERT_TRUE(Fragment);
		struct FTexturedQuadVertex
		{
			float Position[2];
			float UV[2];
			float Color[4];
		};
		// Top-half UI rectangle: asymmetric coverage exposes clip-space Y inversion.
		const FTexturedQuadVertex Vertices[6] = {
			{{0, 0}, {0.5f, 0.5f}, {0.5f, 1, 1, 0.5f}},
			{{4, 0}, {0.5f, 0.5f}, {0.5f, 1, 1, 0.5f}},
			{{0, 2}, {0.5f, 0.5f}, {0.5f, 1, 1, 0.5f}},
			{{4, 0}, {0.5f, 0.5f}, {0.5f, 1, 1, 0.5f}},
			{{4, 2}, {0.5f, 0.5f}, {0.5f, 1, 1, 0.5f}},
			{{0, 2}, {0.5f, 0.5f}, {0.5f, 1, 1, 0.5f}}};
		auto VertexDesc = FRHIBufferCreateDesc::Create(
			"Authored TexturedQuad vertices", sizeof(Vertices), sizeof(FTexturedQuadVertex),
			EBufferUsageFlags::VertexBuffer);
		VertexDesc.InitialData = {.Data = Vertices, .Size = sizeof(Vertices)};
		auto VertexResult = GDynamicRHI->RHICreateBuffer(
			Commands, VertexDesc);
		ASSERT_TRUE(VertexResult);
		auto VertexBuffer = std::move(VertexResult);
		FVertexDeclarationElementList Elements{};
		Elements[0] = {0, 0, EVertexElementType::Float2, 0,
			sizeof(FTexturedQuadVertex)};
		Elements[1] = {0, 8, EVertexElementType::Float2, 1,
			sizeof(FTexturedQuadVertex)};
		Elements[2] = {0, 16, EVertexElementType::Float4, 2,
			sizeof(FTexturedQuadVertex)};
		auto Declaration = GDynamicRHI->RHICreateVertexDeclaration(Elements);
		ASSERT_TRUE(Declaration);
		const std::array<uint8_t, 4> SampledPixel{128, 64, 255, 255};
		auto SampledDesc = FRHITextureCreateDesc::Create2D(
			"Authored TexturedQuad texture", 1, 1, EPixelFormat::RGBA8_UNORM);
		SampledDesc.SetFlags(ETextureCreateFlags::ShaderResource);
		auto SampledResult = GDynamicRHI->RHICreateTexture(Commands, SampledDesc);
		ASSERT_TRUE(SampledResult);
		auto Sampled = std::move(SampledResult);
		Commands.UpdateTexture2D(Sampled.GetReference(),
			0, 0, FUpdateTextureRegion2D(0, 0, 0, 0, 1, 1), 4,
			std::as_bytes(std::span(SampledPixel)));
		Commands.Transition({Sampled.GetReference(), {ERHITextureAspect::Color, 0, 1, 0, 1},
			ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead});
		auto SampledView = Commands.CreateShaderResourceView(Sampled.GetReference(), FRHIViewDesc::CreateTextureSRV());
		auto Sampler = GDynamicRHI->RHICreateSampler(
			FRHISamplerDesc::PointClamp());
		ASSERT_TRUE(SampledView);
		ASSERT_TRUE(Sampler);
		const float Projection[4] = {0.5f, 0.5f, -1, -1};
		auto UniformDesc = FRHIBufferCreateDesc::Create(
			"Authored TexturedQuad projection", sizeof(Projection), sizeof(Projection),
			EBufferUsageFlags::UniformBuffer);
		UniformDesc.InitialData = {.Data = Projection, .Size = sizeof(Projection)};
		auto UniformResult = GDynamicRHI->RHICreateBuffer(
			Commands, UniformDesc);
		ASSERT_TRUE(UniformResult);
		auto Uniform = std::move(UniformResult);
		auto UniformView = GDynamicRHI->RHICreateUniformBufferView(
			Uniform.GetReference(), {.Offset = 0, .Size = sizeof(Projection),
				.Type = ERHIBufferViewType::Uniform});
		ASSERT_TRUE(UniformView);
		auto ColorDesc = FRHITextureCreateDesc::Create2D(
			"Authored TexturedQuad target", 4, 4, EPixelFormat::RGBA8_UNORM);
		ColorDesc.SetFlags(ETextureCreateFlags::RenderTargetable
			| ETextureCreateFlags::CPUReadback);
		auto ColorResult = GDynamicRHI->RHICreateTexture(
			Commands, ColorDesc);
		ASSERT_TRUE(ColorResult);
		auto Color = std::move(ColorResult);
		FRHIRenderPassInfo Pass;
		Pass.RenderTargetLayout.NumColorRenderTargets = 1;
		Pass.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format =
			EPixelFormat::RGBA8_UNORM;
		Pass.ColorRenderTargets[0] = Color.GetReference();
		Pass.ColorClearValues[0] = FClearValueBinding(0, 0, 1, 1);
		FGraphicsPipelineStateInitializer Initializer;
		Initializer.BoundShaders = {Vertex.GetReference(), Fragment.GetReference()};
		Initializer.VertexDeclaration = Declaration.GetReference();
		Initializer.RenderTargetLayout = Pass.RenderTargetLayout;
		Initializer.RasterizerState = RHICreateRasterizerState({.CullMode = ERHICullMode::None});
		Initializer.BlendState = RHICreateBlendState({FRHIColorBlendState::StraightAlpha()});
		auto Pipeline = GDynamicRHI->RHICreateGraphicsPipelineState(
			"AuthoredTexturedQuad", Initializer);
		ASSERT_TRUE(Pipeline);
		const auto Bind = [&](size_t Stage, std::string_view Name, FRHIResource* Resource) {
			const auto& Bindings = Compiled.CompiledShaders[Stage].GetParameterMap();
			const auto Found = Bindings.FindParameterAllocation(Name);
			requiref(Found != nullptr, "Missing TexturedQuad resource");
			return FRHIShaderParameterResource{.Resource = Resource, .SetIndex = Found->SetIndex,
				.BindingIndex = Found->BaseIndex, .Type = Compiled.CompiledShaders[Stage].GetDescriptor(*Found).Type};
		};
		const std::array VertexParameters{Bind(0, "Projection", UniformView.GetReference())};
		const std::array FragmentParameters{Bind(1, "SampledTexture", SampledView.GetReference()),
			Bind(1, "SampledSampler", Sampler.GetReference())};
		const auto Signal = Commands.BeginGPUSubmission(
			{.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics});
		Commands.Transition({Pass.ColorRenderTargets[0],
			ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite});
		Commands.BeginRenderPass(Pass, "AuthoredTexturedQuad");
		Commands.SetGraphicsPipelineState(*Pipeline);
		Commands.SetViewport(0, 0, 0, 4, 4, 1);
		Commands.SetScissor(1, 0, 2, 3);
		Commands.BindVertexBuffer(0, VertexBuffer.GetReference(), 0);
		Commands.SetShaderParameters(Vertex.GetReference(), VertexParameters);
		Commands.SetShaderParameters(Fragment.GetReference(), FragmentParameters);
		Commands.Draw({.VertexCount = 6});
		Commands.EndRenderPass();
		Commands.EndGPUSubmission();
		Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread,
			ERHISubmitFlags::SubmitToGPU);
		FByteBuffer Pixels;
		ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(
			Commands, Color.GetReference(), 0, 0, Pixels));
		EXPECT_EQ(Signal.GetState(), ERHIGPUSubmissionState::Complete);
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
	}

	static auto DrawHitProxy(const FShaderCompilerResult& Compiled) -> void
	{
		auto& Commands = FRHICommandListImmediate::Get();
		auto Vertex = GDynamicRHI->RHICreateShader(
			Compiled.CompiledShaders[0].GetShaderCode());
		auto Fragment = GDynamicRHI->RHICreateShader(
			Compiled.CompiledShaders[1].GetShaderCode());
		ASSERT_TRUE(Vertex);
		ASSERT_TRUE(Fragment);
		struct FHitVertex { float Position[4]; float Distance; };
		const FHitVertex Vertices[3] = {
			{{-1, -1, 0, 1}, 0.25f},
			{{3, -1, 0, 1}, 0.25f},
			{{-1, 3, 0, 1}, 0.25f}};
		auto VertexDesc = FRHIBufferCreateDesc::Create(
			"Authored hit-proxy vertices", sizeof(Vertices), sizeof(FHitVertex),
			EBufferUsageFlags::VertexBuffer);
		VertexDesc.InitialData = {.Data = Vertices, .Size = sizeof(Vertices)};
		auto VertexResult = GDynamicRHI->RHICreateBuffer(
			Commands, VertexDesc);
		ASSERT_TRUE(VertexResult);
		auto VertexBuffer = std::move(VertexResult);
		FVertexDeclarationElementList Elements{};
		Elements[0] = {0, 0, EVertexElementType::Float4, 0,
			sizeof(FHitVertex)};
		Elements[1] = {0, 16, EVertexElementType::Float1, 1,
			sizeof(FHitVertex)};
		auto Declaration = GDynamicRHI->RHICreateVertexDeclaration(Elements);
		ASSERT_TRUE(Declaration);
		const uint32_t HitId[4] = {0x12345678u, 0, 0, 0};
		auto UniformDesc = FRHIBufferCreateDesc::Create(
			"Authored hit-proxy ID", sizeof(HitId), sizeof(HitId),
			EBufferUsageFlags::UniformBuffer);
		UniformDesc.InitialData = {.Data = HitId, .Size = sizeof(HitId)};
		auto UniformResult = GDynamicRHI->RHICreateBuffer(
			Commands, UniformDesc);
		ASSERT_TRUE(UniformResult);
		auto Uniform = std::move(UniformResult);
		auto UniformView = GDynamicRHI->RHICreateUniformBufferView(
			Uniform.GetReference(), {.Offset = 0, .Size = sizeof(HitId),
				.Type = ERHIBufferViewType::Uniform});
		ASSERT_TRUE(UniformView);
		auto ColorDesc = FRHITextureCreateDesc::Create2D(
			"Authored hit-proxy target", 4, 4, EPixelFormat::RG32_UINT);
		ColorDesc.SetFlags(ETextureCreateFlags::RenderTargetable
			| ETextureCreateFlags::CPUReadback);
		auto ColorResult = GDynamicRHI->RHICreateTexture(
			Commands, ColorDesc);
		ASSERT_TRUE(ColorResult);
		auto Color = std::move(ColorResult);
		FRHIRenderPassInfo Pass;
		Pass.RenderTargetLayout.NumColorRenderTargets = 1;
		Pass.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format =
			EPixelFormat::RG32_UINT;
		Pass.ColorRenderTargets[0] = Color.GetReference();
		Pass.ColorClearValues[0] = FClearValueBinding(0, 0, 0, 0);
		FGraphicsPipelineStateInitializer Initializer;
		Initializer.BoundShaders = {Vertex.GetReference(), Fragment.GetReference()};
		Initializer.VertexDeclaration = Declaration.GetReference();
		Initializer.RenderTargetLayout = Pass.RenderTargetLayout;
		Initializer.RasterizerState = RHICreateRasterizerState({.CullMode = ERHICullMode::None});
		auto Pipeline = GDynamicRHI->RHICreateGraphicsPipelineState(
			"AuthoredHitProxy", Initializer);
		ASSERT_TRUE(Pipeline);
		const auto& Binding = Compiled.CompiledShaders[1].GetShaderCode()->Descriptors.front();
		const std::array Parameters{FRHIShaderParameterResource{
			.Resource = UniformView.GetReference(),
			.SetIndex = Binding.SetIndex,
			.BindingIndex = Binding.BindingIndex,
			.Type = ERHIBindingType::UniformBuffer}};
		const auto Signal = Commands.BeginGPUSubmission(
			{.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics});
		Commands.Transition({Pass.ColorRenderTargets[0],
			ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite});
		Commands.BeginRenderPass(Pass, "AuthoredHitProxy");
		Commands.SetGraphicsPipelineState(*Pipeline);
		Commands.SetViewport(0, 0, 0, 4, 4, 1);
		Commands.SetScissor(1, 1, 2, 2);
		Commands.BindVertexBuffer(0, VertexBuffer.GetReference(), 0);
		Commands.SetShaderParameters(Fragment.GetReference(), Parameters);
		Commands.Draw({.VertexCount = 3});
		Commands.EndRenderPass();
		Commands.EndGPUSubmission();
		Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread,
			ERHISubmitFlags::SubmitToGPU);
		FByteBuffer Pixels;
		ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(
			Commands, Color.GetReference(), 0, 0, Pixels));
		EXPECT_EQ(Signal.GetState(), ERHIGPUSubmissionState::Complete);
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
	}

	static auto QualifyShaderDraw(const FShaderTargetIdentity& Target, std::string_view Path,
		void (*Draw)(const FShaderCompilerResult&)) -> void
	{
		FShaderCompileOptions Options(Target);
		Options.EntryPoints = {"VertexMain", "FragmentMain"};
		Options.Frequencies = {EShaderFrequency::Vertex, EShaderFrequency::Fragment};
		FShaderType Policy("HeadlessDrawPolicy", Path, EShaderFrequency::Vertex, "VertexMain");
		Policy.ApplyParameterCompilationEnvironment(Options);
		Options.VirtualShaderPath = Path;
		const auto Compiled = FShaderCompilingManager::Get().CompileMountedSync(Options);
		ASSERT_TRUE(Compiled) << FormatShaderCompilerErrors(Compiled.Errors);
		ASSERT_EQ(Compiled.CompiledShaders.size(), 2u);
		for (auto Mode : {ERHIExecutionMode::Inline, ERHIExecutionMode::Threaded})
		{
			SCOPED_TRACE(Mode == ERHIExecutionMode::Inline ? "inline" : "threaded");
			FScopedRHIEnvironment Device(Mode);
			RunOnRHIRenderingThreadForTests([&] { Draw(Compiled); });
		}
	}

	TEST(FShaderDrawQualificationTests, AuthoredTexturedQuadPreservesScissorAndColor)
	{
		QualifyShaderDraw(GetRuntimeShaderTarget(), "/Engine/Qualification/TexturedQuad", DrawTexturedQuad);
	}

	TEST(FShaderDrawQualificationTests, AuthoredHitProxyPreservesIdsAndDistance)
	{
		QualifyShaderDraw(GetRuntimeShaderTarget(), "/Engine/HitProxyOverlay", DrawHitProxy);
	}

#if defined(__APPLE__)
	TEST(FShaderDrawQualificationTests, BinaryTexturedQuadDrawRequiresNoSourceCompilation)
	{
		FMetalShaderCreationScope Creations;
		QualifyShaderDraw(MetalLibraryShaderTarget, "/Engine/Qualification/TexturedQuad", DrawTexturedQuad);
		EXPECT_EQ(Creations.Take().SourceCompileAttempts, 0u);
	}
#endif
}
