#include "NativeDerivedDataCacheEnvironment.h"
#include "NativeTestEnvironments.h"
#include "NativeTaskEnvironment.h"
#include "BuildCacheRecordPrivate.h"
#include "MetalShaderFormat.h"
#include "Shader/ShaderCompilerCore.h"
#include "RHIResources.h"
#include "ShaderCore.h"
#include "ShaderBuild/ShaderPaths.h"

#include "CoreGlobals.h"
#include "HAL/PlatformLTS.h"
#include "Misc/FileFingerprintCache.h"
#include "NativeTestSupport.h"
#include "Serialization/BinaryFormat.h"
#include "ShaderCompileUtilities.h"
#include "ShaderDependencyManifestStore.h"
#include "Shader/ShaderCompiledOutput.h"
#include "ShaderBuildSession.h"
#include "ShaderOutputTestSupport.h"
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"
#include "Threading/ThreadEvent.h"

#include "gtest/gtest.h"


namespace Durin::Testing
{
	static TTestEnvironments<FDerivedDataCacheEnvironment> Environments;
}

namespace Durin
{
	namespace
	{
		auto GetRoot() -> std::filesystem::path
		{
			return Testing::GetTestWorkDirectory() / "ShaderDerivedData";
		}

		auto EnsureMount() -> void
		{
			static std::once_flag Once;
			std::call_once(Once, [] {
				if (!GIsGameThreadIdInitialized)
				{
					GGameThreadId = FPlatformLTS::GetCurrentThreadId();
					GIsGameThreadIdInitialized = true;
				}
				FShaderPaths::RegisterMountPoint(
					"/ShaderDerivedDataTests/",
					(GetRoot() / "Source").generic_string(),
					(GetRoot() / "Manifests").generic_string());
			});
		}

		auto MakeOptions() -> FShaderCompileOptions
		{
			FShaderCompileOptions Options(VulkanShaderTarget);
			Options.VirtualShaderPath = "/ShaderDerivedDataTests/Test";
			Options.EntryPoints = {"VertexMain", "FragmentMain"};
			Options.Frequencies = {
				EShaderFrequency::Vertex, EShaderFrequency::Fragment};
			Options.CompilerEnvironment = "slang-test-spirv";
			return Options;
		}

		auto MakeEmptySessionRequest(FShaderCompileOptions Options, const FShaderVariantKey& Variant, uint64 BuilderVersion)
			-> std::expected<FShaderSessionRequest, std::string>
		{
			FResolvedShaderSources Sources;
			Sources.Capture = []() -> std::expected<std::shared_ptr<const FShaderSourceArtifacts>, std::string> {
				return std::make_shared<const FShaderSourceArtifacts>(std::map<std::string, FSharedByteBuffer>{});
			};
			auto Recipe = PrepareShaderSessionRecipe(std::move(Options), Variant, BuilderVersion, std::move(Sources));
			if (!Recipe) return std::unexpected(Recipe.error());
			return MakeShaderSessionRequest(std::move(*Recipe));
		}

		auto MakeShader(std::string_view EntryPoint,
			EShaderFrequency Frequency, uint32 Bound) -> FShaderCompilerOutput
		{
			const std::array<uint32, 5> Words = {
				0x07230203u, 0x00010500u, 0u, Bound, 0u};
			FShaderCodeBuilder Shader;
			Shader.Frequency = Frequency;
			Shader.SourceEntryPoint = EntryPoint;
			Shader.BinaryEntryPoint = "main";
			Shader.DebugName = std::string(EntryPoint) + "Debug";
			Shader.Code = FSharedByteBuffer::Copy(std::as_bytes(std::span(Words)));

			Shader.ParameterNames = {"Scene"};
			Shader.Descriptors.push_back({
				.StageFlags = Frequency == EShaderFrequency::Vertex
					? EShaderStageFlags::Vertex : EShaderStageFlags::Fragment,
				.SetIndex = 0,
				.BindingIndex = Bound,
				.Type = ERHIBindingType::UniformBuffer,
				.ArraySize = 1});
			return FShaderCompilerOutput::Finalize(std::move(Shader)).value();
		}

		auto MakeOutput() -> FShaderCompilerResult
		{
			FShaderCompilerResult Output;
			Output.Status = EShaderBuildStatus::Ok;
			Output.CompiledShaders.push_back(MakeShader(
				"VertexMain", EShaderFrequency::Vertex, 1));
			Output.CompiledShaders.push_back(MakeShader(
				"FragmentMain", EShaderFrequency::Fragment, 2));
			return Output;
		}

		auto MakeMetalOutput() -> FShaderCompilerResult
		{
			auto Output = MakeOutput();
			for (auto& Stage : Output.CompiledShaders)
			{
				FShaderCodeBuilder Shader;
				Shader.SourceEntryPoint = Stage.GetShaderCode()->SourceEntryPoint;
				Shader.Frequency = Stage.GetShaderCode()->Frequency;
				Shader.ParameterNames = {"Scene"};
				Shader.Descriptors.push_back({
					.StageFlags = Shader.Frequency == EShaderFrequency::Vertex ? EShaderStageFlags::Vertex : EShaderStageFlags::Fragment,
					.BindingIndex = Stage.GetParameterMap().FindParameterAllocation("Scene")->BaseIndex});
				Shader.Target = MetalShaderTarget;
				Shader.CodeFormat = EShaderCodeFormat::MslSource;
				Shader.BinaryEntryPoint = "main0";
				const std::string Source = "#include <metal_stdlib>\nusing namespace metal;\nvoid main0() {}\n";
				Shader.Code = FSharedByteBuffer::Copy(std::as_bytes(std::span(Source)));

				auto Map = ShaderFormat::BuildMetalBindingMap(Shader.Frequency, Shader.Descriptors);
				if (!Map) return FShaderCompilerResult::Failure("Metal shader binding remap exceeds or conflicts with native slots");
				Shader.PlatformData = ShaderFormat::EncodeMetalMetadata(Shader.Frequency,
					{std::move(Map->Bindings), Map->Identity}).value();
				Stage = FShaderCompilerOutput::Finalize(std::move(Shader)).value();
			}
			return Output;
		}

		auto WriteU32At(Durin::FByteBuffer& Bytes,
			size_t Offset, uint32 Value) -> void
		{
			ASSERT_LE(Offset + sizeof(Value), Bytes.size());
			for (size_t Index = 0; Index < sizeof(Value); ++Index)
				Bytes[Offset + Index] = static_cast<std::byte>(
					(Value >> (Index * 8)) & 0xffu);
		}

		auto ToHex(Durin::FByteView Bytes) -> std::string
		{
			std::string Result;
			Result.reserve(Bytes.size() * 2);
			for (std::byte Byte : Bytes)
				Result += std::format("{:02x}", std::to_integer<uint8>(Byte));
			return Result;
		}

		class FShaderDerivedDataTests : public testing::Test
		{
		protected:
			void SetUp() override
			{
				EnsureMount();
				std::error_code Error;
				Testing::RemoveTestWorkDirectory(GetRoot(), Error);
				ASSERT_FALSE(Error);
				std::filesystem::create_directories(GetRoot() / "Source");
				std::filesystem::create_directories(GetRoot() / "Manifests");
			}
		};

