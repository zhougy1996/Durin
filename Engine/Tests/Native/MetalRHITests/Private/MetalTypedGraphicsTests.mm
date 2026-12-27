#include "NativeRHIEnvironment.h"
#include "NativeTestEnvironmentVariable.h"
#include "NativeRHIExecutionTestSupport.h"
#include "NativeTestEnvironments.h"
#include "NativeTaskEnvironment.h"
#include "DynamicRHI.h"
#import <Metal/Metal.h>
#include "MetalBuffer.h"
#include "MetalTexture.h"
#include "Hash/XxHash.h"
#include "RHICommandList.h"
#include "RHIGlobals.h"
#include "RHITransition.h"
#include "Shader/Shader.h"
#include "Shader/ShaderCookedLibrary.h"
#include "Shader/ShaderData.h"
#include "ShaderFormat.h"
#if DURIN_WITH_EDITOR
#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "Misc/FileHelper.h"
#include "Modules/ModuleManager.h"
#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestSupport.h"
#include "Shader/ShaderCompilingManager.h"
#endif

#include <gtest/gtest.h>

namespace Durin::Testing
{
#if DURIN_WITH_EDITOR
	static TTestEnvironments<FDerivedDataCacheEnvironment, FTaskEnvironment> Environments;
#else
	static TTestEnvironments<FTaskEnvironment> Environments;
#endif

	struct FObservedViews
	{
		__weak id<MTLBuffer> Parent = nil;
		__weak id<MTLTexture> SRV = nil;
		__weak id<MTLTexture> UAV = nil;
	};

