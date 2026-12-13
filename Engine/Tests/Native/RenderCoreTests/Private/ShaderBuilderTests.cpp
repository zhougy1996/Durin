#include "BuildServiceBackendPrivate.h"
#include "BuildCacheRecordPrivate.h"
#include "CacheDispatchPrivate.h"
#include "MetalShaderFormat.h"
#include "ShaderBuild/ShaderPaths.h"
#include "Shader/ShaderCompilerCore.h"
#include "Shader/IShaderBuildModule.h"

#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "Misc/Paths.h"
#include "ShaderBuilder.h"
#include "ShaderSharedOutput.h"
#include "Hash/CanonicalHash.h"
#include "ShaderCompileUtilities.h"
#include "NativeTestSupport.h"
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"
#include "Threading/ThreadEvent.h"
#include "Threading/RunnableThread.h"
#include "Threading/Runnable.h"

#include "gtest/gtest.h"

#include <latch>

namespace Durin
{
	namespace
	{
		auto GetBuilderTestRoot() -> std::filesystem::path
		{
			return Durin::Testing::GetTestWorkDirectory() / "ShaderBuilder";
		}

		auto WriteTestShader(const std::filesystem::path& FilePath) -> void
		{
			std::filesystem::create_directories(FilePath.parent_path());
			std::ofstream Stream(FilePath, std::ios::binary | std::ios::trunc);
			Stream << R"([shader("vertex")]
float4 VertexMain(uint vertexID : SV_VertexID) : SV_Position
{
    float2 positions[3] = { float2(-1.0, -1.0), float2(3.0, -1.0), float2(-1.0, 3.0) };
    return float4(positions[vertexID], 0.0, 1.0);
}
)";
			ASSERT_TRUE(Stream.good());
		}

		auto WriteTextFile(const std::filesystem::path& FilePath, std::string_view Text) -> void
		{
			std::filesystem::create_directories(FilePath.parent_path());
			std::ofstream Stream(FilePath, std::ios::binary | std::ios::trunc);
			Stream << Text;
			ASSERT_TRUE(Stream.good());
		}

		auto MakeCompileOptions() -> FShaderCompileOptions
		{
			FShaderCompileOptions Options;
			Options.Target = VulkanShaderTarget;
			Options.EntryPoints = {"VertexMain"};
			Options.Frequencies = {EShaderFrequency::Vertex};
			return Options;
		}

		auto MakeInvalidShaderCacheHit(const DerivedData::FCacheKey& Key) -> DerivedData::FCacheGetResult
		{
			using namespace DerivedData;
			const auto Descriptor = GetShaderBuildDescriptor();
			FBuildOutputBuilder Output(Descriptor.OutputType, Descriptor.OutputSchema);
			Output.AddValue(FValueId("Metadata"), FSharedByteBuffer::Take(FByteBuffer{std::byte{0}}));
			return std::optional{DerivedData::Private::MakeBuildCacheRecord(Key, std::move(Output).Build().value()).value()};
		}

		class FShaderBuilderTests : public testing::Test
		{
		protected:
			void SetUp() override
			{
				Builder.reset();
				if (!GIsGameThreadIdInitialized)
				{
					GGameThreadId = FPlatformLTS::GetCurrentThreadId();
					GIsGameThreadIdInitialized = true;
				}
				const std::filesystem::path Root = GetBuilderTestRoot();
				PreviousDdcRoot = FPaths::DerivedDataCacheDir();
				std::error_code ErrorCode;
				Durin::Testing::RemoveTestWorkDirectory(Root, ErrorCode);
				ASSERT_FALSE(ErrorCode);
				std::filesystem::create_directories(Root / "Source");
				std::filesystem::create_directories(Root / "Cache");
				FPaths::SetDerivedDataCacheDirForTests(
					(Root / "DDC").generic_string());
				FShaderPaths::RegisterMountPoint(
					"/ShaderBuilderTests/",
					(Root / "Source").generic_string(),
					(Root / "Cache").generic_string()
				);
				WriteTestShader(Root / "Source" / "Simple.slang");
			}

			void TearDown() override
			{
				Builder.reset();
				FPaths::SetDerivedDataCacheDirForTests(PreviousDdcRoot);
			}

			std::unique_ptr<FShaderBuilder> Builder;
			std::string PreviousDdcRoot;
		};
	}

    TEST_F(FShaderBuilderTests, PluginVirtualRootCompilesAndInvalidatesOutsideReadOnlySource)
    {
        const auto Source = GetBuilderTestRoot() / "PluginSource";
        const auto Fixture = std::filesystem::path(FPaths::EngineDir()) / "Tests/Fixtures/Plugins/PluginFixture/Plugins/PluginFixtureRuntime/Shaders/Fixture.slang";
        std::filesystem::create_directories(Source);
        std::filesystem::copy_file(Fixture, Source / "Fixture.slang", std::filesystem::copy_options::overwrite_existing);
        FShaderPaths::RegisterMountPoint("/Plugins/PluginFixtureRuntime/", Source.generic_string());
        const auto& Mounts = FShaderPaths::GetRegisteredMountPoints();
        const auto Mount = std::ranges::find(Mounts, "/Plugins/PluginFixtureRuntime/", &FShaderPaths::FShaderMountPoint::VirtualRoot);
        ASSERT_NE(Mount, Mounts.end());
        EXPECT_TRUE(std::filesystem::path(Mount->CacheDir).lexically_relative(Source).generic_string().starts_with(".."));
        Builder = std::make_unique<FShaderBuilder>();
        const auto First = Builder->GetOrCompile("/Plugins/PluginFixtureRuntime/Fixture", MakeCompileOptions());
        ASSERT_TRUE(First) << FormatShaderCompilerErrors(First.Errors);
        ASSERT_FALSE(First.CompiledShaders.empty());
        WriteTextFile(Source / "Fixture.slang", "[shader(\"vertex\")] float4 VertexMain(uint id : SV_VertexID) : SV_Position { return float4(float(id), 3, 2, 1); }\n");
        AdvanceShaderReloadGeneration();
        const auto Changed = Builder->GetOrCompile("/Plugins/PluginFixtureRuntime/Fixture", MakeCompileOptions());
        ASSERT_TRUE(Changed) << FormatShaderCompilerErrors(Changed.Errors);
        EXPECT_NE(First.CompiledShaders.front().CodeHash, Changed.CompiledShaders.front().CodeHash);
        EXPECT_EQ(std::distance(std::filesystem::directory_iterator(Source), std::filesystem::directory_iterator()), 1);
    }

	TEST_F(FShaderBuilderTests, CompletionStatusSeparatesSuccessFailureAndCancellation)
	{
		FGeneratedShaderCompileRequest Request;
		Request.VirtualPath = "/Generated/Materials/CompletionStatus";
		Request.Source = "[shader(\"fragment\")] float4 Main() : SV_Target0 { return 1.0; }";
		Request.EntryPoints = {"Main"}; Request.Frequencies = {EShaderFrequency::Fragment};
		Builder = std::make_unique<FShaderBuilder>();
		for (int Pass = 0; Pass != 3; ++Pass)
		{
			if (Pass == 2) Builder = std::make_unique<FShaderBuilder>();
			const auto Result = Builder->GetOrCompileGenerated(Request);
			EXPECT_EQ(Result.Status, EShaderBuildStatus::Ok);
			EXPECT_FALSE(Result.CompiledShaders.empty());
			EXPECT_TRUE(Result.Errors.empty());
		}
		uint32 Calls = 0;
		auto Handle = Builder->CompileGenerated(Request,
			{.IsCancelled = [] { return true; }, .bInlineExecution = true},
			[&](auto Result) {
				++Calls;
				EXPECT_EQ(Result.Status, EShaderBuildStatus::Canceled);
				EXPECT_FALSE(Result);
				EXPECT_TRUE(Result.CompiledShaders.empty());
				EXPECT_TRUE(Result.Errors.empty());
			});
		EXPECT_EQ(Handle.Wait(), EShaderBuildWaitResult::Completed);
		EXPECT_EQ(Calls, 1u);
		EXPECT_TRUE(Builder->GetOrCompileGenerated(Request));
		auto BrokenObserver = Builder->CompileGenerated(Request,
			{.IsCancelled = []() -> bool { throw std::runtime_error("observer failure"); }, .bInlineExecution = true},
			[&](auto Result) {
				++Calls;
				EXPECT_EQ(Result.Status, EShaderBuildStatus::Error);
				EXPECT_TRUE(Result.CompiledShaders.empty());
				EXPECT_FALSE(Result.Errors.empty());
			});
		EXPECT_EQ(BrokenObserver.Wait(), EShaderBuildWaitResult::Completed);
		EXPECT_EQ(Calls, 2u);
		Request.EntryPoints.clear();
		const auto Failed = Builder->GetOrCompileGenerated(Request);
		EXPECT_EQ(Failed.Status, EShaderBuildStatus::Error);
		EXPECT_TRUE(Failed.CompiledShaders.empty());
		EXPECT_FALSE(Failed.Errors.empty());
	}

	TEST_F(FShaderBuilderTests, CompilerFailurePreservesDiagnosticsThroughBuildSession)
	{
		FGeneratedShaderCompileRequest Request;
		Request.VirtualPath = "/Generated/Errors/Structured";
		Request.Source = "[shader(\"fragment\")] float4 Main() : SV_Target0 { return 1.0; }";
		Request.EntryPoints = {"MissingEntry"}; Request.Frequencies = {EShaderFrequency::Fragment};
		Builder = std::make_unique<FShaderBuilder>();
		for (uint32 Attempt = 0; Attempt < 2; ++Attempt) {
			const auto Result = Builder->GetOrCompileGenerated(Request);
			ASSERT_EQ(Result.Status, EShaderBuildStatus::Error); EXPECT_TRUE(Result.CompiledShaders.empty());
			ASSERT_FALSE(Result.Errors.empty());
		}
		EXPECT_EQ(Builder->GetStats().Compilations, 2u);
	}

	TEST_F(FShaderBuilderTests, WarmRestartUsesManifestWithoutResolvingOrHashingSources)
	{
		const FShaderCompileOptions Options = MakeCompileOptions();
		Builder = std::make_unique<FShaderBuilder>();
		ASSERT_TRUE(Builder->GetOrCompile("/ShaderBuilderTests/Simple", Options));
		const FShaderBuildStats ColdStats = Builder->GetStats();
		EXPECT_EQ(ColdStats.DependencyResolutions, 1u);
		EXPECT_EQ(ColdStats.Compilations, 1u);
		EXPECT_GT(ColdStats.ContentReads, 0u);

		Builder.reset();
		Builder = std::make_unique<FShaderBuilder>();
		ASSERT_TRUE(Builder->GetOrCompile("/ShaderBuilderTests/Simple", Options));
		const FShaderBuildStats WarmStats = Builder->GetStats();
		EXPECT_EQ(WarmStats.DependencyResolutions, 0u);
		EXPECT_EQ(WarmStats.Compilations, 0u);
		EXPECT_EQ(WarmStats.ContentReads, 0u);
		EXPECT_EQ(WarmStats.ManifestHits, 1u);
		EXPECT_EQ(WarmStats.DdcHits, 1u);
	}

	TEST_F(FShaderBuilderTests, RejectsTargetThatDoesNotMatchActiveCompiler)
	{
		Builder = std::make_unique<FShaderBuilder>();
		auto Options = MakeCompileOptions();
		Options.Target = MetalShaderTarget;
		++Options.Target.SettingsDigest.HashHigh;
		auto Output = Builder->GetOrCompile("/ShaderBuilderTests/Simple", Options);
		EXPECT_FALSE(Output);
		EXPECT_EQ(Output.Status, EShaderBuildStatus::Error);
		EXPECT_EQ(Builder->GetStats().Compilations, 0u);
	}