		struct FMutableShaderOutput
		{
			std::string Schema;
			uint32 SchemaVersion = 0;
			FSharedByteBuffer Metadata;
			std::vector<std::pair<DerivedData::FValueId, FSharedByteBuffer>> Values;
			auto Build() && -> std::expected<DerivedData::FBuildOutput, std::string>
			{
				DerivedData::FBuildOutputBuilder Builder(std::move(Schema), SchemaVersion);
				auto Object = DerivedData::MakeBuildMetadata(Metadata);
				if (!Object || !Builder.AddMeta(DerivedData::FValueId::FromName("Metadata"), std::move(*Object)))
					return std::unexpected("Invalid test metadata.");
				for (auto& [Id, Data] : Values) if (!Builder.AddValue(Id, std::move(Data)))
					return std::unexpected("Invalid test value.");
				return std::move(Builder).Build();
			}
		};
		auto CopyShaderOutput(const DerivedData::FBuildOutput& Output) -> FMutableShaderOutput
		{
			FMutableShaderOutput Copy{.Schema = std::string(Output.GetSchema()), .SchemaVersion = Output.GetSchemaVersion(),
				.Metadata = DerivedData::GetBuildMetadataPayload(Output)};
			for (const auto& Value : Output.GetValues()) Copy.Values.emplace_back(Value.Id, Value.Value.GetData());
			return Copy;
		}
		auto ShaderValueId(uint32 Entry, bool Reflection) -> DerivedData::FValueId
		{ return DerivedData::FValueId::FromName("Durin.Shader.EntryValue").MakeIndexed(Entry * 2 + uint32(Reflection)); }
	}

	TEST_F(FShaderDerivedDataTests, NamedStageIdentityUsesCanonicalAllocations)
	{
		const auto Original = MakeShader("VertexMain", EShaderFrequency::Vertex, 1);
		FShaderCodeBuilder Input;
		Input.SourceEntryPoint = "VertexMain";
		Input.Code = Original.GetShaderCode().GetCode();
		Input.ParameterNames = {"Scene"};
		Input.Descriptors.push_back({ .StageFlags = EShaderStageFlags::Vertex});
		auto& Resources = Input.Descriptors;
		Resources.front().BindingIndex = 7;
		const auto Changed = FShaderCompilerOutput::Finalize(Input);
		ASSERT_TRUE(Changed);
		EXPECT_EQ(Changed->GetShaderCode().GetCodeHash(), Original.GetShaderCode().GetCodeHash());
		EXPECT_NE(Changed->GetOutputHash(), Original.GetOutputHash());
		auto Renamed = Input;
		Renamed.ParameterNames.front() = "RenamedCompilerParameter";
		const auto Alias = FShaderCompilerOutput::Finalize(std::move(Renamed));
		ASSERT_TRUE(Alias);
		EXPECT_NE(Alias->GetOutputHash(), Changed->GetOutputHash());
		EXPECT_EQ(Alias->GetShaderCode().GetShaderIdentity(), Changed->GetShaderCode().GetShaderIdentity());
		Resources.push_back(Resources.front());
		Input.ParameterNames.push_back("Scene");
		Resources.back().BindingIndex = 9;
		EXPECT_TRUE(ShaderFormat::FinalizeShaderCode(Input));
		EXPECT_FALSE(FShaderCompilerOutput::Finalize(Input));
		Input.ParameterNames.back().clear();
		EXPECT_TRUE(ShaderFormat::FinalizeShaderCode(Input));
		EXPECT_FALSE(FShaderCompilerOutput::Finalize(Input));
		Input.ParameterNames.back() = "Other";
		const auto Ordered = FShaderCompilerOutput::Finalize(Input);
		ASSERT_TRUE(Ordered);
		std::ranges::reverse(Resources);
		std::ranges::reverse(Input.ParameterNames);
		const auto Reversed = FShaderCompilerOutput::Finalize(Input);
		ASSERT_TRUE(Reversed);
		EXPECT_EQ(Ordered->GetOutputHash(), Reversed->GetOutputHash());
		Resources.back().BindingIndex = Resources.front().BindingIndex;
		EXPECT_FALSE(FShaderCompilerOutput::Finalize(Input));
		Resources.back().BindingIndex = 7;
		Resources.back().ArraySize = 0;
		EXPECT_FALSE(FShaderCompilerOutput::Finalize(Input));
	}

	TEST_F(FShaderDerivedDataTests, EntryAssociationAndOutputHashAreAtomic)
	{
		const auto Options = MakeOptions();
		auto Product = MakeOutput();
		FByteBuffer Bytes;
		ASSERT_TRUE(ShaderCompiledOutput::Encode(Options, Product, Bytes));
		Bytes.back() ^= std::byte{1};
		FShaderCompilerResult Decoded;
		EXPECT_FALSE(ShaderCompiledOutput::Decode(Bytes, Options, Decoded));
		EXPECT_TRUE(Decoded.CompiledShaders.empty());
		std::swap(Product.CompiledShaders[0], Product.CompiledShaders[1]);
		EXPECT_FALSE(ShaderCompiledOutput::Encode(Options, Product, Bytes));
		EXPECT_TRUE(Testing::WriteShaderOutput(Options, Product).GetValues().empty());
		Product.CompiledShaders.pop_back();
		EXPECT_FALSE(ShaderCompiledOutput::Encode(Options, Product, Bytes));
		EXPECT_TRUE(Testing::WriteShaderOutput(Options, Product).GetValues().empty());
	}

	TEST_F(FShaderDerivedDataTests, SharedStagesExcludeCompilerNamesAndValidateMetadataBeforeCode)
	{
		const auto Options = MakeOptions();
		auto Product = MakeOutput();
		constexpr std::string_view Marker = "CompilerOnlyParameter_7346";
		FShaderCodeBuilder Input;
		static_cast<FShaderMetadata&>(Input) = Product.CompiledShaders.front().GetShaderCode().GetMetadata();
		Input.Code = Product.CompiledShaders.front().GetShaderCode().GetCode();
		Input.ParameterNames.emplace_back(Marker);
		auto Renamed = FShaderCompilerOutput::Finalize(std::move(Input));
		ASSERT_TRUE(Renamed);
		Product.CompiledShaders.front() = std::move(*Renamed);
		FByteBuffer Bytes;
		ASSERT_TRUE(ShaderCompiledOutput::Encode(Options, Product, Bytes));
		const auto Name = std::as_bytes(std::span(Marker));
		EXPECT_FALSE(std::ranges::search(Bytes, Name).empty());
		ASSERT_TRUE(ShaderCompiledOutput::Encode(Options, Product, Bytes, ShaderCompiledOutput::ECodeStorage::Shared));
		EXPECT_TRUE(std::ranges::search(Bytes, Name).empty());
		std::vector<FShaderCode> Stages;
		ASSERT_TRUE(ShaderCompiledOutput::DecodeMetadata(Bytes, Options, Stages));
		ASSERT_EQ(Stages.size(), Product.CompiledShaders.size());
		EXPECT_TRUE(Stages.front().GetCode().IsEmpty());
		EXPECT_EQ(Stages.front()->Descriptors, Product.CompiledShaders.front().GetShaderCode()->Descriptors);
		const std::array Slots{FShaderDescriptor{.BindingIndex = 4}, FShaderDescriptor{.BindingIndex = 9}};
		FShaderBindingContent Bound;
		Bound.Members = {{0, EShaderParameterType::UniformBuffer, 0, 9, 1}, {1, EShaderParameterType::UniformBuffer, 0, 4, 1}};
		const auto Matched = Bound.MatchDescriptors(Slots);
		ASSERT_TRUE(Matched);
		EXPECT_EQ(Matched->front(), &Slots[1]);
		Bound.Members.back().BindingIndex = 9;
		EXPECT_FALSE(Bound.MatchDescriptors(Slots));
		Bytes.back() ^= std::byte{1};
		Stages.clear();
		EXPECT_FALSE(ShaderCompiledOutput::DecodeMetadata(Bytes, Options, Stages));
		EXPECT_TRUE(Stages.empty());
	}