	static auto DrawTypedBuffers(std::span<const FShaderCode> Stages, FObservedViews& Observed) -> void
	{
		auto& Commands = FRHICommandListImmediate::Get();
		ASSERT_EQ(Stages.size(), 2u);
		ASSERT_EQ(Stages[0]->Frequency, EShaderFrequency::Vertex);
		ASSERT_EQ(Stages[1]->Frequency, EShaderFrequency::Fragment);
		auto Vertex = GDynamicRHI->RHICreateShader(Stages[0]);
		auto Fragment = GDynamicRHI->RHICreateShader(Stages[1]);
		auto Declaration = GDynamicRHI->RHICreateVertexDeclaration({});
		FRHIRenderPassInfo Pass;
		Pass.RenderTargetLayout.NumColorRenderTargets = 1;
		Pass.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format = EPixelFormat::RGBA8_UNORM;
		Pass.ColorClearValues[0] = FClearValueBinding(0, 0, 0, 1);
		FGraphicsPipelineStateInitializer Init;
		Init.VertexDeclaration = Declaration;
		Init.BoundShaders = {Vertex.GetReference(), Fragment.GetReference()};
		Init.RenderTargetLayout = Pass.RenderTargetLayout;
		Init.RasterizerState = RHICreateRasterizerState({.CullMode = ERHICullMode::None});
		auto Pipeline = GDynamicRHI->RHICreateGraphicsPipelineState("Typed graphics", Init);
		ASSERT_TRUE(Pipeline);

		constexpr uint32 Offset = 256;
		constexpr uint32 First = Offset / sizeof(uint32);
		constexpr uint32 Sentinel = 0xdeadbeefu;
		const auto MakeBuffer = [&](const char* Name, EBufferUsageFlags Usage, uint32 Value) {
			std::array<uint32, First * 2> Data;
			Data.fill(Sentinel);
			Data[First] = Value;
			auto Desc = FRHIBufferCreateDesc::Create(Name, sizeof(Data), sizeof(uint32),
				Usage | EBufferUsageFlags::FormattedBuffer | EBufferUsageFlags::KeepCPUAccessible);
			Desc.InitialData = {.Data = Data.data(), .Size = sizeof(Data)};
			return GDynamicRHI->RHICreateBuffer(Commands, Desc);
		};
		constexpr std::array Values{0x112200u, 0x334401u, 0x556602u};
		auto Input = MakeBuffer("Original", EBufferUsageFlags::ShaderResource | EBufferUsageFlags::DestinationCopy
			| EBufferUsageFlags::Dynamic | EBufferUsageFlags::CPUWriteDiscard, Values[0]);
		auto Replacement = MakeBuffer("Replacement", EBufferUsageFlags::ShaderResource, Values[2]);
		auto Output = MakeBuffer("Fragment writes", EBufferUsageFlags::UnorderedAccess, Sentinel);
		const auto SRV = FRHIViewDesc::CreateBufferSRV().SetType(FRHIViewDesc::EBufferType::Typed)
			.SetOffsetInBytes(Offset).SetNumElements(1).SetFormat(EPixelFormat::R32_UINT);
		const auto UAV = FRHIViewDesc::CreateBufferUAV().SetType(FRHIViewDesc::EBufferType::Typed)
			.SetOffsetInBytes(Offset).SetNumElements(3).SetFormat(EPixelFormat::R32_UINT);
		ASSERT_TRUE(GDynamicRHI->RHIIsTypedBufferViewSupported(Input, SRV));
		ASSERT_TRUE(GDynamicRHI->RHIIsTypedBufferViewSupported(Output, UAV));
		auto Read = Commands.CreateShaderResourceView(Input, SRV);
		auto Write = Commands.CreateUnorderedAccessView(Output, UAV);
		using FMetalSRV = TMetalShaderView<FRHIShaderResourceView>;
		using FMetalUAV = TMetalShaderView<FRHIUnorderedAccessView>;
		Observed.Parent = (__bridge id<MTLBuffer>)static_cast<void*>(static_cast<FMetalBuffer*>(Input.GetReference())->GetHandle());
		Observed.SRV = (__bridge id<MTLTexture>)static_cast<void*>(static_cast<FMetalSRV*>(Read.GetReference())->GetHandle());
		Observed.UAV = (__bridge id<MTLTexture>)static_cast<void*>(static_cast<FMetalUAV*>(Write.GetReference())->GetHandle());
		const auto& Bindings = Stages[1]->Descriptors;
		const auto Source = std::ranges::find(Bindings, ERHIBindingType::TexelBufferSRV, &FShaderDescriptor::Type);
		const auto Result = std::ranges::find(Bindings, ERHIBindingType::TexelBufferUAV, &FShaderDescriptor::Type);
		ASSERT_NE(Source, Bindings.end());
		ASSERT_NE(Result, Bindings.end());
		ASSERT_EQ(Source->Type, ERHIBindingType::TexelBufferSRV);
		ASSERT_EQ(Result->Type, ERHIBindingType::TexelBufferUAV);
		const auto Draw = [&](FRHICommandList& List, FRHITexture* Target) {
			Pass.ColorRenderTargets[0] = Target;
			List.Transition({Target, ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite});
			List.BeginRenderPass(Pass, "Typed graphics");
			List.SetGraphicsPipelineState(*Pipeline);
			const std::array Parameters{
				FRHIShaderParameterResource{.Resource = Read.GetReference(), .SetIndex = Source->SetIndex,
					.BindingIndex = Source->BindingIndex, .Type = Source->Type},
				FRHIShaderParameterResource{.Resource = Write.GetReference(), .SetIndex = Result->SetIndex,
					.BindingIndex = Result->BindingIndex, .Type = Result->Type}};
			// One update must reach both vertex and fragment texture slots.
			List.SetShaderParameters(Fragment, Parameters);
			List.SetViewport(0, 0, 0, 1, 1, 1);
			List.Draw({.VertexCount = 3});
			List.EndRenderPass();
		};
		auto ColorDesc = FRHITextureCreateDesc::Create2D("Typed result", 1, 1, EPixelFormat::RGBA8_UNORM);
		ColorDesc.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::CPUReadback);
		std::array<TRefCountPtr<FRHITexture>, Values.size()> Targets;
		for (auto& Target : Targets) Target = GDynamicRHI->RHICreateTexture(Commands, ColorDesc);
		// An implicit pass and the explicit recording that follows share one ordered batch.
		Commands.SwitchPipeline(ERHIPipeline::Graphics);
		Draw(Commands, Targets[0]);
		const auto Signal = Commands.BeginGPUSubmission({.Queue = GDynamicRHI->RHIGetQueueCapabilities().Graphics});
		constexpr auto Storage = ERHIAccess::GraphicsShaderReadWrite;
		Commands.Transition({Output.GetReference(), Storage, Storage});
		Commands.Transition({Input.GetReference(), ERHIAccess::GraphicsShaderRead, ERHIAccess::TransferWrite});
		// The first draw must still see the pre-discard word through the same view.
		auto* Patch = Commands.LockBuffer(Input, Offset, sizeof(uint32), EResourceLockMode::WriteOnlyDiscard);
		std::memcpy(Patch, &Values[1], sizeof(uint32));
		Commands.UnlockBuffer(Input);
		Commands.Transition({Input.GetReference(), ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead});
		Draw(Commands, Targets[1]);
		Commands.Transition({Output.GetReference(), Storage, Storage});
		Read = Commands.CreateShaderResourceView(Replacement, SRV);
		Input = nullptr;
		Draw(Commands, Targets[2]);
		Read = nullptr;
		Write = nullptr;
		Replacement = nullptr;
		Commands.EndGPUSubmission();
		// Replay without GPU submission leaves the native owners pending.
		Commands.GetExecutor().Submit(ERHISubmitFlags::FlushRHIThread);
		EXPECT_EQ(Signal.GetState(), ERHIGPUSubmissionState::Pending);
		EXPECT_NE(Observed.Parent, nil);
		EXPECT_NE(Observed.SRV, nil);
		EXPECT_NE(Observed.UAV, nil);
		Commands.ImmediateFlush(EImmediateFlushType::FlushRHIThread, ERHISubmitFlags::SubmitToGPU);
		ASSERT_EQ(GDynamicRHI->RHIWaitForCompletion(Signal, 5'000'000'000), ERHIGPUWaitResult::Complete);
		for (size_t i = 0; i < Targets.size(); ++i)
		{
			FByteBuffer Pixel;
			ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Commands, Targets[i], 0, 0, Pixel));
			const std::array Expected{std::byte(Values[i] >> 16), std::byte(Values[i] >> 8), std::byte(i), std::byte{255}};
			EXPECT_TRUE(std::ranges::equal(Pixel, Expected)) << i;
		}
		const auto* Words = static_cast<const uint32*>(static_cast<FMetalBuffer*>(Output.GetReference())->GetHandle()->contents());
		ASSERT_NE(Words, nullptr);
		for (uint32 i = 0; i < First * 2; ++i)
			EXPECT_EQ(Words[i], i >= First && i < First + Values.size() ? Values[i - First] : Sentinel) << i;
	}

	struct FTypedVertexParameters
	{
		BEGIN_SHADER_PARAMETERS(FTypedVertexParameters)
			SHADER_PARAMETER_TEXEL_BUFFER_SRV(Words);
		END_SHADER_PARAMETERS();
	};

	struct FTypedPixelParameters
	{
		BEGIN_SHADER_PARAMETERS(FTypedPixelParameters)
			SHADER_PARAMETER_TEXEL_BUFFER_SRV(Words);
			SHADER_PARAMETER_TEXEL_BUFFER_UAV(Results);
		END_SHADER_PARAMETERS();
	};

