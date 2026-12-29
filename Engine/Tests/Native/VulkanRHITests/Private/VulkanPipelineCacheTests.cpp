#include "Shader/Shader.h"
#include "NativeRHIExecutionTestSupport.h"
#include "VulkanIntegrationTestFixture.h"
#include "PipelineStateCache.h"
#include "CoreGlobals.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "HAL/PlatformLTS.h"
#include "DynamicRHI.h"
#include "RHIGlobals.h"
#include "RHICommandList.h"
#include "RHIResources.h"
#include "VulkanPlatform.h"
#include "SlangShaderCompiler.h"
#include <gtest/gtest.h>

namespace Durin::VulkanRHI
{
	using FVulkanPipelineExecutionModeTests = FVulkanIntegrationTest;
	using FVulkanPipelineCacheTests = TFreshVulkanRHITest<ERHIExecutionMode::Threaded>;

	TEST_F(FVulkanPipelineExecutionModeTests, PublicAsyncPipelinesShareCreationAndRetainOwnedInputs)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		GIsGameThreadIdInitialized = true;
		FShaderCompileOptions Options(VulkanShaderTarget);
		Options.EntryPoints = {"VertexMain", "FragmentMain", "ComputeMain", "ComputePair"};
		Options.Frequencies = {EShaderFrequency::Vertex, EShaderFrequency::Fragment, EShaderFrequency::Compute, EShaderFrequency::Compute};
		FSlangShaderCompiler Compiler;
		const auto Compiled = Compiler.Compile((std::filesystem::path(DURIN_TEST_DATA_DIR)
			/ "CreationQualification.slang").string(), Options);
		ASSERT_TRUE(Compiled) << FormatShaderCompilerErrors(Compiled.Errors);
		for (const char* Mode : {"threaded", "inline"})
		{
			SCOPED_TRACE(Mode);
			FRHIPipelineStateObservation Outcome;
			{
				Testing::FScopedRHIEnvironment Environment(ResolveRHIExecutionMode(Mode));
				::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
					FPSOPrecacheRequestResult LastPipeline;
					std::array<FShaderRHIRef, 4> Shaders;
					for (size_t Index = 0; Index < Shaders.size(); ++Index)
					{
						const auto& Shader = Compiled.CompiledShaders[Index].GetShaderCode();
						const auto Create = [&] { return GDynamicRHI->RHICreateShader(Shader); };
						auto Other = std::async(std::launch::async, Create);
						Shaders[Index] = Create();
						ASSERT_TRUE(Shaders[Index]);
						EXPECT_EQ(Other.get(), Shaders[Index]);
					}
					// Releasing a shader before deferred deletion must not unlink its replacement.
					Shaders[2] = nullptr;
					const auto ComputeDesc = Compiled.CompiledShaders[2].GetShaderCode();
					Shaders[2] = GDynamicRHI->RHICreateShader(ComputeDesc);
					FRHICommandListImmediate::Get().ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
					EXPECT_EQ(GDynamicRHI->RHICreateShader(ComputeDesc), Shaders[2]);
					auto Declaration = GDynamicRHI->RHICreateVertexDeclaration({});
					FGraphicsPipelineStateInitializer Graphics;
					Graphics.BoundShaders = {Shaders[0], Shaders[1]};
					Graphics.VertexDeclaration = Declaration;
					Graphics.RenderTargetLayout.NumColorRenderTargets = 1;
					Graphics.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format = EPixelFormat::RGBA8_UNORM;
					FComputePipelineStateInitializer Compute;
					Compute.ComputeShader = Shaders[2];
					for (bool IsCompute : {false, true})
					{
						SCOPED_TRACE(IsCompute);
						const auto Request = [&] { return IsCompute
							? PipelineStateCache::PrecacheComputePipelineState(Compute, "async")
							: PipelineStateCache::PrecacheGraphicsPipelineState(Graphics, "async"); };
						auto Warm = Request();
						ASSERT_EQ(Warm.Wait(), ERHIPipelineState::Ready);
						const auto WarmCompute = IsCompute ? GDynamicRHI->RHICreateComputePipelineState("warm", Compute) : FComputePipelineStateRHIRef{};
						const auto WarmGraphics = IsCompute ? FGraphicsPipelineStateRHIRef{} : GDynamicRHI->RHICreateGraphicsPipelineState("warm", Graphics);
						const auto OriginalState = Graphics.RasterizerState;
						if (IsCompute) Compute.ComputeShader = Shaders[3];
						else Graphics.RasterizerState = RHICreateRasterizerState({.bEnableDepthBias = true});
						std::vector<FPSOPrecacheRequestResult> Requests;
						Requests.push_back(IsCompute
							? PipelineStateCache::PrecacheComputePipelineState(Compute, "async",
								EPSOPrecachePriority::Medium, EPSOPrecacheInMemoryMode::Cached)
							: Request());
						std::vector<std::future<FPSOPrecacheRequestResult>> Producers;
						for (uint32 Index = 1; Index < 16; ++Index)
							Producers.push_back(std::async(std::launch::async, Request));
						for (auto& Producer : Producers) Requests.push_back(Producer.get());
						if (IsCompute) ASSERT_TRUE(PipelineStateCache::ReleasePrecachedPSO(Requests[0].RequestID));
						Requests[0] = {};
						std::promise<void> Marker;
						auto MarkerFuture = Marker.get_future();
						auto& Immediate = FRHICommandListImmediate::Get();
						const auto MarkerSerial = GCommandListExecutor.GetLastSubmittedSerial();
						Immediate.EnqueueLambda([&] { Marker.set_value(); });
						GCommandListExecutor.Submit(ERHISubmitFlags::None);
						EXPECT_EQ(GCommandListExecutor.GetLastSubmittedSerial(), MarkerSerial);
						EXPECT_EQ(MarkerFuture.wait_for(std::chrono::seconds(5)), std::future_status::ready);
						Graphics.RasterizerState = OriginalState;
						Compute.ComputeShader = Shaders[2];
						const auto Serial = GCommandListExecutor.GetLastSubmittedSerial();
						if (IsCompute) EXPECT_EQ(GDynamicRHI->RHICreateComputePipelineState("ready", Compute), WarmCompute);
						else EXPECT_EQ(GDynamicRHI->RHICreateGraphicsPipelineState("ready", Graphics), WarmGraphics);
						EXPECT_EQ(GCommandListExecutor.GetLastSubmittedSerial(), Serial);
						EXPECT_NE(Requests[1].RequestID, Warm.RequestID);
						for (size_t Index = 1; Index < Requests.size(); ++Index) EXPECT_EQ(Requests[Index].Wait(), ERHIPipelineState::Ready);
						LastPipeline = Requests.back();
					}
					Shaders = {};
					Declaration = nullptr;
					EXPECT_EQ(LastPipeline.GetState(), ERHIPipelineState::Ready);
					Outcome = LastPipeline.Observation;
				});
			}
			EXPECT_EQ(Outcome.GetState(), ERHIPipelineState::Ready);
		}
	}

	template<typename TTest>
	static auto WithPipelineInitializers(TTest&& Test) -> void
	{
		FShaderCompileOptions Options(VulkanShaderTarget);
		Options.EntryPoints = {"VertexMain", "FragmentMain", "ComputeMain"};
		Options.Frequencies = {EShaderFrequency::Vertex, EShaderFrequency::Fragment,
			EShaderFrequency::Compute};
		FSlangShaderCompiler Compiler;
		const auto Compiled = Compiler.Compile((std::filesystem::path(DURIN_TEST_DATA_DIR)
			/ "CreationQualification.slang").string(), Options);
		ASSERT_TRUE(Compiled) << FormatShaderCompilerErrors(Compiled.Errors);
		ASSERT_EQ(Compiled.CompiledShaders.size(), 3u);
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			ASSERT_NE(GRHIThread, nullptr);
			std::array<FShaderRHIRef, 3> Shaders;
			for (size_t Index = 0; Index < Shaders.size(); ++Index)
			{
				const auto& Shader = Compiled.CompiledShaders[Index].GetShaderCode();
				auto Desc = Shader;
				Shaders[Index] = GDynamicRHI->RHICreateShader(Desc);
				ASSERT_TRUE(Shaders[Index]);
			}
			auto Declaration = GDynamicRHI->RHICreateVertexDeclaration({});
			ASSERT_TRUE(Declaration);
			FGraphicsPipelineStateInitializer Graphics;
			Graphics.BoundShaders.VertexShader = Shaders[0];
			Graphics.BoundShaders.FragmentShader = Shaders[1];
			Graphics.VertexDeclaration = Declaration;
			Graphics.RenderTargetLayout.NumColorRenderTargets = 1;
			Graphics.RenderTargetLayout.ColorAttachments[0].RenderTarget.Format = EPixelFormat::RGBA8_UNORM;
			FComputePipelineStateInitializer Compute;
			Compute.ComputeShader = Shaders[2];
			Test(Graphics, Compute);
		});
	}

	TEST_F(FVulkanPipelineCacheTests, ConcurrentGraphicsAndComputeCreationPreservesDistinctGraphicsStates)
	{
		WithPipelineInitializers([](auto Graphics, auto Compute) {
			std::promise<void> Start;
			auto Gate = Start.get_future().share();
			auto Background = std::async(std::launch::async, [&] {
				Gate.wait();
				return GDynamicRHI->RHICreateComputePipelineState("Compute", Compute);
			});
			Start.set_value();
			auto First = GDynamicRHI->RHICreateGraphicsPipelineState("First", Graphics);
			auto ComputeState = Background.get();
			ASSERT_TRUE(First && ComputeState);

			Graphics.RasterizerState = RHICreateRasterizerState({.CullMode = ERHICullMode::Front});
			auto Other = GDynamicRHI->RHICreateGraphicsPipelineState("Other", Graphics);
			ASSERT_TRUE(Other);
			EXPECT_NE(First, Other);
		});
	}

	TEST_F(FVulkanPipelineCacheTests, DeferredComputeDestructorCannotEraseReplacement)
	{
		WithPipelineInitializers([](auto, auto Compute) {
			auto Old = GDynamicRHI->RHICreateComputePipelineState("old", Compute);
			ASSERT_TRUE(Old);
			Old = nullptr;
			auto Replacement = GDynamicRHI->RHICreateComputePipelineState("replacement", Compute);
			ASSERT_TRUE(Replacement);
			auto& Cmd = FRHICommandListImmediate::Get();
			Cmd.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
			EXPECT_EQ(GDynamicRHI->RHICreateComputePipelineState("live", Compute), Replacement);
			Replacement = nullptr;
			Cmd.ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
		});
	}

	TEST_F(FVulkanPipelineCacheTests, DrawAfterPrecacheRequestProducesExpectedPixels)
	{
		WithPipelineInitializers([](auto Graphics, auto) {
			Graphics.RasterizerState = RHICreateRasterizerState({.CullMode = ERHICullMode::None});
			auto& Cmd = FRHICommandListImmediate::Get();
			auto Output = GDynamicRHI->RHICreateTexture(Cmd, FRHITextureCreateDesc::Create2D(
				"Late", 8, 8, EPixelFormat::RGBA8_UNORM).SetFlags(
					ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::CPUReadback));
			ASSERT_TRUE(Output);
			FRHIRenderPassInfo Pass;
			Pass.RenderTargetLayout = Graphics.RenderTargetLayout;
			Pass.ColorRenderTargets[0] = Output;
			auto Warm = PipelineStateCache::PrecacheGraphicsPipelineState(Graphics);
			ASSERT_TRUE(Warm);
			auto Runtime = PipelineStateCache::TryGetOrCreateGraphicsPipelineState(Graphics);
			ASSERT_TRUE(Runtime);
			Cmd.Transition({Output, ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite});
			Cmd.BeginRenderPass(Pass, "Late");
			Cmd.SetGraphicsPipelineState(Runtime);
			Cmd.SetViewport(0, 0, 0, 8, 8, 1);
			Cmd.SetScissor(0, 0, 8, 8);
			Cmd.Draw({.VertexCount = 3});
			Cmd.EndRenderPass();
			FByteBuffer Pixels;
			ASSERT_TRUE(GDynamicRHI->RHIReadTexture2D(Cmd, Output, 0, 0, Pixels));
			ASSERT_EQ(Pixels.size(), 8u * 8u * 4u);
			EXPECT_EQ(Warm.Wait(), ERHIPipelineState::Ready);
			EXPECT_GT(std::count(Pixels.begin(), Pixels.end(), std::byte{191}), 20);
		});
	}

	template<typename TTest>
	static void WithIsolatedDriverCache(TTest&& Test)
	{
		// Preserve any existing driver data while exercising a real save/load boundary.
		const auto Path = std::filesystem::path(FPaths::LaunchSavedDir()) / "Vulkan" / "PipelineCache-v1.bin";
		const auto Backup = Path.string() + ".before-test";
		ASSERT_FALSE(std::filesystem::exists(Backup));
		const bool Saved = std::filesystem::exists(Path);
		if (Saved) std::filesystem::rename(Path, Backup);
		struct FRestore
		{
			std::filesystem::path File, Original;
			bool Saved;
			~FRestore()
			{
				std::error_code Error;
				std::filesystem::remove(File, Error);
				EXPECT_FALSE(Error) << Error.message();
				if (Saved) std::filesystem::rename(Original, File, Error);
				EXPECT_FALSE(Error) << Error.message();
			}
		} Restore{Path, Backup, Saved};
		Test(Path);
	}

	TEST_F(FVulkanPipelineExecutionModeTests, DriverCacheRepairsInvalidHeadersAndRestoresRemovedFiles)
	{
		WithIsolatedDriverCache([](const auto& Path) {
			const auto Restart = [&](bool Remove = false) {
				Testing::FScopedRHIEnvironment Environment(ResolveRHIExecutionMode("threaded"));
				if (Remove) ASSERT_TRUE(std::filesystem::remove(Path));
			};

			Restart();
			auto File = FFileHelper::LoadFileToArray(Path);
			ASSERT_TRUE(File);
			constexpr size_t WrapperSize = 5 * sizeof(uint32) + VK_UUID_SIZE;
			constexpr uint32 InvalidSize = 4 * sizeof(uint32) + VK_UUID_SIZE + 1;
			ASSERT_GE(File->size(), WrapperSize + sizeof(InvalidSize));
			std::memcpy(File->data() + WrapperSize, &InvalidSize, sizeof(InvalidSize));
			ASSERT_TRUE(FFileHelper::SaveArrayToFileAtomically(*File, Path));
			Restart();
			const auto Repaired = FFileHelper::LoadFileToArray(Path);
			ASSERT_TRUE(Repaired);
			ASSERT_GE(Repaired->size(), WrapperSize + sizeof(uint32));
			uint32 HeaderSize = 0;
			std::memcpy(&HeaderSize, Repaired->data() + WrapperSize, sizeof(HeaderSize));
			EXPECT_EQ(HeaderSize, 4 * sizeof(uint32) + VK_UUID_SIZE);
			Restart(true);

			auto Before = FFileHelper::LoadFileToArray(Path);
			ASSERT_TRUE(Before);
			std::filesystem::last_write_time(Path, std::filesystem::last_write_time(Path) - std::chrono::hours(24));
			const auto Stamp = std::filesystem::last_write_time(Path);
			Restart();
			auto After = FFileHelper::LoadFileToArray(Path);
			ASSERT_TRUE(After);
			// A driver may change its serialization even without new pipelines.
			if (*Before == *After) EXPECT_EQ(std::filesystem::last_write_time(Path), Stamp);
		});
	}

	TEST_F(FVulkanPipelineCacheTests, ConcurrentComputeMissPublishesOneLiveObject)
	{
		WithPipelineInitializers([](auto, auto Compute) {
			std::promise<void> Start;
			auto Gate = Start.get_future().share();
			auto Request = [&] {
				Gate.wait();
				return GDynamicRHI->RHICreateComputePipelineState("Concurrent", Compute);
			};
			std::array<std::future<FComputePipelineStateRHIRef>, 8> Producers;
			for (auto& Producer : Producers) Producer = std::async(std::launch::async, Request);
			Start.set_value();
			const auto First = Producers.front().get();
			ASSERT_TRUE(First);
			for (size_t Index = 1; Index < Producers.size(); ++Index) EXPECT_EQ(Producers[Index].get(), First);
		});
	}

	TEST_F(FVulkanPipelineCacheTests, SynchronousCreationRemainsAvailableAfterPrecacheShutdown)
	{
		GGameThreadId = FPlatformLTS::GetCurrentThreadId();
		GIsGameThreadIdInitialized = true;
		FShaderCompileOptions Options(VulkanShaderTarget);
		Options.EntryPoints = {"ComputeMain"};
		Options.Frequencies = {EShaderFrequency::Compute};
		FSlangShaderCompiler Compiler;
		const auto Compiled = Compiler.Compile((std::filesystem::path(DURIN_TEST_DATA_DIR) / "CreationQualification.slang").string(), Options);
		ASSERT_TRUE(Compiled) << FormatShaderCompilerErrors(Compiled.Errors);
		::Durin::Testing::RunOnRHIRenderingThreadForTests([&] {
			const auto& Input = Compiled.CompiledShaders.front().GetShaderCode();

			auto Shader = GDynamicRHI->RHICreateShader(Input);
			FComputePipelineStateInitializer Initializer;
			Initializer.ComputeShader = Shader;
			auto Optional = PipelineStateCache::PrecacheComputePipelineState(Initializer, "optional");
			ASSERT_TRUE(Optional);
			EXPECT_EQ(Optional.Wait(), ERHIPipelineState::Ready);
			GDynamicRHI->RHIGetPipelineStateCache()->Shutdown();
			auto Required = GDynamicRHI->RHICreateComputePipelineState("required", Initializer);
			ASSERT_TRUE(Required);
		});
	}
}