#if defined(__APPLE__)
	TEST_F(FShaderBuilderTests, MetalAndVulkanCompileAndWarmInSeparateCacheEntries)
	{
		Builder = std::make_unique<FShaderBuilder>();
		auto MetalOptions = MakeCompileOptions();
		MetalOptions.Target = MetalShaderTarget;
		const auto Metal = Builder->GetOrCompile("/ShaderBuilderTests/Simple", MetalOptions);
		ASSERT_TRUE(Metal) << FormatShaderCompilerErrors(Metal.Errors);
		ASSERT_EQ(Metal.CompiledShaders.size(), 1u);
		EXPECT_EQ(Metal.CompiledShaders[0].Target, MetalShaderTarget);
		EXPECT_EQ(Metal.CompiledShaders[0].CodeFormat, EShaderCodeFormat::Msl20Source);
		EXPECT_NE(ShaderFormat::DecodeMetalMetadata(Metal.CompiledShaders[0].Frequency, Metal.CompiledShaders[0].PlatformData.GetBytes())->Identity, FXxHash128{});
		const auto Vulkan = Builder->GetOrCompile("/ShaderBuilderTests/Simple", MakeCompileOptions());
		ASSERT_TRUE(Vulkan) << FormatShaderCompilerErrors(Vulkan.Errors);
		EXPECT_EQ(Vulkan.CompiledShaders[0].Target, VulkanShaderTarget);
		EXPECT_NE(Metal.CompiledShaders[0].CodeHash, Vulkan.CompiledShaders[0].CodeHash);
		EXPECT_EQ(Builder->GetStats().Compilations, 2u);
		Builder.reset();
		Builder = std::make_unique<FShaderBuilder>();
		const auto WarmMetal = Builder->GetOrCompile("/ShaderBuilderTests/Simple", MetalOptions);
		ASSERT_TRUE(WarmMetal) << FormatShaderCompilerErrors(WarmMetal.Errors);
		EXPECT_EQ(WarmMetal.CompiledShaders[0].CodeHash, Metal.CompiledShaders[0].CodeHash);
		EXPECT_EQ(ShaderFormat::DecodeMetalMetadata(WarmMetal.CompiledShaders[0].Frequency, WarmMetal.CompiledShaders[0].PlatformData.GetBytes())->Identity,
			ShaderFormat::DecodeMetalMetadata(Metal.CompiledShaders[0].Frequency, Metal.CompiledShaders[0].PlatformData.GetBytes())->Identity);
		const auto WarmVulkan = Builder->GetOrCompile("/ShaderBuilderTests/Simple", MakeCompileOptions());
		ASSERT_TRUE(WarmVulkan) << FormatShaderCompilerErrors(WarmVulkan.Errors);
		EXPECT_EQ(WarmVulkan.CompiledShaders[0].CodeHash, Vulkan.CompiledShaders[0].CodeHash);
		EXPECT_EQ(Builder->GetStats().Compilations, 0u);
		EXPECT_EQ(Builder->GetStats().DdcHits, 2u);
	}

	TEST_F(FShaderBuilderTests, CacheOnlyMetalRequestReportsRejectedLibrary)
	{
		using namespace DerivedData;
		struct FCache final : ICacheBackend
		{
			mutable std::atomic_uint32_t Gets = 0, Puts = 0;
			auto Get(const FCacheGetBackendRequest& Request) const -> FCacheGetResult override
			{
				if (++Gets == 1) return std::optional<FCacheRecord>{}; // Source MSL is built on a miss.
				FBuildOutputBuilder Output("Metal.Library", 1);
				Output.AddValue(FValueId::FromName("Library"), FSharedByteBuffer::Take(FByteBuffer{std::byte{0}}));
				return std::optional{DerivedData::Private::MakeBuildCacheRecord(Request.Key, std::move(Output).Build().value()).value()};
			}
			auto Put(const FCachePutBackendRequest& Request) const -> FCachePutResult override
			{
				++Puts;
				return Request.Record;
			}
		};
		auto Cache = std::make_shared<FCache>();
		auto Service = std::make_shared<FShaderBuildService>(std::function<void(std::string_view)>{},
			DerivedData::Private::FBuildBackendOptions{.Cache = Cache});
		Builder = std::make_unique<FShaderBuilder>(Service);
		FGeneratedShaderCompileRequest Request;
		Request.VirtualPath = "/Generated/CacheOnlyMetal";
		Request.Source = "[shader(\"fragment\")] float4 Main() : SV_Target0 { return float4(1,0,0,1); }";
		Request.EntryPoints = {"Main"};
		Request.Frequencies = {EShaderFrequency::Fragment};
		Request.Target = MetalLibraryShaderTarget;
		FShaderCompilerOutput Output;
		auto Handle = Builder->CompileGenerated(Request,
			{.bInlineExecution = true, .NativeProducerIdentity = "cache-only-test", .bNativeCacheOnly = true},
			[&](auto Result) { Output = std::move(Result); });
		ASSERT_EQ(Handle.Wait(), EShaderBuildWaitResult::Completed);
		EXPECT_EQ(Output.Status, EShaderBuildStatus::Error);
		EXPECT_NE(FormatShaderCompilerErrors(Output.Errors).find("Invalid cached Metal library."), std::string::npos);
		EXPECT_EQ(Cache->Gets.load(), 2u);
		EXPECT_EQ(Cache->Puts.load(), 1u);
	}