	TEST_F(FShaderDerivedDataTests, CompleteMultiStagePayloadRoundTrips)
	{
		const FShaderCompileOptions Options = MakeOptions();
		const FShaderCompilerResult Expected = MakeOutput();
		Durin::FByteBuffer First;
		Durin::FByteBuffer Second;
		FShaderOperationResult Error;
		ASSERT_TRUE((Error = ShaderCompiledOutput::Encode(Options, Expected, First))) << std::string(Error.error());
		ASSERT_TRUE((Error = ShaderCompiledOutput::Encode(Options, Expected, Second))) << std::string(Error.error());
		EXPECT_EQ(First, Second);
		ASSERT_GE(First.size(), 24u);
		uint32 Magic = 0;
		uint32 Schema = 0;
		uint32 Marker = 0;
		EXPECT_TRUE(ReadLittleEndianAt<uint32>(First, 0, Magic));
		EXPECT_TRUE(ReadLittleEndianAt<uint32>(First, 4, Schema));
		EXPECT_TRUE(ReadLittleEndianAt<uint32>(First, 8, Marker));
		EXPECT_EQ(Magic, ShaderCompiledOutput::PayloadMagic);
		EXPECT_EQ(Schema, ShaderCompiledOutput::PayloadSchemaVersion);
		EXPECT_EQ(Marker, BinaryFormatMarker);

		FShaderCompilerResult Loaded;
		ASSERT_TRUE((Error = ShaderCompiledOutput::Decode(First, Options, Loaded))) << std::string(Error.error());
		ASSERT_EQ(Loaded.CompiledShaders.size(), 2u);
		for (size_t Index = 0; Index < Loaded.CompiledShaders.size(); ++Index)
		{
			const auto& Stage = Loaded.CompiledShaders[Index];
			EXPECT_EQ(Stage.GetOutputHash(), Expected.CompiledShaders[Index].GetOutputHash());
			const auto* Scene = Stage.GetParameterMap().FindParameterAllocation("Scene");
			ASSERT_NE(Scene, nullptr);
			EXPECT_EQ(Scene->BaseIndex, Index + 1);
			const FShaderCode& Actual = Stage.GetShaderCode();
			const FShaderCode& Wanted = Expected.CompiledShaders[Index].GetShaderCode();
			EXPECT_EQ(Actual.GetShaderIdentity(), Wanted.GetShaderIdentity());
			EXPECT_EQ(Actual.GetTarget(), Wanted.GetTarget());
			EXPECT_EQ(Actual.GetCodeFormat(), Wanted.GetCodeFormat());
			EXPECT_EQ(Actual->SourceEntryPoint, Wanted->SourceEntryPoint);
			EXPECT_EQ(Actual->Frequency, Wanted->Frequency);
			EXPECT_EQ(Actual->ComputeThreadGroupSize, Wanted->ComputeThreadGroupSize);
			EXPECT_EQ(Actual.GetCodeHash(), Wanted.GetCodeHash());
			EXPECT_TRUE(std::ranges::equal(Actual.GetCode().GetBytes(), Wanted.GetCode().GetBytes()));
			EXPECT_EQ(Actual->Descriptors,
				Wanted->Descriptors);
		}
	}


	TEST_F(FShaderDerivedDataTests, SessionRejectsMismatchedIdentityBeforeOptionsDecoding)
	{
		FShaderBuildService Service;
		const uint64 Version = Service.GetBuildVersion();
		EXPECT_NE(Version, 0u);
		EXPECT_EQ(Version, Service.GetBuildVersion());
		auto Options = MakeOptions();
		Options.CompilerEnvironment = Service.GetCompilerEnvironmentIdentity();
		const FShaderVariantKey Variant{.Value = {17, 29}};
		auto Request = MakeEmptySessionRequest(Options, Variant, Version ^ (uint64{1} << 63));
		ASSERT_TRUE(Request);
		DerivedData::FBuildDefinitionBuilder Definition("Durin.Shader.Compile");
		Definition.AddConstant("BuilderVersion", Version ^ (uint64{1} << 63))
			.AddConstant("Options", std::string("invalid"))
			.AddInput("Closure", "CapturedShaderClosure");
		auto InvalidOptions = std::move(Definition).Build();
		ASSERT_TRUE(InvalidOptions);
		Request->Definition = std::move(*InvalidOptions);
		const auto Result = Service.Execute(std::move(*Request), DerivedData::EBuildPolicy::Build);
		EXPECT_EQ(Result.Status, DerivedData::EStatus::Error);
		EXPECT_TRUE(Result.Output.HasError());
		EXPECT_TRUE(Result.Output.GetValues().empty());
	}

	TEST_F(FShaderDerivedDataTests, ClosingShaderSubmissionRetainsAdmittedCompilerState)
	{
		using namespace DerivedData;
		ASSERT_FALSE(IsTaskSchedulerRunning());
		Durin::Testing::FScopedTaskEnvironment Workers({.Workers = 2});
		class FBlockedCache final : public ICacheBackend
		{
		public:
			mutable FThreadEvent Entered;
			mutable FThreadEvent Release;
			auto Get(const FCacheGetBackendRequest&) const -> FCacheGetResult override
			{
				Entered.Trigger();
				EXPECT_TRUE(Release.WaitFor(10));
				return std::optional<FCacheRecord>{};
			}
			auto Put(const FCachePutBackendRequest&) const -> FCachePutResult override
			{
				ADD_FAILURE() << "Invalid build should not be cached";
				return std::unexpected(FCacheError{ECacheError::InvalidRequest, "Unexpected store"});
			}
		};
		auto Cache = std::make_shared<FBlockedCache>();
		std::optional<FBuildCompleteParams> Admitted, Rejected;
		FRequestOwner AdmittedOwner, RejectedOwner;
		struct FReleaseCache { FThreadEvent& Event; ~FReleaseCache() { Event.Trigger(); } } ReleaseCache{Cache->Release};

		auto Service = std::make_unique<FShaderBuildService>(Cache);
		auto Options = MakeOptions();
		Options.CompilerEnvironment = Service->GetCompilerEnvironmentIdentity();
		auto Request = MakeEmptySessionRequest(Options, FShaderVariantKey{.Value = {17, 29}}, Service->GetBuildVersion() ^ (uint64{1} << 63));
		ASSERT_TRUE(Request);

		Service->Submit(*Request, AdmittedOwner, [&](auto Result) { Admitted = std::move(Result); });
		ASSERT_TRUE(Cache->Entered.WaitFor(5));
		Service->Close();
		Service->Submit(std::move(*Request), RejectedOwner, [&](auto Result) { Rejected = std::move(Result); });
		Service.reset();
		ASSERT_TRUE(Rejected);
		EXPECT_EQ(Rejected->Status, EStatus::Canceled);

		Cache->Release.Trigger();
		AdmittedOwner.Wait();
		ASSERT_TRUE(Admitted);
		EXPECT_EQ(Admitted->Status, EStatus::Error);
		EXPECT_TRUE(Admitted->Output.HasError());
	}

