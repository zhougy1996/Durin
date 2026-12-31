#if DURIN_WITH_EDITOR
#include "ShaderFormat.h"
#include "MetalShaderFormat.h"
#endif

#include "Shader/Shader.h"
#include "ShaderCore.h"
#include "Shader/ShaderCookedLibrary.h"
#include "ShaderLibraryTestSupport.h"

#include "Misc/FileHelper.h"
#include "NativeTestSupport.h"
#include "Hash/XxHash.h"
#include "Serialization/MemoryArchive.h"

#include "gtest/gtest.h"

namespace Durin
{
#if DURIN_WITH_EDITOR
	namespace
	{
		auto MakeMap(std::span<const FShaderType* const> Types, const FShaderCompilerResult& Output,
			const FShaderTargetIdentity& Target) -> std::shared_ptr<FShaderMapBase>
		{
			auto Map = std::make_shared<FShaderMapBase>();
			const auto Status = Map->Initialize(Types, Output, Target);
			EXPECT_TRUE(Status) << Status.error();
			return Map;
		}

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
			FShaderLibraryCooker Cooker(Request.TargetPlatform, Request.TargetProfile);
			ASSERT_TRUE(FShaderLibraryCooker::AddShaderMap(Request, {7, 9},
				*MakeMap(std::array<const FShaderType*, 2>{&Producer, &Vertex}, MakeOutput(), VulkanShaderTarget)));
			ASSERT_TRUE(Cooker.Save(Bytes));
		}
		Member.Offset = 16;
		const auto Target = Register();
		FShaderCookedLibrary Library;
		ASSERT_TRUE(Testing::OpenShaderLibrary(Bytes, Request.TargetPlatform, Request.TargetProfile,
			std::span(&Request, 1), Library));
		FShaderType Vertex("FTestVertex", "/Test/Library", EShaderFrequency::Vertex, "VertexMain");
		const std::array<const FShaderType*, 2> Types{&Vertex, &Target};
		FShaderMapBase Map;
		ASSERT_TRUE(Library.LoadShaderMap(Request, Types, Map));
		EXPECT_TRUE(Map.GetResource()->GetStage(0).GetCode().IsEmpty());
		const auto& Uniforms = Map.GetShader(&Target)->GetBindings().GetUniformBuffers();
		ASSERT_EQ(Uniforms.size(), 1u);
		EXPECT_EQ(Uniforms.front(), (FShaderParameterBinding{16, 1, 5, EShaderParameterType::UniformBuffer, 1}));
		const FShaderType Missing("MissingLayout", "/Test/Library", EShaderFrequency::Fragment, "FragmentMain");
		const auto* Installed = Map.GetShader(&Target);
		const std::array Wrong{&Missing, static_cast<const FShaderType*>(&Vertex)};
		EXPECT_FALSE(Library.LoadShaderMap(Request, Wrong, Map));
		EXPECT_EQ(Map.GetShader(&Target), Installed);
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
		const auto Encode = [&](FByteBuffer& Bytes) -> FShaderOperationResult {
			FShaderLibraryCooker Cooker(Request.TargetPlatform, Request.TargetProfile);
			if (auto Result = FShaderLibraryCooker::AddShaderMap(Request, {7, 9}, *MakeMap(Owners.Types, Output, VulkanShaderTarget)); !Result)
				return Result;
			return Cooker.Save(Bytes);
		};
		FByteBuffer First, Second;
		ASSERT_TRUE(Encode(First));
		std::ranges::reverse(Owners.Types);
		std::ranges::reverse(Output.CompiledShaders);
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
		Output.CompiledShaders.clear();
		Check(Map);
		FShaderCookedLibrary Library;
		ASSERT_TRUE(Testing::OpenShaderLibrary(First, Request.TargetPlatform, Request.TargetProfile, std::span(&Request, 1), Library));
		ASSERT_TRUE(Library.LoadShaderMap(Request, Owners.Types, Map));
		EXPECT_TRUE(Map.GetResource()->GetStage(0).GetCode().IsEmpty());
		Check(Map);