#endif

	TEST_F(FShaderBuilderTests, CorruptDdcValueIsRecompiledAndRepaired)
	{
		const FShaderCompileOptions Options = MakeCompileOptions();
		Builder = std::make_unique<FShaderBuilder>();
		ASSERT_TRUE(Builder->GetOrCompile(
			"/ShaderBuilderTests/Simple", Options));
		Builder.reset();

		const std::filesystem::path Bucket = GetBuilderTestRoot()
											 / "DDC" / "records" / "v5" / "Shader";
		std::vector<std::filesystem::path> Entries;
		std::error_code Error;
		for (std::filesystem::recursive_directory_iterator It(Bucket, Error), End;
			!Error && It != End; It.increment(Error))
		{
			if (It->is_regular_file() && It->path().extension() == ".bin")
				Entries.push_back(It->path());
		}
		ASSERT_FALSE(Error) << Error.message();
		ASSERT_EQ(Entries.size(), 1u);
		{
			std::ofstream Stream(Entries.front(),
				std::ios::binary | std::ios::trunc);
			Stream << "corrupt";
			ASSERT_TRUE(Stream.good());
		}

		Builder = std::make_unique<FShaderBuilder>();
		const FShaderCompilerOutput Repaired = Builder->GetOrCompile(
			"/ShaderBuilderTests/Simple", Options);
		ASSERT_TRUE(Repaired) << FormatShaderCompilerErrors(Repaired.Errors);
		const FShaderBuildStats Stats =
			Builder->GetStats();
		EXPECT_EQ(Stats.DdcHits, 0u);
		EXPECT_EQ(Stats.Compilations, 1u);
		EXPECT_EQ(Stats.ManifestHits, 1u);
	}

	TEST(FShaderCacheFallbackTests, RetryClearsOnlyTheQueryFlagForAnActiveLocalBuild)
	{
		using namespace DerivedData;
		using ShaderBuildPrivate::GetRejectedCacheHitRetryPolicy;
		const FBuildCompleteParams Hit{.BuildStatus = EBuildExecutionFlags::CacheQuery | EBuildExecutionFlags::CacheQueryHit,
			.Status = EStatus::Ok};
		FRequestOwner Owner;
		const auto Retry = GetRejectedCacheHitRetryPolicy(Hit, EBuildPolicy::Default, Owner);
		ASSERT_TRUE(Retry);
		EXPECT_EQ(Retry->GetFlags(), EBuildPolicy::Build | EBuildPolicy::CacheStore);
		const auto RetryWithoutStore = GetRejectedCacheHitRetryPolicy(Hit, EBuildPolicy::Build | EBuildPolicy::CacheQuery, Owner);
		ASSERT_TRUE(RetryWithoutStore);
		EXPECT_EQ(RetryWithoutStore->GetFlags(), EBuildPolicy::Build);
		EXPECT_FALSE(GetRejectedCacheHitRetryPolicy(Hit, EBuildPolicy::Cache, Owner)) << "Cache-only request";
		EXPECT_FALSE(GetRejectedCacheHitRetryPolicy(Hit, *Retry, Owner)) << "Retry with cache queries disabled";

		Owner.Cancel();
		EXPECT_FALSE(GetRejectedCacheHitRetryPolicy(Hit, EBuildPolicy::Default, Owner)) << "Canceled request owner";
	}

	TEST(FShaderCacheFallbackTests, MetalStagesStartWithTheRequestPolicy)
	{
		using namespace DerivedData;
		using ShaderBuildPrivate::GetInitialMetalLibraryBuildPolicy;
		EXPECT_EQ(GetInitialMetalLibraryBuildPolicy(false, false).GetFlags(), EBuildPolicy::Default);
		EXPECT_EQ(GetInitialMetalLibraryBuildPolicy(true, false).GetFlags(), EBuildPolicy::Build | EBuildPolicy::CacheStore);
		EXPECT_EQ(GetInitialMetalLibraryBuildPolicy(false, true).GetFlags(), EBuildPolicy::Cache);
	}

	TEST_F(FShaderBuilderTests, MountedTypedInvalidHitRebuildsOnceAndClosedBuilderCancels)
	{
		using namespace DerivedData;
		struct FCache final : ICacheBackend
		{
			mutable std::optional<FCacheRecord> Record;
			mutable bool InvalidProduct = false;
			mutable uint32 Gets = 0, Puts = 0;
			auto Get(const FCacheGetBackendRequest& Request) const -> FCacheGetResult override
			{
				++Gets;
				if (!Record || !InvalidProduct) return Record;
				return MakeInvalidShaderCacheHit(Request.Key);
			}
			auto Put(const FCachePutBackendRequest& Request) const -> FCachePutResult override
			{ ++Puts; Record = Request.Record; return Request.Record; }
		};
		auto Cache = std::make_shared<FCache>();
		auto MakeService = [&] { return std::make_shared<FShaderBuildService>(std::function<void(std::string_view)>{}, Durin::DerivedData::Private::FBuildBackendOptions{.Cache = Cache}); };
		Builder = std::make_unique<FShaderBuilder>(MakeService());
		const auto Cold = Builder->GetOrCompile("/ShaderBuilderTests/Simple", MakeCompileOptions()); ASSERT_TRUE(Cold);
		Builder.reset(); Cache->InvalidProduct = true;
		Builder = std::make_unique<FShaderBuilder>(MakeService());
		const auto Repaired = Builder->GetOrCompile("/ShaderBuilderTests/Simple", MakeCompileOptions()); ASSERT_TRUE(Repaired) << FormatShaderCompilerErrors(Repaired.Errors);
		EXPECT_EQ(Repaired.CompiledShaders.front().CodeHash, Cold.CompiledShaders.front().CodeHash);
		EXPECT_EQ(Builder->GetStats().Compilations, 1u); EXPECT_EQ(Cache->Gets, 2u); EXPECT_EQ(Cache->Puts, 2u);
		EXPECT_EQ(Builder->GetStats().DdcHits, 1u);
		Builder.reset(); Cache->InvalidProduct = false;
		Builder = std::make_unique<FShaderBuilder>(MakeService());
		EXPECT_TRUE(Builder->GetOrCompile("/ShaderBuilderTests/Simple", MakeCompileOptions()));
		EXPECT_EQ(Builder->GetStats().Compilations, 0u);
		Builder->Close();
		const auto Closed = Builder->GetOrCompile("/ShaderBuilderTests/Simple", MakeCompileOptions());
		EXPECT_EQ(Closed.Status, EShaderBuildStatus::Canceled);
		EXPECT_TRUE(Closed.CompiledShaders.empty()); EXPECT_TRUE(Closed.Errors.empty());
		const auto GeneratedClosed = Builder->GetOrCompileGenerated({});
		EXPECT_EQ(GeneratedClosed.Status, EShaderBuildStatus::Canceled);
		EXPECT_TRUE(GeneratedClosed.CompiledShaders.empty()); EXPECT_TRUE(GeneratedClosed.Errors.empty());
		EXPECT_EQ(Cache->Gets, 3u); EXPECT_EQ(Cache->Puts, 2u);
	}

	TEST_F(FShaderBuilderTests, RejectedHitFollowedByCompileFailureCompletesOnceWithCompilerDiagnostic)
	{
		using namespace DerivedData;
		struct FCache final : ICacheBackend
		{
			mutable std::atomic_uint32_t Gets = 0, Puts = 0;
			auto Get(const FCacheGetBackendRequest& Request) const -> FCacheGetResult override
			{
				++Gets;
				return MakeInvalidShaderCacheHit(Request.Key);
			}
			auto Put(const FCachePutBackendRequest& Request) const -> FCachePutResult override
			{
				++Puts;
				return Request.Record;
			}
		};
		auto Cache = std::make_shared<FCache>();
		auto Service = std::make_shared<FShaderBuildService>(std::function<void(std::string_view)>{},
			DerivedData::Private::FBuildBackendOptions{.Cache = Cache});
		Builder = std::make_unique<FShaderBuilder>(Service);
		FGeneratedShaderCompileRequest Request;
		Request.VirtualPath = "/Generated/Errors/RejectedHit";
		Request.Source = "[shader(\"fragment\")] float4 Main() : SV_Target0 { return 1.0; }";
		Request.EntryPoints = {"MissingRetryEntry"};
		Request.Frequencies = {EShaderFrequency::Fragment};
		uint32 Callbacks = 0;
		FShaderCompilerOutput Output;
		auto Handle = Builder->CompileGenerated(Request, {.bInlineExecution = true}, [&](auto Result) {
			++Callbacks;
			Output = std::move(Result);
		});
		EXPECT_EQ(Handle.Wait(), EShaderBuildWaitResult::Completed);
		Builder->Close();
		EXPECT_EQ(Callbacks, 1u);
		EXPECT_EQ(Output.Status, EShaderBuildStatus::Error);
		EXPECT_TRUE(Output.CompiledShaders.empty());
		const auto Diagnostic = FormatShaderCompilerErrors(Output.Errors);
		EXPECT_NE(Diagnostic.find("MissingRetryEntry"), std::string::npos) << Diagnostic;
		EXPECT_EQ(Cache->Gets.load(), 1u);
		EXPECT_EQ(Cache->Puts.load(), 0u);
		EXPECT_EQ(Builder->GetStats().DdcHits, 1u);
		EXPECT_EQ(Builder->GetStats().Compilations, 1u);
	}

	TEST_F(FShaderBuilderTests, CachedErrorIsRejectedAndShaderRecompiled)
	{
		using namespace DerivedData;
		struct FNegativeCache final : ICacheBackend
		{
			auto Get(const FCacheGetBackendRequest& Request) const -> FCacheGetResult override
			{
				const auto Descriptor = GetShaderBuildDescriptor();
				FBuildOutputBuilder Output(Descriptor.OutputType, Descriptor.OutputSchema);
				Output.AddMessage(EBuildMessageSeverity::Error, "deterministic shader failure");
				return std::optional{Durin::DerivedData::Private::MakeBuildCacheRecord(Request.Key, std::move(Output).Build().value()).value()};
			}
			auto Put(const FCachePutBackendRequest& Request) const -> FCachePutResult override
			{ return Request.Record; }
		};
		auto Service = std::make_shared<FShaderBuildService>(std::function<void(std::string_view)>{}, Durin::DerivedData::Private::FBuildBackendOptions{.Cache = std::make_shared<FNegativeCache>()});
		Builder = std::make_unique<FShaderBuilder>(Service);
		const auto Result = Builder->GetOrCompile("/ShaderBuilderTests/Simple", MakeCompileOptions());
		EXPECT_EQ(Result.Status, EShaderBuildStatus::Ok) << FormatShaderCompilerErrors(Result.Errors);
		EXPECT_FALSE(Result.CompiledShaders.empty());
		EXPECT_EQ(Builder->GetStats().Compilations, 1u);
		EXPECT_EQ(Builder->GetStats().DdcHits, 0u);
	}

	TEST_F(FShaderBuilderTests, OutputBudgetIncludesMetadataOnMemoryAndDdcHits)
	{
		Builder = std::make_unique<FShaderBuilder>();
		FGeneratedShaderCompileRequest Request;
		Request.VirtualPath = "/Generated/BudgetParity";
		Request.Source = "[shader(\"vertex\")] float4 Main(uint id : SV_VertexID) : SV_Position { return float4(1,0,0,1); }";
		Request.EntryPoints = {"Main"}; Request.Frequencies = {EShaderFrequency::Vertex};
		const auto Cold = Builder->GetOrCompileGenerated(Request); ASSERT_TRUE(Cold);
		// Enough for code alone, insufficient for the full build product.
		Request.MaximumOutputBytes = Cold.CompiledShaders.front().Code.size();
		EXPECT_FALSE(Builder->GetOrCompileGenerated(Request));
		EXPECT_EQ(Builder->GetStats().Compilations, 1u);
		Builder.reset(); Builder = std::make_unique<FShaderBuilder>();
		EXPECT_FALSE(Builder->GetOrCompileGenerated(Request));
		EXPECT_EQ(Builder->GetStats().Compilations, 0u);
		Request.MaximumOutputBytes = 256ull * 1024 * 1024;
		EXPECT_TRUE(Builder->GetOrCompileGenerated(Request));
		EXPECT_EQ(Builder->GetStats().DdcHits, 1u);
	}

	TEST_F(FShaderBuilderTests, DdcStoreFailureDoesNotDiscardCompiledOutput)
	{
		const std::filesystem::path BlockedRoot =
			GetBuilderTestRoot() / "BlockedDdc";
		{
			std::ofstream Stream(BlockedRoot, std::ios::binary);
			Stream << "not a directory";
			ASSERT_TRUE(Stream.good());
		}
		FPaths::SetDerivedDataCacheDirForTests(BlockedRoot.generic_string());
		Builder = std::make_unique<FShaderBuilder>();
		const FShaderCompilerOutput Output = Builder->GetOrCompile(
			"/ShaderBuilderTests/Simple", MakeCompileOptions());
		ASSERT_TRUE(Output) << FormatShaderCompilerErrors(Output.Errors);
		const FShaderBuildStats Stats =
			Builder->GetStats();
		EXPECT_EQ(Stats.Compilations, 1u);
		EXPECT_EQ(Stats.OutputEntries, 1u);
	}

	TEST_F(FShaderBuilderTests,
		SourceTreeFingerprintReusesManifestAndInvalidatesOnChange)
	{
		const FShaderCompileOptions Options = MakeCompileOptions();
		Builder = std::make_unique<FShaderBuilder>();
		FShaderSourceDependencyFingerprint ColdFingerprint;
		FShaderOperationResult Error;
		ASSERT_TRUE((Error = Builder->BuildSourceTreeFingerprint("/ShaderBuilderTests/Simple", Options, ColdFingerprint))) << std::string(Error.error());
		EXPECT_EQ(ColdFingerprint.VirtualPath,
			"/ShaderBuilderTests/Simple");
		EXPECT_FALSE(ColdFingerprint.ContentHash.IsZero());
		EXPECT_EQ(Builder->GetStats().DependencyResolutions, 1u);
		FShaderSourceDependencyFingerprint SameGenerationFingerprint;
		ASSERT_TRUE((Error = Builder->BuildSourceTreeFingerprint("/ShaderBuilderTests/Simple", Options, SameGenerationFingerprint))) << std::string(Error.error());
		EXPECT_EQ(SameGenerationFingerprint, ColdFingerprint);
		const auto SameGenerationStats = Builder->GetStats();
		EXPECT_EQ(SameGenerationStats.DependencyResolutions, 1u);
		EXPECT_EQ(SameGenerationStats.ManifestHits, 0u);
		EXPECT_EQ(SameGenerationStats.SourceTreeFingerprintHits, 1u);

		std::vector<FShaderSourceDependencyFingerprint> ColdManifest;
		ASSERT_TRUE((Error = Builder->BuildSourceDependencyManifest("/ShaderBuilderTests/Simple", Options, ColdManifest))) << std::string(Error.error());
		ASSERT_FALSE(ColdManifest.empty());
		EXPECT_EQ(Builder->GetStats().DependencyResolutions, 1u);
		EXPECT_EQ(Builder->GetStats().ManifestHits, 1u);

		Builder.reset();
		Builder = std::make_unique<FShaderBuilder>();
		FShaderSourceDependencyFingerprint WarmFingerprint;
		ASSERT_TRUE((Error = Builder->BuildSourceTreeFingerprint("/ShaderBuilderTests/Simple", Options, WarmFingerprint))) << std::string(Error.error());
		EXPECT_EQ(WarmFingerprint, ColdFingerprint);
		const auto WarmStats = Builder->GetStats();
		EXPECT_EQ(WarmStats.DependencyResolutions, 0u);
		EXPECT_EQ(WarmStats.ManifestHits, 1u);
		EXPECT_EQ(WarmStats.ContentReads, 0u);
		EXPECT_EQ(WarmStats.SourceTreeFingerprintHits, 0u);

		WriteTextFile(GetBuilderTestRoot() / "Source/Simple.slang",
			R"([shader("vertex")]
float4 VertexMain(uint vertexID : SV_VertexID) : SV_Position
{
    return float4(float(vertexID), 1.0, 2.0, 1.0);
}
)");
		FShaderSourceDependencyFingerprint BeforeReloadFingerprint;
		ASSERT_TRUE((Error = Builder->BuildSourceTreeFingerprint("/ShaderBuilderTests/Simple", Options, BeforeReloadFingerprint))) << std::string(Error.error());
		EXPECT_EQ(BeforeReloadFingerprint, WarmFingerprint);
		EXPECT_EQ(Builder->GetStats().DependencyResolutions, 0u);
		EXPECT_EQ(
			Builder->GetStats().SourceTreeFingerprintHits, 1u);
		Builder->ApplySourceChanges({});
		FShaderSourceDependencyFingerprint ChangedFingerprint;
		ASSERT_TRUE((Error = Builder->BuildSourceTreeFingerprint("/ShaderBuilderTests/Simple", Options, ChangedFingerprint))) << std::string(Error.error());
		EXPECT_NE(ChangedFingerprint.ContentHash,
			ColdFingerprint.ContentHash);
		EXPECT_EQ(Builder->GetStats().DependencyResolutions, 1u);
		std::vector<FShaderSourceDependencyFingerprint> ChangedManifest;
		ASSERT_TRUE((Error = Builder->BuildSourceDependencyManifest("/ShaderBuilderTests/Simple", Options, ChangedManifest))) << std::string(Error.error());
		EXPECT_NE(ChangedManifest, ColdManifest);
		EXPECT_EQ(Builder->GetStats().DependencyResolutions, 1u);
		EXPECT_EQ(Builder->GetStats().ManifestHits, 2u);
	}

	TEST_F(FShaderBuilderTests, AsyncCacheWaitReleasesWorkerAndCancellationIsSubscriberScoped)
	{
		ASSERT_FALSE(IsTaskSchedulerRunning());
		ASSERT_TRUE(InitializeTaskScheduler(1));
		struct FStop { ~FStop() { ShutdownTaskScheduler(); } } Stop;
		struct FGateCache final : DerivedData::ICacheBackend
		{
			mutable FThreadEvent Entered, Release;
			auto Get(const DerivedData::FCacheGetBackendRequest& Request) const -> DerivedData::FCacheGetResult override
			{
				Entered.Trigger();
				Release.WaitFor(10.0);
				return DerivedData::GetCacheBackend().Get(Request);
			}
			auto Put(const DerivedData::FCachePutBackendRequest& Request) const -> DerivedData::FCachePutResult override
			{
				return DerivedData::GetCacheBackend().Put(Request);
			}
		};
		auto Cache = std::make_shared<FGateCache>();
		struct FRelease { std::shared_ptr<FGateCache> Cache; ~FRelease() { Cache->Release.Trigger(); } } Release{Cache};
		auto Service = std::make_shared<FShaderBuildService>(std::function<void(std::string_view)>{}, DerivedData::Private::FBuildBackendOptions{.Cache = Cache});
		Builder = std::make_unique<FShaderBuilder>(Service);
		FGeneratedShaderCompileRequest Request;
		Request.VirtualPath = "/Generated/Materials/AsyncGate";
		Request.Source = "[shader(\"fragment\")] float4 FragmentMain() : SV_Target0 { return float4(1,0,0,1); }";
		Request.EntryPoints = {"FragmentMain"}; Request.Frequencies = {EShaderFrequency::Fragment};
		std::atomic_uint32_t FirstCallbacks = 0, SecondCallbacks = 0;
		auto First = Builder->CompileGenerated(Request, {}, [&](auto Output) { EXPECT_EQ(Output.Status, EShaderBuildStatus::Canceled); EXPECT_TRUE(Output.Errors.empty()); EXPECT_TRUE(Output.CompiledShaders.empty()); ++FirstCallbacks; });
		ASSERT_TRUE(Cache->Entered.WaitFor(5.0));
		auto Lease = std::make_shared<int>(42); std::weak_ptr<int> Weak = Lease;
		auto Second = Builder->CompileGenerated(Request, {}, [&, Capture = std::move(Lease)](auto Output) { EXPECT_TRUE(Output) << FormatShaderCompilerErrors(Output.Errors); ++SecondCallbacks; });
		FThreadEvent Unrelated;
		auto Marker = Tasks::Launch("UnrelatedShaderWork", [&] { Unrelated.Trigger(); });
		ASSERT_TRUE(Unrelated.WaitFor(5.0));
		EXPECT_TRUE(First.RequestCancel());
		EXPECT_EQ(First.Wait(), EShaderBuildWaitResult::Completed);
		EXPECT_EQ(FirstCallbacks, 1u);
		EXPECT_EQ(SecondCallbacks, 0u);
		Cache->Release.Trigger();
		EXPECT_EQ(Second.Wait(), EShaderBuildWaitResult::Completed);
		EXPECT_TRUE(Weak.expired());
		EXPECT_EQ(SecondCallbacks, 1u);
		EXPECT_EQ(Builder->GetStats().Compilations, 1u);
		Builder->Close();
	}

	TEST_F(FShaderBuilderTests, CancelingLastSubscriberRetiresDeliveryWhileRunningCompileFillsCache)
	{
		using namespace DerivedData;
		ASSERT_FALSE(IsTaskSchedulerRunning());
		ASSERT_TRUE(InitializeTaskScheduler(1));
		struct FStop { ~FStop() { ShutdownTaskScheduler(); } } Stop;
		struct FObservedCache final : ICacheBackend
		{
			mutable std::atomic_uint32_t Gets = 0, Puts = 0;
			auto Get(const FCacheGetBackendRequest& Request) const -> FCacheGetResult override
			{
				++Gets;
				return GetCacheBackend().Get(Request);
			}
			auto Put(const FCachePutBackendRequest& Request) const -> FCachePutResult override
			{
				++Puts;
				return GetCacheBackend().Put(Request);
			}
		};
		auto Cache = std::make_shared<FObservedCache>();
		FThreadEvent Entered, Release;
		std::atomic_uint32_t Callbacks = 0;
		struct FDrain
		{
			FThreadEvent& Release;
			std::unique_ptr<FShaderBuilder>& Builder;
			~FDrain() { Release.Trigger(); Builder.reset(); }
		} Drain{Release, Builder};
		auto Service = std::make_shared<FShaderBuildService>([&](std::string_view) {
			Entered.Trigger();
			if (!Release.WaitFor(30.0)) throw std::runtime_error("Shader compile gate was not released.");
		}, DerivedData::Private::FBuildBackendOptions{.Cache = Cache});
		Builder = std::make_unique<FShaderBuilder>(Service);
		FGeneratedShaderCompileRequest Request;
		Request.VirtualPath = "/Generated/CancelLastSubscriber";
		Request.Source = "[shader(\"fragment\")] float4 Main() : SV_Target0 { return 1.0; }";
		Request.EntryPoints = {"Main"};
		Request.Frequencies = {EShaderFrequency::Fragment};
		auto Handle = Builder->CompileGenerated(Request, {}, [&](auto Output) {
			++Callbacks;
			EXPECT_EQ(Output.Status, EShaderBuildStatus::Canceled);
			EXPECT_TRUE(Output.CompiledShaders.empty());
			EXPECT_TRUE(Output.Errors.empty());
		});
		ASSERT_TRUE(Entered.WaitFor(10.0));
		ASSERT_TRUE(Handle.RequestCancel());
		ASSERT_TRUE(Handle.IsComplete());
		EXPECT_EQ(Handle.Wait(), EShaderBuildWaitResult::Completed);
		EXPECT_EQ(Callbacks.load(), 1u);
		EXPECT_EQ(Cache->Gets.load(), 1u);
		EXPECT_EQ(Cache->Puts.load(), 0u);

		Release.Trigger();
		Builder->Close();
		EXPECT_EQ(Callbacks.load(), 1u);
		EXPECT_EQ(Cache->Gets.load(), 1u);
		EXPECT_EQ(Cache->Puts.load(), 1u);
		EXPECT_EQ(Builder->GetStats().Compilations, 1u);

		Builder = std::make_unique<FShaderBuilder>();
		const auto Warm = Builder->GetOrCompileGenerated(Request);
		ASSERT_TRUE(Warm) << FormatShaderCompilerErrors(Warm.Errors);
		EXPECT_EQ(Builder->GetStats().DdcHits, 1u);
		EXPECT_EQ(Builder->GetStats().Compilations, 0u);
	}

	TEST_F(FShaderBuilderTests, RenderingThreadRejectsInlineCompilationAndWaits)
	{
		Builder = std::make_unique<FShaderBuilder>();
		class FRenderInvocation final : public FRunnable
		{
		public:
			std::function<void()> Function;
			auto Run() -> uint32 override { Function(); return 0; }
		} Invocation;
		FShaderBuildHandle Mounted, Generated;
		uint32 Calls = 0;
		Invocation.Function = [&] {
			auto Complete = [&](auto Output) {
				EXPECT_EQ(Output.Status, EShaderBuildStatus::Error);
				EXPECT_NE(FormatShaderCompilerErrors(Output.Errors).find("rendering thread"), std::string::npos);
				++Calls;
			};
			Mounted = Builder->CompileMounted("/ShaderBuilderTests/Simple", MakeCompileOptions(), {.bInlineExecution = true}, Complete);
			Generated = Builder->CompileGenerated({}, {.bInlineExecution = true}, Complete);
			EXPECT_EQ(Mounted.Wait(), EShaderBuildWaitResult::Completed);
			EXPECT_EQ(Generated.Wait(), EShaderBuildWaitResult::Completed);
			EXPECT_EQ(Builder->GetOrCompile("/ShaderBuilderTests/Simple", MakeCompileOptions()).Status, EShaderBuildStatus::Error);
			EXPECT_EQ(Builder->GetOrCompileGenerated({}).Status, EShaderBuildStatus::Error);
		};
		std::unique_ptr<FRunnableThread> Thread(FRunnableThread::Create(&Invocation, "ShaderBackendSyncContract", 0,
			EThreadPriority::Normal, EThreadRole::RenderingThread));
		ASSERT_NE(Thread, nullptr);
		Thread->WaitForCompletion();
		EXPECT_EQ(Calls, 2u);
		EXPECT_EQ(Builder->GetStats().Compilations, 0u);
		EXPECT_EQ(Mounted.Wait(), EShaderBuildWaitResult::Completed);
		EXPECT_EQ(Generated.Wait(), EShaderBuildWaitResult::Completed);
	}

	TEST_F(FShaderBuilderTests, SharedSubscriberWaitDoesNotJoinPeerCallbacks)
	{
		ASSERT_FALSE(IsTaskSchedulerRunning()); ASSERT_TRUE(InitializeTaskScheduler(1));
		struct FStop { ~FStop() { ShutdownTaskScheduler(); } } Stop;
		struct FGate final : DerivedData::ICacheBackend
		{
			mutable FThreadEvent Entered, Release;
			auto Get(const DerivedData::FCacheGetBackendRequest&) const -> DerivedData::FCacheGetResult override { Entered.Trigger(); Release.WaitFor(10); return std::optional<DerivedData::FCacheRecord>{}; }
			auto Put(const DerivedData::FCachePutBackendRequest& Request) const -> DerivedData::FCachePutResult override { return Request.Record; }
		};
		auto Gate = std::make_shared<FGate>(); FThreadEvent FirstDone, PeerEntered, PeerRelease;
		struct FRelease { std::shared_ptr<FGate> Gate; FThreadEvent& Peer; ~FRelease() { Gate->Release.Trigger(); Peer.Trigger(); } } Release{Gate, PeerRelease};
		auto Service = std::make_shared<FShaderBuildService>(std::function<void(std::string_view)>{}, DerivedData::Private::FBuildBackendOptions{.Cache = Gate});
		Builder = std::make_unique<FShaderBuilder>(Service);
		FGeneratedShaderCompileRequest Request;
		Request.VirtualPath = "/Generated/Materials/PeerCompletion";
		Request.Source = "[shader(\"fragment\")] float4 FragmentMain() : SV_Target0 { return float4(1,0,0,1); }";
		Request.EntryPoints = {"FragmentMain"}; Request.Frequencies = {EShaderFrequency::Fragment};
		auto First = Builder->CompileGenerated(Request, {}, [&](auto Output) { EXPECT_TRUE(Output); FirstDone.Trigger(); });
		ASSERT_TRUE(Gate->Entered.WaitFor(5));
		auto Second = Builder->CompileGenerated(Request, {.bInlineExecution = true}, [&](auto Output) {
			EXPECT_TRUE(Output); EXPECT_EQ(First.Wait(), EShaderBuildWaitResult::Completed);
			PeerEntered.Trigger(); EXPECT_TRUE(PeerRelease.WaitFor(10));
		});
		Gate->Release.Trigger();
		EXPECT_EQ(First.Wait(), EShaderBuildWaitResult::Completed);
		ASSERT_TRUE(PeerEntered.WaitFor(5)); EXPECT_TRUE(First.IsComplete()); EXPECT_FALSE(Second.IsComplete());
		PeerRelease.Trigger(); EXPECT_EQ(Second.Wait(), EShaderBuildWaitResult::Completed); Builder->Close();
	}

	TEST_F(FShaderBuilderTests, FanoutCancellationRetiresSubscriberBeforeDelivery)
	{
		ASSERT_FALSE(IsTaskSchedulerRunning());
		struct FGate final : DerivedData::ICacheBackend
		{
			mutable FThreadEvent Entered, Release;
			auto Get(const DerivedData::FCacheGetBackendRequest&) const -> DerivedData::FCacheGetResult override { Entered.Trigger(); Release.WaitFor(10); return std::optional<DerivedData::FCacheRecord>{}; }
			auto Put(const DerivedData::FCachePutBackendRequest& Request) const -> DerivedData::FCachePutResult override { return Request.Record; }
		};
		auto Gate = std::make_shared<FGate>();
		struct FRelease { std::shared_ptr<FGate> Gate; ~FRelease() { Gate->Release.Trigger(); } } Release{Gate};
		auto Service = std::make_shared<FShaderBuildService>(std::function<void(std::string_view)>{}, DerivedData::Private::FBuildBackendOptions{.Cache = Gate});
		Builder = std::make_unique<FShaderBuilder>(Service);
		FGeneratedShaderCompileRequest Request;
		Request.VirtualPath = "/Generated/Materials/CancelMetalFanout";
		Request.Source = "[shader(\"fragment\")] float4 FragmentMain() : SV_Target0 { return float4(1,0,0,1); }";
#if defined(__APPLE__)
		Request.Target = MetalShaderTarget;
#endif
		Request.EntryPoints = {"FragmentMain"}; Request.Frequencies = {EShaderFrequency::Fragment};
		const auto FirstTarget = Request.Target;
		FShaderBuildHandle Canceled;
		std::atomic_uint32_t SourceCallbacks = 0, CanceledCallbacks = 0;
		auto OnSource = [&](auto Output) {
			EXPECT_TRUE(Output) << FormatShaderCompilerErrors(Output.Errors);
			Canceled.RequestCancel();
			EXPECT_EQ(Canceled.Wait(), EShaderBuildWaitResult::Completed);
			EXPECT_TRUE(Canceled.IsComplete());
			++SourceCallbacks;
		};
		auto FirstSubmission = std::async(std::launch::async, [&] { return Builder->CompileGenerated(Request, {.bInlineExecution = true}, OnSource); });
		ASSERT_TRUE(Gate->Entered.WaitFor(5));
		FShaderBuildRequestOptions SubscriberOptions{.bInlineExecution = true};
#if defined(__APPLE__)
		Request.Target = MetalLibraryShaderTarget;
		SubscriberOptions.NativeProducerIdentity = "fanout-test";
		SubscriberOptions.bNativeCacheOnly = true;
#endif
		Canceled = Builder->CompileGenerated(Request, SubscriberOptions, [&](auto Output) {
			EXPECT_EQ(Output.Status, EShaderBuildStatus::Canceled); ++CanceledCallbacks;
		});
		Request.Target = FirstTarget;
		auto Last = Builder->CompileGenerated(Request, {.bInlineExecution = true}, OnSource);
		Gate->Release.Trigger();
		auto First = FirstSubmission.get();
		EXPECT_EQ(First.Wait(), EShaderBuildWaitResult::Completed);
		EXPECT_EQ(Last.Wait(), EShaderBuildWaitResult::Completed);
		Builder->Close();
		EXPECT_EQ(SourceCallbacks, 2u); EXPECT_EQ(CanceledCallbacks, 1u);
	}

	TEST_F(FShaderBuilderTests, InlineReentryAndDispatchFailureCompleteThroughOutputs)
	{
		Builder = std::make_unique<FShaderBuilder>();
		FGeneratedShaderCompileRequest Request;
		Request.VirtualPath = "/Generated/Materials/InlineInvalid";
		uint32 Callbacks = 0;
		auto Deferred = Builder->CompileGenerated(Request, {}, [&](auto Output) { EXPECT_FALSE(Output); ++Callbacks; });
		EXPECT_EQ(Deferred.Wait(), EShaderBuildWaitResult::Completed);
		EXPECT_EQ(Callbacks, 1u);
		bool Returned = false;
		auto Inline = Builder->CompileGenerated(Request, {.bInlineExecution = true}, [&](auto Output) {
			EXPECT_FALSE(Returned); EXPECT_FALSE(Output); ++Callbacks;
			auto Nested = Builder->CompileGenerated(Request, {.bInlineExecution = true}, [&](auto) { ++Callbacks; });
			EXPECT_EQ(Nested.Wait(), EShaderBuildWaitResult::Completed);
			EXPECT_EQ(Deferred.Wait(), EShaderBuildWaitResult::Completed);
		});
		Returned = true;
		EXPECT_EQ(Inline.Wait(), EShaderBuildWaitResult::Completed);
		EXPECT_EQ(Callbacks, 3u);
		auto Canceled = Builder->CompileGenerated(Request, {.IsCancelled = [] { return true; }, .bInlineExecution = true}, [&](auto Output) { EXPECT_EQ(Output.Status, EShaderBuildStatus::Canceled); ++Callbacks; });
		Canceled.RequestCancel();
		EXPECT_EQ(Canceled.Wait(), EShaderBuildWaitResult::Completed);
		EXPECT_EQ(Callbacks, 4u);
		Builder->Close();
		auto Closed = Builder->CompileGenerated(Request, {}, [&](auto Output) { EXPECT_EQ(Output.Status, EShaderBuildStatus::Canceled); ++Callbacks; });
		EXPECT_EQ(Closed.Wait(), EShaderBuildWaitResult::Completed);
		EXPECT_EQ(Callbacks, 5u);
		auto Retired = Builder->CompileGenerated(Request, {}, [&](auto Output) { EXPECT_EQ(Output.Status, EShaderBuildStatus::Canceled); ++Callbacks; });
		Builder.reset();
		EXPECT_EQ(Retired.Wait(), EShaderBuildWaitResult::Completed);
		EXPECT_EQ(Callbacks, 6u);
	}

	TEST_F(FShaderBuilderTests, QueuedCancellationAndShutdownRetireExactlyOnce)
	{
		ASSERT_FALSE(IsTaskSchedulerRunning()); ASSERT_TRUE(InitializeTaskScheduler(1));
		struct FStop { ~FStop() { ShutdownTaskScheduler(); } } Stop;
		FThreadEvent Entered, Release;
		auto Blocker = Tasks::Launch("HoldShaderPreparation", [&] { Entered.Trigger(); Release.WaitFor(10); });
		struct FRelease { FThreadEvent& Event; ~FRelease() { Event.Trigger(); } } Cleanup{Release};
		ASSERT_TRUE(Entered.WaitFor(5)); Builder = std::make_unique<FShaderBuilder>();
		FGeneratedShaderCompileRequest Request; Request.VirtualPath = "/Generated/Materials/QueuedCancellation";
		Request.Source = "[shader(\"fragment\")] float4 FragmentMain() : SV_Target0 { return float4(1,0,0,1); }";
		Request.EntryPoints = {"FragmentMain"}; Request.Frequencies = {EShaderFrequency::Fragment};
		std::atomic_uint32_t Calls = 0;
		auto Handle = Builder->CompileGenerated(Request, {}, [&](auto Output) { EXPECT_EQ(Output.Status, EShaderBuildStatus::Canceled); EXPECT_TRUE(Output.Errors.empty()); EXPECT_TRUE(Output.CompiledShaders.empty()); ++Calls; });
		EXPECT_TRUE(Handle.RequestCancel()); EXPECT_FALSE(Handle.RequestCancel()); EXPECT_EQ(Calls, 1u);
		auto Closing = std::async(std::launch::async, [&] { Builder->Close(); });
		Release.Trigger(); Closing.get(); EXPECT_EQ(Handle.Wait(), EShaderBuildWaitResult::Completed);
		EXPECT_EQ(Calls, 1u); EXPECT_EQ(Builder->GetStats().Compilations, 0u);
		EXPECT_TRUE(Blocker.Wait());
	}

	TEST_F(FShaderBuilderTests, GeneratedClosureUsesCallerEnvironmentWithoutMaterialConventions)
	{
		WriteTextFile(GetBuilderTestRoot() / "Source/Simple.slang", "float4 Offset() { return float4(1,0,0,1); }");
		WriteTextFile(GetBuilderTestRoot() / "Source/Environment.slang", "#if USE_OFFSET\nimport Simple;\n#endif\n");
		Builder = std::make_unique<FShaderBuilder>();
		auto Options = MakeCompileOptions(); Options.EntryPoints = {"Main"}; Options.Macros = {{"USE_OFFSET", "1"}};
		FShaderSourceDependencyFingerprint Tree;
		ASSERT_TRUE(Builder->BuildSourceTreeFingerprint("/ShaderBuilderTests/Environment", Options, Tree));
		FGeneratedShaderCompileRequest Request; Request.VirtualPath = "/Generated/Procedural/Closure";
		Request.Source = "import Simple; [shader(\"vertex\")] float4 Main(uint id : SV_VertexID) : SV_Position { return Offset(); }";
		Request.EntryPoints = {"Main"}; Request.Frequencies = {EShaderFrequency::Vertex}; Request.AllowedImportVirtualPrefixes = {"/ShaderBuilderTests/"};
		Request.ExpectedSourceTree = FShaderSourceTreeDescription{Tree.VirtualPath, Tree.ContentHash, {"Main"}, {EShaderFrequency::Vertex}, Options.Macros, true};
		const auto Output = Builder->GetOrCompileGenerated(Request);
		ASSERT_TRUE(Output) << FormatShaderCompilerErrors(Output.Errors); ASSERT_EQ(Output.CompiledShaders.size(), 1u);
		EXPECT_EQ(Output.CompiledShaders.front().SourceEntryPoint, "Main");
		Request.ExpectedSourceTree->EntryPoints.clear();
		EXPECT_EQ(Builder->GetOrCompileGenerated(Request).Status, EShaderBuildStatus::Error);
	}

	TEST_F(FShaderBuilderTests, ExpectedFingerprintRejectsMutationWithUnchangedFileFacts)
	{
		const auto File = GetBuilderTestRoot() / "Source/Simple.slang";
		const std::string Source = "[shader(\"vertex\")] float4 VertexMain(uint id : SV_VertexID) : SV_Position { return float4(1,0,0,1); }";
		WriteTextFile(File, Source); Builder = std::make_unique<FShaderBuilder>();
		FShaderSourceDependencyFingerprint Before; ASSERT_TRUE(Builder->BuildSourceTreeFingerprint("/ShaderBuilderTests/Simple", MakeCompileOptions(), Before));
		const auto Time = std::filesystem::last_write_time(File); auto Changed = Source; Changed.replace(Changed.find("float4(1,"), 9, "float4(2,"); WriteTextFile(File, Changed); std::filesystem::last_write_time(File, Time);
		FGeneratedShaderCompileRequest Request; Request.VirtualPath = "/Generated/Materials/FingerprintConflict";
		Request.Source = "import Simple; [shader(\"vertex\")] float4 Main(uint id : SV_VertexID) : SV_Position { return float4(1,0,0,1); }";
		Request.EntryPoints = {"Main"}; Request.Frequencies = {EShaderFrequency::Vertex}; Request.AllowedImportVirtualPrefixes = {"/ShaderBuilderTests/"}; Request.ExpectedSourceTree = FShaderSourceTreeDescription{Before.VirtualPath, Before.ContentHash, {"Main"}, {EShaderFrequency::Vertex}};
		const auto Rejected = Builder->GetOrCompileGenerated(Request); EXPECT_FALSE(Rejected); EXPECT_EQ(Rejected.Status, EShaderBuildStatus::Error);
		Builder->ApplySourceChanges({.Paths = {"/ShaderBuilderTests/Simple"}, .bComplete = true, .bContentOnly = true});
		FShaderSourceDependencyFingerprint After;
		ASSERT_TRUE(Builder->BuildSourceTreeFingerprint("/ShaderBuilderTests/Simple", MakeCompileOptions(), After));
		EXPECT_NE(Before.ContentHash, After.ContentHash);
	}

	TEST_F(FShaderBuilderTests, MaterialStageReusesVerifiedSourceTreeUntilInvalidated)
	{
		constexpr std::string_view Environment = "/ShaderBuilderTests/Environment";
		const auto Imported = GetBuilderTestRoot() / "Source/Simple.slang";
		WriteTextFile(Imported, "float4 Offset() { return float4(1,0,0,1); }");
		WriteTextFile(GetBuilderTestRoot() / "Source/Environment.slang", "#if USE_OFFSET\nimport Simple;\n#endif\n");
		Builder = std::make_unique<FShaderBuilder>();
		auto Options = MakeCompileOptions();
		Options.EntryPoints = {"Main"};
		Options.Macros = {{"USE_OFFSET", "1"}, {"SECOND_MACRO", "1"}};
		FShaderSourceDependencyFingerprint Before;
		ASSERT_TRUE(Builder->BuildSourceTreeFingerprint(Environment, Options, Before));

		FGeneratedShaderCompileRequest Request;
		Request.VirtualPath = "/Generated/MaterialStages/VerifiedSourceTree";
		Request.Source = "import Simple; [shader(\"vertex\")] float4 Main(uint id : SV_VertexID) : SV_Position { return Offset(); }";
		Request.EntryPoints = {"Main"};
		Request.Frequencies = {EShaderFrequency::Vertex};
		Request.AllowedImportVirtualPrefixes = {"/ShaderBuilderTests/"};
		Request.bForceRecompile = true;
		Request.ExpectedSourceTree = FShaderSourceTreeDescription{Before.VirtualPath, Before.ContentHash,
			Options.EntryPoints, Options.Frequencies, Options.Macros, true};
		const auto First = Builder->GetOrCompileGenerated(Request);
		ASSERT_TRUE(First) << FormatShaderCompilerErrors(First.Errors);
		ASSERT_EQ(First.CompiledShaders.size(), 1u);
		const auto BeforeReuse = Builder->GetStats();

		const auto Timestamp = std::filesystem::last_write_time(Imported);
		WriteTextFile(Imported, "float4 Offset() { return float4(2,0,0,1); }");
		std::filesystem::last_write_time(Imported, Timestamp);
		const auto Reused = Builder->GetOrCompileGenerated(Request);
		ASSERT_TRUE(Reused) << FormatShaderCompilerErrors(Reused.Errors);
		ASSERT_EQ(Reused.CompiledShaders.size(), 1u);
		EXPECT_EQ(Reused.CompiledShaders.front().CodeHash, First.CompiledShaders.front().CodeHash);
		EXPECT_EQ(Builder->GetStats().ManifestHits, BeforeReuse.ManifestHits);
		EXPECT_EQ(Builder->GetStats().Compilations, BeforeReuse.Compilations + 1);

		Builder->ApplySourceChanges({.Paths = {"/ShaderBuilderTests/Simple"}, .bComplete = true, .bContentOnly = true});
		const auto Stale = Builder->GetOrCompileGenerated(Request);
		EXPECT_EQ(Stale.Status, EShaderBuildStatus::Error);
		FShaderSourceDependencyFingerprint After;
		ASSERT_TRUE(Builder->BuildSourceTreeFingerprint(Environment, Options, After));
		EXPECT_NE(After.ContentHash, Before.ContentHash);
		Request.ExpectedSourceTree->ContentHash = After.ContentHash;
		const auto Recompiled = Builder->GetOrCompileGenerated(Request);
		ASSERT_TRUE(Recompiled) << FormatShaderCompilerErrors(Recompiled.Errors);
		ASSERT_EQ(Recompiled.CompiledShaders.size(), 1u);
		EXPECT_NE(Recompiled.CompiledShaders.front().CodeHash, First.CompiledShaders.front().CodeHash);
	}

	TEST_F(FShaderBuilderTests, ReloadRefreshesOnlyProvenUnchangedDependencyLists)
	{
		constexpr std::string_view Root = "/ShaderBuilderTests/Environment";
		const auto Source = GetBuilderTestRoot() / "Source";
		WriteTextFile(Source / "Simple.slang", "public float Value() {\n    return 1.0;\n}\n");
		WriteTextFile(Source / "Added.slang", "public float AddedValue() { return 3.0; }\n");
		WriteTextFile(Source / "MacroAdded.slang", "public float MacroValue() { return 4.0; }\n");
		const std::string Environment = "import Simple;\n#define ENABLE_EXTRA 0\n#if ENABLE_EXTRA\nimport MacroAdded;\n#endif\n";
		WriteTextFile(Source / "Environment.slang", Environment);
		Builder = std::make_unique<FShaderBuilder>();
		const auto Options = MakeCompileOptions();
		auto Tree = Builder->BuildSourceTree(Root, Options);
		ASSERT_TRUE(Tree);
		const auto InitialTree = *Tree;
		EXPECT_EQ(Builder->BuildSourceTree(Root, Options), Tree);

		const auto Reload = [&](std::string Changed, bool Complete, uint64 ExpectedParses) {
			const auto Before = Builder->GetStats();
			const auto Previous = (*Tree)->Fingerprint.ContentHash;
			Builder->ApplySourceChanges({.Paths = {std::move(Changed)}, .bComplete = Complete, .bContentOnly = true});
			Tree = Builder->BuildSourceTree(Root, Options);
			ASSERT_TRUE(Tree);
			EXPECT_NE((*Tree)->Fingerprint.ContentHash, Previous);
			EXPECT_EQ(Builder->GetStats().DependencyResolutions - Before.DependencyResolutions, ExpectedParses);
		};
		const auto HasFile = [&](std::string_view File) {
			return std::ranges::contains((*Tree)->DependencyPaths, File);
		};
		const auto Compile = [&] {
			FGeneratedShaderCompileRequest Request;
			Request.VirtualPath = "/Generated/MaterialStages/ReloadClosure";
			Request.Source = "import Simple; [shader(\"vertex\")] float4 VertexMain(uint id : SV_VertexID) : SV_Position { return float4(Value(),0,0,1); }";
			Request.EntryPoints = Options.EntryPoints;
			Request.Frequencies = Options.Frequencies;
			Request.AllowedImportVirtualPrefixes = {"/ShaderBuilderTests/"};
			const auto& Fingerprint = (*Tree)->Fingerprint;
			Request.ExpectedSourceTree = FShaderSourceTreeDescription{Fingerprint.VirtualPath, Fingerprint.ContentHash,
				Options.EntryPoints, Options.Frequencies, Options.Macros, true};
			return Builder->GetOrCompileGenerated(Request);
		};
		const auto Initial = Compile();
		ASSERT_TRUE(Initial);
		WriteTextFile(Source / "Simple.slang", "public float Value() {\n    return 2.0;\n}\n");
		ASSERT_NO_FATAL_FAILURE(Reload("/ShaderBuilderTests/Simple", true, 0));
		EXPECT_FALSE(HasFile("/ShaderBuilderTests/Added"));
		const auto Literal = Compile();
		ASSERT_TRUE(Literal);
		EXPECT_NE(Literal.CompiledShaders.front().CodeHash, Initial.CompiledShaders.front().CodeHash);

		WriteTextFile(Source / "Simple.slang", "import Added;\npublic float Value() { return AddedValue(); }\n");
		ASSERT_NO_FATAL_FAILURE(Reload("/ShaderBuilderTests/Simple", true, 1));
		EXPECT_TRUE(HasFile("/ShaderBuilderTests/Added"));
		EXPECT_FALSE(std::ranges::contains(InitialTree->DependencyPaths, "/ShaderBuilderTests/Added"));
		const auto Imported = Compile();
		ASSERT_TRUE(Imported);
		EXPECT_NE(Imported.CompiledShaders.front().CodeHash, Literal.CompiledShaders.front().CodeHash);

		auto Enabled = Environment;
		Enabled.replace(Enabled.find("EXTRA 0"), 7, "EXTRA 1");
		WriteTextFile(Source / "Environment.slang", Enabled);
		ASSERT_NO_FATAL_FAILURE(Reload("/ShaderBuilderTests/Environment", true, 1));
		EXPECT_TRUE(HasFile("/ShaderBuilderTests/MacroAdded"));
		EXPECT_TRUE(Compile());

		WriteTextFile(Source / "Environment.slang", Environment);
		ASSERT_NO_FATAL_FAILURE(Reload("/ShaderBuilderTests/Environment", false, 1));
		EXPECT_FALSE(HasFile("/ShaderBuilderTests/MacroAdded"));
	}

	TEST_F(FShaderBuilderTests, MissingSourceChangeBatchForcesFullResolution)
	{
		constexpr std::string_view Root = "/ShaderBuilderTests/Environment";
		const auto Source = GetBuilderTestRoot() / "Source";
		const auto Imported = Source / "Simple.slang";
		WriteTextFile(Imported, "public float Value() {\n    return 1.0;\n}\n");
		WriteTextFile(Source / "Environment.slang", "import Simple;\n");
		WriteTextFile(Source / "Unrelated.slang", "public float Other() { return 3.0; }\n");
		Builder = std::make_unique<FShaderBuilder>();
		const auto Options = MakeCompileOptions();
		FShaderSourceDependencyFingerprint Before;
		ASSERT_TRUE(Builder->BuildSourceTreeFingerprint(Root, Options, Before));
		const auto WarmStats = Builder->GetStats();

		WriteTextFile(Source / "Unrelated.slang", "public float Other() { return 4.0; }\n");
		Builder->ApplySourceChanges({.Paths = {"/ShaderBuilderTests/Unrelated"}, .bComplete = true, .bContentOnly = true});
		FShaderSourceDependencyFingerprint After;
		ASSERT_TRUE(Builder->BuildSourceTreeFingerprint(Root, Options, After));
		EXPECT_EQ(After, Before);
		EXPECT_EQ(Builder->GetStats().SourceTreeFingerprintHits, WarmStats.SourceTreeFingerprintHits + 1);
		EXPECT_EQ(Builder->GetStats().DependencyResolutions, WarmStats.DependencyResolutions);

		const auto Timestamp = std::filesystem::last_write_time(Imported);
		WriteTextFile(Imported, "public float Value() {\n    return 2.0;\n}\n");
		std::filesystem::last_write_time(Imported, Timestamp);
		Builder->ApplySourceChanges({});
		ASSERT_TRUE(Builder->BuildSourceTreeFingerprint(Root, Options, After));
		EXPECT_NE(After.ContentHash, Before.ContentHash);
		EXPECT_EQ(Builder->GetStats().DependencyResolutions, WarmStats.DependencyResolutions + 1);
		FShaderSourceDependencyFingerprint Reused;
		ASSERT_TRUE(Builder->BuildSourceTreeFingerprint(Root, Options, Reused));
		EXPECT_EQ(Reused, After);
		EXPECT_EQ(Builder->GetStats().SourceTreeFingerprintHits, WarmStats.SourceTreeFingerprintHits + 2);
		EXPECT_EQ(Builder->GetStats().DependencyResolutions, WarmStats.DependencyResolutions + 1);
	}

	TEST_F(FShaderBuilderTests,
		GeneratedSourceCompilesFromMemoryUsesCacheAndEnforcesImports)
	{
		WriteTextFile(GetBuilderTestRoot() / "Source/Imported.slang",
			"module Imported; public float GeneratedValue() { return 0.25; }\n");
		Builder = std::make_unique<FShaderBuilder>();
		FGeneratedShaderCompileRequest Request;
		Request.VirtualPath =
			"/Generated/Materials/00112233445566778899aabbccddeeff";
		Request.Source = R"(module GeneratedMaterialTest;
import Imported;
[shader("fragment")]
float4 FragmentMain() : SV_Target0
{
    return float4(GeneratedValue(), 0.5, 0.75, 1.0);
}
)";
		Request.EntryPoints = {"FragmentMain"};
		Request.Frequencies = {EShaderFrequency::Fragment};
		Request.AllowedImportVirtualPrefixes = {
			"/ShaderBuilderTests/"};
		const FShaderCompilerOutput First =
			Builder->GetOrCompileGenerated(Request);
		ASSERT_TRUE(First) << FormatShaderCompilerErrors(First.Errors);
		ASSERT_EQ(First.CompiledShaders.size(), 1u);
		const auto ColdStats = Builder->GetStats();
		EXPECT_EQ(ColdStats.Compilations, 1u);
		const FShaderCompilerOutput Warm =
			Builder->GetOrCompileGenerated(Request);
		ASSERT_TRUE(Warm) << FormatShaderCompilerErrors(Warm.Errors);
		const auto WarmStats = Builder->GetStats();
		EXPECT_EQ(WarmStats.Compilations, ColdStats.Compilations);
		EXPECT_EQ(WarmStats.MemoryHits, ColdStats.MemoryHits + 1u);

		Builder.reset();
		Builder = std::make_unique<FShaderBuilder>();
		const FShaderCompilerOutput RestartWarm =
			Builder->GetOrCompileGenerated(Request);
		ASSERT_TRUE(RestartWarm) << FormatShaderCompilerErrors(RestartWarm.Errors);
		const auto RestartWarmStats = Builder->GetStats();
		EXPECT_EQ(RestartWarmStats.DependencyResolutions, 0u);
		EXPECT_EQ(RestartWarmStats.ManifestHits, 1u);
		EXPECT_EQ(RestartWarmStats.DdcHits, 1u);
		EXPECT_EQ(RestartWarmStats.Compilations, 0u);
		EXPECT_EQ(RestartWarmStats.ContentReads, 0u);

		Request.AllowedImportVirtualPrefixes.clear();
		const FShaderCompilerOutput Rejected =
			Builder->GetOrCompileGenerated(Request);
		EXPECT_FALSE(Rejected);
		EXPECT_EQ(Rejected.Status, EShaderBuildStatus::Error);
	}

	TEST_F(FShaderBuilderTests,
		GeneratedManifestInvalidatesWhenImportedModuleChanges)
	{
		const std::filesystem::path ImportedPath =
			GetBuilderTestRoot() / "Source/Imported.slang";
		WriteTextFile(ImportedPath,
			"module Imported; public float GeneratedValue() { return 0.25; }\n");
		FGeneratedShaderCompileRequest Request;
		Request.VirtualPath =
			"/Generated/Materials/ffeeddccbbaa99887766554433221100";
		Request.Source = R"(module GeneratedMaterialInvalidationTest;
import Imported;
[shader("fragment")]
float4 FragmentMain() : SV_Target0
{
    return float4(GeneratedValue(), 0.5, 0.75, 1.0);
}
)";
		Request.EntryPoints = {"FragmentMain"};
		Request.Frequencies = {EShaderFrequency::Fragment};
		Request.AllowedImportVirtualPrefixes = {
			"/ShaderBuilderTests/"};

		Builder = std::make_unique<FShaderBuilder>();
		const FShaderCompilerOutput First =
			Builder->GetOrCompileGenerated(Request);
		ASSERT_TRUE(First) << FormatShaderCompilerErrors(First.Errors);
		ASSERT_EQ(First.CompiledShaders.size(), 1u);
		const FXxHash128 FirstHash = First.CompiledShaders.front().CodeHash;
		Builder.reset();

		WriteTextFile(ImportedPath,
			"module Imported; public float GeneratedValue() { return 0.875; }\n");
		std::filesystem::last_write_time(
			ImportedPath,
			std::filesystem::last_write_time(ImportedPath)
				+ std::chrono::seconds(2));
		Builder = std::make_unique<FShaderBuilder>();
		const FShaderCompilerOutput Changed =
			Builder->GetOrCompileGenerated(Request);
		ASSERT_TRUE(Changed) << FormatShaderCompilerErrors(Changed.Errors);
		ASSERT_EQ(Changed.CompiledShaders.size(), 1u);
		EXPECT_NE(Changed.CompiledShaders.front().CodeHash, FirstHash);
		const auto Stats = Builder->GetStats();
		EXPECT_EQ(Stats.DependencyResolutions, 1u);
		EXPECT_EQ(Stats.ManifestHits, 0u);
		EXPECT_EQ(Stats.DdcHits, 0u);
		EXPECT_EQ(Stats.Compilations, 1u);
	}

	TEST_F(FShaderBuilderTests,
		GeneratedShaderWithoutImportsReusesEmptyManifestAfterRestart)
	{
		FGeneratedShaderCompileRequest Request;
		Request.VirtualPath =
			"/Generated/Materials/1234567890abcdef1234567890abcdef";
		Request.Source = R"(module GeneratedMaterialWithoutImports;
[shader("fragment")]
float4 FragmentMain() : SV_Target0
{
    return float4(0.25, 0.5, 0.75, 1.0);
}
)";
		Request.EntryPoints = {"FragmentMain"};
		Request.Frequencies = {EShaderFrequency::Fragment};

		Builder = std::make_unique<FShaderBuilder>();
		const FShaderCompilerOutput First =
			Builder->GetOrCompileGenerated(Request);
		ASSERT_TRUE(First) << FormatShaderCompilerErrors(First.Errors);
		Builder.reset();

		Builder = std::make_unique<FShaderBuilder>();
		const FShaderCompilerOutput Warm =
			Builder->GetOrCompileGenerated(Request);
		ASSERT_TRUE(Warm) << FormatShaderCompilerErrors(Warm.Errors);
		const auto Stats = Builder->GetStats();
		EXPECT_EQ(Stats.DependencyResolutions, 0u);
		EXPECT_EQ(Stats.ManifestHits, 1u);
		EXPECT_EQ(Stats.DdcHits, 1u);
		EXPECT_EQ(Stats.Compilations, 0u);
	}

	// The gate is inside CompileSource, after acquiring its global session.
	// Deadlines only prevent a regression from hanging the test process; no
	// throughput/timing threshold is used as a performance acceptance gate.
	TEST_F(FShaderBuilderTests, WarmGeneratedCachesBypassBlockedCompiler)
	{
		for (const bool Restart : {false, true})
		{
			Builder.reset();
			FGeneratedShaderCompileRequest Warm;
			Warm.VirtualPath = "/Generated/Materials/Warm";
			Warm.Source = "[shader(\"fragment\")] float4 FragmentMain() : SV_Target0 { return 1.0; }";
			Warm.EntryPoints = {"FragmentMain"};
			Warm.Frequencies = {EShaderFrequency::Fragment};
			auto Cold = Warm;
			Cold.VirtualPath = "/Generated/Materials/Blocked";
			Cold.bForceRecompile = true;
			std::promise<void> Entered, Release;
			auto EnteredFuture = Entered.get_future();
			auto ReleaseFuture = Release.get_future().share();
			auto Hook = [&](std::string_view Path) {
				if (Path != Cold.VirtualPath) return;
				Entered.set_value();
				if (ReleaseFuture.wait_for(std::chrono::seconds(30)) != std::future_status::ready)
					throw std::runtime_error("Compile gate was not released");
			};
			Builder = std::make_unique<FShaderBuilder>(Hook);
			ASSERT_TRUE(Builder->GetOrCompileGenerated(Warm));
			if (Restart)
			{
				Builder.reset();
				Builder = std::make_unique<FShaderBuilder>(Hook);
			}
			const auto Before = Builder->GetStats();
			auto Slow = std::async(std::launch::async, [&] { return Builder->GetOrCompileGenerated(Cold); });
			const auto EnteredStatus = EnteredFuture.wait_for(std::chrono::seconds(10));
			auto Hit = std::async(std::launch::async, [&] { return Builder->GetOrCompileGenerated(Warm); });
			const auto HitStatus = Hit.wait_for(std::chrono::seconds(10));
			Release.set_value();
			EXPECT_EQ(EnteredStatus, std::future_status::ready);
			EXPECT_EQ(HitStatus, std::future_status::ready);
			EXPECT_TRUE(Hit.get());
			EXPECT_TRUE(Slow.get());
			const auto After = Builder->GetStats();
			EXPECT_EQ(Restart ? After.DdcHits - Before.DdcHits : After.MemoryHits - Before.MemoryHits, 1u);
			Builder.reset();
		}
	}

	TEST_F(FShaderBuilderTests, DifferentGeneratedRequestsUseIndependentSlangSessions)
	{
		FGeneratedShaderCompileRequest Request;
		Request.VirtualPath = "/Generated/Materials/BlockedCold";
		Request.Source = "[shader(\"fragment\")] float4 FragmentMain() : SV_Target0 { return 1.0; }";
		Request.EntryPoints = {"FragmentMain"};
		Request.Frequencies = {EShaderFrequency::Fragment};
		std::promise<void> Entered, Release;
		auto EnteredFuture = Entered.get_future();
		auto ReleaseFuture = Release.get_future().share();
		Builder = std::make_unique<FShaderBuilder>([&](std::string_view Path) {
			if (Path != Request.VirtualPath) return;
			Entered.set_value();
			if (ReleaseFuture.wait_for(std::chrono::seconds(30)) != std::future_status::ready)
				throw std::runtime_error("Compile gate was not released");
		});
		auto First = std::async(std::launch::async, [&] { return Builder->GetOrCompileGenerated(Request); });
		const auto EnteredStatus = EnteredFuture.wait_for(std::chrono::seconds(10));
		auto SecondRequest = Request;
		SecondRequest.VirtualPath = "/Generated/Materials/IndependentCold";
		SecondRequest.Source += "\n// distinct dependency identity";
		auto Second = std::async(std::launch::async, [&] { return Builder->GetOrCompileGenerated(SecondRequest); });
		const auto SecondStatus = Second.wait_for(std::chrono::seconds(10));
		Release.set_value();
		EXPECT_EQ(EnteredStatus, std::future_status::ready);
		EXPECT_EQ(SecondStatus, std::future_status::ready);
		EXPECT_TRUE(First.get());
		EXPECT_TRUE(Second.get());
		EXPECT_EQ(Builder->GetStats().Compilations, 2u);
	}

	TEST_F(FShaderBuilderTests, ConcurrentGeneratedRequestsCompileOnceAndExceptionsAllowRetry)
	{
		FGeneratedShaderCompileRequest Request;
		Request.VirtualPath = "/Generated/Materials/SingleFlight";
		Request.Source = "[shader(\"fragment\")] float4 FragmentMain() : SV_Target0 { return 1.0; }";
		Request.EntryPoints = {"FragmentMain"};
		Request.Frequencies = {EShaderFrequency::Fragment};
		std::atomic_bool Throw = true;
		Builder = std::make_unique<FShaderBuilder>([&](std::string_view) {
			if (Throw.load()) throw std::runtime_error("Injected compiler failure");
		});
		std::latch Start(1);
		std::vector<std::future<FShaderCompilerOutput>> Requests;
		for (int Index = 0; Index < 8; ++Index)
			Requests.push_back(std::async(std::launch::async, [&] {
				Start.wait();
				return Builder->GetOrCompileGenerated(Request);
			}));
		Start.count_down();
		for (auto& Future : Requests)
		{
			const auto Failed = Future.get();
			EXPECT_FALSE(Failed);
			EXPECT_EQ(Failed.Status, EShaderBuildStatus::Error);
			EXPECT_FALSE(Failed.Errors.empty());
			EXPECT_TRUE(Failed.CompiledShaders.empty());
		}
		Throw = false;
		const auto Before = Builder->GetStats();
		Requests.clear();
		for (int Index = 0; Index < 8; ++Index)
			Requests.push_back(std::async(std::launch::async, [&] { return Builder->GetOrCompileGenerated(Request); }));
		for (auto& Future : Requests) EXPECT_TRUE(Future.get());
		EXPECT_EQ(Builder->GetStats().Compilations - Before.Compilations, 1u);
	}

	TEST_F(FShaderBuilderTests, ConcurrentCapturedRequestsKeepContentAndImportPolicySeparate)
	{
		auto Artifacts = [](std::string_view Text) {
			const auto View = std::as_bytes(std::span(Text.data(), Text.size()));
			return std::make_shared<FShaderSourceArtifacts>(
				std::map<std::string, FByteBuffer>{{"/Captured/Included.slang", FByteBuffer(View.begin(), View.end())}},
				std::vector<std::string>{"/Captured/"});
		};
		FGeneratedShaderCompileRequest Request;
		Request.VirtualPath = "/Generated/Materials/CapturedConcurrent";
		Request.Source = "import Included; [shader(\"fragment\")] float4 FragmentMain() : SV_Target0 { return Value(); }";
		Request.EntryPoints = {"FragmentMain"};
		Request.Frequencies = {EShaderFrequency::Fragment};
		Request.AllowedImportVirtualPrefixes = {"/Captured/"};
		Request.SourceArtifacts = Artifacts("public float4 Value() { return float4(1, 0, 0, 1); }");
		std::promise<void> Entered, Release;
		auto EnteredFuture = Entered.get_future();
		auto ReleaseFuture = Release.get_future().share();
		std::atomic_uint32_t Calls = 0;
		Builder = std::make_unique<FShaderBuilder>([&](std::string_view) {
			if (Calls.fetch_add(1) != 0) return;
			Entered.set_value();
			if (ReleaseFuture.wait_for(std::chrono::seconds(30)) != std::future_status::ready)
				throw std::runtime_error("Compile gate was not released");
		});
		auto First = std::async(std::launch::async, [&] { return Builder->GetOrCompileGenerated(Request); });
		const auto EnteredStatus = EnteredFuture.wait_for(std::chrono::seconds(10));
		auto Changed = Request;
		Changed.SourceArtifacts = Artifacts("public float4 Value() { return float4(0, 1, 0, 1); }");
		auto Second = std::async(std::launch::async, [&] { return Builder->GetOrCompileGenerated(Changed); });
		auto Denied = Request;
		Denied.AllowedImportVirtualPrefixes = {"/Other/"};
		auto Invalid = std::async(std::launch::async, [&] { return Builder->GetOrCompileGenerated(Denied); });
		const auto SecondStatus = Second.wait_for(std::chrono::seconds(10));
		const auto InvalidStatus = Invalid.wait_for(std::chrono::seconds(10));
		Release.set_value();
		EXPECT_EQ(EnteredStatus, std::future_status::ready);
		EXPECT_EQ(SecondStatus, std::future_status::ready);
		EXPECT_EQ(InvalidStatus, std::future_status::ready);
		const auto FirstOutput = First.get();
		const auto SecondOutput = Second.get();
		EXPECT_FALSE(Invalid.get());
		ASSERT_TRUE(FirstOutput) << FormatShaderCompilerErrors(FirstOutput.Errors);
		ASSERT_TRUE(SecondOutput) << FormatShaderCompilerErrors(SecondOutput.Errors);
		ASSERT_EQ(FirstOutput.CompiledShaders.size(), 1u);
		ASSERT_EQ(SecondOutput.CompiledShaders.size(), 1u);
		EXPECT_NE(FirstOutput.CompiledShaders[0].CodeHash, SecondOutput.CompiledShaders[0].CodeHash);
		EXPECT_EQ(Calls.load(), 2u);
	}

	TEST_F(FShaderBuilderTests, ConcurrentIdenticalRequestsCompileOnce)
	{
		const FShaderCompileOptions Options = MakeCompileOptions();
		Builder = std::make_unique<FShaderBuilder>();
		std::vector<std::future<FShaderCompilerOutput>> Requests;
		for (uint32 Index = 0; Index < 8; ++Index)
		{
			Requests.push_back(std::async(std::launch::async, [this, Options] {
				return Builder->GetOrCompile("/ShaderBuilderTests/Simple", Options);
			}));
		}

		std::vector<FShaderCompilerOutput> Outputs;
		for (auto& Request : Requests)
		{
			Outputs.push_back(Request.get()); ASSERT_TRUE(Outputs.back());
		}
		auto Hit = Builder->GetOrCompile("/ShaderBuilderTests/Simple", Options);
		ASSERT_TRUE(Hit);
		for (const auto& Output : Outputs)
			EXPECT_EQ(Output.CompiledShaders[0].Code.data(), Hit.CompiledShaders[0].Code.data());
		const FShaderBuildStats Stats = Builder->GetStats();
		EXPECT_EQ(Stats.DependencyResolutions, 1u);
		EXPECT_EQ(Stats.Compilations, 1u);
		Builder.reset();
		for (const auto& Output : Outputs)
			EXPECT_EQ(FXxHash128::HashBuffer(Output.CompiledShaders[0].Code), Hit.CompiledShaders[0].CodeHash);
	}

	TEST_F(FShaderBuilderTests,
		ConcurrentColdFileAndGeneratedRequestsCompleteSafely)
	{
		constexpr uint32 FileRequestCount = 6;
		const std::filesystem::path SourceRoot =
			GetBuilderTestRoot() / "Source";
		for (uint32 Index = 0; Index < FileRequestCount; ++Index)
		{
			WriteTestShader(SourceRoot /
				std::format("Concurrent{}.slang", Index));
		}
		WriteTextFile(SourceRoot / "ConcurrentImported.slang",
			"module ConcurrentImported; "
			"public float ConcurrentValue() { return 0.25; }\n");

		FGeneratedShaderCompileRequest GeneratedRequest;
		GeneratedRequest.VirtualPath =
			"/Generated/Materials/abcdefabcdefabcdefabcdefabcdefab";
		GeneratedRequest.Source = R"(module ConcurrentGeneratedMaterial;
import ConcurrentImported;
[shader("fragment")]
float4 FragmentMain() : SV_Target0
{
    return float4(ConcurrentValue(), 0.5, 0.75, 1.0);
}
)";
		GeneratedRequest.EntryPoints = {"FragmentMain"};
		GeneratedRequest.Frequencies = {EShaderFrequency::Fragment};
		GeneratedRequest.AllowedImportVirtualPrefixes = {
			"/ShaderBuilderTests/"};

		Builder = std::make_unique<FShaderBuilder>();
		std::latch StartGate(1);
		std::vector<std::future<FShaderCompilerOutput>> Requests;
		Requests.reserve(FileRequestCount + 1);
		for (uint32 Index = 0; Index < FileRequestCount; ++Index)
		{
			Requests.push_back(std::async(std::launch::async,
				[this, &StartGate, Index] {
					StartGate.wait();
					return Builder->GetOrCompile(std::format(
						"/ShaderBuilderTests/Concurrent{}", Index),
						MakeCompileOptions());
				}));
		}
		Requests.push_back(std::async(std::launch::async,
			[this, &StartGate, GeneratedRequest] {
				StartGate.wait();
				return Builder->GetOrCompileGenerated(GeneratedRequest);
			}));
		StartGate.count_down();

		for (auto& Request : Requests)
		{
			const FShaderCompilerOutput Output = Request.get();
			EXPECT_TRUE(Output) << FormatShaderCompilerErrors(Output.Errors);
		}
		const FShaderBuildStats Stats =
			Builder->GetStats();
		EXPECT_EQ(Stats.DependencyResolutions, FileRequestCount + 1u);
		EXPECT_EQ(Stats.Compilations, FileRequestCount + 1u);
	}

	TEST_F(FShaderBuilderTests,
		CorrectedShaderRecompilesAfterAnUncachedFailure)
	{
		const std::filesystem::path ShaderPath =
			GetBuilderTestRoot() / "Source" / "Simple.slang";
		WriteTextFile(
			ShaderPath,
			"[shader(\"vertex\")] broken shader source\n");
		Builder = std::make_unique<FShaderBuilder>();

		const FShaderCompileOptions Options = MakeCompileOptions();
		const FShaderCompilerOutput Broken =
			Builder->GetOrCompile("/ShaderBuilderTests/Simple", Options);
		EXPECT_FALSE(Broken);
		EXPECT_EQ(Broken.Status, EShaderBuildStatus::Error);

		WriteTestShader(ShaderPath);
		std::filesystem::last_write_time(
			ShaderPath,
			std::filesystem::last_write_time(ShaderPath)
				+ std::chrono::seconds(2));
		const FShaderCompilerOutput Corrected =
			Builder->GetOrCompile("/ShaderBuilderTests/Simple", Options);
		EXPECT_TRUE(Corrected);
		const FShaderBuildStats Stats =
			Builder->GetStats();
		EXPECT_EQ(Stats.DependencyResolutions, 2u);
		EXPECT_EQ(Stats.Compilations, 1u);
	}

	TEST_F(FShaderBuilderTests,
		ForceRecompileBypassesSuccessfulMemoryAndDiskOutputReuse)
	{
		Builder = std::make_unique<FShaderBuilder>();
		const FShaderCompileOptions Options = MakeCompileOptions();
		ASSERT_TRUE(
			Builder->GetOrCompile("/ShaderBuilderTests/Simple", Options));
		ASSERT_TRUE(
			Builder->GetOrCompile("/ShaderBuilderTests/Simple", Options));
		const FShaderBuildStats WarmStats =
			Builder->GetStats();
		ASSERT_EQ(WarmStats.Compilations, 1u);
		ASSERT_EQ(WarmStats.MemoryHits, 1u);

		FShaderCompileOptions ForcedOptions = Options;
		ForcedOptions.bForceRecompile = true;
		ASSERT_TRUE(Builder->GetOrCompile(
			"/ShaderBuilderTests/Simple", ForcedOptions));
		const FShaderBuildStats ForcedStats =
			Builder->GetStats();
		EXPECT_EQ(ForcedStats.Compilations, 2u);
		EXPECT_EQ(ForcedStats.MemoryHits, 1u);
		EXPECT_EQ(ForcedStats.DdcHits, 0u);
	}

	TEST_F(FShaderBuilderTests, AlternatingMacroDependencyGraphsRemainWarmHits)
	{
		const std::filesystem::path SourceRoot = GetBuilderTestRoot() / "Source";
		WriteTextFile(SourceRoot / "VariantA.slang", "static const float SelectedValue = 1.0;\n");
		WriteTextFile(SourceRoot / "VariantB.slang", "static const float SelectedValue = 2.0;\n");
		WriteTextFile(SourceRoot / "Conditional.slang", R"(#ifdef USE_A
#include "VariantA.slang"
#else
#include "VariantB.slang"
#endif
[shader("vertex")]
float4 VertexMain(uint vertexID : SV_VertexID) : SV_Position
{
    return float4(SelectedValue + float(vertexID), 0.0, 0.0, 1.0);
}
)"
		);

		FShaderCompileOptions FirstOptions = MakeCompileOptions();
		FirstOptions.Macros.emplace_back("USE_A");
		FShaderCompileOptions SecondOptions = MakeCompileOptions();
		SecondOptions.Macros.emplace_back("USE_B");

		Builder = std::make_unique<FShaderBuilder>();
		ASSERT_TRUE(Builder->GetOrCompile("/ShaderBuilderTests/Conditional", FirstOptions));
		ASSERT_TRUE(Builder->GetOrCompile("/ShaderBuilderTests/Conditional", SecondOptions));
		Builder.reset();

		Builder = std::make_unique<FShaderBuilder>();
		ASSERT_TRUE(Builder->GetOrCompile("/ShaderBuilderTests/Conditional", FirstOptions));
		ASSERT_TRUE(Builder->GetOrCompile("/ShaderBuilderTests/Conditional", SecondOptions));
		const FShaderBuildStats WarmStats = Builder->GetStats();
		EXPECT_EQ(WarmStats.DependencyResolutions, 0u);
		EXPECT_EQ(WarmStats.Compilations, 0u);
		EXPECT_EQ(WarmStats.ContentReads, 0u);
		EXPECT_EQ(WarmStats.ManifestHits, 2u);
		EXPECT_EQ(WarmStats.DdcHits, 2u);
	}

	TEST_F(FShaderBuilderTests,
		ImportedModuleChangeRecompilesEveryDependentShader)
	{
		const std::filesystem::path SourceRoot =
			GetBuilderTestRoot() / "Source";
		const std::filesystem::path ModulePath =
			SourceRoot / "VertexFactory" / "Shared.slang";
		constexpr std::string_view FirstModule = R"(module Shared;
public float GetPositionOffset()
{
    return 1.0;
}
)";
		constexpr std::string_view SecondModule = R"(module Shared;