	TEST(ShaderTargetEncoding, PreservesFieldOrderAndRejectsTruncation)
	{
		auto Target = MetalLibraryShaderTarget;
		Target.SettingsDigest.HashLow = 0x0706050403020100ull;
		Target.SettingsDigest.HashHigh = 0x0f0e0d0c0b0a0908ull;
		FBinaryWriter Writer;
		ShaderCompiledOutput::WriteTarget(Writer, Target);
		const FByteView Bytes = Writer.GetBytes();
		EXPECT_EQ(ToHex(Bytes), "02000000020000000100000003000000000102030405060708090a0b0c0d0e0f");
		FShaderTargetIdentity Decoded;
		for (size_t Size = 0; Size < Bytes.size(); ++Size)
		{
			FBinaryReader Short(Bytes.first(Size));
			EXPECT_FALSE(ShaderCompiledOutput::ReadTarget(Short, Decoded)) << Size;
		}
		EXPECT_EQ(Decoded, VulkanShaderTarget);
		FBinaryReader Reader(Bytes);
		ASSERT_TRUE(ShaderCompiledOutput::ReadTarget(Reader, Decoded));
		EXPECT_EQ(Decoded, Target);
	}
	TEST_F(FShaderDerivedDataTests, SingleStagePayloadMatchesGoldenBytes)
	{
		FShaderCompileOptions Options = MakeOptions();
		Options.EntryPoints.resize(1);
		Options.Frequencies.resize(1);
		FShaderCompilerResult Output = MakeOutput();
		Output.CompiledShaders.pop_back();
		Durin::FByteBuffer Bytes;
		FShaderOperationResult Error;
		ASSERT_TRUE((Error = ShaderCompiledOutput::Encode(Options, Output, Bytes))) << std::string(Error.error());
		EXPECT_EQ(ToHex(Bytes),
			"445348441000000004030201000000000100000001000000010000000100000000000000000000000000000000000000010000000a000000000000005665727465784d61696e04000000000000006d61696e00000000010000000000000000000000000000000f000000000000005665727465784d61696e4465627567cf9a2d3c094317863728ab64520b8eeb14000000000000000302230700050100000000000100000000000000010000000100000000000000010000000000000001000000000000000000000005000000ffffffff00000000000000000100000000000000000000005c01f4ee36bd2febba9fff9be953878a05000000000000005363656e65fde40b7ce170aa88ac57ffdc402cb867");
	}

	TEST_F(FShaderDerivedDataTests, ShaderViewRolesSurviveBothPayloadsAndRejectLegacyStorage)
	{
		const auto Options = MakeOptions();
		auto Product = MakeOutput();
		FShaderCodeBuilder Shader;
		Shader.SourceEntryPoint = Product.CompiledShaders.front().GetShaderCode()->SourceEntryPoint;
		Shader.Code = Product.CompiledShaders.front().GetShaderCode().GetCode();
		auto& Bindings = Shader.Descriptors;
		Bindings.clear();
		for (auto Type : {ERHIBindingType::BufferSRV, ERHIBindingType::BufferUAV,
			ERHIBindingType::TexelBufferSRV, ERHIBindingType::TexelBufferUAV,
			ERHIBindingType::Texture, ERHIBindingType::StorageImage})
		{
			const auto Slot = static_cast<uint32>(Bindings.size());
			Shader.ParameterNames.push_back(std::format("View{}", Slot));
			Bindings.push_back({.StageFlags = EShaderStageFlags::Vertex,
				.BindingIndex = Slot, .Type = Type, .ArraySize = 2,
				.ResourceShape = IsTexelBufferBinding(Type) ? EShaderResourceShape::TexelUInt
					: IsBufferBinding(Type) ? EShaderResourceShape::Buffer : EShaderResourceShape::Texture2D});
		}
		Product.CompiledShaders.front() = FShaderCompilerOutput::Finalize(Shader).value();
		FByteBuffer Bytes;
		ASSERT_TRUE(ShaderCompiledOutput::Encode(Options, Product, Bytes));
		FShaderCompilerResult Decoded;
		ASSERT_TRUE(ShaderCompiledOutput::Decode(Bytes, Options, Decoded));
		EXPECT_EQ(Decoded.CompiledShaders.front().GetShaderCode()->Descriptors, Product.CompiledShaders.front().GetShaderCode()->Descriptors);
		const auto Shared = Testing::WriteShaderOutput(Options, Product);
		const auto Restored = ShaderSharedOutput::Assemble(Options, Shared);
		ASSERT_TRUE(Restored);
		EXPECT_EQ(Restored.CompiledShaders.front().GetShaderCode()->Descriptors, Product.CompiledShaders.front().GetShaderCode()->Descriptors);
		Bytes[4] = std::byte{8};
		EXPECT_FALSE(ShaderCompiledOutput::Decode(Bytes, Options, Decoded));
		const auto Identity = Product.CompiledShaders.front().GetShaderCode().GetShaderIdentity();
		Bindings.front().Type = ERHIBindingType::BufferUAV;
		EXPECT_NE(Identity, ShaderFormat::FinalizeShaderCode(Shader).value().GetShaderIdentity());
		Bindings[2].ResourceShape = EShaderResourceShape::Buffer;
		EXPECT_FALSE(ShaderFormat::FinalizeShaderCode(Shader));
		Bindings[2].ResourceShape = EShaderResourceShape::TexelUInt;
		Bindings.front().Type = static_cast<ERHIBindingType>(4);
		EXPECT_FALSE(ShaderFormat::FinalizeShaderCode(Shader));
	}

	TEST_F(FShaderDerivedDataTests, StaticUniformMembershipDistinguishesIdenticalBytecode)
	{
		FShaderCodeBuilder Shader;
		Shader.Code = MakeShader("VertexMain", EShaderFrequency::Vertex, 1).GetShaderCode().GetCode();
		Shader.Descriptors.push_back({ .StageFlags = EShaderStageFlags::Vertex});
		auto& Binding = Shader.Descriptors.front();
		Binding.Type = ERHIBindingType::BufferSRV;
		Binding.ResourceShape = EShaderResourceShape::Buffer;
		const auto Direct = ShaderFormat::FinalizeShaderCode(Shader).value().GetShaderIdentity();
		Binding.StaticUniform = {ERHIUniformBufferStaticSlot::Scene, 0};
		const auto Scene = ShaderFormat::FinalizeShaderCode(Shader).value().GetShaderIdentity();
		EXPECT_NE(Direct, Scene);
		Binding.StaticUniform.ResourceIndex = 1;
		EXPECT_NE(ShaderFormat::FinalizeShaderCode(Shader).value().GetShaderIdentity(), Scene);
		Binding.StaticUniform = {ERHIUniformBufferStaticSlot::BasePass, 0};
		EXPECT_NE(ShaderFormat::FinalizeShaderCode(Shader).value().GetShaderIdentity(), Scene);
	}

	TEST_F(FShaderDerivedDataTests, MetalComputeThreadGroupSurvivesBothPayloads)
	{
		FShaderCompileOptions Options = MakeOptions();
		Options.Target = MetalShaderTarget;
		Options.EntryPoints = {"ComputeMain"};
		Options.Frequencies = {EShaderFrequency::Compute};
		FShaderCodeBuilder Shader;
		Shader.Target = MetalShaderTarget;
		Shader.CodeFormat = EShaderCodeFormat::MslSource;
		Shader.Frequency = EShaderFrequency::Compute;
		Shader.ComputeThreadGroupSize = {8, 4, 2};
		Shader.SourceEntryPoint = "ComputeMain";
		Shader.BinaryEntryPoint = "main0";
		const std::string Source = "#include <metal_stdlib>\nusing namespace metal;\n"
			"kernel void main0(uint3 tid [[thread_position_in_grid]]) {}\n";
		Shader.Code = FSharedByteBuffer::Copy(std::as_bytes(std::span(Source)));

		auto Map = ShaderFormat::BuildMetalBindingMap(Shader.Frequency, Shader.Descriptors);
		ASSERT_TRUE(Map);
		Shader.PlatformData = ShaderFormat::EncodeMetalMetadata(Shader.Frequency,
			{std::move(Map->Bindings), Map->Identity}).value();
		FShaderCompilerResult Product;
		Product.Status = EShaderBuildStatus::Ok;
		Product.CompiledShaders.push_back(FShaderCompilerOutput::Finalize(std::move(Shader)).value());
		Durin::FByteBuffer Bytes;
		ASSERT_TRUE(ShaderCompiledOutput::Encode(Options, Product, Bytes));
		FShaderCompilerResult Decoded;
		ASSERT_TRUE(ShaderCompiledOutput::Decode(Bytes, Options, Decoded));
		ASSERT_EQ(Decoded.CompiledShaders.size(), 1u);
		EXPECT_EQ(Decoded.CompiledShaders[0].GetShaderCode()->ComputeThreadGroupSize,
			(std::array<uint32, 3>{8, 4, 2}));
		auto Shared = Testing::WriteShaderOutput(Options, Product);
		ASSERT_FALSE(Shared.GetValues().empty());
		auto Restored = ShaderSharedOutput::Assemble(Options, Shared);
		ASSERT_TRUE(Restored) << FormatShaderCompilerErrors(Restored.Errors);
		ASSERT_EQ(Restored.CompiledShaders.size(), 1u);
		EXPECT_EQ(Restored.CompiledShaders[0].GetShaderCode()->ComputeThreadGroupSize,
			(std::array<uint32, 3>{8, 4, 2}));
	}

