#include "ShaderLibraryTestSupport.h"
#include "HAL/FileManager.h"
#include "RHIResources.h"
#include "ShaderCore.h"
#include "MetalShaderFormat.h"
#include "ShaderOutputTestSupport.h"
#include <gtest/gtest.h>
#include "NativeTestEnvironmentVariable.h"

#include "Shader/Shader.h"
#include "Shader/ShaderParameterSchema.h"
#include "Shader/ShaderCompiledOutput.h"
#include "Shader/ShaderCookedLibrary.h"
#include "Misc/FileHelper.h"
#include "Misc/ContentPathInspection.h"
#include "SlangShaderCompiler.h"
#include "SlangModuleCache.h"
#include "SlangShaderDependencyResolver.h"

#include <barrier>
#include <exception>
#include <regex>


namespace Durin
{
	TEST(FSlangModuleCacheTests, ReuseTracksMacrosShadingModelAndTransitiveSources)
	{
		FSlangShaderCompiler Compiler;
		FSlangModuleCache Cache;
		FShaderCompileOptions Options(VulkanShaderTarget);
		Options.VirtualShaderPath = "/Generated/MaterialStages/Test";
		Options.EntryPoints = {"Main"};
		Options.Frequencies = {EShaderFrequency::Fragment};
		Options.Macros = {{"VALUE_SCALE", "2"}, {"DURIN_MATERIAL_SHADING_MODEL", "0"}};
		const std::string Root = "import Shared; [shader(\"fragment\")] float4 Main() : SV_Target { return Shade(); }";
		std::map<std::string, FSharedByteBuffer> Files;
		const auto SetFile = [&](std::string Name, std::string_view Text) {
			Files[Name] = FSharedByteBuffer::Copy(std::as_bytes(std::span(Text)));
			Options.SourceArtifacts = std::make_shared<const FShaderSourceArtifacts>(Files, std::vector<std::string>{"/Lib"});
		};
		SetFile("/Lib/Shared.slang", "import Leaf; public float Shade() { return VALUE_SCALE * LeafValue() + DURIN_MATERIAL_SHADING_MODEL; }");
		SetFile("/Lib/Leaf.slang", "#include \"Value.inl\"\npublic float LeafValue() { return LEAF_VALUE; }");
		SetFile("/Lib/Value.inl", "#define LEAF_VALUE 3.0\n");
		FXxHash128 Previous{};
		const auto Verify = [&](bool ExpectedHit, bool ExpectedChange) {
			const auto Key = FSlangModuleCache::MakeKey(Options, "/Generated/MaterialStages", Root);
			ASSERT_TRUE(Key);
			EXPECT_EQ(!Cache.Find(*Key).empty(), ExpectedHit);
			const auto Reference = Compiler.CompileSource("Test", Options.VirtualShaderPath, Root, Options);
			ASSERT_TRUE(Reference) << FormatShaderCompilerErrors(Reference.Errors);
			const auto Actual = Compiler.CompileSource("Test", Options.VirtualShaderPath, Root, Options, &Cache);
			ASSERT_TRUE(Actual) << FormatShaderCompilerErrors(Actual.Errors);
			ASSERT_EQ(Actual.CompiledShaders.size(), 1u);
			const auto& Shader = Actual.CompiledShaders.front().GetShaderCode();
			EXPECT_TRUE(std::ranges::equal(Shader.GetCode(), Reference.CompiledShaders.front().GetShaderCode().GetCode()));
			EXPECT_EQ(Shader.GetCodeHash() != Previous, ExpectedChange);
			Previous = Shader.GetCodeHash();
			EXPECT_EQ(Cache.Find(*Key).size(), 2u);
		};
		Verify(false, true);
		Options.ParameterSignatures[{"Main", EShaderFrequency::Fragment}] = {.HashLow = 2};
		Verify(true, false);
		Options.Macros[0].Value = "4";
		Verify(false, true);
		Options.Macros[1].Value = "2";
		Verify(false, true);
		SetFile("/Lib/Value.inl", "#define LEAF_VALUE 5.0\n");
		Verify(false, true);
		Verify(true, false);
		Files.erase("/Lib/Value.inl");
		Options.SourceArtifacts = std::make_shared<const FShaderSourceArtifacts>(Files, std::vector<std::string>{"/Lib"});
		const auto Missing = Compiler.CompileSource("Test", Options.VirtualShaderPath, Root, Options, &Cache);
		EXPECT_FALSE(Missing);
		EXPECT_FALSE(Missing.Errors.empty());
	}

	namespace
	{
		// Scan shader declarations and C++ emitters together. Native MSL indices
		// require their own exact native-fixture boundary exceptions.
		const std::regex FixedResourceLocation(
			R"(vk\s*::\s*binding\s*\(([^)]*)\)|\bregister\s*\(\s*([tusb]\s*[0-9]+[^)]*)\)|\[\[\s*(buffer|texture|sampler)\s*\(([^)]*)\))");

		auto LocationToken(const std::smatch& Match) -> std::string
		{
			std::string Token = Match[1].matched ? "v:" + Match[1].str()
				: Match[2].matched ? "r:" + Match[2].str() : "m:" + Match[3].str() + ":" + Match[4].str();
			std::erase_if(Token, [](unsigned char C) { return std::isspace(C); });
			return Token;
		}

		auto FindFixedResourceLocations(const std::string& Source) -> std::vector<std::pair<size_t, std::string>>
		{
			std::vector<std::pair<size_t, std::string>> Result;
			for (size_t Begin = 0; Begin < Source.size();)
			{
				const auto Position = std::min({Source.find("vk", Begin), Source.find("register", Begin), Source.find("[[", Begin)});
				if (Position == std::string::npos) break;
				std::smatch Match;
				if ((Source[Position] == '[' || Position == 0 || !(std::isalnum(static_cast<unsigned char>(Source[Position - 1])) || Source[Position - 1] == '_'))
					&& std::regex_search(Source.begin() + Position, Source.end(), Match, FixedResourceLocation, std::regex_constants::match_continuous))
					Result.emplace_back(Position, LocationToken(Match));
				Begin = Position + 1;
			}
			return Result;
		}

		auto FindBinding(const FShaderCompilerOutput& Product, std::string_view Name) -> const FShaderDescriptor*
		{
			const auto* Allocation = Product.GetParameterMap().FindParameterAllocation(Name);
			if (!Allocation) return nullptr;
			const auto& Descriptors = Product.GetShaderCode()->Descriptors;
			const auto It = std::ranges::find_if(Descriptors, [&](const auto& D) {
				return D.SetIndex == Allocation->SetIndex && D.BindingIndex == Allocation->BaseIndex;
			});
			return It == Descriptors.end() ? nullptr : &*It;
		}

		auto GetSpirvInterfaceLocations(
			const FShaderCode& Shader,
			uint32 StorageClass
		) -> std::set<uint32>
		{
			constexpr uint16 OpDecorate = 71;
			constexpr uint16 OpVariable = 59;
			constexpr uint32 DecorationLocation = 30;
			std::vector<uint32> Words(
				Shader.GetCode().size() / sizeof(uint32)
			);
			std::memcpy(
				Words.data(),
				Shader.GetCode().data(),
				Shader.GetCode().size()
			);

			std::unordered_map<uint32, uint32> LocationsById;
			std::set<uint32> InputIds;
			for (size_t Offset = 5; Offset < Words.size();)
			{
				const uint32 Instruction = Words[Offset];
				const uint16 WordCount =
					static_cast<uint16>(Instruction >> 16);
				const uint16 OpCode =
					static_cast<uint16>(Instruction & 0xffffu);
				if (WordCount == 0
					|| Offset + WordCount > Words.size())
				{
					return {};
				}
				if (OpCode == OpDecorate && WordCount >= 4
					&& Words[Offset + 2] == DecorationLocation)
				{
					LocationsById.emplace(
						Words[Offset + 1],
						Words[Offset + 3]
					);
				}
				else if (OpCode == OpVariable && WordCount >= 4
						 && Words[Offset + 3] == StorageClass)
				{
					InputIds.insert(Words[Offset + 2]);
				}
				Offset += WordCount;
			}

			std::set<uint32> InputLocations;
			for (const uint32 InputId : InputIds)
			{
				if (const auto It = LocationsById.find(InputId);
					It != LocationsById.end())
				{
					InputLocations.insert(It->second);
				}
			}
			return InputLocations;
		}

		auto GetSpirvInputLocations(
			const FShaderCode& Shader
		) -> std::set<uint32>
		{
			constexpr uint32 StorageClassInput = 1;
			return GetSpirvInterfaceLocations(Shader, StorageClassInput);
		}

		auto GetSpirvOutputLocations(
			const FShaderCode& Shader
		) -> std::set<uint32>
		{
			constexpr uint32 StorageClassOutput = 3;
			return GetSpirvInterfaceLocations(Shader, StorageClassOutput);
		}

		auto GetSpirvImageFormats(
			const FShaderCode& Shader
		) -> std::set<uint32>
		{
			constexpr uint16 OpTypeImage = 25;
			std::vector<uint32> Words(
				Shader.GetCode().size() / sizeof(uint32)
			);
			std::memcpy(
				Words.data(),
				Shader.GetCode().data(),
				Shader.GetCode().size()
			);

			std::set<uint32> Formats;
			for (size_t Offset = 5; Offset < Words.size();)
			{
				const uint32 Instruction = Words[Offset];
				const uint16 WordCount =
					static_cast<uint16>(Instruction >> 16);
				const uint16 OpCode =
					static_cast<uint16>(Instruction & 0xffffu);
				if (WordCount == 0
					|| Offset + WordCount > Words.size())
				{
					return {};
				}
				if (OpCode == OpTypeImage && WordCount >= 9)
				{
					Formats.insert(Words[Offset + 8]);
				}
				Offset += WordCount;
			}
			return Formats;
		}

