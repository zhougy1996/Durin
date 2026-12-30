#if DURIN_WITH_EDITOR
#include "ShaderFormat.h"
#include "MetalShaderFormat.h"
#endif

#include "Shader/Shader.h"
#include "ShaderCore.h"
#include "Shader/ShaderCookedLibrary.h"
#include "ShaderLibraryTestSupport.h"

#include "Hash/XxHash.h"
#include "Serialization/MemoryArchive.h"

#include "gtest/gtest.h"

namespace Durin
{
#if DURIN_WITH_EDITOR
	namespace
	{
		struct FTestOwners
		{
			FShaderParameterMemberMetadata View{.Name = "View", .Size = sizeof(FRHIUniformBufferRange)};
			FShaderParametersMetadata Metadata{.StructSize = sizeof(FRHIUniformBufferRange), .Members = std::span(&View, 1)};
			FShaderType Fragment{"FTestFragment", "/Test/Library", EShaderFrequency::Fragment, "FragmentMain",
				{}, nullptr, {}, &Metadata};
			FShaderType Vertex{"FTestVertex", "/Test/Library", EShaderFrequency::Vertex, "VertexMain"};
			std::vector<const FShaderType*> Types{&Fragment, &Vertex};

			auto Request() const -> FShaderRuntimeRequest
			{
				auto Result = Testing::MakeLibraryRequest();
				Result.Members.front().ParameterSchemaIdentity = (*Fragment.GetParameterLayout())->Identity;
				return Result;
			}
		};

		auto MakeShader(
			std::string EntryPoint,
			EShaderFrequency Frequency,
			uint32 Bound) -> FShaderCompilerOutput
		{
			const std::array<uint32, 5> Words = {
				0x07230203u, 0x00010500u, 0u, Bound, 0u};
			FShaderCodeBuilder Shader;
			Shader.Frequency = Frequency;
			Shader.SourceEntryPoint = std::move(EntryPoint);
			Shader.BinaryEntryPoint = "main";
			Shader.DebugName = Shader.SourceEntryPoint;
			Shader.Code = FSharedByteBuffer::Copy(std::as_bytes(std::span(Words)));

			if (Frequency == EShaderFrequency::Fragment)
			{
				Shader.ParameterNames.push_back("View");
				Shader.Descriptors.push_back({.StageFlags = EShaderStageFlags::Fragment,
					.SetIndex = 1, .BindingIndex = 5, .Type = ERHIBindingType::UniformBuffer, .ConstantBufferSize = 64});
			}
			return FShaderCompilerOutput::Finalize(std::move(Shader)).value();
		}

		auto MakeOutput() -> FShaderCompilerResult
		{
			FShaderCompilerResult Output;
			Output.Status = EShaderBuildStatus::Ok;
			Output.CompiledShaders.push_back(MakeShader(
				"FragmentMain", EShaderFrequency::Fragment, 1));
			Output.CompiledShaders.push_back(MakeShader(
				"VertexMain", EShaderFrequency::Vertex, 2));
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
				Shader.Descriptors = Stage.GetShaderCode()->Descriptors;
				if (Shader.Frequency == EShaderFrequency::Fragment) Shader.ParameterNames.push_back("View");
				Shader.Target = MetalLibraryShaderTarget;
				Shader.CodeFormat = EShaderCodeFormat::MetalLibrary;
				Shader.BinaryEntryPoint = "main0";
				FByteBuffer Library(88);
				Library[0] = std::byte{'M'}; Library[1] = std::byte{'T'};
				Library[2] = std::byte{'L'}; Library[3] = std::byte{'B'};
				Library[16] = std::byte{88};
				Shader.Code = FSharedByteBuffer::Take(std::move(Library));

				auto Map = ShaderFormat::BuildMetalBindingMap(Shader.Frequency, Shader.Descriptors);
				if (!Map) return FShaderCompilerResult::Failure("Metal shader binding remap exceeds or conflicts with native slots");
				Shader.PlatformData = ShaderFormat::EncodeMetalMetadata(Shader.Frequency,
					{std::move(Map->Bindings), Map->Identity}).value();
				Stage = FShaderCompilerOutput::Finalize(std::move(Shader)).value();
			}
			return Output;
		}
	}