#if DURIN_WITH_EDITOR
	static auto ProduceLibrary(const FShaderRuntimeRequest& Request, std::span<const FShaderType* const> Types,
		const std::filesystem::path& Path) -> void
	{
		if (!GIsGameThreadIdInitialized)
		{
			GGameThreadId = FPlatformLTS::GetCurrentThreadId();
			GIsGameThreadIdInitialized = true;
		}
		ASSERT_TRUE(FModuleManager::Get().LoadModule("ShaderBuild"));
		FGeneratedShaderCompileRequest Build;
		Build.VirtualPath = "/Generated/MetalTypedGraphics";
		Build.Target = MetalLibraryShaderTarget;
		Build.Source = R"(
			Buffer<uint> Words;
			RWBuffer<uint> Results;
			struct Varyings { float4 Position : SV_Position; float Red : TEXCOORD0; };
			[shader("vertex")]
			Varyings VertexMain(uint id : SV_VertexID)
			{
				Varyings v;
				v.Position = float4(id == 1 ? 3 : -1, id == 2 ? 3 : -1, 0, 1);
				v.Red = float(Words[0] >> 16);
				return v;
			}
			[shader("fragment")]
			float4 FragmentMain(Varyings v) : SV_Target
			{
				uint word = Words[0];
				uint index = word & 255;
				if (index < 3) Results[index] = (uint(v.Red) << 16) | (word & 65535);
				return float4(v.Red, (word >> 8) & 255, index, 255) / 255.0;
			})";
		for (const auto& Member : Request.Members)
		{
			Build.EntryPoints.push_back(Member.EntryPoint);
			Build.Frequencies.push_back(Member.Frequency);
		}
		const auto Output = FShaderCompilingManager::Get().CompileGeneratedSync(Build);
		ASSERT_TRUE(Output) << FormatShaderCompilerErrors(Output.Errors);
		auto Content = FShaderMapBuildContent::Build(Types, Output, Build.Target);
		ASSERT_TRUE(Content) << Content.error();
		FShaderCookedLibraryRecord Record{Request, FXxHash128::HashBuffer(Build.Source), std::move(*Content)};
		FByteBuffer Bytes;
		const auto Encoded = EncodeShaderCookedLibrary(Request.TargetPlatform, Request.TargetProfile,
			std::span(&Record, 1), Bytes);
		ASSERT_TRUE(Encoded) << Encoded.error();
		std::filesystem::create_directories(Path.parent_path());
		ASSERT_TRUE(FFileHelper::SaveArrayToFile(Bytes, Path));
	}