        auto ExpectResource(const FShaderCompilerOutput& Shader, std::string_view Name,
            ERHIBindingType Type, EShaderStageFlags Stage) -> void
        {
            const auto* Binding = FindBinding(Shader, Name);
            ASSERT_NE(Binding, nullptr) << Name;
            EXPECT_EQ(Binding->Type, Type);
            EXPECT_EQ(Binding->StageFlags, Stage);
            EXPECT_EQ(Binding->ArraySize, 1u);
        }

	} // namespace

	class FShaderReflectionTests : public ::testing::Test
	{
	protected:
	};

	TEST(FShaderSourcePolicyTests, FixedLocationsRequireExactBoundaryExceptions)
	{
		struct FException
		{
			std::string Path;
			std::string Test;
			std::vector<std::string> Tokens;
			std::string Reason;
			std::vector<std::string> Observed;
		};
		std::vector<FException> Exceptions{
			{"Engine/Shaders/Slang/Qualification/SlicedDDS.slang", "", {"v:0,0", "v:1,0", "v:2,0", "v:3,0"}, "Direct RHI sliced DDS cube and volume sampling ABI"},
			{"Engine/Shaders/Slang/Qualification/AsyncReaders.slang", "", {"v:0,0", "v:1,0"}, "Direct graphics and async compute shared-read bindings"},
			{"Engine/Tests/Native/VulkanRHITests/Data/SharedReadCompute.slang", "", {"v:0,0", "v:1,0"}, "Direct RHI shared texture read and storage output bindings"},
			{"Engine/Tests/Native/VulkanRHITests/Data/RecoverableResourceFactories.slang", "", {"v:0,0", "v:1,0", "v:5,2", "v:3,0", "v:7,2"}, "Sparse sets, dynamic offsets and compatible pipeline transitions"},
			{"Engine/Tests/Native/VulkanRHITests/Data/DualUseTexture.slang", "", {"v:0,0", "v:1,0", "v:2,0", "v:3,0", "v:4,0"}, "Distinct texture and buffer bindings across entry points"},
			{"Engine/Tests/Native/VulkanRHITests/Data/DeferredBufferVersions.slang", "", {"v:0,0", "v:1,0", "v:2,0", "v:3,0"}, "Direct RHI versioned-resource replay ABI"},
			{"Engine/Tests/Native/VulkanRHITests/Data/VulkanTextureSampling.slang", "", {"v:0,0", "v:1,0", "v:2,0", "v:3,0", "v:4,0", "v:5,0", "v:6,0", "v:7,0", "v:8,0", "v:9,0", "v:10,0", "v:11,0", "v:12,0"}, "Direct RHI texture/view/sampler ABI"},
			{"Engine/Tests/Native/VulkanRHITests/Data/VolumeTextureCompute.slang", "", {"v:0,0", "v:1,0", "v:2,0", "v:3,0"}, "Independent 3D sampling and storage oracle"},
			{"Engine/Tests/Native/VulkanRHITests/Data/VolumetricCloudFixture.slang", "", {"v:0,0", "v:1,0", "v:2,0", "v:3,0", "v:4,0"}, "Independent low-level density sampling oracle"},
			{"Engine/Tests/Native/VulkanRHITests/Data/ComputeGraphicsInterop.slang", "", {"v:0,0"}, "Direct compute-to-graphics queue/barrier ABI"},
			{"Engine/Tests/Data/MetalShaderQualification/PublicComputePipeline.slang", "", {"v:0,0", "v:1,0", "v:2,0"}, "Direct native compute qualification"},
			{"Engine/Tests/Data/MetalShaderQualification/ResourceArray.slang", "", {"v:0,0", "v:1,0", "v:2,0"}, "Logical-to-native array expansion"},
			{"Engine/Tests/Native/RenderCoreTests/Private/ShaderReflectionTests.cpp", "FShaderReflectionTests.MetalComputeReservesArraySlots", {"v:0,0", "v:1,0", "v:2,0"}, "Compact Metal array slots"},
			{"Engine/Tests/Native/RenderCoreTests/Private/ShaderReflectionTests.cpp", "FShaderReflectionTests.ContactVisibilityUsesCompilerAllocationsAcrossStagesAndCookReplay", {"v:11,2"}, "Controlled graphics/compute relocation through DDC and Cook"},
			{"Engine/Tests/Native/EngineTests/Private/Materials/MaterialCompilerTests.cpp", "FMaterialBindingContractTests.AdmissionPreservesCompilerAssignedLocations", {"v:11,2"}, "Controlled accepted-material allocation relocation"},
			{"Engine/Tests/Native/MetalShaderQualificationTests/Private/MetalShaderQualificationTests.mm", "FMetalShaderQualificationTests.R8StorageTextureWriteProducesCheckedReadback", {"m:texture:0"}, "Direct native MSL R8StorageTextureWriteProducesCheckedReadback ABI"},
			{"Engine/Tests/Native/MetalShaderQualificationTests/Private/MetalShaderQualificationTests.mm", "FMetalShaderQualificationTests.SRGBTextureSamplingDecodesToLinearColor", {"m:texture:0"}, "Direct native MSL SRGBTextureSamplingDecodesToLinearColor ABI"},
			{"Engine/Tests/Native/MetalShaderQualificationTests/Private/MetalShaderQualificationTests.mm", "FMetalShaderQualificationTests.DepthArrayComparisonSamplesCorrectLayer", {"m:texture:0", "m:sampler:0", "m:buffer:0"}, "Direct native MSL DepthArrayComparisonSamplesCorrectLayer ABI"},
			{"Engine/Tests/Native/MetalShaderQualificationTests/Private/MetalShaderQualificationTests.mm", "FMetalShaderQualificationTests.RGBA16CubeSamplingSelectsExpectedFace", {"m:texture:0", "m:buffer:0"}, "Direct native MSL RGBA16CubeSamplingSelectsExpectedFace ABI"},
			{"Engine/Tests/Native/MetalShaderQualificationTests/Private/MetalShaderQualificationTests.mm", "FMetalShaderQualificationTests.RGBA32FloatTextureSamplesWithLinearFilter", {"m:texture:0"}, "Direct native MSL RGBA32FloatTextureSamplesWithLinearFilter ABI"},
			{"Engine/Tests/Native/MetalRHITests/Private/MetalRHIResourceTests.mm", "FMetalRHIBufferTests.DeferredUniformVersionsReachSeparateDispatches", {"m:buffer:0", "m:buffer:1"}, "Direct native MSL DeferredUniformVersionsReachSeparateDispatches ABI"},
			{"Engine/Tests/Native/MetalRHITests/Private/MetalRHIResourceTests.mm", "FMetalRHIComputeTests.RecordedDispatchWritesStructuredBufferInBothExecutionModes", {"m:buffer:0", "m:buffer:1"}, "Direct native MSL RecordedDispatchWritesStructuredBufferInBothExecutionModes ABI"},
			{"Engine/Tests/Native/MetalRHITests/Private/MetalRHIResourceTests.mm", "FMetalRHIComputeTests.SparseDynamicArraysSurviveEncoderRestartAndPipelineReplacement", {"m:buffer:0", "m:buffer:1", "m:buffer:2", "m:buffer:3", "m:buffer:0", "m:buffer:1", "m:buffer:2", "m:buffer:3"}, "Direct native MSL SparseDynamicArraysSurviveEncoderRestartAndPipelineReplacement ABI"},
			{"Engine/Tests/Native/MetalRHITests/Private/MetalRHIResourceTests.mm", "FMetalRHIComputeTests.StorageWriteThenSampleUsesNativeTextureAndSamplerViews", {"m:texture:0", "m:texture:0", "m:sampler:0", "m:buffer:0", "m:texture:0", "m:sampler:0", "m:buffer:0"}, "Direct native MSL StorageWriteThenSampleUsesNativeTextureAndSamplerViews ABI"},
			{"Engine/Tests/Native/MetalRHITests/Private/MetalRHIResourceTests.mm", "FMetalRHITextureTests.ProductionFallbackDescriptorsAdmitShaderOnlyUsage", {"m:texture:0", "m:buffer:0", "m:texture:0"}, "Direct native MSL ProductionFallbackDescriptorsAdmitShaderOnlyUsage ABI"},
			{"Engine/Tests/Native/MetalRHITests/Private/MetalRHIResourceTests.mm", "FMetalRHITextureTests.BC1SrgbCubeUploadsAndReadsBlockRowsAndMipTail", {"m:texture:0", "m:buffer:0"}, "Direct native MSL BC1SrgbCubeUploadsAndReadsBlockRowsAndMipTail ABI"},
			{"Engine/Tests/Native/MetalRHITests/Private/MetalRHIResourceTests.mm", "FMetalRHITextureTests.VolumeMipCopiesPreserveDepthSlices", {"m:texture:0", "m:buffer:0"}, "Direct native MSL VolumeMipCopiesPreserveDepthSlices ABI"},
			{"Engine/Tests/Native/MetalRHITests/Private/MetalRHIResourceTests.mm", "FMetalRHISubmissionTests.DelayedGPUCompletionRetainsPayloadAndShutdownDrainsCallbacks", {"m:buffer:0"}, "Direct native MSL DelayedGPUCompletionRetainsPayloadAndShutdownDrainsCallbacks ABI"},
			{"Engine/Tests/Native/MetalRHITests/Private/MetalRHIHeadlessTests.cpp", "", {"m:texture:0", "m:texture:1", "m:texture:0"}, "Shared native MSL attachment readback for depth, stencil and resolved color"},
			{"Engine/Tests/Native/MetalRHITests/Private/MetalRHIHeadlessTests.cpp", "FMetalRHIHeadlessTests.ShaderCreationValidatesTargetEntryAndNativeBindingMap", {"m:buffer:0"}, "Direct native MSL ShaderCreationValidatesTargetEntryAndNativeBindingMap ABI"},
			{"Engine/Tests/Native/MetalRHITests/Private/MetalRHIHeadlessTests.cpp", "FMetalRHIHeadlessTests.RecordedTriangleDrawFillsColorTargetInBothExecutionModes", {"m:buffer:0"}, "Direct native MSL RecordedTriangleDrawFillsColorTargetInBothExecutionModes ABI"},
			{"Engine/Tests/Native/MetalRHITests/Private/MetalRHIHeadlessTests.cpp", "FMetalRHIHeadlessTests.SparseDynamicArraysFanOutAcrossGraphicsStages", {"m:buffer:16", "m:buffer:17", "m:buffer:0", "m:buffer:1"}, "Direct native MSL SparseDynamicArraysFanOutAcrossGraphicsStages ABI"}
		};
		const auto Root = std::filesystem::path(DURIN_ENGINE_SHADER_SOURCE_DIR).parent_path().parent_path().parent_path();
		const auto Workspace = FFileHelper::LoadFileToString(Root / "Durin.dworkspace");
		ASSERT_TRUE(Workspace) << Workspace.error().GetMessage();
		const std::regex ProjectPattern(R"re("([^"]+\.dproject)")re");
		const std::regex TestPattern(R"(\bTEST(?:_F)?\s*\(\s*(\w+)\s*,\s*(\w+)\s*\))");
		const std::set<std::string> Extensions{".slang", ".hlsl", ".hlsli", ".fx", ".cpp", ".h", ".hpp", ".inl", ".mm", ".metal"};
		size_t ProjectCount = 0;
		for (std::sregex_iterator Project(Workspace->begin(), Workspace->end(), ProjectPattern), End; Project != End; ++Project)
		{
			++ProjectCount;
			const auto ProjectFile = Root / (*Project)[1].str();
			std::error_code Error;
			std::filesystem::path ReparsePoint;
			if (ContentStorage::FindReparsePointInPath(Root, ProjectFile.parent_path(), ReparsePoint, Error)) continue;
			if (Error)
			{
				ADD_FAILURE() << ProjectFile.parent_path().string() << ": " << Error.message();
				continue;
			}
			const bool IsProjectFile = std::filesystem::is_regular_file(ProjectFile, Error);
			if (Error || !IsProjectFile)
			{
				ADD_FAILURE() << ProjectFile.string() << ": " << (Error ? Error.message() : "not a regular project file");
				continue;
			}
			for (const char* Subtree : {"Shaders", "Source", "Tests", "Plugins"})
			{
				const auto Directory = ProjectFile.parent_path() / Subtree;
				struct FSourceVisitor final : IPlatformFile::FDirectoryVisitor
				{
					std::function<void(const FFilePath&)> OnFile;
					auto ShouldVisitLeafPathname(std::string_view Name) -> bool override
					{
						return !Name.starts_with('.') && Name != "ThirdParty" && Name != "Binaries"
							&& Name != "Build" && Name != "Intermediate";
					}
					auto Visit(const FFilePath& File, bool bIsDirectory) -> bool override
					{
						if (!bIsDirectory) OnFile(File);
						return true;
					}
				} Visitor;
				Visitor.OnFile = [&](const FFilePath& File)
				{
					if (!Extensions.contains(File.extension().string())) return;
					const auto Path = File.lexically_relative(Root).generic_string();
					const auto Source = FFileHelper::LoadFileToString(File);
					if (!Source)
					{
						ADD_FAILURE() << File.string() << ": " << Source.error().GetMessage();
						return;
					}
					if (!(Source->contains("vk") && Source->contains("binding")) && !Source->contains("register") && !Source->contains("[[")) return;
					for (const auto& [Position, Token] : FindFixedResourceLocations(*Source))
					{
						std::string Test;
						for (auto CasePosition = Source->find("TEST"); CasePosition != std::string::npos && CasePosition < Position; CasePosition = Source->find("TEST", CasePosition + 1))
						{
							std::smatch Case;
							if (std::regex_search(Source->begin() + CasePosition, Source->end(), Case, TestPattern, std::regex_constants::match_continuous))
								Test = Case[1].str() + "." + Case[2].str();
						}
						const auto Exception = std::ranges::find_if(Exceptions, [&](const auto& E) { return E.Path == Path && E.Test == Test; });
						const auto Line = 1 + std::count(Source->begin(), Source->begin() + Position, '\n');
						EXPECT_NE(Exception, Exceptions.end()) << Path << ':' << Line << " unapproved fixed resource location";
						if (Exception != Exceptions.end()) Exception->Observed.push_back(Token);
					}
				};
				auto& Files = IFileManager::Get();
				if (Files.DirectoryExists(Directory))
					EXPECT_TRUE(Files.IterateDirectoryRecursively(Directory, Visitor)) << Directory.string();
			}
		}
		EXPECT_GT(ProjectCount, 0u);
		for (auto& Exception : Exceptions)
		{
			EXPECT_FALSE(Exception.Reason.empty());
			std::ranges::sort(Exception.Tokens);
			std::ranges::sort(Exception.Observed);
			EXPECT_EQ(Exception.Observed, Exception.Tokens) << Exception.Path << ' ' << Exception.Test
				<< ": stale or changed exception: " << Exception.Reason;
		}
		// Exercise alternate syntax without adding fixed-layout fixture declarations.
		const std::string Probes = "vk" " :: binding \n ( 7, 3 ) : reg" "ister ( t9, space2 ) Value[" "[ texture ( 5 ) ]]";
		std::vector<std::string> Tokens;
		for (const auto& [Position, Token] : FindFixedResourceLocations(Probes)) Tokens.push_back(Token);
		EXPECT_EQ(Tokens, (std::vector<std::string>{"v:7,3", "r:t9,space2", "m:texture:5"}));
	}

	TEST_F(FShaderReflectionTests, PooledSessionsDoNotCrossThreadLifetimes)
	{
		FSlangGlobalSessionPool Pool;
		slang::IGlobalSession* FirstSession = nullptr;
		slang::IGlobalSession* NextSession = nullptr;
		std::thread First([&] {
			auto Lease = Pool.Acquire();
			FirstSession = Lease.operator->();
		});
		First.join();
		std::thread Next([&] {
			auto Lease = Pool.Acquire();
			NextSession = Lease.operator->();
		});
		Next.join();
		// std::thread::id can be recycled after join; this is still a new thread.
		EXPECT_NE(FirstSession, NextSession);
	}

	TEST_F(FShaderReflectionTests, PooledSessionsSurviveResolverChurnAndConcurrentReflection)
	{
		constexpr std::string_view Source = R"(
Texture2D<float4> Inputs[2];
SamplerState InputSamplers[2];
RWStructuredBuffer<uint> Output;
[shader("compute")]
[numthreads(2, 1, 1)]
void ComputeMain(uint3 id : SV_DispatchThreadID)
{
    Output[id.x] = uint(Inputs[id.x].SampleLevel(InputSamplers[id.x], float2(0.5, 0.5), 0).r * 255);
}
)";
		FSlangShaderCompiler Compiler;
		// Exceed the pool's four idle slots, then repeat to cover warm reuse
		// across resolver destruction without turning this into a stress benchmark.
		constexpr uint32 WorkerCount = 6;
		constexpr uint32 IterationCount = 3;
		std::barrier Start(WorkerCount);
		std::vector<std::future<std::string>> Workers;
		for (uint32 Worker = 0; Worker < WorkerCount; ++Worker)
			Workers.push_back(std::async(std::launch::async, [&] {
				FShaderCompileOptions Options(VulkanShaderTarget);
				Options.VirtualShaderPath = "/Unit/SessionLifetime";
				Options.EntryPoints = {"ComputeMain"};
				Options.Frequencies = {EShaderFrequency::Compute};
				Start.arrive_and_wait();
				for (uint32 Iteration = 0; Iteration < IterationCount; ++Iteration)
				{
					{
						FSlangShaderDependencyResolver Resolver;
						std::vector<std::string> Dependencies;
						const auto Resolved = Resolver.ResolveSource("SessionLifetime", "/Unit/SessionLifetime.slang", Source, Options, Dependencies);
						if (!Resolved) return std::string(Resolved.error());
					}
					const auto Result = Compiler.CompileSource("SessionLifetime", "/Unit/SessionLifetime.slang", Source, Options);
					if (!Result) return FormatShaderCompilerErrors(Result.Errors);
					if (Result.CompiledShaders.size() != 1 || Result.CompiledShaders.front().GetShaderCode()->Descriptors.size() != 3)
						return std::string("Reflection lost resource bindings after resolver destruction.");
				}
				return std::string{};
			}));
		for (auto& Worker : Workers) EXPECT_EQ(Worker.get(), "");
	}

	TEST_F(FShaderReflectionTests, CompilerSessionsSurviveSequentialWorkerLifetimes)
	{
		FSlangShaderCompiler Compiler;
		const auto Path = (std::filesystem::path(DURIN_TEST_DATA_DIR) / "StorageResources.slang").string();
		FShaderCompileOptions Options(VulkanShaderTarget);
		Options.EntryPoints = {"fragmentMain"};
		Options.Frequencies = {EShaderFrequency::Fragment};
		for (uint32 Iteration = 0; Iteration < 16; ++Iteration)
		{
			SCOPED_TRACE(Iteration);
			FShaderCompilerResult Output;
			std::exception_ptr Failure;
			std::thread Worker([&] {
				try { Output = Compiler.Compile(Path, Options); }
				catch (...) { Failure = std::current_exception(); }
			});
			Worker.join();
			if (Failure) std::rethrow_exception(Failure);
			ASSERT_TRUE(Output) << FormatShaderCompilerErrors(Output.Errors);
			ASSERT_EQ(Output.CompiledShaders.size(), 1u);
			EXPECT_FALSE(Output.CompiledShaders.front().GetShaderCode()->Descriptors.empty());
		}
	}

	TEST_F(FShaderReflectionTests, ByteAddressAndTexelSlotsPreserveRolesAndNumericClass)
	{
		FShaderCompileOptions Options(VulkanShaderTarget);
		Options.EntryPoints = {"computeMain"};
		Options.Frequencies = {EShaderFrequency::Compute};
		FSlangShaderCompiler Compiler;
		const auto Bytes = Compiler.CompileSource("Bytes", "/Unit/Bytes.slang", R"(
			ByteAddressBuffer Input;
			RWByteAddressBuffer Output;
			[shader("compute")] [numthreads(1,1,1)]
			void computeMain() { Output.Store(0, Input.Load(0)); }
		)", Options);
		ASSERT_TRUE(Bytes) << FormatShaderCompilerErrors(Bytes.Errors);
		const auto& Bindings = Bytes.CompiledShaders.front().GetShaderCode()->Descriptors;
		ASSERT_EQ(Bindings.size(), 2u);
		EXPECT_EQ(Bindings[0].Type, ERHIBindingType::BufferSRV);
		EXPECT_EQ(Bindings[1].Type, ERHIBindingType::BufferUAV);
		const auto Texels = Compiler.CompileSource("Texels", "/Unit/Texels.slang", R"(
			Buffer<float4> Input;
			RWBuffer<uint> Output;
			[shader("compute")] [numthreads(1,1,1)]
			void computeMain() { Output[0] = uint(Input[0].x); }
		)", Options);
		ASSERT_TRUE(Texels) << FormatShaderCompilerErrors(Texels.Errors);
		const auto& Slots = Texels.CompiledShaders.front().GetShaderCode()->Descriptors;
		ASSERT_EQ(Slots.size(), 2u);
		EXPECT_EQ(Slots[0].Type, ERHIBindingType::TexelBufferSRV);
		EXPECT_EQ(Slots[0].ResourceShape, EShaderResourceShape::TexelFloat);
		EXPECT_EQ(Slots[1].Type, ERHIBindingType::TexelBufferUAV);
		EXPECT_EQ(Slots[1].ResourceShape, EShaderResourceShape::TexelUInt);
	}

	TEST_F(FShaderReflectionTests, ReflectsStorageBuffersAndImages)
	{
		const std::filesystem::path ShaderPath = std::filesystem::path(DURIN_TEST_DATA_DIR) / "StorageResources.slang";
		FShaderCompileOptions Options(VulkanShaderTarget);
		Options.EntryPoints = {"fragmentMain"};
		Options.Frequencies = {EShaderFrequency::Fragment};

		FSlangShaderCompiler Compiler;
		const FShaderCompilerResult Output = Compiler.Compile(ShaderPath.string(), Options);
		ASSERT_TRUE(Output) << FormatShaderCompilerErrors(Output.Errors);
		ASSERT_EQ(Output.CompiledShaders.size(), 1u);

		const auto& Bindings = Output.CompiledShaders[0].GetShaderCode()->Descriptors;
		ASSERT_EQ(Bindings.size(), 3u);
		EXPECT_EQ(FindBinding(Output.CompiledShaders[0], "ReadBuffer"), &Bindings[0]);
		EXPECT_EQ(Bindings[0].Type, ERHIBindingType::BufferSRV);
		EXPECT_EQ(FindBinding(Output.CompiledShaders[0], "WriteBuffer"), &Bindings[1]);
		EXPECT_EQ(Bindings[1].Type, ERHIBindingType::BufferUAV);
		EXPECT_EQ(FindBinding(Output.CompiledShaders[0], "OutputImage"), &Bindings[2]);
		EXPECT_EQ(Bindings[2].Type, ERHIBindingType::StorageImage);
	}

    TEST_F(FShaderReflectionTests, FiniteEditorProgramsRetainOptimizedAllocationsThroughLibraryReplay)
    {
        for (const auto Program : {"ImGui", "TexturePreview"}) {
            SCOPED_TRACE(Program);
            FShaderCompileOptions Options(VulkanShaderTarget);
            Options.VirtualShaderPath = std::format("/Engine/{}", Program);
            Options.EntryPoints = {"VertexMain", "FragmentMain"};
            Options.Frequencies = {EShaderFrequency::Vertex, EShaderFrequency::Fragment};
            FShaderType Policy("Vertex", Options.VirtualShaderPath, EShaderFrequency::Vertex, "VertexMain");
            FShaderType Pixel("pixel", Options.VirtualShaderPath, EShaderFrequency::Fragment, "FragmentMain");
            Policy.ApplyParameterCompilationEnvironment(Options);
            const auto Output = FSlangShaderCompiler().Compile(
                (std::filesystem::path(DURIN_ENGINE_SHADER_SOURCE_DIR) / std::format("{}.slang", Program)).string(), Options);
            ASSERT_TRUE(Output) << FormatShaderCompilerErrors(Output.Errors);
            ASSERT_EQ(Output.CompiledShaders.size(), 2u);
            const bool ImGui = std::string_view(Program) == "ImGui";
            EXPECT_EQ(Output.CompiledShaders[0].GetShaderCode()->Descriptors.size(), ImGui ? 1u : 0u);
            EXPECT_EQ(Output.CompiledShaders[1].GetShaderCode()->Descriptors.size(), ImGui ? 2u : 3u);
            FShaderRuntimeRequest Request{.TargetPlatform = EShaderTargetPlatform::Win64,
                .TargetProfile = EShaderTargetProfile::EditorValidation, .Category = EShaderRuntimeRequestCategory::FeatureProgram,
                .Owner = "FiniteEditorAllocationTest", .Name = Program,
                .Members = {{"Vertex", "VertexMain", EShaderFrequency::Vertex}, {"pixel", "FragmentMain", EShaderFrequency::Fragment}}};
            const FShaderCookedLibraryRecord Record{Request, {.HashLow = 1}, Output, {&Policy, &Pixel}};
            FByteBuffer Bytes;
            ASSERT_TRUE(EncodeShaderCookedLibrary(EShaderTargetPlatform::Win64, EShaderTargetProfile::EditorValidation, std::span(&Record, 1), Bytes));
            FShaderCookedLibrary Library;
            ASSERT_TRUE(Testing::OpenShaderLibrary(Bytes, EShaderTargetPlatform::Win64,
                EShaderTargetProfile::EditorValidation, std::span(&Request, 1), Library));
            FCookedShaderMapContent ReplayContent;
            auto& Replay = ReplayContent.Stages;
            ASSERT_TRUE(Library.LoadContent(Request, ReplayContent));
            ASSERT_EQ(Replay.size(), 2u);
            for (size_t Index = 0; Index < 2; ++Index)
                EXPECT_EQ(Replay[Index]->Descriptors, Output.CompiledShaders[Index].GetShaderCode()->Descriptors);
            FShaderCookedLibrary WrongProfile;
            EXPECT_FALSE(Testing::OpenShaderLibrary(Bytes, EShaderTargetPlatform::Win64,
                EShaderTargetProfile::Game, {}, WrongProfile));
        }
    }

	TEST_F(FShaderReflectionTests, TexturePreviewCompilesWithMaterialNormalDecoder)
	{
		const auto ShaderPath = std::filesystem::path(DURIN_ENGINE_SHADER_SOURCE_DIR)
			/ "TexturePreview.slang";
		FShaderCompileOptions Options(VulkanShaderTarget);
		Options.VirtualShaderPath = "/Engine/TexturePreview";
		Options.EntryPoints = {"VertexMain", "FragmentMain"};
		Options.Frequencies = {EShaderFrequency::Vertex, EShaderFrequency::Fragment};
		FSlangShaderCompiler Compiler;
		const auto Output = Compiler.Compile(ShaderPath.string(), Options);
		ASSERT_TRUE(Output) << FormatShaderCompilerErrors(Output.Errors);
		ASSERT_EQ(Output.CompiledShaders.size(), 2u);
		EXPECT_TRUE(Output.CompiledShaders[0].GetShaderCode()->Descriptors.empty());
		const auto& Fragment = Output.CompiledShaders[1].GetShaderCode();
		ASSERT_EQ(Fragment->Descriptors.size(), 3u);
		ExpectResource(Output.CompiledShaders[1], "PreviewTexture", ERHIBindingType::Texture, EShaderStageFlags::Fragment);
		ExpectResource(Output.CompiledShaders[1], "PreviewSampler", ERHIBindingType::Sampler, EShaderStageFlags::Fragment);
		ExpectResource(Output.CompiledShaders[1], "PreviewSettings", ERHIBindingType::UniformBuffer, EShaderStageFlags::Fragment);
	}

#if defined(__APPLE__)
	TEST_F(FShaderReflectionTests, MetalLowersTexelBuffersToNativeTextureSlots)
	{
		constexpr auto Source = R"(
			Buffer<float4> Colors;
			RWBuffer<uint> Indices;
			RWStructuredBuffer<uint> Result;
			[shader("compute")] [numthreads(1,1,1)]
			void readMain() { Result[0] = uint(Colors[0].x); }
			[shader("compute")] [numthreads(1,1,1)]
			void writeMain() { Indices[0] = 42; }
		)";
		FSlangShaderCompiler Compiler;
		for (const auto& [Entry, Resource] : {std::pair{"readMain", "Colors"}, std::pair{"writeMain", "Indices"}})
		{
			SCOPED_TRACE(Entry);
			FShaderCompileOptions Options(MetalShaderTarget);
			Options.EntryPoints = {Entry};
			Options.Frequencies = {EShaderFrequency::Compute};
			const auto Output = Compiler.CompileSource("Texels", "/Unit/Texels.slang", Source, Options);
			ASSERT_TRUE(Output) << FormatShaderCompilerErrors(Output.Errors);
			const auto& Shader = Output.CompiledShaders.at(0).GetShaderCode();
			const std::string_view MSL(reinterpret_cast<const char*>(Shader.GetCode().data()), Shader.GetCode().size());
			EXPECT_TRUE(MSL.contains("texture_buffer<")) << MSL;
			const auto Map = ShaderFormat::DecodeMetalMetadata(Shader->Frequency, Shader->PlatformData.GetBytes());
			ASSERT_TRUE(Map);
			const auto Role = std::string_view(Resource) == "Colors" ? ERHIBindingType::TexelBufferSRV : ERHIBindingType::TexelBufferUAV;
			const auto It = std::ranges::find(Map->Bindings, Role, &FMetalShaderBinding::Type);
			ASSERT_NE(It, Map->Bindings.end());
			const auto* Logical = FindBinding(Output.CompiledShaders[0], Resource);
			ASSERT_NE(Logical, nullptr);
			EXPECT_EQ(It->SetIndex, Logical->SetIndex);
			EXPECT_EQ(It->BindingIndex, Logical->BindingIndex);
			EXPECT_EQ(It->Slot, 0u);
			EXPECT_EQ(Logical->ResourceShape, Role == ERHIBindingType::TexelBufferSRV
				? EShaderResourceShape::TexelFloat : EShaderResourceShape::TexelUInt);
		}
	}