#endif

	TEST(FShaderRuntimeInventoryTests, RegisteredSignaturesRejectStaleRequestsAndIgnoreHostRelocation)
	{
		FShaderParameterMemberMetadata Member{.Name = "Input", .Size = sizeof(void*),
			.Type = EShaderParameterType::Texture, .bOptional = true, .ShaderType = "Texture2D"};
		const FShaderParametersMetadata Metadata{.StructSize = 32, .Members = std::span(&Member, 1)};
		FShaderRuntimeRequest Original;
		FXxHash128 OriginalKey;
		const auto Register = [&](bool First, bool Compatible) {
			FShaderType Type("RegisteredFragment", "/Unit/Test", EShaderFrequency::Fragment,
				"FragmentMain", {}, nullptr, {}, &Metadata);
			FShaderRequestRegistration Registration;
			const std::array Types{&Type};
			ASSERT_TRUE(RegisterShaderRuntimeRequest(Testing::MakeLibraryRequest(), EShaderRequestEligibility::GameAndEditor,
				Registration, Types));
			const auto Requests = GetRegisteredShaderRuntimeRequests(EShaderTargetProfile::Game,
				EShaderRuntimeRequestCategory::GlobalSet);
			const auto FoundRequest = std::ranges::find(Requests, "Tests.Primary", &FShaderRuntimeRequest::Name);
			ASSERT_NE(FoundRequest, Requests.end());
			const auto& Request = *FoundRequest;
			FXxHash128 Key;
			ASSERT_TRUE(BuildShaderRuntimeRequestIdentity(Request, Key));
			if (First)
			{
				Original = Request;
				OriginalKey = Key;
			}
			EXPECT_EQ(Key == OriginalKey, Compatible);
			std::vector<const FShaderType*> Found;
			EXPECT_EQ(GetShaderRuntimeRequestBuildTypes(Original, Found).has_value(), Compatible);
			EXPECT_EQ(Found.size(), Compatible ? 1u : 0u);
			ASSERT_TRUE(Registration.Reset());
		};
		Register(true, true);
		Member.Offset = 16;
		Register(false, true);
		Member.Type = EShaderParameterType::GraphTexture;
		Register(false, false);
		Member.Type = EShaderParameterType::Texture;
		Member.ShaderType = "TextureCube";
		Register(false, false);
	}