	TEST_F(FShaderDerivedDataTests, SuccessfulDiagnosticsSurviveCacheRecordConversion)
	{
		using namespace DerivedData;
		auto Product = MakeOutput(); Product.AddDiagnostics("/Test/Main.slang(12): warning: first\nwarning: second");
		ASSERT_TRUE(Product); ASSERT_EQ(Product.Errors.size(), 2u);
		auto Built = Testing::WriteShaderOutput(MakeOptions(), Product); ASSERT_FALSE(Built.GetValues().empty());
		const auto Key = FCacheKey::FromHash(FCacheBucket::FromString("ShaderDiagnostics"), FXxHash128::HashBuffer("diagnostics"));
		auto Record = Durin::DerivedData::Private::MakeBuildCacheRecord(Key, Built);
		ASSERT_TRUE(Record);
		auto Cached = Durin::DerivedData::Private::ReadBuildOutput(Key, *Record);
		ASSERT_TRUE(Cached);
		auto Restored = ShaderSharedOutput::Assemble(MakeOptions(), *Cached); ASSERT_TRUE(Restored);
		ASSERT_EQ(Restored.Errors.size(), 2u); EXPECT_EQ(Restored.Errors[0].ErrorVirtualFilePath, "/Test/Main.slang");
		EXPECT_EQ(Restored.Errors[0].ErrorLineString, "12"); EXPECT_EQ(Restored.Errors[1].StrippedErrorMessage, "warning: second");
		EXPECT_EQ(Restored.CompiledShaders.size(), Product.CompiledShaders.size());
	}

	TEST_F(FShaderDerivedDataTests, RejectsMalformedValuesWithoutPartialOutput)
	{
		const FShaderCompileOptions Options = MakeOptions();
		Durin::FByteBuffer Bytes;
		FShaderOperationResult Error;
		ASSERT_TRUE((Error = ShaderCompiledOutput::Encode(Options, MakeOutput(), Bytes))) << std::string(Error.error());
		auto ExpectRejected = [&](Durin::FByteBuffer Candidate) {
			FShaderCompilerResult Loaded;
			Loaded.Status = EShaderBuildStatus::Ok;
			Loaded.CompiledShaders.push_back(MakeShader(
				"Old", EShaderFrequency::Vertex, 1));
			ASSERT_FALSE((Error = ShaderCompiledOutput::Decode(Candidate, Options, Loaded)));
			EXPECT_FALSE(static_cast<bool>(Loaded));
			EXPECT_TRUE(Loaded.CompiledShaders.empty());
		};

		Durin::FByteBuffer BadMagic = Bytes;
		BadMagic[0] = std::byte{0};
		ExpectRejected(std::move(BadMagic));
		Durin::FByteBuffer BadMarker = Bytes;
		BadMarker[8] ^= std::byte{0x40};
		ExpectRejected(std::move(BadMarker));
		Durin::FByteBuffer BadVersion = Bytes;
		WriteU32At(BadVersion, 4,
			ShaderCompiledOutput::PayloadSchemaVersion + 1);
		ExpectRejected(std::move(BadVersion));
		Durin::FByteBuffer LegacyVersion = Bytes;
		WriteU32At(LegacyVersion, 4,
			ShaderCompiledOutput::PayloadSchemaVersion - 1);
		ExpectRejected(std::move(LegacyVersion));
		Durin::FByteBuffer Reserved = Bytes;
		Reserved[12] = std::byte{1};
		ExpectRejected(std::move(Reserved));
		Durin::FByteBuffer WrongTarget = Bytes;
		WriteU32At(WrongTarget, 16, uint32(EShaderTargetPlatform::MacOS));
		ExpectRejected(std::move(WrongTarget));
		Durin::FByteBuffer WrongOutputFormat = Bytes;
		WriteU32At(WrongOutputFormat, 28, uint32(EShaderCodeFormat::MslSource));
		ExpectRejected(std::move(WrongOutputFormat));
		Durin::FByteBuffer Truncated = Bytes;
		Truncated.pop_back();
		ExpectRejected(std::move(Truncated));
		Durin::FByteBuffer Trailing = Bytes;
		Trailing.push_back(std::byte{0});
		ExpectRejected(std::move(Trailing));
		Durin::FByteBuffer CorruptCode = Bytes;
		const auto It = std::ranges::search(CorruptCode,
			std::array{std::byte{0x03}, std::byte{0x02},
				std::byte{0x23}, std::byte{0x07}});
		ASSERT_NE(It.begin(), CorruptCode.end());
		*It.begin() = std::byte{0};
		ExpectRejected(std::move(CorruptCode));
		Durin::FByteBuffer BadFrequency = Bytes;
		WriteU32At(BadFrequency, 82,
			static_cast<uint32>(EShaderFrequency::RayMiss) + 1);
		ExpectRejected(std::move(BadFrequency));
		Durin::FByteBuffer BadFormat = Bytes;
		WriteU32At(BadFormat, 86, uint32(EShaderCodeFormat::MslSource));
		ExpectRejected(std::move(BadFormat));
		Durin::FByteBuffer BadHash = Bytes;
		BadHash[125] ^= std::byte{1};
		ExpectRejected(std::move(BadHash));
		Durin::FByteBuffer BadBindingCount = Bytes;
		WriteU32At(BadBindingCount, 169, 65537);
		ExpectRejected(std::move(BadBindingCount));

		FShaderCompileOptions WrongRequest = Options;
		WrongRequest.EntryPoints[0] = "WrongMain";
		FShaderCompilerResult Loaded;
		EXPECT_FALSE((Error = ShaderCompiledOutput::Decode(Bytes, WrongRequest, Loaded)));
		EXPECT_TRUE(Loaded.CompiledShaders.empty());

	}