	TEST_F(FShaderReflectionTests, MetalIsolatesNamesFromBuiltinsAndAddressSpaces)
	{
		constexpr auto Source = R"(
[noinline]
bool isfinite(float x) { return !isinf(x) && !isnan(x); }
[shader("fragment")]
float4 FragmentMain(float4 p : SV_Position) : SV_Target
{
    float3 device = p.xyz * p.w;
    return float4(device.x, isfinite(device.y) ? device.y : 0.0, device.z, p.w);
}
)";
		FShaderCompileOptions Options(MetalShaderTarget);
		Options.VirtualShaderPath = "/Unit/MetalHelperNames";
		Options.EntryPoints = {"FragmentMain"};
		Options.Frequencies = {EShaderFrequency::Fragment};
		const auto Output = FSlangShaderCompiler().CompileSource(
			"MetalHelperNames", "/Unit/MetalHelperNames.slang", Source, Options);
		ASSERT_TRUE(Output) << FormatShaderCompilerErrors(Output.Errors);
		ASSERT_EQ(Output.CompiledShaders.size(), 1u);
		const auto& Shader = Output.CompiledShaders.front().GetShaderCode();
		const std::string_view Msl(reinterpret_cast<const char*>(Shader.GetCode().data()), Shader.GetCode().size());
		EXPECT_FALSE(Msl.contains("bool isfinite(")) << Msl;
		EXPECT_FALSE(Msl.contains("float3 device ")) << Msl;
	}

	TEST_F(FShaderReflectionTests, MetalTexturePreviewCarriesCheckedNativeBindings)
	{
		const auto ShaderPath = std::filesystem::path(DURIN_ENGINE_SHADER_SOURCE_DIR)
			/ "TexturePreview.slang";
		FShaderCompileOptions Options(MetalShaderTarget);
		Options.VirtualShaderPath = "/Engine/TexturePreview";
		Options.EntryPoints = {"VertexMain", "FragmentMain"};
		Options.Frequencies = {EShaderFrequency::Vertex, EShaderFrequency::Fragment};
		const auto Output = FSlangShaderCompiler().Compile(ShaderPath.string(), Options);
		ASSERT_TRUE(Output) << FormatShaderCompilerErrors(Output.Errors);
		ASSERT_EQ(Output.CompiledShaders.size(), 2u);
		for (const auto& Stage : Output.CompiledShaders)
		{
			const auto& Shader = Stage.GetShaderCode();
			EXPECT_EQ(Shader.GetTarget(), MetalShaderTarget);
			EXPECT_EQ(Shader.GetCodeFormat(), EShaderCodeFormat::MslSource);
			EXPECT_EQ(Shader->BinaryEntryPoint, "main0");
			ASSERT_TRUE(!Shader.GetCode().IsEmpty());
			const std::string_view Source(reinterpret_cast<const char*>(Shader.GetCode().data()),
				Shader.GetCode().size());
			EXPECT_TRUE(Source.contains("#include <metal_stdlib>"));
			EXPECT_NE(ShaderFormat::DecodeMetalMetadata(Shader->Frequency, Shader->PlatformData.GetBytes())->Identity, FXxHash128{});
		}
		const auto& Fragment = Output.CompiledShaders[1].GetShaderCode();
		ASSERT_EQ(ShaderFormat::DecodeMetalMetadata(Fragment->Frequency, Fragment->PlatformData.GetBytes())->Bindings.size(), 3u);
        const auto Native = ShaderFormat::DecodeMetalMetadata(Fragment->Frequency, Fragment->PlatformData.GetBytes());
        ASSERT_TRUE(Native);
        for (const auto& Resource : Fragment->Descriptors) {
            const auto Match = std::ranges::find_if(Native->Bindings, [&](const auto& Binding) {
                return Binding.SetIndex == Resource.SetIndex && Binding.BindingIndex == Resource.BindingIndex;
            });
            ASSERT_NE(Match, Native->Bindings.end());
            EXPECT_EQ(Match->Type, Resource.Type);
            EXPECT_EQ(Match->Count, Resource.ArraySize);
        }
	}

	TEST_F(FShaderReflectionTests, MetalComputeReservesArraySlots)
	{
		constexpr std::string_view Source = R"(
[[vk::binding(0, 0)]] Texture2D<float4> Inputs[2];
[[vk::binding(1, 0)]] SamplerState InputSamplers[2];
[[vk::binding(2, 0)]] RWStructuredBuffer<uint> Output;
[shader("compute")]
[numthreads(2, 1, 1)]
void ComputeMain(uint3 id : SV_DispatchThreadID)
{
    Output[id.x] = uint(Inputs[id.x].SampleLevel(InputSamplers[id.x], float2(0.5, 0.5), 0).r * 255);
}
)";
		FShaderCompileOptions Options(MetalShaderTarget);
		Options.VirtualShaderPath = "/Unit/MetalBindingArrays";
		Options.EntryPoints = {"ComputeMain"};
		Options.Frequencies = {EShaderFrequency::Compute};
		const auto Output = FSlangShaderCompiler().CompileSource(
			"MetalBindingArrays", "/Unit/MetalBindingArrays.slang", Source, Options);
		ASSERT_TRUE(Output) << FormatShaderCompilerErrors(Output.Errors);
		ASSERT_EQ(Output.CompiledShaders.size(), 1u);
		const auto& Shader = Output.CompiledShaders[0].GetShaderCode();
		ASSERT_EQ(ShaderFormat::DecodeMetalMetadata(Shader->Frequency, Shader->PlatformData.GetBytes())->Bindings.size(), 3u);
		EXPECT_EQ(Shader->ComputeThreadGroupSize,
			(std::array<uint32, 3>{2, 1, 1}));
		EXPECT_EQ(ShaderFormat::DecodeMetalMetadata(Shader->Frequency, Shader->PlatformData.GetBytes())->Bindings[0], (FMetalShaderBinding{0, 0, ERHIBindingType::Texture, 0, 2}));
		EXPECT_EQ(ShaderFormat::DecodeMetalMetadata(Shader->Frequency, Shader->PlatformData.GetBytes())->Bindings[1], (FMetalShaderBinding{0, 1, ERHIBindingType::Sampler, 0, 2}));
		EXPECT_EQ(ShaderFormat::DecodeMetalMetadata(Shader->Frequency, Shader->PlatformData.GetBytes())->Bindings[2], (FMetalShaderBinding{0, 2, ERHIBindingType::BufferUAV, 0, 1}));
	}