#if DURIN_WITH_EDITOR
	TEST(FShaderCookedLibraryTests, RegisteredContentSurvivesProducerAndRelocatesOnLoad)
	{
		auto Request = Testing::MakeLibraryRequest();
		FShaderParameterMemberMetadata Member{.Name = "View", .Size = sizeof(FRHIUniformBufferRange)};
		const FShaderParametersMetadata Metadata{.StructSize = 16 + sizeof(FRHIUniformBufferRange),
			.Members = std::span(&Member, 1)};
		const auto Register = [&] {
			return FShaderType("FTestFragment", "/Test/Library", EShaderFrequency::Fragment, "FragmentMain",
				{}, nullptr, {}, &Metadata);
		};
		FByteBuffer Bytes;
		{
			const auto Producer = Register();
			FShaderType Vertex("FTestVertex", "/Test/Library", EShaderFrequency::Vertex, "VertexMain");
			Request.Members.front().ParameterSchemaIdentity = (*Producer.GetParameterLayout())->Identity;
			FShaderCookedLibraryRecord Record{Request, {7, 9},
				FShaderMapBuildContent::Build(std::array<const FShaderType*, 2>{&Producer, &Vertex}, MakeOutput(), VulkanShaderTarget).value()};
			ASSERT_TRUE(EncodeShaderCookedLibrary(Request.TargetPlatform, Request.TargetProfile, std::span(&Record, 1), Bytes));
		}
		Member.Offset = 16;
		const auto Target = Register();
		FShaderCookedLibrary Library;
		ASSERT_TRUE(Testing::OpenShaderLibrary(Bytes, Request.TargetPlatform, Request.TargetProfile,
			std::span(&Request, 1), Library));
		FShaderType Vertex("FTestVertex", "/Test/Library", EShaderFrequency::Vertex, "VertexMain");
		const std::array<const FShaderType*, 2> Types{&Vertex, &Target};
		FShaderMapBuildContent Content;
		ASSERT_TRUE(Library.LoadContent(Request, Types, Content));
		ASSERT_EQ(Content.Entries.size(), 2u);
		ASSERT_EQ(Content.Entries.front().Bindings.Members.size(), 1u);
		EXPECT_TRUE(Content.Resources.front().GetCode().IsEmpty());
		FShaderMapBase Map;
		const auto Restore = [&] { return Map.InitializeContent(Content, Library.GetTarget(), &Library); };
		ASSERT_TRUE(Restore());
		const auto& Uniforms = Map.GetShader(&Target)->GetBindings().GetUniformBuffers();
		ASSERT_EQ(Uniforms.size(), 1u);
		EXPECT_EQ(Uniforms.front(), (FShaderParameterBinding{16, 1, 5, EShaderParameterType::UniformBuffer, 1}));
		const FShaderType Missing("MissingLayout", "/Test/Library", EShaderFrequency::Fragment, "FragmentMain");
		auto Unregistered = Content;
		Unregistered.Entries.front().Key.Type = &Missing;
		Unregistered.Entries.front().Bindings = {};
		EXPECT_FALSE(Map.InitializeContent(std::move(Unregistered), Library.GetTarget(), &Library));
		Content.Entries.front().Bindings.Members.front().MemberIndex = 1;
		EXPECT_FALSE(Restore());
	}

	TEST(FShaderCookedLibraryTests, SharedEntryKeepsLogicalBindingsAcrossReorderedCompilerProducts)
	{
		FTestOwners Owners;
		const FShaderParameterMemberMetadata View{.Name = "View", .Offset = sizeof(FRHIUniformBufferRange),
			.Size = sizeof(FRHIUniformBufferRange), .bOptional = true};
		const FShaderParametersMetadata Metadata{.StructSize = 2 * sizeof(FRHIUniformBufferRange), .Members = std::span(&View, 1)};
		const FShaderType Other("FTestOther", "/Test/Library", EShaderFrequency::Fragment, "FragmentMain",
			{}, nullptr, {}, &Metadata, EShaderTypeCategory::Global);
		auto Request = Owners.Request();
		Request.Members.insert(Request.Members.begin() + 1, FShaderRuntimeRequestMember{
			"FTestOther", "FragmentMain", EShaderFrequency::Fragment, (*Other.GetParameterLayout())->Identity});
		Owners.Types.push_back(&Other);
		FShaderCompileOptions Options(VulkanShaderTarget);
		ASSERT_TRUE(BuildShaderMapCompileOptions(Owners.Types, Options));
		ASSERT_EQ(Options.EntryPoints.size(), 2u);
		auto Output = MakeOutput();
		// Equal code bytes, different execution and physical interfaces.
		Output.CompiledShaders[1] = MakeShader("VertexMain", EShaderFrequency::Vertex, 1);
		FShaderCookedLibraryRecord Record{Request, {7, 9}, FShaderMapBuildContent::Build(Owners.Types, Output, VulkanShaderTarget).value()};
		const auto Encode = [&](FByteBuffer& Bytes) {
			return EncodeShaderCookedLibrary(Request.TargetPlatform, Request.TargetProfile, std::span(&Record, 1), Bytes);
		};
		FByteBuffer First, Second;
		ASSERT_TRUE(Encode(First));
		std::ranges::reverse(Owners.Types);
		std::ranges::reverse(Output.CompiledShaders);
		Record.Content = FShaderMapBuildContent::Build(Owners.Types, Output, VulkanShaderTarget).value();
		FShaderCompileOptions Reversed(VulkanShaderTarget);
		ASSERT_TRUE(BuildShaderMapCompileOptions(Owners.Types, Reversed));
		EXPECT_EQ(Options.ParameterSignatures, Reversed.ParameterSignatures);
		ASSERT_TRUE(Encode(Second));
		EXPECT_EQ(First, Second);

		const auto Check = [&](FShaderMapBase& Map) {
			const auto* A = Map.GetShader(&Owners.Fragment);
			const auto* B = Map.GetShader(&Other);
			const auto* C = Map.GetShader(&Owners.Vertex);
			ASSERT_TRUE(A && B && C);
			ASSERT_EQ(Map.GetResource()->GetNumShaders(), 2u);
			EXPECT_EQ(A->GetResourceIndex(), B->GetResourceIndex());
			EXPECT_NE(A->GetResourceIndex(), C->GetResourceIndex());
			const auto& Fragment = Map.GetResource()->GetStage(A->GetResourceIndex());
			const auto& Vertex = Map.GetResource()->GetStage(C->GetResourceIndex());
			EXPECT_EQ(Fragment.GetCodeHash(), Vertex.GetCodeHash());
			EXPECT_NE(Fragment.GetShaderIdentity(), Vertex.GetShaderIdentity());
			const FRHIUniformBufferRange Values[] = {{.Offset = 16, .Size = 64}, {.Offset = 96, .Size = 64}};
			const auto Left = ResolveShaderParameterResources(Owners.Metadata, A->GetBindings(), Values);
			const auto Right = ResolveShaderParameterResources(Metadata, B->GetBindings(), Values);
			ASSERT_EQ(Left.size(), 1u);
			ASSERT_EQ(Right.size(), 1u);
			EXPECT_EQ(Left.front().Offset, 16u);
			EXPECT_EQ(Right.front().Offset, 96u);
			EXPECT_EQ(Left.front().BindingIndex, 5u);
			EXPECT_EQ(Right.front().BindingIndex, 5u);
		};
		FShaderMapBase Map;
		ASSERT_TRUE(Map.Initialize(Owners.Types, Output, VulkanShaderTarget));
		Record.Content = {};
		Output.CompiledShaders.clear();
		Check(Map);
		FShaderCookedLibrary Library;
		ASSERT_TRUE(Testing::OpenShaderLibrary(First, Request.TargetPlatform, Request.TargetProfile, std::span(&Request, 1), Library));
		FShaderMapBuildContent Content;
		ASSERT_TRUE(Library.LoadContent(Request, Owners.Types, Content));
		ASSERT_EQ(Content.Entries.size(), 3u);
		ASSERT_EQ(Content.Resources.size(), 2u);
		EXPECT_TRUE(Content.Resources.front().GetCode().IsEmpty());
		std::ranges::reverse(Content.Entries);
		const auto Restore = [&] { return Map.InitializeContent(Content, Library.GetTarget(), &Library); };
		ASSERT_TRUE(Restore());
		auto& Last = Content.Entries.back();
		const auto Original = Last;
		Last.ResourceIndex = Content.Entries.front().ResourceIndex;
		EXPECT_FALSE(Restore());
		Last.ResourceIndex = INDEX_NONE_U32;
		EXPECT_FALSE(Restore());
		Last = Content.Entries.front();
		EXPECT_FALSE(Restore());
		Last = Original;
		Last.Bindings.Members.front().BindingIndex++;
		EXPECT_FALSE(Restore());
		Last = Original;
		ASSERT_TRUE(Map.InitializeContent(std::move(Content), Library.GetTarget(), &Library));
		Check(Map);

		// A retained resource can still supply Cook after its map and the original library handle are gone.
		const auto Resource = Map.GetResourceRef();
		Map.Reset();
		Library = {};
		FMaterialShaderCodeTable Code;
		ASSERT_TRUE(Resource->CollectShaderCode(Code));
		ASSERT_EQ(Code.size(), 1u);
		EXPECT_EQ(FXxHash128::HashBuffer(Code.begin()->second), Code.begin()->first);
	}

	TEST(FShaderCookedLibraryTests, EqualBytesAndEntryNamesKeepDifferentPhysicalInterfaces)
	{
		FTestOwners Owners;
		const FShaderType Other("FTestOther", "/Test/Library", EShaderFrequency::Fragment, "FragmentMain",
			{}, nullptr, {}, &Owners.Metadata);
		auto Request = Owners.Request();
		Request.Members.back() = Request.Members.front();
		Request.Members.back().TypeName = Other.GetName();
		const auto First = MakeShader("FragmentMain", EShaderFrequency::Fragment, 1);
		const auto& Stage = First.GetShaderCode();
		FShaderCodeBuilder Input;
		static_cast<FShaderMetadata&>(Input) = Stage.GetMetadata();
		Input.Code = Stage.GetCode();
		Input.ParameterNames = {"View"};
		Input.Descriptors.front().BindingIndex = 11;
		const auto Second = FShaderCompilerOutput::Finalize(std::move(Input)).value();
		ASSERT_EQ(Second.GetShaderCode().GetCodeHash(), Stage.GetCodeHash());
		FShaderCookedLibraryRecord Record{Request, {9, 11}, {
			{{{&Owners.Fragment}, 0, Owners.Fragment.BindParameters(First).value()},
			 {{&Other}, 1, Other.BindParameters(Second).value()}},
			{Stage, Second.GetShaderCode()}}};
		FByteBuffer Bytes;
		const auto Encode = [&] { return EncodeShaderCookedLibrary(Request.TargetPlatform,
			Request.TargetProfile, std::span(&Record, 1), Bytes); };
		ASSERT_TRUE(Encode());
		FShaderCookedLibrary Library;
		ASSERT_TRUE(Testing::OpenShaderLibrary(Bytes, Request.TargetPlatform, Request.TargetProfile,
			std::span(&Request, 1), Library));
		const std::array<const FShaderType*, 2> Types{&Other, &Owners.Fragment};
		FShaderMapBuildContent Loaded;
		ASSERT_TRUE(Library.LoadContent(Request, Types, Loaded));
		ASSERT_EQ(Loaded.Resources.size(), 2u);
		FShaderMapBase Map;
		ASSERT_TRUE(Map.InitializeContent(Loaded, Library.GetTarget(), &Library));
		EXPECT_EQ(Map.GetShader(&Other)->GetBindings().GetUniformBuffers().front().BindingIndex, 11u);
		EXPECT_EQ(Map.GetShader(&Owners.Fragment)->GetBindings().GetUniformBuffers().front().BindingIndex, 5u);
		std::swap(Loaded.Entries[0].ResourceIndex, Loaded.Entries[1].ResourceIndex);
		EXPECT_FALSE(Map.InitializeContent(std::move(Loaded), Library.GetTarget(), &Library));
		std::swap(Record.Content.Entries[0].ResourceIndex, Record.Content.Entries[1].ResourceIndex);
		EXPECT_FALSE(Encode());
	}

	TEST(FShaderCookedLibraryTests, BindingCodecRejectsTruncationStaleIdentityAndNoncanonicalMembers)
	{
		FShaderBindingContent Content{{3, 5}, {{0, EShaderParameterType::Texture, 2, 3, 2},
			{1, EShaderParameterType::Sampler, 2, 4, 1}}};
		FByteBuffer WriterStorage;
		FMemoryWriter Writer(WriterStorage);
		Content.Write(Writer);
		const auto Bytes = std::move(WriterStorage);
		FMemoryReader Truncated(FByteView(Bytes).first(Bytes.size() - 1));
		EXPECT_FALSE(FShaderBindingContent::Read(Truncated, Content.SchemaIdentity));
		FMemoryReader Stale(Bytes);
		EXPECT_FALSE(FShaderBindingContent::Read(Stale, {3, 6}));
		std::ranges::reverse(Content.Members);
		FByteBuffer ReversedStorage;
		FMemoryWriter Reversed(ReversedStorage);
		Content.Write(Reversed);
		const auto Invalid = std::move(ReversedStorage);
		FMemoryReader Reader(Invalid);
		EXPECT_FALSE(FShaderBindingContent::Read(Reader, Content.SchemaIdentity));
	}

	TEST(FShaderCookedLibraryTests,
		CanonicalContentAndAddressableStages)
	{
		FTestOwners Owners;
		const auto Request = Owners.Request();
		FShaderCookedLibraryRecord Record{
			.Request = Request,
			.ProductionIdentity = {17, 29},
			.Content = FShaderMapBuildContent::Build(Owners.Types, MakeOutput(), VulkanShaderTarget).value(),
		};
		Durin::FByteBuffer First;
		Durin::FByteBuffer Second;
		FShaderOperationResult Error;
		ASSERT_TRUE((Error = EncodeShaderCookedLibrary(EShaderTargetPlatform::Win64, EShaderTargetProfile::Game, std::span(&Record, 1), First))) << std::string(Error.error());
		const auto& Stage = Record.Content.Resources.front();
		const FMaterialShaderCodeTable MaterialStages{{Stage.GetCodeHash(), Stage.GetCode()}};
		ASSERT_TRUE((Error = EncodeShaderCookedLibrary(EShaderTargetPlatform::Win64, EShaderTargetProfile::Game,
			std::span(&Record, 1), Second, MaterialStages))) << Error.error();
		EXPECT_EQ(First, Second);

		FShaderCookedLibrary Library;
		ASSERT_TRUE((Error = Testing::OpenShaderLibrary(First, EShaderTargetPlatform::Win64, EShaderTargetProfile::Game, std::span(&Request, 1), Library))) << std::string(Error.error());
		auto ChangedSchema = Request;
		ChangedSchema.Members.front().ParameterSchemaIdentity = {.HashLow = 1};
		FShaderMapBuildContent RejectedSchema;
		EXPECT_FALSE(Library.LoadContent(ChangedSchema, Owners.Types, RejectedSchema));
		FShaderMapBuildContent LoadedContent;
		auto& Loaded = LoadedContent.Resources;
		ASSERT_TRUE((Error = Library.LoadContent(Request, Owners.Types, LoadedContent))) << std::string(Error.error());
		ASSERT_EQ(Loaded.size(), 2u);
		const auto& Fragment = Loaded.at(LoadedContent.Entries.front().ResourceIndex);
		EXPECT_EQ(Fragment->SourceEntryPoint, "FragmentMain");
		EXPECT_EQ(Fragment->Descriptors,
			Stage->Descriptors);
		EXPECT_EQ(Loaded[LoadedContent.Entries.back().ResourceIndex]->SourceEntryPoint, "VertexMain");
		EXPECT_TRUE(std::ranges::equal(Library.LoadShaderCode(Fragment.GetCodeHash()).GetBytes(),
			Stage.GetCode().GetBytes()));
	}


	TEST(FShaderCookedLibraryTests,
		RejectsWrongTargetMissingRequestAndCorruptBytes)
	{
		FTestOwners Owners;
		const auto Request = Owners.Request();
		const FShaderCookedLibraryRecord Record{
			.Request = Request,
			.ProductionIdentity = {3, 5},
			.Content = FShaderMapBuildContent::Build(Owners.Types, MakeOutput(), VulkanShaderTarget).value(),
		};
		Durin::FByteBuffer Bytes;
		FShaderOperationResult Error;
		ASSERT_TRUE((Error = EncodeShaderCookedLibrary(EShaderTargetPlatform::Win64, EShaderTargetProfile::Game, std::span(&Record, 1), Bytes))) << std::string(Error.error());

		for (const size_t Offset : {size_t{4}, size_t{8}, size_t{140}})
		{
			auto Invalid = Bytes;
			Invalid[Offset] ^= std::byte{0x40};
			FShaderCookedLibrary Rejected;
			const auto Result = Testing::OpenShaderLibrary(Invalid, EShaderTargetPlatform::Win64,
				EShaderTargetProfile::Game, std::span(&Request, 1), Rejected);
			ASSERT_FALSE(Result);
		}

		FShaderCookedLibrary Library;
		EXPECT_FALSE((Error = Testing::OpenShaderLibrary(Bytes, EShaderTargetPlatform::Win64, EShaderTargetProfile::EditorValidation, {}, Library)));
		const FShaderRuntimeRequest Missing = Testing::MakeLibraryRequest("Tests.Missing");
		EXPECT_FALSE((Error = Testing::OpenShaderLibrary(Bytes, EShaderTargetPlatform::Win64, EShaderTargetProfile::Game, std::span(&Missing, 1), Library)));
		const auto& Stage = Record.Content.Resources.front();
		{
			auto Damaged = Bytes;
			const auto& Name = Request.Members.back().EntryPoint;
			const auto Entry = std::ranges::search(Damaged, std::as_bytes(std::span(Name)));
			ASSERT_FALSE(Entry.empty());
			*Entry.begin() ^= std::byte{1};
			FShaderCookedLibrary Corrupt;
			ASSERT_TRUE(Testing::OpenShaderLibrary(Damaged, Request.TargetPlatform, Request.TargetProfile,
				std::span(&Request, 1), Corrupt));
			FShaderMapBuildContent Content;
			Content.Resources.push_back(Stage);
			Content.Entries.emplace_back();
			EXPECT_FALSE(Corrupt.LoadContent(Request, Owners.Types, Content));
			EXPECT_TRUE(Content.Resources.empty());
			EXPECT_TRUE(Content.Entries.empty());
		}
		auto Range = std::ranges::search(Bytes, Stage.GetCode().GetBytes());
		ASSERT_FALSE(Range.empty());
		*Range.begin() ^= std::byte{1};
		ASSERT_TRUE((Error = Testing::OpenShaderLibrary(Bytes, EShaderTargetPlatform::Win64, EShaderTargetProfile::Game, std::span(&Request, 1), Library)));
		FShaderMapBuildContent LoadedContent;
		ASSERT_TRUE(Library.LoadContent(Request, Owners.Types, LoadedContent));
		EXPECT_TRUE(Library.LoadShaderCode(Stage.GetCodeHash()).IsEmpty());
	}

	TEST(FShaderCookedLibraryTests, UnregisteredAllocationsCannotEnterShaderMaps)
	{
		FShaderType Fragment("FTestFragment", "/Test/Library", EShaderFrequency::Fragment, "FragmentMain");
		FShaderType Vertex("FTestVertex", "/Test/Library", EShaderFrequency::Vertex, "VertexMain");
		const auto Output = MakeOutput();
		const std::array Types{&Fragment, &Vertex};
		const auto& Stages = Output.CompiledShaders;
		EXPECT_TRUE(Vertex.BindParameters(Stages.back()));
		const auto Bound = Fragment.BindParameters(Stages.front());
		ASSERT_FALSE(Bound);
		EXPECT_TRUE(Bound.error().contains("Unclaimed"));
		FShaderMapBase Map;
		EXPECT_FALSE(Map.Initialize(Types, Output, VulkanShaderTarget));
		EXPECT_FALSE(Map.InitializeContent({{FShaderMapEntry{{&Fragment}, 0}}, {Stages.front().GetShaderCode()}}, VulkanShaderTarget));
		EXPECT_EQ(Map.GetShader(&Fragment), nullptr);
		FByteBuffer Bytes;
		const FShaderCookedLibraryRecord Record{Testing::MakeLibraryRequest(), {7, 11},
			{{{{&Fragment}, 0}, {{&Vertex}, 1}}, {Stages.front().GetShaderCode(), Stages.back().GetShaderCode()}}};
		EXPECT_FALSE(EncodeShaderCookedLibrary(Record.Request.TargetPlatform, Record.Request.TargetProfile,
			std::span(&Record, 1), Bytes));
	}

	TEST(FShaderCookedLibraryTests, CanceledCompilationCannotBePublishedAsCookedCompilerOutput)
	{
		FTestOwners Owners;
		auto Output = MakeOutput();
		Output.Status = EShaderBuildStatus::Canceled;
		EXPECT_FALSE(FShaderMapBuildContent::Build(Owners.Types, Output, VulkanShaderTarget));
		Output.Status = EShaderBuildStatus::Ok;
		Owners.Types.clear();
		EXPECT_FALSE(FShaderMapBuildContent::Build(Owners.Types, Output, VulkanShaderTarget));
	}

	TEST(FShaderCookedLibraryTests, MacOSLibraryKeepsBinaryAndRejectsVulkanAdmission)
	{
		FTestOwners Owners;
		auto Request = Owners.Request();
		Request.TargetPlatform = EShaderTargetPlatform::MacOS;
		auto Output = MakeMetalOutput();
		ASSERT_TRUE(Output) << FormatShaderCompilerErrors(Output.Errors);
		const FShaderCookedLibraryRecord Record{
			.Request = Request, .ProductionIdentity = {7, 11}, .Content = FShaderMapBuildContent::Build(Owners.Types, Output, MetalLibraryShaderTarget).value()};
		FByteBuffer Bytes;
		FShaderOperationResult Error;
		ASSERT_TRUE((Error = EncodeShaderCookedLibrary(EShaderTargetPlatform::MacOS,
			EShaderTargetProfile::Game, std::span(&Record, 1), Bytes)))
			<< std::string(Error.error());
		FShaderCookedLibrary Library;
		ASSERT_TRUE((Error = Testing::OpenShaderLibrary(Bytes, EShaderTargetPlatform::MacOS,
			EShaderTargetProfile::Game, std::span(&Request, 1), Library)))
			<< std::string(Error.error());
		FShaderMapBuildContent LoadedContent;
		auto& Loaded = LoadedContent.Resources;
		ASSERT_TRUE((Error = Library.LoadContent(Request, Owners.Types, LoadedContent))) << std::string(Error.error());
		ASSERT_EQ(Loaded.size(), 2u);
		const auto& Fragment = Loaded.at(LoadedContent.Entries.front().ResourceIndex);
		EXPECT_EQ(Fragment.GetTarget(), MetalLibraryShaderTarget);
		EXPECT_EQ(Fragment.GetCodeFormat(), EShaderCodeFormat::MetalLibrary);
		EXPECT_EQ(Fragment->BinaryEntryPoint, "main0");
		EXPECT_EQ(ShaderFormat::DecodeMetalMetadata(Fragment->Frequency, Fragment->PlatformData.GetBytes())->Identity,
			ShaderFormat::DecodeMetalMetadata(Output.CompiledShaders[0].GetShaderCode()->Frequency, Output.CompiledShaders[0].GetShaderCode()->PlatformData.GetBytes())->Identity);
		EXPECT_TRUE(std::ranges::equal(Library.LoadShaderCode(Fragment.GetCodeHash()), Output.CompiledShaders[0].GetShaderCode().GetCode()));
		EXPECT_FALSE((Error = Testing::OpenShaderLibrary(Bytes, EShaderTargetPlatform::Win64,
			EShaderTargetProfile::Game, {}, Library)));
		auto WrongOutput = MakeOutput();
		const FShaderCookedLibraryRecord WrongRecord{
			.Request = Request, .ProductionIdentity = {7, 11}, .Content = FShaderMapBuildContent::Build(Owners.Types, WrongOutput, VulkanShaderTarget).value()};
		EXPECT_FALSE((Error = EncodeShaderCookedLibrary(EShaderTargetPlatform::MacOS,
			EShaderTargetProfile::Game, std::span(&WrongRecord, 1), Bytes)));
	}
#endif
}