		FShaderMapBase OtherMap;
		ASSERT_TRUE(Library.LoadShaderMap(Request, Owners.Types, OtherMap));
		EXPECT_EQ(Map.GetResource(), OtherMap.GetResource());
		Map.Reset();
		Library = {};
		Check(OtherMap);
	}

	TEST(FShaderCookedLibraryTests, MapPermutationsCanExceedTheRuntimeRequestLimit)
	{
		FTestOwners Owners;
		FShaderMapBase Source;
		FShaderMapBase::FBuilder Builder(Source, VulkanShaderTarget);
		std::array<FShaderMapKey, 64> Keys;
		for (uint32 Id = 0; Id < Keys.size(); ++Id)
		{
			Keys[Id] = {&Owners.Vertex, Id};
			auto Slot = Builder.AddShaderCompilerOutput(MakeShader("VertexMain", EShaderFrequency::Vertex, Id + 3));
			ASSERT_TRUE(Slot);
			ASSERT_TRUE(Builder.AddShader({Keys[Id], *Slot, {}}));
		}
		ASSERT_TRUE(Builder.FinalizeContent());
		const auto Request = Owners.Request();
		FByteBuffer Archive;
		FMemoryWriter Writer(Archive);
		FShaderMapResourceCode Code;
		ASSERT_TRUE(Source.SaveArchive(Writer, Code));
		EXPECT_FALSE(FShaderLibraryCooker::AddShaderCode("Package", std::span(&Code, 1)));
		FShaderLibraryCooker Cooker(Request.TargetPlatform, Request.TargetProfile);
		ASSERT_TRUE(FShaderLibraryCooker::AddShaderCode("Package", std::span(&Code, 1)));
		FByteBuffer Bytes;
		ASSERT_TRUE(Cooker.Save(Bytes));
		FShaderCookedLibrary Library;
		ASSERT_TRUE(Testing::OpenShaderLibrary(Bytes, Request.TargetPlatform, Request.TargetProfile, {}, Library));
		FShaderMapBase Restored;
		FMemoryReader Reader(Archive);
		ASSERT_TRUE(Restored.LoadArchive(Reader, Library, Keys));
		EXPECT_EQ(Restored.GetResource()->GetNumShaders(), Keys.size());
		EXPECT_EQ(Restored.GetContent(nullptr)->GetNumShaders(), Keys.size());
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
		auto Source = std::make_shared<FShaderMapBase>();
		FShaderMapBase::FBuilder Builder(*Source, VulkanShaderTarget);
		auto A = Builder.AddShaderCompilerOutput(First);
		auto B = Builder.AddShaderCompilerOutput(Second);
		ASSERT_TRUE(A && B);
		auto Stale = Owners.Fragment.BindParameters(First).value();
		Stale.SchemaIdentity = {};
		EXPECT_FALSE(Builder.AddShader({{&Owners.Fragment}, *A, std::move(Stale)}));
		EXPECT_FALSE(Builder.AddShader({{&Owners.Fragment}, *B, Owners.Fragment.BindParameters(First).value()}));
		ASSERT_TRUE(Builder.AddShader({{&Owners.Fragment}, *A, Owners.Fragment.BindParameters(First).value()}));
		ASSERT_TRUE(Builder.AddShader({{&Other}, *B, Other.BindParameters(Second).value()}));
		ASSERT_TRUE(Builder.FinalizeContent());
		FShaderLibraryCooker Cooker(Request.TargetPlatform, Request.TargetProfile);
		ASSERT_TRUE(FShaderLibraryCooker::AddShaderMap(Request, {9, 11}, *Source));
		FByteBuffer Bytes;
		ASSERT_TRUE(Cooker.Save(Bytes));
		FShaderCookedLibrary Library;
		ASSERT_TRUE(Testing::OpenShaderLibrary(Bytes, Request.TargetPlatform, Request.TargetProfile,
			std::span(&Request, 1), Library));
		const std::array<const FShaderType*, 2> Types{&Other, &Owners.Fragment};
		FShaderMapBase Map;
		ASSERT_TRUE(Library.LoadShaderMap(Request, Types, Map));
		ASSERT_EQ(Map.GetResource()->GetNumShaders(), 2u);
		EXPECT_EQ(Map.GetShader(&Other)->GetBindings().GetUniformBuffers().front().BindingIndex, 11u);
		EXPECT_EQ(Map.GetShader(&Owners.Fragment)->GetBindings().GetUniformBuffers().front().BindingIndex, 5u);
		FByteBuffer Archive;
		FMemoryWriter Writer(Archive);
		FShaderMapResourceCode Code;
		ASSERT_TRUE(Source->SaveArchive(Writer, Code));
		const auto* Installed = Map.GetShader(&Other);
		const std::array<FShaderMapKey, 2> Keys{{{&Owners.Fragment}, {&Other}}};
		// Fail after constructing the first instance. The previous map must survive.
		FMemoryReader Short{FByteView(Archive).first(Archive.size() - 1)};
		EXPECT_FALSE(Map.LoadArchive(Short, Library, Keys));
		Archive.push_back(std::byte{1});
		FMemoryReader Extra(Archive);
		EXPECT_FALSE(Map.LoadArchive(Extra, Library, Keys));
		EXPECT_EQ(Map.GetShader(&Other), Installed);
	}

	TEST(FShaderCookedLibraryTests, BindingCodecRejectsTruncationAndNoncanonicalMembers)
	{
		FShaderBindingContent Content{{3, 5}, {{0, EShaderParameterType::Texture, 2, 3, 2},
			{1, EShaderParameterType::Sampler, 2, 4, 1}}};
		FByteBuffer WriterStorage;
		FMemoryWriter Writer(WriterStorage);
		Content.Write(Writer);
		const auto Bytes = std::move(WriterStorage);
		FMemoryReader Truncated(FByteView(Bytes).first(Bytes.size() - 1));
		EXPECT_FALSE(FShaderBindingContent::Read(Truncated));
		std::ranges::reverse(Content.Members);
		FByteBuffer ReversedStorage;
		FMemoryWriter Reversed(ReversedStorage);
		Content.Write(Reversed);
		const auto Invalid = std::move(ReversedStorage);
		FMemoryReader Reader(Invalid);
		EXPECT_FALSE(FShaderBindingContent::Read(Reader));
	}

	TEST(FShaderCookedLibraryTests,
		SharedResourcesFollowOnlyReusedPackagesAcrossGenerations)
	{
		FTestOwners Owners;
		const auto Request = Owners.Request();
		auto Source = MakeMap(Owners.Types, MakeOutput(), VulkanShaderTarget);
		FShaderLibraryCooker Cooker(Request.TargetPlatform, Request.TargetProfile);
		ASSERT_TRUE(FShaderLibraryCooker::AddShaderMap(Request, {17, 29}, *Source));
		FByteBuffer First, Second;
		const auto& Stage = Source->GetResource()->GetStage(0);
		FShaderMapResourceCode Code;
		FByteBuffer Archive;
		FMemoryWriter Writer(Archive);
		ASSERT_TRUE(Source->SaveArchive(Writer, Code));
		ASSERT_TRUE(FShaderLibraryCooker::AddShaderCode("A", std::span(&Code, 1)));
		// The alias sorts after the vertex type, reversing the logical order of the stages.
		const FShaderType Alias("ZFragment", "/Test/Library", EShaderFrequency::Fragment, "FragmentMain",
			{}, nullptr, {}, &Owners.Metadata);
		const std::array<const FShaderType*, 2> Types{&Owners.Vertex, &Alias};
		auto Other = MakeMap(Types, MakeOutput(), VulkanShaderTarget);
		FByteBuffer AliasArchive;
		FMemoryWriter AliasWriter(AliasArchive);
		FShaderMapResourceCode AliasCode;
		ASSERT_TRUE(Other->SaveArchive(AliasWriter, AliasCode));
		ASSERT_TRUE(FShaderLibraryCooker::AddShaderCode("B", std::span(&AliasCode, 1)));
		ASSERT_TRUE(Cooker.Save(First));
		ASSERT_TRUE(FShaderLibraryCooker::AddShaderCode("B", std::span(&AliasCode, 1)));
		EXPECT_FALSE(Cooker.Save(Second, First.size() - 1));
		ASSERT_TRUE(Cooker.Save(Second));
		FShaderOperationResult Error;
		EXPECT_EQ(First, Second);

		FShaderCookedLibrary Library;
		ASSERT_TRUE((Error = Testing::OpenShaderLibrary(First, EShaderTargetPlatform::Win64, EShaderTargetProfile::Game, std::span(&Request, 1), Library))) << std::string(Error.error());
		const auto Root = Testing::CreateTestFixtureDirectory("ShaderHistory");
		const auto Path = Root / ShaderCookedLibraryRelativePath;
		std::filesystem::create_directories(Path.parent_path());
		const std::array<FShaderMapKey, 2> AliasKeys{{{&Owners.Vertex}, {&Alias}}};
		FByteBuffer Imported;
		{
			ASSERT_TRUE(FFileHelper::SaveArrayToFile(First, Path));
			FShaderLibraryCooker Copy(Request.TargetPlatform, Request.TargetProfile);
			EXPECT_FALSE(Copy.OpenPrevious(Root, {}));
			ASSERT_TRUE(Copy.OpenPrevious(Root, FXxHash128::HashBuffer(First)));
			const std::array<std::string_view, 1> Reused{"B"};
			ASSERT_TRUE(Copy.FinishPopulate(Reused));
			ASSERT_TRUE(Copy.Save(Imported));
			FShaderCookedLibrary ImportedLibrary;
			ASSERT_TRUE(Testing::OpenShaderLibrary(Imported, Request.TargetPlatform, Request.TargetProfile, {}, ImportedLibrary));
			FShaderMapBase Restored;
			FMemoryReader Reader(AliasArchive);
			ASSERT_TRUE(Restored.LoadArchive(Reader, ImportedLibrary, AliasKeys));
			EXPECT_TRUE(std::ranges::equal(ImportedLibrary.LoadShaderCode(Stage.GetCodeHash()), Stage.GetCode()));
		}
		{
			ASSERT_TRUE(FFileHelper::SaveArrayToFile(Imported, Path));
			FShaderLibraryCooker Pruned(Request.TargetPlatform, Request.TargetProfile);
			FByteBuffer Empty;
			ASSERT_TRUE(Pruned.Save(Empty));
			ASSERT_TRUE(Pruned.OpenPrevious(Root, FXxHash128::HashBuffer(Imported)));
			const std::array<std::string_view, 1> Removed{"A"};
			ASSERT_TRUE(Pruned.FinishPopulate(Removed));
			ASSERT_TRUE(Pruned.Save(Second));
			EXPECT_EQ(Empty, Second);
		}
		ASSERT_TRUE(FShaderLibraryCooker::AddShaderCode("A", std::span(&Code, 1)));
		ASSERT_TRUE(Cooker.Save(Second));
		EXPECT_EQ(First, Second);
		auto ChangedSchema = Request;
		ChangedSchema.Members.front().ParameterSchemaIdentity = {.HashLow = 1};
		FShaderMapBase Map;
		EXPECT_FALSE(Library.LoadShaderMap(ChangedSchema, Owners.Types, Map));
		ASSERT_TRUE((Error = Library.LoadShaderMap(Request, Owners.Types, Map))) << Error.error();
		ASSERT_EQ(Map.GetResource()->GetNumShaders(), 2u);
		FMemoryReader AliasReader(AliasArchive);
		ASSERT_TRUE(Other->LoadArchive(AliasReader, Library, AliasKeys));
		EXPECT_EQ(Map.GetResource(), Other->GetResource());
		EXPECT_EQ(Map.GetShader(&Owners.Fragment)->GetResourceIndex(), Other->GetShader(&Alias)->GetResourceIndex());
		const auto& Fragment = Map.GetResource()->GetStage(Map.GetShader(&Owners.Fragment)->GetResourceIndex());
		EXPECT_EQ(Fragment->SourceEntryPoint, "FragmentMain");
		EXPECT_EQ(Fragment->Descriptors,
			Stage->Descriptors);
		EXPECT_EQ(Map.GetResource()->GetStage(Map.GetShader(&Owners.Vertex)->GetResourceIndex())->SourceEntryPoint, "VertexMain");
		EXPECT_TRUE(std::ranges::equal(Library.LoadShaderCode(Fragment.GetCodeHash()).GetBytes(),
			Stage.GetCode().GetBytes()));
	}


	TEST(FShaderCookedLibraryTests,
		RejectsWrongTargetMissingRequestAndCorruptBytes)
	{
		FTestOwners Owners;
		const auto Request = Owners.Request();
		auto Source = MakeMap(Owners.Types, MakeOutput(), VulkanShaderTarget);
		FShaderLibraryCooker Cooker(Request.TargetPlatform, Request.TargetProfile);
		ASSERT_TRUE(FShaderLibraryCooker::AddShaderMap(Request, {17, 29}, *Source));
		FByteBuffer Bytes;
		FShaderOperationResult Error;
		ASSERT_TRUE(Cooker.Save(Bytes));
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
		const auto& Stage = Source->GetResource()->GetStage(0);
		{
			auto Damaged = Bytes;
			const auto& Name = Request.Members.back().EntryPoint;
			const auto Entry = std::ranges::search(Damaged, std::as_bytes(std::span(Name)));
			ASSERT_FALSE(Entry.empty());
			*Entry.begin() ^= std::byte{1};
			FShaderCookedLibrary Corrupt;
			ASSERT_TRUE(Testing::OpenShaderLibrary(Damaged, Request.TargetPlatform, Request.TargetProfile,
				std::span(&Request, 1), Corrupt));
			FShaderMapBase Map;
			EXPECT_FALSE(Corrupt.LoadShaderMap(Request, Owners.Types, Map));
			EXPECT_FALSE(Map.GetResource());
		}
		auto Range = std::ranges::search(Bytes, Stage.GetCode().GetBytes());
		ASSERT_FALSE(Range.empty());
		*Range.begin() ^= std::byte{1};
		ASSERT_TRUE((Error = Testing::OpenShaderLibrary(Bytes, EShaderTargetPlatform::Win64, EShaderTargetProfile::Game, std::span(&Request, 1), Library)));
		FShaderMapBase LoadedContent;
		ASSERT_TRUE(Library.LoadShaderMap(Request, Owners.Types, LoadedContent));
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
		EXPECT_EQ(Map.GetShader(&Fragment), nullptr);
		FShaderMapBase::FBuilder Builder(Map, VulkanShaderTarget);
		ASSERT_TRUE(Builder.AddShaderCompilerOutput(Stages.front()));
		EXPECT_FALSE(Builder.AddShader({{&Fragment}, 0}));
		EXPECT_FALSE(Builder.AddShader({{&Vertex}, INDEX_NONE_U32}));
		EXPECT_FALSE(Builder.AddShader({{&Vertex}, 0}));
	}

	TEST(FShaderCookedLibraryTests, CanceledCompilationCannotBePublishedAsCookedCompilerOutput)
	{
		FTestOwners Owners;
		auto Output = MakeOutput();
		FShaderMapBase Map;
		Output.Status = EShaderBuildStatus::Canceled;
		EXPECT_FALSE(Map.Initialize(Owners.Types, Output, VulkanShaderTarget));
		Output.Status = EShaderBuildStatus::Ok;
		Owners.Types.clear();
		EXPECT_FALSE(Map.Initialize(Owners.Types, Output, VulkanShaderTarget));
	}

	TEST(FShaderCookedLibraryTests, MacOSLibraryKeepsBinaryAndRejectsVulkanAdmission)
	{
		FTestOwners Owners;
		auto Request = Owners.Request();
		Request.TargetPlatform = EShaderTargetPlatform::MacOS;
		auto Output = MakeMetalOutput();
		ASSERT_TRUE(Output) << FormatShaderCompilerErrors(Output.Errors);
		FShaderLibraryCooker Cooker(Request.TargetPlatform, Request.TargetProfile);
		ASSERT_TRUE(FShaderLibraryCooker::AddShaderMap(Request, {7, 11}, *MakeMap(Owners.Types, Output, MetalLibraryShaderTarget)));
		FByteBuffer Bytes;
		FShaderOperationResult Error;
		ASSERT_TRUE(Cooker.Save(Bytes));
		FShaderCookedLibrary Library;
		ASSERT_TRUE((Error = Testing::OpenShaderLibrary(Bytes, EShaderTargetPlatform::MacOS,
			EShaderTargetProfile::Game, std::span(&Request, 1), Library)))
			<< std::string(Error.error());
		FShaderMapBase LoadedContent;
		ASSERT_TRUE((Error = Library.LoadShaderMap(Request, Owners.Types, LoadedContent))) << Error.error();
		ASSERT_EQ(LoadedContent.GetResource()->GetNumShaders(), 2u);
		const auto& Fragment = LoadedContent.GetResource()->GetStage(LoadedContent.GetShader(&Owners.Fragment)->GetResourceIndex());
		EXPECT_EQ(Fragment.GetTarget(), MetalLibraryShaderTarget);
		EXPECT_EQ(Fragment.GetCodeFormat(), EShaderCodeFormat::MetalLibrary);
		EXPECT_EQ(Fragment->BinaryEntryPoint, "main0");
		EXPECT_EQ(ShaderFormat::DecodeMetalMetadata(Fragment->Frequency, Fragment->PlatformData.GetBytes())->Identity,
			ShaderFormat::DecodeMetalMetadata(Output.CompiledShaders[0].GetShaderCode()->Frequency, Output.CompiledShaders[0].GetShaderCode()->PlatformData.GetBytes())->Identity);
		EXPECT_TRUE(std::ranges::equal(Library.LoadShaderCode(Fragment.GetCodeHash()), Output.CompiledShaders[0].GetShaderCode().GetCode()));
		EXPECT_FALSE((Error = Testing::OpenShaderLibrary(Bytes, EShaderTargetPlatform::Win64,
			EShaderTargetProfile::Game, {}, Library)));
		auto WrongOutput = MakeOutput();
		FShaderLibraryCooker Wrong(Request.TargetPlatform, Request.TargetProfile);
		EXPECT_FALSE(FShaderLibraryCooker::AddShaderMap(Request, {7, 11}, *MakeMap(Owners.Types, WrongOutput, VulkanShaderTarget)));
	}
#endif
}