#endif

	TEST_F(FShaderReflectionTests, VolumetricCloudPublishesMatchedSpatialBindingsAndRgba16Output)
	{
		const std::filesystem::path ShaderPath =
			std::filesystem::path(DURIN_ENGINE_SHADER_SOURCE_DIR)
			/ "VolumetricCloud.slang";
		FShaderCompileOptions Options(VulkanShaderTarget);
		Options.VirtualShaderPath = "/Engine/VolumetricCloud";
		Options.EntryPoints = {"VertexMain", "CloudFragmentMain", "CloudComputeMain"};
		Options.Frequencies = {EShaderFrequency::Vertex, EShaderFrequency::Fragment, EShaderFrequency::Compute};

		FSlangShaderCompiler Compiler;
		const FShaderCompilerResult Output =
			Compiler.Compile(ShaderPath.string(), Options);
		ASSERT_TRUE(Output) << FormatShaderCompilerErrors(Output.Errors);
		ASSERT_EQ(Output.CompiledShaders.size(), 3u);
		const FShaderCode& Vertex = Output.CompiledShaders[0].GetShaderCode();
		const FShaderCode& Fragment = Output.CompiledShaders[1].GetShaderCode();
		const FShaderCode& Compute = Output.CompiledShaders[2].GetShaderCode();
		EXPECT_TRUE(Vertex->Descriptors.empty());
		ASSERT_EQ(Fragment->Descriptors.size(), 6u);
		ASSERT_EQ(Compute->Descriptors.size(), 7u);

		for (const FShaderCode* Shader : {&Fragment, &Compute})
		{
			const EShaderStageFlags Stage = Shader == &Fragment ? EShaderStageFlags::Fragment : EShaderStageFlags::Compute;
			ExpectResource(Output.CompiledShaders[Shader == &Fragment ? 1 : 2], "BaseDensity", ERHIBindingType::Texture, Stage);
			ExpectResource(Output.CompiledShaders[Shader == &Fragment ? 1 : 2], "DetailDensity", ERHIBindingType::Texture, Stage);
			ExpectResource(Output.CompiledShaders[Shader == &Fragment ? 1 : 2], "WeatherTexture", ERHIBindingType::Texture, Stage);
			ExpectResource(Output.CompiledShaders[Shader == &Fragment ? 1 : 2], "SceneDepth", ERHIBindingType::Texture, Stage);
			ExpectResource(Output.CompiledShaders[Shader == &Fragment ? 1 : 2], "DensitySampler", ERHIBindingType::Sampler, Stage);
			ExpectResource(Output.CompiledShaders[Shader == &Fragment ? 1 : 2], "Params", ERHIBindingType::UniformBuffer, Stage);
		}
		ExpectResource(Output.CompiledShaders[2], "CloudOutput", ERHIBindingType::StorageImage, EShaderStageFlags::Compute);
		constexpr uint32 SpirvImageFormatRgba16f = 2;
		EXPECT_TRUE(GetSpirvImageFormats(Compute).contains(
			SpirvImageFormatRgba16f
		));
	}

	TEST_F(FShaderReflectionTests, VolumetricCloudShadowPublishesMatchedLightSpaceBindings)
	{
		const std::filesystem::path ShaderPath =
			std::filesystem::path(DURIN_ENGINE_SHADER_SOURCE_DIR)
			/ "VolumetricCloudShadow.slang";
		FShaderCompileOptions Options(VulkanShaderTarget);
		Options.VirtualShaderPath = "/Engine/VolumetricCloudShadow";
		Options.EntryPoints = {"VertexMain", "CloudVisibilityFragmentMain", "CloudVisibilityComputeMain"};
		Options.Frequencies = {EShaderFrequency::Vertex, EShaderFrequency::Fragment, EShaderFrequency::Compute};
		FSlangShaderCompiler Compiler;
		const FShaderCompilerResult Output = Compiler.Compile(
			ShaderPath.string(), Options
		);
		ASSERT_TRUE(Output) << FormatShaderCompilerErrors(Output.Errors);
		ASSERT_EQ(Output.CompiledShaders.size(), 3u);
		const FShaderCode& Fragment = Output.CompiledShaders[1].GetShaderCode();
		const FShaderCode& Compute = Output.CompiledShaders[2].GetShaderCode();
		ASSERT_EQ(Fragment->Descriptors.size(), 5u);
		ASSERT_EQ(Compute->Descriptors.size(), 6u);
		for (const FShaderCode* Shader : {&Fragment, &Compute})
		{
			const EShaderStageFlags Stage = Shader == &Fragment ? EShaderStageFlags::Fragment : EShaderStageFlags::Compute;
			const std::array<const char*, 3> Textures{
				"BaseDensity", "DetailDensity", "WeatherTexture"
			};
			for (uint32 Index = 0; Index < Textures.size(); ++Index)
				ExpectResource(Output.CompiledShaders[Shader == &Fragment ? 1 : 2], Textures[Index], ERHIBindingType::Texture, Stage);
			ExpectResource(Output.CompiledShaders[Shader == &Fragment ? 1 : 2], "DensitySampler", ERHIBindingType::Sampler, Stage);
			ExpectResource(Output.CompiledShaders[Shader == &Fragment ? 1 : 2], "Params", ERHIBindingType::UniformBuffer, Stage);
		}
		ExpectResource(Output.CompiledShaders[2], "CloudVisibilityOutput", ERHIBindingType::StorageImage, EShaderStageFlags::Compute);
	}

	TEST_F(FShaderReflectionTests, VolumetricCloudCompositePublishesDepthAwareReconstructionBindings)
	{
		const std::filesystem::path ShaderPath =
			std::filesystem::path(DURIN_ENGINE_SHADER_SOURCE_DIR)
			/ "VolumetricCloudComposite.slang";
		FShaderCompileOptions Options(VulkanShaderTarget);
		Options.VirtualShaderPath = "/Engine/VolumetricCloudComposite";
		Options.EntryPoints = {"VertexMain", "FragmentMain"};
		Options.Frequencies = {
			EShaderFrequency::Vertex, EShaderFrequency::Fragment
		};
		FSlangShaderCompiler Compiler;
		const FShaderCompilerResult Output = Compiler.Compile(ShaderPath.string(), Options);
		ASSERT_TRUE(Output) << FormatShaderCompilerErrors(Output.Errors);
		ASSERT_EQ(Output.CompiledShaders.size(), 2u);
		EXPECT_TRUE(Output.CompiledShaders[0].GetShaderCode()->Descriptors.empty());
		const FShaderCode& Fragment = Output.CompiledShaders[1].GetShaderCode();
		ASSERT_EQ(Fragment->Descriptors.size(), 5u);
		ExpectResource(Output.CompiledShaders[1], "SceneColorTexture", ERHIBindingType::Texture, EShaderStageFlags::Fragment);
		ExpectResource(Output.CompiledShaders[1], "CloudTexture", ERHIBindingType::Texture, EShaderStageFlags::Fragment);
		ExpectResource(Output.CompiledShaders[1], "SceneDepthTexture", ERHIBindingType::Texture, EShaderStageFlags::Fragment);
		ExpectResource(Output.CompiledShaders[1], "DebugTexture", ERHIBindingType::Texture, EShaderStageFlags::Fragment);
		ExpectResource(Output.CompiledShaders[1], "Params", ERHIBindingType::UniformBuffer, EShaderStageFlags::Fragment);
	}

	TEST_F(FShaderReflectionTests, VolumetricCloudTemporalPublishesTypedHistoryBindings)
	{
		const std::filesystem::path ShaderPath =
			std::filesystem::path(DURIN_ENGINE_SHADER_SOURCE_DIR)
			/ "VolumetricCloudTemporal.slang";
		FShaderCompileOptions Options(VulkanShaderTarget);
		Options.VirtualShaderPath = "/Engine/VolumetricCloudTemporal";
		Options.EntryPoints = {"VertexMain", "FragmentMain"};
		Options.Frequencies = {
			EShaderFrequency::Vertex, EShaderFrequency::Fragment
		};
		FSlangShaderCompiler Compiler;
		const FShaderCompilerResult Output = Compiler.Compile(ShaderPath.string(), Options);
		ASSERT_TRUE(Output) << FormatShaderCompilerErrors(Output.Errors);
		ASSERT_EQ(Output.CompiledShaders.size(), 2u);
		EXPECT_TRUE(Output.CompiledShaders[0].GetShaderCode()->Descriptors.empty());
		const FShaderCode& Fragment = Output.CompiledShaders[1].GetShaderCode();
		ASSERT_EQ(Fragment->Descriptors.size(), 4u);
		ExpectResource(Output.CompiledShaders[1], "CurrentCloud", ERHIBindingType::Texture, EShaderStageFlags::Fragment);
		ExpectResource(Output.CompiledShaders[1], "PreviousCloud", ERHIBindingType::Texture, EShaderStageFlags::Fragment);
		ExpectResource(Output.CompiledShaders[1], "HistorySampler", ERHIBindingType::Sampler, EShaderStageFlags::Fragment);
		ExpectResource(Output.CompiledShaders[1], "Params", ERHIBindingType::UniformBuffer, EShaderStageFlags::Fragment);
	}

	TEST_F(FShaderReflectionTests, FragmentDepthOutputCompilesWithoutPipelineBindings)
	{
		const std::filesystem::path ShaderPath = std::filesystem::path(DURIN_TEST_DATA_DIR) / "FragmentDepth.slang";
		FShaderCompileOptions Options(VulkanShaderTarget);
		Options.EntryPoints = {"fragmentMain"};
		Options.Frequencies = {EShaderFrequency::Fragment};

		FSlangShaderCompiler Compiler;
		const FShaderCompilerResult Output = Compiler.Compile(ShaderPath.string(), Options);
		ASSERT_TRUE(Output) << FormatShaderCompilerErrors(Output.Errors);
		ASSERT_EQ(Output.CompiledShaders.size(), 1u);

		const FShaderCode& Shader = Output.CompiledShaders[0].GetShaderCode();
		EXPECT_EQ(Shader->Frequency, EShaderFrequency::Fragment);
		EXPECT_FALSE(Shader.GetCode().IsEmpty());
		EXPECT_TRUE(Shader->Descriptors.empty());
	}

	TEST_F(FShaderReflectionTests, MeshVertexShaderPreservesVertexAbi)
	{
		const std::filesystem::path ShaderPath =
			std::filesystem::path(DURIN_ENGINE_SHADER_SOURCE_DIR)
			/ "StaticMeshBasePass.slang";
		FShaderCompileOptions Options(VulkanShaderTarget);
		Options.VirtualShaderPath = "/Engine/StaticMeshBasePass";
		Options.EntryPoints = {"VertexMain"};
		Options.Frequencies = {
			EShaderFrequency::Vertex
		};

		FSlangShaderCompiler Compiler;
		const FShaderCompilerResult Output =
			Compiler.Compile(ShaderPath.string(), Options);
		ASSERT_TRUE(Output) << FormatShaderCompilerErrors(Output.Errors);
		ASSERT_EQ(Output.CompiledShaders.size(), 1u);
		const FShaderCode& VertexShader =
			Output.CompiledShaders[0].GetShaderCode();

		EXPECT_EQ(VertexShader->SourceEntryPoint, "VertexMain");
		EXPECT_EQ(VertexShader->BinaryEntryPoint, "main");
		EXPECT_EQ(
			GetSpirvInputLocations(VertexShader),
			(std::set<uint32>{0, 1, 2, 3, 4, 5, 6, 7, 8})
		);

		ASSERT_EQ(VertexShader->Descriptors.size(), 4u);
		for (const auto Name : {"MaterialView", "GPUScenePrimitiveSceneData", "GPUSceneInstanceSceneData",
			"GPUSceneInstancePayloadData"}) {
			const auto* Binding = FindBinding(Output.CompiledShaders[0], Name);
			ASSERT_NE(Binding, nullptr) << Name;
			EXPECT_EQ(Binding->StaticUniform.Slot, ERHIUniformBufferStaticSlot::Count);
			EXPECT_EQ(Binding->Type, std::string_view(Name) == "MaterialView" ? ERHIBindingType::UniformBuffer : ERHIBindingType::BufferSRV);
			EXPECT_EQ(Binding->ArraySize, 1u);
			EXPECT_EQ(Binding->StageFlags, EShaderStageFlags::Vertex);
		}
	}

    TEST_F(FShaderReflectionTests, RegisteredGraphicsIsolatesIndependentStageAllocations)
    {
        FSlangShaderCompiler Compiler;
        FShaderCompileOptions VertexOptions(VulkanShaderTarget), FragmentOptions(VulkanShaderTarget);
        VertexOptions.Target = FragmentOptions.Target = VulkanShaderTarget;
        VertexOptions.EntryPoints = {"Main"}; FragmentOptions.EntryPoints = {"Main"};
        VertexOptions.Frequencies = {EShaderFrequency::Vertex};
        FragmentOptions.Frequencies = {EShaderFrequency::Fragment};
        FShaderType VertexType("IndependentVertex", "/Unit/Vertex", EShaderFrequency::Vertex, "Main");
        FShaderType FragmentType("IndependentFragment", "/Unit/Fragment", EShaderFrequency::Fragment, "Main");
        VertexType.ApplyParameterCompilationEnvironment(VertexOptions);
        FragmentType.ApplyParameterCompilationEnvironment(FragmentOptions);
        const auto Vertex = Compiler.CompileSource("IndependentVertex", "/Unit/Vertex.slang",
            "struct Data { float4 Position; }; ConstantBuffer<Data> Input; [shader(\"vertex\")] float4 Main() : SV_Position { return Input.Position; }", VertexOptions);
        const auto Fragment = Compiler.CompileSource("IndependentFragment", "/Unit/Fragment.slang",
            "Texture2D<float4> Input; [shader(\"fragment\")] float4 Main() : SV_Target { return Input.Load(int3(0,0,0)); }", FragmentOptions);
        ASSERT_TRUE(Vertex) << FormatShaderCompilerErrors(Vertex.Errors);
        ASSERT_TRUE(Fragment) << FormatShaderCompilerErrors(Fragment.Errors);
        const auto& V = Vertex.CompiledShaders[0].GetShaderCode()->Descriptors;
        const auto& F = Fragment.CompiledShaders[0].GetShaderCode()->Descriptors;
        ASSERT_EQ(V.size(), 1u); ASSERT_EQ(F.size(), 1u);
        EXPECT_EQ(V[0].BindingIndex, F[0].BindingIndex);
        EXPECT_EQ(V[0].SetIndex, 0u);
        EXPECT_EQ(F[0].SetIndex, 1u);
    }

	TEST_F(FShaderReflectionTests, ContactVisibilityUsesCompilerAllocationsAcrossStagesAndCookReplay)
    {
        const auto Path = std::filesystem::path(DURIN_ENGINE_SHADER_SOURCE_DIR) / "ContactShadow.slang";
        auto Loaded = FFileHelper::LoadFileToString(Path);
        ASSERT_TRUE(Loaded);
        std::string Source = *Loaded;
        FShaderCompileOptions Options(VulkanShaderTarget);
        Options.VirtualShaderPath = "/Engine/ContactShadow";
        Options.EntryPoints = {"VertexMain", "ContactVisibilityFragmentMain", "ContactVisibilityComputeMain"};
        Options.Frequencies = {EShaderFrequency::Vertex, EShaderFrequency::Fragment, EShaderFrequency::Compute};
        FShaderType Type("ContactAllocationPolicy", Options.VirtualShaderPath, EShaderFrequency::Fragment, "ContactVisibilityFragmentMain");
        Type.ModifyCompilationEnvironment({}, Options);
        const auto Check = [&](const FShaderCompilerResult& Output) {
            ASSERT_TRUE(Output) << FormatShaderCompilerErrors(Output.Errors);
            ASSERT_EQ(Output.CompiledShaders.size(), 3u);
            EXPECT_TRUE(Output.CompiledShaders[0].GetShaderCode()->Descriptors.empty());
            for (size_t Index : {1u, 2u}) {
                const auto& Shader = Output.CompiledShaders[Index].GetShaderCode();
                EXPECT_EQ(Shader->Descriptors.size(), Index == 1 ? 5u : 6u);
                for (const char* Name : {"GBufferMaterial", "GBufferNormals", "GBufferSurface", "SceneDepth"}) {
                    const auto* Binding = FindBinding(Output.CompiledShaders[Index], Name);
                    ASSERT_NE(Binding, nullptr);
                    EXPECT_EQ(Binding->Type, ERHIBindingType::Texture);
                    EXPECT_EQ(Binding->ResourceShape, EShaderResourceShape::Texture2D);
                }
                const auto* Params = FindBinding(Output.CompiledShaders[Index], "Params");
                ASSERT_NE(Params, nullptr);
                EXPECT_EQ(Params->ConstantBufferSize, 192u);
                EXPECT_NE(Params->LayoutHash, 0u);
                if (Index == 1) EXPECT_EQ(GetSpirvOutputLocations(Shader), (std::set<uint32>{0}));
                else {
                    const auto* Storage = FindBinding(Output.CompiledShaders[Index], "ContactVisibilityOutput");
                    ASSERT_NE(Storage, nullptr);
                    EXPECT_EQ(Storage->Type, ERHIBindingType::StorageImage);
                }
            }
        };
        FSlangShaderCompiler Compiler;
        const auto Original = Compiler.CompileSource("ContactShadow", Path.string(), Source, Options);
        Check(Original);
        ASSERT_TRUE(Original);
        const auto Declaration = Source.find("ConstantBuffer<ContactShadowUniform> Params;");
        ASSERT_NE(Declaration, std::string::npos);
        // Controlled relocation is a test input, never a feature ABI.
        Source.insert(Declaration, "[[vk::binding(11, 2)]] ");
        const auto Relocated = Compiler.CompileSource("ContactShadow", Path.string(), Source, Options);
        Check(Relocated);
        ASSERT_TRUE(Relocated);
        for (size_t Index : {1u, 2u}) {
            const auto* Binding = FindBinding(Relocated.CompiledShaders[Index], "Params");
            ASSERT_NE(Binding, nullptr);
            EXPECT_EQ(Binding->SetIndex, 2u);
            EXPECT_EQ(Binding->BindingIndex, 11u);
            EXPECT_NE(*Binding, *FindBinding(Original.CompiledShaders[Index], "Params"));
        }
        // Carry the actual compiler allocation through shared output and the cooked library.
        auto Shared = Testing::WriteShaderOutput(Options, Relocated);
        ASSERT_FALSE(Shared.GetValues().empty());
        auto Warm = ShaderSharedOutput::Assemble(Options, Shared);
        ASSERT_TRUE(Warm) << FormatShaderCompilerErrors(Warm.Errors);
        for (size_t Index = 0; Index < 3; ++Index)
        {
            const auto& Fresh = Relocated.CompiledShaders[Index];
            const auto& Cached = Warm.CompiledShaders[Index];

            EXPECT_EQ(Cached.GetOutputHash(), Fresh.GetOutputHash());
            if (Index == 0) continue;
            const auto* Params = Cached.GetParameterMap().FindParameterAllocation("Params");
            ASSERT_NE(Params, nullptr);
            EXPECT_EQ(Params->SetIndex, 2u);
            EXPECT_EQ(Params->BaseIndex, 11u);
        }
        FByteBuffer Payload;
        ASSERT_TRUE(ShaderCompiledOutput::Encode(Options, Warm, Payload));
        FShaderCompilerResult Decoded;
        ASSERT_TRUE(ShaderCompiledOutput::Decode(Payload, Options, Decoded));
        FShaderRuntimeRequest Request{.TargetPlatform = EShaderTargetPlatform::Win64,
            .TargetProfile = EShaderTargetProfile::Game, .Category = EShaderRuntimeRequestCategory::GlobalSet,
            .Owner = "ContactAllocationTest", .Name = "Contact.Allocation"};
        for (size_t Index = 0; Index < 3; ++Index)
            Request.Members.push_back({std::format("Contact{}", Index), Options.EntryPoints[Index], Options.Frequencies[Index]});
        struct FReplayParameters {
            FRHITexture* GBufferMaterial; FRHITexture* GBufferNormals; FRHITexture* GBufferSurface;
            FRHITexture* SceneDepth; FRHIUniformBufferRange Params; FRHIUnorderedAccessView* ContactVisibilityOutput;
        };
        const std::array Members{
            MakeShaderParameterMemberMetadata<ERHIBindingType::Texture, FRHITexture*>("GBufferMaterial", offsetof(FReplayParameters, GBufferMaterial)),
            MakeShaderParameterMemberMetadata<ERHIBindingType::Texture, FRHITexture*>("GBufferNormals", offsetof(FReplayParameters, GBufferNormals)),
            MakeShaderParameterMemberMetadata<ERHIBindingType::Texture, FRHITexture*>("GBufferSurface", offsetof(FReplayParameters, GBufferSurface)),
            MakeShaderParameterMemberMetadata<ERHIBindingType::Texture, FRHITexture*>("SceneDepth", offsetof(FReplayParameters, SceneDepth)),
            MakeShaderParameterMemberMetadata<ERHIBindingType::UniformBuffer, FRHIUniformBufferRange>("Params", offsetof(FReplayParameters, Params)),
            MakeShaderParameterMemberMetadata<ERHIBindingType::StorageImage, FRHIUnorderedAccessView*, true>("ContactVisibilityOutput", offsetof(FReplayParameters, ContactVisibilityOutput))};
        const auto Metadata = MakeInlineShaderParametersMetadata<FReplayParameters>("Replay", Members);
        FShaderType First("Contact0", "/Unit/Replay", Options.Frequencies[0], Options.EntryPoints[0]);
        FShaderType Second("Contact1", "/Unit/Replay", Options.Frequencies[1], Options.EntryPoints[1],
            {}, nullptr, nullptr, nullptr, &Metadata);
        FShaderType Third("Contact2", "/Unit/Replay", Options.Frequencies[2], Options.EntryPoints[2],
            {}, nullptr, nullptr, nullptr, &Metadata);
        const std::vector<const FShaderType*> Types{&First, &Second, &Third};
        for (size_t Index : {1u, 2u})
            Request.Members[Index].ParameterSchemaIdentity = (*Types[Index]->GetParameterLayout())->Identity;
        const FShaderCookedLibraryRecord Record{Request, {.HashLow = 17}, Decoded, Types};
        FByteBuffer LibraryBytes;
        ASSERT_TRUE(EncodeShaderCookedLibrary(EShaderTargetPlatform::Win64, EShaderTargetProfile::Game,
            std::span(&Record, 1), LibraryBytes));
        FShaderCookedLibrary Library;
        ASSERT_TRUE(Testing::OpenShaderLibrary(LibraryBytes,
            EShaderTargetPlatform::Win64, EShaderTargetProfile::Game, std::span(&Request, 1), Library));
        FCookedShaderMapContent RuntimeContent;
        auto& Runtime = RuntimeContent.Stages;
        ASSERT_TRUE(Library.LoadContent(Request, RuntimeContent));
        ASSERT_EQ(Runtime.size(), 3u);
        for (size_t Index = 0; Index < 3; ++Index)
            EXPECT_EQ(Runtime[Index]->Descriptors, Relocated.CompiledShaders[Index].GetShaderCode()->Descriptors);
        for (size_t Index : {1u, 2u}) {
            const auto& ReplayType = *Types[Index];
            FShaderMapBase Map;
            const std::array Entries{FShaderMapEntry{{&ReplayType}, 0}};
            auto Result = Map.InitializeSharedContent(Entries, {Runtime[Index]}, Library, std::span(&RuntimeContent.Bindings[Index], 1));
            ASSERT_TRUE(Result) << Result.error();
            const auto Bindings = Map.GetShader(&ReplayType)->GetBindings().GetUniformBuffers();
            const auto Params = std::ranges::find(Bindings, offsetof(FReplayParameters, Params), &FShaderParameterBinding::Offset);
            ASSERT_NE(Params, Bindings.end());
            EXPECT_EQ(Params->SetIndex, 2u); EXPECT_EQ(Params->BindingIndex, 11u);
        }
    }

	TEST_F(FShaderReflectionTests, DeferredDirectionalLightingPublishesNamedInputs)
	{
		const auto Path = std::filesystem::path(DURIN_ENGINE_SHADER_SOURCE_DIR) / "DeferredDirectionalLighting.slang";
		FShaderCompileOptions Options(VulkanShaderTarget);
		Options.VirtualShaderPath = "/Engine/DeferredDirectionalLighting";
		Options.EntryPoints = {"VertexMain", "DirectionalLightMain"};
		Options.Frequencies = {EShaderFrequency::Vertex, EShaderFrequency::Fragment};
		const auto Output = FSlangShaderCompiler().Compile(Path.string(), Options);
		ASSERT_TRUE(Output) << FormatShaderCompilerErrors(Output.Errors);
		ASSERT_EQ(Output.CompiledShaders.size(), 2u);
		const auto& Fragment = Output.CompiledShaders[1].GetShaderCode();
		EXPECT_EQ(GetSpirvOutputLocations(Fragment), (std::set<uint32>{0}));
		ASSERT_EQ(Fragment->Descriptors.size(), 12u);
		for (const auto Name : {"GBufferMaterial", "GBufferNormals", "GBufferSurface", "GBufferModelData", "SceneDepth",
			"DirectionalShadowTexture", "ContactVisibility", "VolumetricCloudVisibility"})
			ExpectResource(Output.CompiledShaders[1], Name, ERHIBindingType::Texture, EShaderStageFlags::Fragment);
		for (const auto Name : {"View", "Lighting", "Directional"})
			ExpectResource(Output.CompiledShaders[1], Name, ERHIBindingType::UniformBuffer, EShaderStageFlags::Fragment);
		EXPECT_EQ(FindBinding(Output.CompiledShaders[1], "DirectionalLights"), nullptr);
		ExpectResource(Output.CompiledShaders[1], "DirectionalShadowSampler", ERHIBindingType::Sampler, EShaderStageFlags::Fragment);
	}

	TEST_F(FShaderReflectionTests, ProductionDeferredDoesNotSampleItsSceneColorAttachment)
	{
		const auto Path = std::filesystem::path(DURIN_ENGINE_SHADER_SOURCE_DIR) / "DeferredProductionLighting.slang";
		FShaderCompileOptions Options(VulkanShaderTarget);
		Options.VirtualShaderPath = "/Engine/DeferredProductionLighting";
		Options.EntryPoints = {"ProductionFragmentMain"};
		Options.Frequencies = {EShaderFrequency::Fragment};
		const auto Output = FSlangShaderCompiler().Compile(Path.string(), Options);
		ASSERT_TRUE(Output) << FormatShaderCompilerErrors(Output.Errors);
		ASSERT_EQ(Output.CompiledShaders.size(), 1u);
		const auto& Fragment = Output.CompiledShaders[0].GetShaderCode();
		for (const auto* Name : {"GBufferMaterial", "GBufferNormals", "GBufferSurface", "GBufferModelData",
			"SceneDepth", "EnvironmentPrefiltered", "EnvironmentBrdfLut", "GroundTruthAmbientOcclusionResolved"})
			ExpectResource(Output.CompiledShaders[0], Name, ERHIBindingType::Texture, EShaderStageFlags::Fragment);
		ExpectResource(Output.CompiledShaders[0], "LocalLights", ERHIBindingType::BufferSRV, EShaderStageFlags::Fragment);
		ExpectResource(Output.CompiledShaders[0], "SkyIrradianceSH", ERHIBindingType::BufferSRV, EShaderStageFlags::Fragment);
		EXPECT_EQ(FindBinding(Output.CompiledShaders[0], "GroundTruthAmbientOcclusionRaw"), nullptr);
		EXPECT_EQ(FindBinding(Output.CompiledShaders[0], "BasePassColor"), nullptr);
	}

} // namespace Durin