public float GetPositionOffset()
{
    return 2.0;
}
)";
		constexpr std::string_view DependentTemplate = R"(module DEPENDENT_MODULE;
import VertexFactory.Shared;

[shader("vertex")]
float4 VertexMain(uint vertexID : SV_VertexID) : SV_Position
{
    return float4(GetPositionOffset() + float(vertexID), 0.0, 0.0, 1.0);
}
)";
		WriteTextFile(ModulePath, FirstModule);
		for (const std::string_view Name : {"DependentA", "DependentB"})
		{
			std::string Source(DependentTemplate);
			Source.replace(
				Source.find("DEPENDENT_MODULE"),
				std::string_view("DEPENDENT_MODULE").size(),
				Name);
			WriteTextFile(
				SourceRoot / (std::string(Name) + ".slang"),
				Source);
		}

		Builder = std::make_unique<FShaderBuilder>();
		const FShaderCompileOptions Options = MakeCompileOptions();
		const FShaderCompilerOutput FirstA = Builder->GetOrCompile(
			"/ShaderBuilderTests/DependentA", Options);
		const FShaderCompilerOutput FirstB = Builder->GetOrCompile(
			"/ShaderBuilderTests/DependentB", Options);
		ASSERT_TRUE(FirstA) << FormatShaderCompilerErrors(FirstA.Errors);
		ASSERT_TRUE(FirstB) << FormatShaderCompilerErrors(FirstB.Errors);
		ASSERT_EQ(FirstA.CompiledShaders.size(), 1u);
		ASSERT_EQ(FirstB.CompiledShaders.size(), 1u);
		const FXxHash128 FirstAHash =
			FirstA.CompiledShaders[0].CodeHash;
		const FXxHash128 FirstBHash =
			FirstB.CompiledShaders[0].CodeHash;

		WriteTextFile(ModulePath, SecondModule);
		std::filesystem::last_write_time(
			ModulePath,
			std::filesystem::last_write_time(ModulePath)
				+ std::chrono::seconds(2));
		const FShaderCompilerOutput SecondA = Builder->GetOrCompile(
			"/ShaderBuilderTests/DependentA", Options);
		const FShaderCompilerOutput SecondB = Builder->GetOrCompile(
			"/ShaderBuilderTests/DependentB", Options);
		ASSERT_TRUE(SecondA) << FormatShaderCompilerErrors(SecondA.Errors);
		ASSERT_TRUE(SecondB) << FormatShaderCompilerErrors(SecondB.Errors);
		ASSERT_EQ(SecondA.CompiledShaders.size(), 1u);
		ASSERT_EQ(SecondB.CompiledShaders.size(), 1u);
		EXPECT_NE(SecondA.CompiledShaders[0].CodeHash, FirstAHash);
		EXPECT_NE(SecondB.CompiledShaders[0].CodeHash, FirstBHash);

		const FShaderBuildStats Stats =
			Builder->GetStats();
		EXPECT_EQ(Stats.DependencyResolutions, 4u);
		EXPECT_EQ(Stats.Compilations, 4u);
		EXPECT_EQ(Stats.MemoryHits, 0u);
		EXPECT_EQ(Stats.DdcHits, 0u);
	}

	TEST_F(FShaderBuilderTests, ProductionErrorShadersCompileAllPassesAndReuseCachedOutput)
	{
		const auto Root = GetBuilderTestRoot();
		FShaderPaths::RegisterMountPoint("/ProductionErrorShaders/",
			(std::filesystem::path(FPaths::EngineDir()) / "Shaders/Slang").generic_string(),
			(Root / "ProductionErrorShaders").generic_string());
		constexpr std::string_view VirtualPath = "/ProductionErrorShaders/StaticMeshBasePass";
		FShaderCompileOptions Options;
		Options.EntryPoints = {"FragmentMain", "GeometryFragmentMain",
			"OpaqueShadowFragmentMain", "ShadowFragmentMain"};
		Options.Frequencies.assign(Options.EntryPoints.size(), EShaderFrequency::Fragment);
		Options.Macros = {{"DURIN_MATERIAL_BLEND_MODE", "1"},
			{"DURIN_MATERIAL_SHADING_MODEL", "1"},
			{"DURIN_MATERIAL_OPACITY_MASK_THRESHOLD_BITS", "1056964608"}};
		Builder = std::make_unique<FShaderBuilder>();
		std::vector<FShaderSourceDependencyFingerprint> Manifest;
		const auto ManifestResult = Builder->BuildSourceDependencyManifest(VirtualPath, Options, Manifest);
		ASSERT_TRUE(ManifestResult) << ManifestResult.error();
		ASSERT_FALSE(Manifest.empty());
		EXPECT_TRUE(std::ranges::is_sorted(Manifest, {}, &FShaderSourceDependencyFingerprint::VirtualPath));
		EXPECT_TRUE(std::ranges::any_of(Manifest, [&](const auto& Dependency) {
			return Dependency.VirtualPath == VirtualPath;
		}));
		for (const auto& Dependency : Manifest)
		{
			EXPECT_TRUE(Dependency.VirtualPath.starts_with('/'));
			EXPECT_EQ(Dependency.VirtualPath.find(':'), std::string::npos);
			EXPECT_EQ(Dependency.VirtualPath.find('\\'), std::string::npos);
			EXPECT_FALSE(Dependency.ContentHash.IsZero());
		}

		const auto Cold = Builder->GetOrCompile(VirtualPath, Options);
		ASSERT_TRUE(Cold) << FormatShaderCompilerErrors(Cold.Errors);
		ASSERT_EQ(Cold.CompiledShaders.size(), Options.EntryPoints.size());
		EXPECT_EQ(Builder->GetStats().Compilations, 1u);
		for (size_t Index = 0; Index < Cold.CompiledShaders.size(); ++Index)
		{
			const auto& Shader = Cold.CompiledShaders[Index];
			EXPECT_EQ(Shader.SourceEntryPoint, Options.EntryPoints[Index]);
			EXPECT_EQ(Shader.Frequency, EShaderFrequency::Fragment);
			EXPECT_FALSE(Shader.Code.IsEmpty());
			EXPECT_TRUE(Shader.Reflection.ResourceBindings.empty());
		}
		auto ExpectCachedOutput = [&](const FShaderCompilerOutput& Cached) {
			ASSERT_TRUE(Cached) << FormatShaderCompilerErrors(Cached.Errors);
			ASSERT_EQ(Cached.CompiledShaders.size(), Cold.CompiledShaders.size());
			for (size_t Index = 0; Index < Cold.CompiledShaders.size(); ++Index)
			{
				EXPECT_EQ(Cached.CompiledShaders[Index].SourceEntryPoint, Options.EntryPoints[Index]);
				EXPECT_EQ(Cached.CompiledShaders[Index].CodeHash, Cold.CompiledShaders[Index].CodeHash);
			}
		};
		ExpectCachedOutput(Builder->GetOrCompile(VirtualPath, Options));
		EXPECT_EQ(Builder->GetStats().Compilations, 1u);
		EXPECT_EQ(Builder->GetStats().MemoryHits, 1u);
		Builder = std::make_unique<FShaderBuilder>();
		ExpectCachedOutput(Builder->GetOrCompile(VirtualPath, Options));
		EXPECT_EQ(Builder->GetStats().Compilations, 0u);
		EXPECT_EQ(Builder->GetStats().DdcHits, 1u);
	}

	TEST_F(FShaderBuilderTests, CapturedIncludesNeverReopenLiveSources)
	{
		Builder = std::make_unique<FShaderBuilder>();
		const auto Root = GetBuilderTestRoot() / "Source";
		const auto Main = (Root / "Owned.slang").generic_string();
		const auto Include = (Root / "OwnedInclude.slang").generic_string();
		const std::string Source = R"(#include "OwnedInclude.slang"
[shader("vertex")]
float4 VertexMain(uint vertexID : SV_VertexID) : SV_Position
{
    return CapturedPosition();
}
)";
		const std::string Included = "float4 CapturedPosition() { return float4(0, 0, 0, 1); }";
		std::map<std::string, FByteBuffer> Files;
		auto Bytes = [](std::string_view Text) {
			const auto View = std::as_bytes(std::span(Text.data(), Text.size()));
			return FByteBuffer(View.begin(), View.end());
		};
		Files.emplace(Main, Bytes(Source));
		Files.emplace(Include, Bytes(Included));
		FShaderCompileOptions Options = MakeCompileOptions();
		const auto Artifacts = std::make_shared<FShaderSourceArtifacts>(Files);
		Options.SourceArtifacts = Artifacts;
		Files.clear();
		std::vector<FShaderSourceDependencyFingerprint> Before, After;
		FShaderOperationResult Error;
		ASSERT_TRUE((Error = Builder->BuildSourceDependencyManifest(Main, Options, Before))) << std::string(Error.error());
		ASSERT_EQ(Before.size(), 2u);
		WriteTextFile(Root / "Owned.slang", "invalid live root");
		WriteTextFile(Root / "OwnedInclude.slang", "invalid live include");
		const auto Output = Builder->GetOrCompile(Main, Options);
		ASSERT_TRUE(Output) << FormatShaderCompilerErrors(Output.Errors);
		ASSERT_TRUE((Error = Builder->BuildSourceDependencyManifest(Main, Options, After))) << std::string(Error.error());
		EXPECT_EQ(Before, After);
		WriteTextFile(Root / "OwnedInclude.slang", Included);
		auto Incomplete = Artifacts->GetFiles();
		Incomplete.erase(Include);
		Options.SourceArtifacts = std::make_shared<FShaderSourceArtifacts>(Incomplete);
		EXPECT_FALSE(Builder->GetOrCompile(Main, Options));
		EXPECT_FALSE((Error = Builder->BuildSourceDependencyManifest(Main, Options, After)));
	}
	TEST_F(FShaderBuilderTests, GeneratedRootUsesCapturedIncludeAndDeclarationLimits)
	{
		Builder = std::make_unique<FShaderBuilder>();
		const std::string Include = "float4 CapturedPosition() { return float4(0, 0, 0, 1); }";
		const auto View = std::as_bytes(std::span(Include.data(), Include.size()));
		FGeneratedShaderCompileRequest Request;
		Request.VirtualPath = "/Generated/Materials/Captured.slang";
		Request.Source = R"(import Included;
[shader("vertex")]
float4 VertexMain(uint vertexID : SV_VertexID) : SV_Position { return CapturedPosition(); }
)";
		Request.EntryPoints = {"VertexMain"};
		Request.Frequencies = {EShaderFrequency::Vertex};
		Request.AllowedImportVirtualPrefixes = {"/Captured/"};
		Request.SourceArtifacts = std::make_shared<FShaderSourceArtifacts>(
			std::map<std::string, FByteBuffer>{{"/Captured/Included.slang", FByteBuffer(View.begin(), View.end())}},
			std::vector<std::string>{"/Captured/"});
		const auto Output = Builder->GetOrCompileGenerated(Request);
		ASSERT_TRUE(Output) << FormatShaderCompilerErrors(Output.Errors);
		Request.AllowedImportVirtualPrefixes = {"/Different/"};
		EXPECT_FALSE(Builder->GetOrCompileGenerated(Request));
	}
	TEST_F(FShaderBuilderTests, ResolverRejectsChangedBytesUnderCapturedIdentity)
	{
		const auto File = GetBuilderTestRoot() / "Source/Simple.slang";
		FFileFingerprintCache Fingerprints;
		FShaderMetaData MetaData;
		ASSERT_TRUE(ShaderCompileUtilities::BuildShaderMetaData({File.generic_string()}, Fingerprints, MetaData));
		auto Captured = ShaderCompileUtilities::CaptureSourceArtifacts(MetaData);
		ASSERT_TRUE(Captured);
		EXPECT_TRUE((*Captured)->GetFiles().contains("/ShaderBuilderTests/Simple.slang"));
		WriteTextFile(File, "changed after definition capture");
		auto Rejected = ShaderCompileUtilities::CaptureSourceArtifacts(MetaData);
		ASSERT_FALSE(Rejected);
		// The already captured generation remains independently compilable.
		auto Options = MakeCompileOptions();
		Options.SourceArtifacts = *Captured;
		Builder = std::make_unique<FShaderBuilder>();
		ASSERT_TRUE(Builder->GetOrCompile("/ShaderBuilderTests/Simple", Options));
	}

	TEST_F(FShaderBuilderTests, GeneratedCompilerUsesResolvedGenerationAfterLiveIncludeChanges)
	{
		const auto Include = GetBuilderTestRoot() / "Source/Frozen.slang";
		WriteTextFile(Include, "public float4 Position() { return float4(0, 0, 0, 1); }");
		FGeneratedShaderCompileRequest Request;
		Request.VirtualPath = "/Generated/Materials/FrozenGeneration";
		Request.Source = R"(import Frozen;
[shader("vertex")]
float4 VertexMain(uint vertexID : SV_VertexID) : SV_Position { return Position(); }
)";
		Request.EntryPoints = {"VertexMain"};
		Request.Frequencies = {EShaderFrequency::Vertex};
		Request.AllowedImportVirtualPrefixes = {"/ShaderBuilderTests/"};
		bool bHookRan = false;
		Builder = std::make_unique<FShaderBuilder>([&](std::string_view) {
			bHookRan = true;
			WriteTextFile(Include, "invalid live include after source resolution");
		});
		const auto Output = Builder->GetOrCompileGenerated(Request);
		ASSERT_TRUE(Output) << FormatShaderCompilerErrors(Output.Errors);
		EXPECT_TRUE(bHookRan);
		Builder = std::make_unique<FShaderBuilder>();
		EXPECT_FALSE(Builder->GetOrCompileGenerated(Request));
	}
} // namespace Durin