	TEST_F(FShaderDerivedDataTests, OutputKeyIncludesExactRequestButNotForcePolicy)
	{
		const FShaderVariantKey Variant{
			.Value = FXxHash128::FromString(
				"00112233445566778899aabbccddeeff")};
		FShaderCompileOptions Options = MakeOptions();
		Options.SourceArtifacts = std::make_shared<const FShaderSourceArtifacts>(std::map<std::string, FSharedByteBuffer>{});
		auto Key = [&](const FShaderCompileOptions& RequestOptions, uint64 BuilderVersion = 0x123456789abcdef0ull,
			uint32 FunctionVersion = ShaderCompileBuildFunctionVersion) -> DerivedData::FCacheKey {
			auto Request = MakeEmptySessionRequest(RequestOptions, Variant, BuilderVersion);
			if (!Request) return {};
			DerivedData::FRequestOwner Owner; DerivedData::FBuildInputMetaResolvedParams Metadata;
			Request->Resolver->ResolveInputMeta(Request->Definition, Owner, [&](auto&& Params) { Metadata = std::move(Params); }); Owner.Wait();
			if (Metadata.Status != DerivedData::EStatus::Ok) return {};
			auto Descriptor = GetShaderBuildDescriptor();
			Descriptor.Version = FunctionVersion;
			DerivedData::FBuildActionBuilder Builder(Request->Definition, Descriptor);
			for (const auto& Identity : Metadata.Inputs) Builder.AddInput(Identity);
			auto Action = std::move(Builder).Build();
			return Action ? Action->GetKey() : DerivedData::FCacheKey{};
		};
		const auto First = Key(Options);
		ASSERT_TRUE(First.IsValid());
		EXPECT_NE(Key(Options, 0x123456789abcdef0ull ^ (uint64{1} << 63)), First);
		EXPECT_NE(Key(Options, 0x123456789abcdef0ull, ShaderCompileBuildFunctionVersion + 1), First);
		EXPECT_FALSE(Key(Options, 0).IsValid());
		auto OtherCompiler = Options;
		OtherCompiler.CompilerEnvironment += "-other";
		EXPECT_NE(Key(OtherCompiler), First);
		auto Declared = Options;
		auto& Signature = Declared.ParameterSignatures[{Options.EntryPoints.front(), Options.Frequencies.front()}];
		EXPECT_FALSE(Key(Declared).IsValid());
		Signature = {.HashLow = 42};
		const auto DeclaredKey = Key(Declared);
		ASSERT_TRUE(DeclaredKey.IsValid());
		EXPECT_NE(DeclaredKey, First);
		Declared.ParameterSignatures.emplace(std::pair{"Absent", EShaderFrequency::Vertex}, Signature);
		EXPECT_FALSE(Key(Declared).IsValid());
		auto StaticScene = Options;
		StaticScene.StaticUniforms["Scene"] = {ERHIUniformBufferStaticSlot::Scene};
		const auto StaticKey = Key(StaticScene);
		ASSERT_TRUE(StaticKey.IsValid());
		EXPECT_NE(StaticKey, First);
		Options.bForceRecompile = true;
		EXPECT_EQ(Key(Options), First);
		Options.EntryPoints[1] = "OtherMain";
		EXPECT_NE(Key(Options), First);
		Options.EntryPoints[1] = Options.EntryPoints[0];
		Options.Frequencies[1] = Options.Frequencies[0];
		EXPECT_FALSE(Key(Options).IsValid());
	}

	TEST_F(FShaderDerivedDataTests, PortableIdentityIgnoresPhysicalFingerprintFacts)
	{
		FShaderMetaData First;
		First.SourceTreeSignature = FXxHash128::FromString(
			"ffeeddccbbaa99887766554433221100");
		First.Dependencies.push_back({
			.NormalizedPath = "C:/checkout-a/Shaders/Common.slang",
			.LastWriteTime = std::filesystem::file_time_type(
				std::filesystem::file_time_type::duration(10)),
			.FileSize = 10,
			.ContentHash = FXxHash64::FromString("abcdefabcdefabcd")});
		First.PortableDependencies.push_back({
			.VirtualPath = "/Engine/Common.slang",
			.ContentHash = First.Dependencies.front().ContentHash});
		FShaderMetaData Second = First;
		Second.Dependencies.front().NormalizedPath =
			"D:/checkout-b/Shaders/Common.slang";
		Second.Dependencies.front().LastWriteTime =
			std::filesystem::file_time_type(
				std::filesystem::file_time_type::duration(999));
		std::vector<FShaderMacroDefinition> Macros;
		FShaderVariantKey FirstKey;
		FShaderVariantKey SecondKey;
		FShaderCompileOptions Options(VulkanShaderTarget);
		Options.VirtualShaderPath = "/Engine/Test";
		Options.CompilerEnvironment = "compiler";
		ShaderCompileUtilities::BuildVariantKey(Options, First.SourceTreeSignature, FirstKey);
		ShaderCompileUtilities::BuildVariantKey(Options, Second.SourceTreeSignature, SecondKey);
		EXPECT_EQ(FirstKey.Value, SecondKey.Value);
		FShaderVariantKey MetalKey;
		Options.Target = MetalShaderTarget;
		ShaderCompileUtilities::BuildVariantKey(Options, First.SourceTreeSignature, MetalKey);
		EXPECT_NE(FirstKey.Value, MetalKey.Value);
		FShaderDependencyKey VulkanDependency;
		FShaderDependencyKey MetalDependency;
		ShaderCompileUtilities::BuildDependencyKey(
			"/Engine/Test", Macros, "compiler", VulkanShaderTarget, VulkanDependency);
		ShaderCompileUtilities::BuildDependencyKey(
			"/Engine/Test", Macros, "compiler", MetalShaderTarget, MetalDependency);
		EXPECT_NE(VulkanDependency.Value, MetalDependency.Value);
	}

	TEST_F(FShaderDerivedDataTests, LocalManifestRoundTripsAndRejectsStaleDependencyHashes)
	{
		const std::filesystem::path Dependency =
			GetRoot() / "Source" / "Common.slang";
		{
			std::ofstream Stream(Dependency, std::ios::binary);
			Stream << "static const float Value = 1.0;\n";
		}
		FFileFingerprintCache Cold;
		FShaderMetaData MetaData;
		FShaderOperationResult Error;
		ASSERT_TRUE((Error = ShaderCompileUtilities::BuildShaderMetaData({Dependency.generic_string()}, Cold, MetaData))) << std::string(Error.error());
		ASSERT_EQ(MetaData.PortableDependencies.size(), 1u);
		EXPECT_EQ(MetaData.PortableDependencies.front().VirtualPath,
			"/ShaderDerivedDataTests/Common");

		FShaderDependencyKey Key;
		ShaderCompileUtilities::BuildDependencyKey(
			"/ShaderDerivedDataTests/Test", {}, "compiler", VulkanShaderTarget, Key);
		FShaderDependencyManifestStore Store;
		const auto Path = FShaderDependencyManifestStore::MakePath("/ShaderDerivedDataTests/Test", Key);
		ASSERT_TRUE(Store.Save(Path, MetaData));
		FShaderMetaData Loaded;
		ASSERT_TRUE(Store.Load(Path, Loaded));
		FFileFingerprintCache Warm;
		const ShaderCompileUtilities::FMetaDataReuseResult ReuseResult =
			ShaderCompileUtilities::TryReuseMetaData(Loaded, Warm);
		EXPECT_EQ(ReuseResult.Status,
			ShaderCompileUtilities::EMetaDataReuseStatus::Current);
		EXPECT_TRUE(ReuseResult.Error.empty());

		Loaded.PortableDependencies.front().ContentHash = {};
		const ShaderCompileUtilities::FMetaDataReuseResult StaleResult =
			ShaderCompileUtilities::TryReuseMetaData(Loaded, Warm);
		EXPECT_EQ(StaleResult.Status,
			ShaderCompileUtilities::EMetaDataReuseStatus::Stale);
		EXPECT_TRUE(StaleResult.Error.empty());
	}
	TEST_F(FShaderDerivedDataTests, SharedOutputRetainsImmutableAllocationsAndCodeAcrossWaiters)
	{
		static_assert(!std::is_constructible_v<FShaderCode, FShaderCodeBuilder>);
		const auto Options = MakeOptions();
		auto Product = MakeOutput();
		const auto* Bytes = Product.CompiledShaders[0].GetShaderCode().GetCode().data();
		auto Output = Testing::WriteShaderOutput(Options, Product); ASSERT_FALSE(Output.GetValues().empty());
		EXPECT_EQ(Output.FindValue(ShaderValueId(0, false))->GetData().data(), Bytes);
		Product = {};
		auto Assembled = ShaderSharedOutput::Assemble(Options, Output); ASSERT_TRUE(Assembled);
		auto Waiter = Assembled;
		for (size_t Index = 0; Index < Waiter.CompiledShaders.size(); ++Index)
		{
			const auto& Stage = Waiter.CompiledShaders[Index];
			EXPECT_EQ(&Stage.GetParameterMap(), &Assembled.CompiledShaders[Index].GetParameterMap());
			EXPECT_EQ(Stage.GetOutputHash(), MakeOutput().CompiledShaders[Index].GetOutputHash());
		}
		Output = {}; Assembled = FShaderCompilerResult{};
		EXPECT_EQ(Waiter.CompiledShaders[0].GetShaderCode().GetCode().data(), Bytes);
		EXPECT_EQ(Waiter.CompiledShaders[0].GetShaderCode().GetShaderIdentity(), MakeOutput().CompiledShaders[0].GetShaderCode().GetShaderIdentity());
		EXPECT_EQ(FXxHash128::HashBuffer(Waiter.CompiledShaders[0].GetShaderCode().GetCode()), Waiter.CompiledShaders[0].GetShaderCode().GetCodeHash());
		EXPECT_EQ(Waiter.CompiledShaders[0].GetShaderCode()->DebugName, Options.VirtualShaderPath + "::VertexMain");
		EXPECT_EQ(Waiter.CompiledShaders[0].GetShaderCode()->Descriptors, MakeOutput().CompiledShaders[0].GetShaderCode()->Descriptors);
	}