#endif

	TEST(FMetalTypedGraphicsTests, CookedStagesPreserveViewsThroughUpdatesAndReplay)
	{
		FShaderType VertexType("FTypedVS", "/Test/Typed", EShaderFrequency::Vertex, "VertexMain",
			{}, nullptr, {}, FTypedVertexParameters::GetOwnParametersMetadata());
		FShaderType PixelType("FTypedWritePS", "/Test/Typed", EShaderFrequency::Fragment, "FragmentMain",
			{}, nullptr, {}, FTypedPixelParameters::GetOwnParametersMetadata());
		const std::array<const FShaderType*, 2> Types{&VertexType, &PixelType};
		const FShaderRuntimeRequest Request{
			.TargetPlatform = EShaderTargetPlatform::MacOS,
			.TargetProfile = EShaderTargetProfile::Game,
			.Category = EShaderRuntimeRequestCategory::FeatureProgram,
			.Owner = "MetalRHITests",
			.Name = "Metal.TypedGraphics",
			.Members = {{"FTypedVS", "VertexMain", EShaderFrequency::Vertex, (*VertexType.GetParameterLayout())->Identity},
				{"FTypedWritePS", "FragmentMain", EShaderFrequency::Fragment, (*PixelType.GetParameterLayout())->Identity}}};
		const auto* Root = std::getenv("DURIN_TYPED_GRAPHICS_COOK_DIR");
#if DURIN_WITH_EDITOR
		const auto Path = (Root && *Root ? std::filesystem::path(Root) : GetTestWorkDirectory())
				/ "MetalTypedGraphics" / ShaderCookedLibraryRelativePath;
		ASSERT_NO_FATAL_FAILURE(ProduceLibrary(Request, Types, Path));
#else
		ASSERT_TRUE(Root && *Root) << "Set DURIN_TYPED_GRAPHICS_COOK_DIR to the MetalTypedGraphicsTests Editor output.";
		const auto Path = std::filesystem::path(Root) / "MetalTypedGraphics" / ShaderCookedLibraryRelativePath;
#endif
		std::vector<FShaderCode> Stages;
		{
			FShaderCookedLibrary Library;
			const auto Opened = FShaderCookedLibrary::Open(Path, Request.TargetPlatform, Request.TargetProfile,
				std::span(&Request, 1), Library);
			ASSERT_TRUE(Opened) << Opened.error();
			FShaderMapBuildContent Content;
			const auto Loaded = Library.LoadContent(Request, Types, Content);
			ASSERT_TRUE(Loaded) << Loaded.error();
			for (const auto& Entry : Content.Entries)
			{
				auto& Stage = Stages.emplace_back(Content.Resources.at(Entry.ResourceIndex));
				ASSERT_EQ(Stage.GetCodeFormat(), EShaderCodeFormat::MetalLibrary);
				std::string Error;
				auto Code = Library.LoadShaderCode(Stage.GetCodeHash(), &Error);
				ASSERT_FALSE(Code.IsEmpty()) << Error;
				Stage = ShaderFormat::ResolveSharedShaderCode(Stage, std::move(Code));
				ASSERT_TRUE(Stage);
			}
		}
		for (const char* Mode : {"inline", "threaded"})
		{
			SCOPED_TRACE(Mode);
			FScopedEnvironmentVariable Execution("DURIN_RHI_EXECUTION", Mode);
			FObservedViews Observed;
			@autoreleasepool
			{
				FScopedRHIEnvironment DeviceScope(ERHIInitializationMode::Headless);
				RunOnRHIRenderingThreadForTests([&] { DrawTypedBuffers(Stages, Observed); });
			}
			EXPECT_EQ(Observed.Parent, nil);
			EXPECT_EQ(Observed.SRV, nil);
			EXPECT_EQ(Observed.UAV, nil);
		}
	}
}