	TEST_F(FShaderDerivedDataTests, MetalSharedOutputRoundTripsAndRejectsStaleRemaps)
	{
		auto Options = MakeOptions();
		Options.Target = MetalShaderTarget;
		auto Product = MakeMetalOutput();
		ASSERT_TRUE(Product) << FormatShaderCompilerErrors(Product.Errors);
		auto Output = Testing::WriteShaderOutput(Options, Product);
		ASSERT_FALSE(Output.GetValues().empty());
		EXPECT_EQ(Output.GetSchemaVersion(), ShaderCompileOutputSchemaVersion);
		auto Legacy = CopyShaderOutput(Output);
		Legacy.SchemaVersion = 5;
		auto OldPayload = std::move(Legacy).Build();
		ASSERT_TRUE(OldPayload);
		EXPECT_FALSE(ShaderSharedOutput::Assemble(Options, *OldPayload));
		auto Assembled = ShaderSharedOutput::Assemble(Options, Output);
		ASSERT_TRUE(Assembled) << FormatShaderCompilerErrors(Assembled.Errors);
		ASSERT_EQ(Assembled.CompiledShaders.size(), Product.CompiledShaders.size());
		for (size_t Index = 0; Index < Product.CompiledShaders.size(); ++Index)
		{
			EXPECT_EQ(Assembled.CompiledShaders[Index].GetShaderCode().GetCodeFormat(), EShaderCodeFormat::MslSource);
			EXPECT_EQ(ShaderFormat::DecodeMetalMetadata(Assembled.CompiledShaders[Index].GetShaderCode()->Frequency, Assembled.CompiledShaders[Index].GetShaderCode()->PlatformData.GetBytes())->Bindings,
				ShaderFormat::DecodeMetalMetadata(Product.CompiledShaders[Index].GetShaderCode()->Frequency, Product.CompiledShaders[Index].GetShaderCode()->PlatformData.GetBytes())->Bindings);
			EXPECT_EQ(ShaderFormat::DecodeMetalMetadata(Assembled.CompiledShaders[Index].GetShaderCode()->Frequency, Assembled.CompiledShaders[Index].GetShaderCode()->PlatformData.GetBytes())->Identity,
				ShaderFormat::DecodeMetalMetadata(Product.CompiledShaders[Index].GetShaderCode()->Frequency, Product.CompiledShaders[Index].GetShaderCode()->PlatformData.GetBytes())->Identity);
		}
		auto CorruptCode = CopyShaderOutput(Output);
		for (auto& [Id, Value] : CorruptCode.Values)
			if (Id == ShaderValueId(0, false))
			{
				FByteBuffer Bytes(Value.begin(), Value.end());
				Bytes[0] = std::byte{0};
				Value = FSharedByteBuffer::Take(std::move(Bytes));
			}
		auto BadCode = std::move(CorruptCode).Build();
		ASSERT_TRUE(BadCode);
		auto Rejected = ShaderSharedOutput::Assemble(Options, *BadCode);
		ASSERT_FALSE(Rejected);
		EXPECT_EQ(Rejected.Status, EShaderBuildStatus::Error); EXPECT_FALSE(Rejected.Errors.empty());
		auto CorruptHash = CopyShaderOutput(Output);
		for (auto& [Id, Value] : CorruptHash.Values)
			if (Id == ShaderValueId(0, false))
			{
				FByteBuffer Bytes(Value.begin(), Value.end());
				Bytes.back() ^= std::byte{1};
				Value = FSharedByteBuffer::Take(std::move(Bytes));
			}
		auto BadHash = std::move(CorruptHash).Build();
		ASSERT_TRUE(BadHash);
		Rejected = ShaderSharedOutput::Assemble(Options, *BadHash);
		ASSERT_FALSE(Rejected);
		EXPECT_EQ(Rejected.Status, EShaderBuildStatus::Error); EXPECT_FALSE(Rejected.Errors.empty());
		auto CorruptMap = CopyShaderOutput(Output);
		for (auto& [Id, Value] : CorruptMap.Values)
			if (Id == ShaderValueId(0, true))
			{
				FByteBuffer Bytes(Value.begin(), Value.end());
				Bytes.back() ^= std::byte{1};
				Value = FSharedByteBuffer::Take(std::move(Bytes));
			}
		auto BadMap = std::move(CorruptMap).Build();
		ASSERT_TRUE(BadMap);
		Rejected = ShaderSharedOutput::Assemble(Options, *BadMap);
		ASSERT_FALSE(Rejected);
		EXPECT_EQ(Rejected.Status, EShaderBuildStatus::Error); EXPECT_FALSE(Rejected.Errors.empty());
	}

	TEST_F(FShaderDerivedDataTests, MetalCookedPayloadRoundTripsAndRejectsWrongTargetOrRemap)
	{
		auto Options = MakeOptions();
		Options.Target = MetalShaderTarget;
		const auto Product = MakeMetalOutput();
		ASSERT_TRUE(Product) << FormatShaderCompilerErrors(Product.Errors);
		FByteBuffer Bytes;
		FShaderOperationResult Error;
		ASSERT_TRUE((Error = ShaderCompiledOutput::Encode(Options, Product, Bytes)))
			<< std::string(Error.error());
		FShaderCompilerResult Loaded;
		ASSERT_TRUE((Error = ShaderCompiledOutput::Decode(Bytes, Options, Loaded)))
			<< std::string(Error.error());
		ASSERT_EQ(Loaded.CompiledShaders.size(), Product.CompiledShaders.size());
		for (size_t Index = 0; Index < Product.CompiledShaders.size(); ++Index)
		{
			const auto& Actual = Loaded.CompiledShaders[Index].GetShaderCode();
			const auto& Expected = Product.CompiledShaders[Index].GetShaderCode();
			EXPECT_EQ(Actual.GetTarget(), MetalShaderTarget);
			EXPECT_EQ(Actual.GetCodeFormat(), EShaderCodeFormat::MslSource);
			EXPECT_EQ(Actual->BinaryEntryPoint, "main0");
			EXPECT_EQ(Actual.GetCodeHash(), Expected.GetCodeHash());
			EXPECT_EQ(ShaderFormat::DecodeMetalMetadata(Actual->Frequency, Actual->PlatformData.GetBytes())->Bindings, ShaderFormat::DecodeMetalMetadata(Expected->Frequency, Expected->PlatformData.GetBytes())->Bindings);
			EXPECT_EQ(ShaderFormat::DecodeMetalMetadata(Actual->Frequency, Actual->PlatformData.GetBytes())->Identity, ShaderFormat::DecodeMetalMetadata(Expected->Frequency, Expected->PlatformData.GetBytes())->Identity);
		}
		auto VulkanOptions = MakeOptions();
		EXPECT_FALSE((Error = ShaderCompiledOutput::Decode(Bytes, VulkanOptions, Loaded)));
		EXPECT_TRUE(Loaded.CompiledShaders.empty());
		FByteBuffer VulkanBytes;
		ASSERT_TRUE(ShaderCompiledOutput::Encode(VulkanOptions, MakeOutput(), VulkanBytes));
		EXPECT_FALSE((Error = ShaderCompiledOutput::Decode(VulkanBytes, Options, Loaded)));
		auto CorruptMap = Bytes;
		CorruptMap.back() ^= std::byte{1};
		EXPECT_FALSE((Error = ShaderCompiledOutput::Decode(CorruptMap, Options, Loaded)));
		EXPECT_TRUE(Loaded.CompiledShaders.empty());
		auto CorruptMsl = Bytes;
		const auto Header = std::as_bytes(std::span(std::string_view("#include <metal_stdlib>")));
		const auto Match = std::ranges::search(CorruptMsl, Header);
		ASSERT_NE(Match.begin(), CorruptMsl.end());
		*Match.begin() = std::byte{0};
		EXPECT_FALSE((Error = ShaderCompiledOutput::Decode(CorruptMsl, Options, Loaded)));
	}

	TEST_F(FShaderDerivedDataTests, IndependentlyBuiltOutputIsValidatedAgainstRequest)
	{
		using namespace DerivedData;
		auto Options = MakeOptions();
		auto Output = Testing::WriteShaderOutput(Options, MakeOutput()); ASSERT_FALSE(Output.GetValues().empty());
		auto Clone = std::move(CopyShaderOutput(Output)).Build(); ASSERT_TRUE(Clone);
		EXPECT_FALSE(Clone->SharesStateWith(Output));
		EXPECT_TRUE(ShaderSharedOutput::Assemble(Options, *Clone));
		auto OtherOptions = Options;
		OtherOptions.VirtualShaderPath += ".other";
		EXPECT_FALSE(ShaderSharedOutput::Assemble(OtherOptions, Output));
		OtherOptions = Options;
		OtherOptions.Target = MetalShaderTarget;
		EXPECT_FALSE(ShaderSharedOutput::Assemble(OtherOptions, Output));
		auto RejectedRequest = Testing::WriteShaderOutput(OtherOptions, MakeOutput());
		EXPECT_TRUE(RejectedRequest.GetValues().empty());
		EXPECT_FALSE(ShaderSharedOutput::ReadErrors(RejectedRequest).empty());

		auto Tampered = CopyShaderOutput(Output);
		FByteBuffer Metadata(Tampered.Metadata.begin(), Tampered.Metadata.end());
		WriteU32At(Metadata, 12 + Options.VirtualShaderPath.size(),
			uint32(EShaderTargetPlatform::MacOS));
		Tampered.Metadata = FSharedByteBuffer::Take(std::move(Metadata));
		auto WrongMetadata = std::move(Tampered).Build(); ASSERT_TRUE(WrongMetadata);
		auto RejectedMetadata = ShaderSharedOutput::Assemble(Options, *WrongMetadata);
		ASSERT_FALSE(RejectedMetadata);
		EXPECT_EQ(RejectedMetadata.Status, EShaderBuildStatus::Error); EXPECT_FALSE(RejectedMetadata.Errors.empty());
	}

	TEST_F(FShaderDerivedDataTests, CancellationBeforeEncodingOrDuringSecondEntryLeavesContextEmpty)
	{
		using namespace DerivedData;
		class FCancelOwner final : public IRequestOwner
		{
		public:
			auto Begin(IRequest*) -> void override { ADD_FAILURE(); }
			auto End(IRequest*) -> TRefCountPtr<IRequest> override { ADD_FAILURE(); return {}; }
			auto BeginBarrier(const FRequestBarrier&) -> void override { ADD_FAILURE(); }
			auto EndBarrier(const FRequestBarrier&) -> void override { ADD_FAILURE(); }
			auto GetPriority() const -> ERequestPriority override { return ERequestPriority::Normal; }
			explicit FCancelOwner(uint32 Limit) : CancelAt(Limit) {}
			auto IsCanceled() const -> bool override { return ++Polls >= CancelAt; }
			const uint32 CancelAt;
			mutable uint32 Polls = 0;
		};
		auto Product = MakeOutput();
		Product.AddDiagnostics("warning before cancellation");
		for (const uint32 CancelAt : {1u, 5u}) {
			SCOPED_TRACE(CancelAt);
			FCancelOwner Owner(CancelAt);
			const auto Output = Testing::WriteShaderOutput(MakeOptions(), Product, Owner);
			EXPECT_EQ(Owner.Polls, CancelAt);
			EXPECT_TRUE(Output.GetValues().empty());
			EXPECT_TRUE(Output.GetMetadata().empty());
			EXPECT_TRUE(Output.GetObservations().empty());
			EXPECT_FALSE(Output.HasError());
		}
	}

	TEST_F(FShaderDerivedDataTests, SharedOutputRejectsMalformedMetadataCodeAndReflection)
	{
		using namespace DerivedData;
		const auto Options = MakeOptions();
		auto Output = Testing::WriteShaderOutput(Options, MakeOutput()); ASSERT_FALSE(Output.GetValues().empty());
		for (uint32 Fault = 0; Fault < 9; ++Fault)
		{
			SCOPED_TRACE(Fault);
			auto Data = CopyShaderOutput(Output);
			if (Fault == 0) ++Data.SchemaVersion;
			if (Fault == 1) Data.Metadata = FSharedByteBuffer::Copy(Data.Metadata.GetBytes().first(4));
			if (Fault == 2) Data.Values.pop_back();
			if (Fault == 3) Data.Values.push_back({FValueId::FromName("Unexpected"), FSharedByteBuffer::Take(FByteBuffer(1))});
			if (Fault >= 4) for (auto& [Id, Value] : Data.Values)
			{
				if ((Fault < 6 && Id == ShaderValueId(0, false)) || (Fault >= 6 && Id == ShaderValueId(0, true)))
				{
					FByteBuffer Bytes(Value.begin(), Value.end());
					if (Fault == 4) Bytes[0] ^= std::byte{1};
					if (Fault == 5) Bytes[12] ^= std::byte{1};
					if (Fault == 6) WriteU32At(Bytes, 0, 65537);
					if (Fault == 7) Bytes.pop_back();
					if (Fault == 8) Bytes.push_back(std::byte{});
					Value = FSharedByteBuffer::Take(std::move(Bytes));
				}
			}
			auto Bad = std::move(Data).Build(); ASSERT_TRUE(Bad);
			EXPECT_FALSE(ShaderSharedOutput::Assemble(Options, *Bad));
		}
		uint32 Checks = 0;
		auto Cancelled = ShaderSharedOutput::Assemble(Options, Output, [&] { return ++Checks == 3; });
		ASSERT_FALSE(Cancelled); EXPECT_EQ(Cancelled.Status, EShaderBuildStatus::Canceled); EXPECT_TRUE(Cancelled.Errors.empty());
		const auto CanceledAssembly = ShaderSharedOutput::Assemble(Options, Output, [] { return true; });
		EXPECT_EQ(CanceledAssembly.Status, EShaderBuildStatus::Canceled); EXPECT_TRUE(CanceledAssembly.CompiledShaders.empty()); EXPECT_TRUE(CanceledAssembly.Errors.empty());
	}

}
