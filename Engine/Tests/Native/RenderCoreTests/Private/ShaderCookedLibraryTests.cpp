#include "ShaderFormat.h"
#include "ShaderLibraryTestSupport.h"
#include "Shader/Shader.h"
#include "MetalShaderFormat.h"
#include "ShaderCore.h"
#include "Shader/ShaderCookedLibrary.h"
#include "Shader/ShaderData.h"

#include "Hash/XxHash.h"

#include "gtest/gtest.h"

namespace Durin
{
	namespace
	{
		auto MakeRequest(
			std::string Name = "Tests.Primary",
			EShaderTargetProfile Profile = EShaderTargetProfile::Game)
			-> FShaderRuntimeRequest
		{
			return {
				.TargetPlatform = EShaderTargetPlatform::Win64,
				.TargetProfile = Profile,
				.Category = EShaderRuntimeRequestCategory::GlobalSet,
				.Owner = "RenderCoreTests",
				.Name = std::move(Name),
				.Members = {
					{"FTestFragment", "FragmentMain",
						EShaderFrequency::Fragment},
					{"FTestVertex", "VertexMain", EShaderFrequency::Vertex},
				},
			};
		}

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
				Shader.Reflection.ResourceBindings.push_back({.Name = "View", .StageFlags = EShaderStageFlags::Fragment,
					.SetIndex = 1, .BindingIndex = 5, .Type = ERHIBindingType::UniformBuffer, .ConstantBufferSize = 64});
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
				Shader.Target = MetalLibraryShaderTarget;
				Shader.CodeFormat = EShaderCodeFormat::MetalLibrary;
				Shader.BinaryEntryPoint = "main0";
				FByteBuffer Library(88);
				Library[0] = std::byte{'M'}; Library[1] = std::byte{'T'};
				Library[2] = std::byte{'L'}; Library[3] = std::byte{'B'};
				Library[16] = std::byte{88};
				Shader.Code = FSharedByteBuffer::Take(std::move(Library));

				auto Map = ShaderFormat::BuildMetalBindingMap(Shader.Frequency, Shader.Reflection.ResourceBindings);
				if (!Map) return FShaderCompilerResult::Failure("Metal shader binding remap exceeds or conflicts with native slots");
				Shader.PlatformData = ShaderFormat::EncodeMetalMetadata(Shader.Frequency,
					{std::move(Map->Bindings), Map->Identity}).value();
				Stage = FShaderCompilerOutput::Finalize(std::move(Shader)).value();
			}
			return Output;
		}

	}

	TEST(FShaderRuntimeInventoryTests, RegisteredSignaturesRejectStaleRequestsAndIgnoreHostRelocation)
	{
		ResetShaderRuntimeInventoryForTesting();
		FShaderParameterMemberMetadata Member{.Name = "Input", .Size = sizeof(void*),
			.Type = EShaderParameterType::Texture, .ShaderType = "Texture2D"};
		const FShaderParametersMetadata Metadata{.StructSize = 32, .Members = std::span(&Member, 1)};
		FShaderRuntimeRequest Original;
		FXxHash128 OriginalKey;
		const auto Register = [&](bool First, bool Compatible) {
			FShaderType Type("RegisteredFragment", "/Unit/Test", EShaderFrequency::Fragment,
				"FragmentMain", {}, nullptr, nullptr, nullptr, &Metadata);
			FShaderRequestRegistration Registration;
			const std::array Types{&Type};
			ASSERT_TRUE(RegisterShaderRuntimeRequest(MakeRequest(), EShaderRequestEligibility::GameAndEditor,
				Registration, Types));
			const auto Requests = GetRegisteredShaderRuntimeRequests(EShaderTargetProfile::Game,
				EShaderRuntimeRequestCategory::GlobalSet);
			ASSERT_EQ(Requests.size(), 1u);
			const auto& Request = Requests.front();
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
		Member.ShaderType = "TextureCube";
		Register(false, false);
	}

	TEST(FShaderRuntimeInventoryTests,
		CanonicalFreezeFiltersEditorAndRejectsTargetReplacement)
	{
		ResetShaderRuntimeInventoryForTesting();
		FShaderOperationResult Error;
		FShaderRuntimeRequest Game = MakeRequest();
		Game.TargetPlatform = EShaderTargetPlatform::Invalid;
		Game.TargetProfile = EShaderTargetProfile::Invalid;
		FShaderRequestRegistration GameRegistration;
		Error = RegisterShaderRuntimeRequest(std::move(Game), EShaderRequestEligibility::GameAndEditor, GameRegistration);
		ASSERT_TRUE(GameRegistration.IsValid()) << std::string(Error.error());
		FShaderRuntimeRequest Editor = MakeRequest("Tests.EditorOnly");
		Editor.TargetPlatform = EShaderTargetPlatform::Invalid;
		Editor.TargetProfile = EShaderTargetProfile::Invalid;
		FShaderRequestRegistration EditorRegistration;
		Error = RegisterShaderRuntimeRequest(std::move(Editor), EShaderRequestEligibility::EditorOnly, EditorRegistration);
		ASSERT_TRUE(EditorRegistration.IsValid()) << std::string(Error.error());

		std::vector<FShaderRuntimeRequest> Inventory;
		ASSERT_TRUE((Error = FreezeShaderRuntimeInventory(EShaderTargetPlatform::Win64, EShaderTargetProfile::Game, Inventory))) << std::string(Error.error());
		ASSERT_EQ(Inventory.size(), 1u);
		EXPECT_EQ(Inventory.front().Name, "Tests.Primary");
		EXPECT_EQ(Inventory.front().Members.front().TypeName, "FTestFragment");
		EXPECT_FALSE((Error = FreezeShaderRuntimeInventory(EShaderTargetPlatform::Win64, EShaderTargetProfile::EditorValidation, Inventory)));
		EXPECT_FALSE((Error = GameRegistration.Reset()));
		ResetShaderRuntimeInventoryForTesting();
	}

	TEST(FShaderCookedLibraryTests,
		CanonicalMetadataAndAddressableStages)
	{
		const FShaderRuntimeRequest Request = MakeRequest();
		FShaderCookedLibraryRecord Record{
			.Request = Request,
			.ProductionIdentity = {17, 29},
			.Output = MakeOutput(),
		};
		Durin::FByteBuffer First;
		Durin::FByteBuffer Second;
		FShaderOperationResult Error;
		ASSERT_TRUE((Error = EncodeShaderCookedLibrary(EShaderTargetPlatform::Win64, EShaderTargetProfile::Game, std::span(&Record, 1), First))) << std::string(Error.error());
		const auto& Stage = Record.Output.CompiledShaders.front().GetShaderCode();
		const FMaterialShaderCodeTable MaterialStages{{Stage.GetCodeHash(), Stage.GetCode()}};
		ASSERT_TRUE((Error = EncodeShaderCookedLibrary(EShaderTargetPlatform::Win64, EShaderTargetProfile::Game,
			std::span(&Record, 1), Second, MaterialStages))) << Error.error();
		EXPECT_EQ(First, Second);

		FShaderCookedLibrary Library;
		ASSERT_TRUE((Error = Testing::OpenShaderLibrary(First, EShaderTargetPlatform::Win64, EShaderTargetProfile::Game, std::span(&Request, 1), Library))) << std::string(Error.error());
		auto ChangedSchema = Request;
		ChangedSchema.Members.front().ParameterSchemaIdentity = {.HashLow = 1};
		std::vector<FShaderCode> RejectedSchema;
		EXPECT_FALSE(Library.LoadMetadata(ChangedSchema, RejectedSchema));
		std::vector<FShaderCode> Loaded;
		ASSERT_TRUE((Error = Library.LoadMetadata(Request, Loaded))) << std::string(Error.error());
		ASSERT_EQ(Loaded.size(), 2u);
		EXPECT_EQ(Loaded[0]->SourceEntryPoint, "FragmentMain");
		EXPECT_EQ(Loaded[0]->Reflection.ResourceBindings,
			Record.Output.CompiledShaders[0].GetShaderCode()->Reflection.ResourceBindings);
		EXPECT_EQ(Loaded[1]->SourceEntryPoint, "VertexMain");
		EXPECT_TRUE(std::ranges::equal(Library.LoadShaderCode(Loaded[0].GetCodeHash()).GetBytes(),
			Record.Output.CompiledShaders[0].GetShaderCode().GetCode().GetBytes()));
	}


	TEST(FShaderCookedLibraryTests,
		RejectsWrongTargetMissingRequestAndCorruptBytes)
	{
		const FShaderRuntimeRequest Request = MakeRequest();
		const FShaderCookedLibraryRecord Record{
			.Request = Request,
			.ProductionIdentity = {3, 5},
			.Output = MakeOutput(),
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
		const FShaderRuntimeRequest Missing = MakeRequest("Tests.Missing");
		EXPECT_FALSE((Error = Testing::OpenShaderLibrary(Bytes, EShaderTargetPlatform::Win64, EShaderTargetProfile::Game, std::span(&Missing, 1), Library)));
		const auto& Stage = Record.Output.CompiledShaders.front().GetShaderCode();
		auto Range = std::ranges::search(Bytes, Stage.GetCode().GetBytes());
		ASSERT_FALSE(Range.empty());
		*Range.begin() ^= std::byte{1};
		ASSERT_TRUE((Error = Testing::OpenShaderLibrary(Bytes, EShaderTargetPlatform::Win64, EShaderTargetProfile::Game, std::span(&Request, 1), Library)));
		std::vector<FShaderCode> Loaded;
		ASSERT_TRUE(Library.LoadMetadata(Request, Loaded));
		EXPECT_TRUE(Library.LoadShaderCode(Stage.GetCodeHash()).IsEmpty());
	}

	TEST(FShaderCookedLibraryTests, CanceledCompilationCannotBePublishedAsCookedCompilerOutput)
	{
		FShaderCookedLibraryRecord Record{
			.Request = MakeRequest(), .ProductionIdentity = {7, 11}, .Output = MakeOutput()};
		FByteBuffer Bytes;
		ASSERT_TRUE(EncodeShaderCookedLibrary(EShaderTargetPlatform::Win64,
			EShaderTargetProfile::Game, std::span(&Record, 1), Bytes));
		Record.Output.Status = EShaderBuildStatus::Canceled;
		EXPECT_FALSE(EncodeShaderCookedLibrary(EShaderTargetPlatform::Win64,
			EShaderTargetProfile::Game, std::span(&Record, 1), Bytes));
	}

	TEST(FShaderCookedLibraryTests, MacOSLibraryKeepsBinaryAndRejectsVulkanAdmission)
	{
		auto Request = MakeRequest();
		Request.TargetPlatform = EShaderTargetPlatform::MacOS;
		auto Output = MakeMetalOutput();
		ASSERT_TRUE(Output) << FormatShaderCompilerErrors(Output.Errors);
		const FShaderCookedLibraryRecord Record{
			.Request = Request, .ProductionIdentity = {7, 11}, .Output = Output};
		FByteBuffer Bytes;
		FShaderOperationResult Error;
		ASSERT_TRUE((Error = EncodeShaderCookedLibrary(EShaderTargetPlatform::MacOS,
			EShaderTargetProfile::Game, std::span(&Record, 1), Bytes)))
			<< std::string(Error.error());
		FShaderCookedLibrary Library;
		ASSERT_TRUE((Error = Testing::OpenShaderLibrary(Bytes, EShaderTargetPlatform::MacOS,
			EShaderTargetProfile::Game, std::span(&Request, 1), Library)))
			<< std::string(Error.error());
		std::vector<FShaderCode> Loaded;
		ASSERT_TRUE((Error = Library.LoadMetadata(Request, Loaded))) << std::string(Error.error());
		ASSERT_EQ(Loaded.size(), 2u);
		EXPECT_EQ(Loaded[0].GetTarget(), MetalLibraryShaderTarget);
		EXPECT_EQ(Loaded[0].GetCodeFormat(), EShaderCodeFormat::MetalLibrary);
		EXPECT_EQ(Loaded[0]->BinaryEntryPoint, "main0");
		EXPECT_EQ(ShaderFormat::DecodeMetalMetadata(Loaded[0]->Frequency, Loaded[0]->PlatformData.GetBytes())->Identity,
			ShaderFormat::DecodeMetalMetadata(Output.CompiledShaders[0].GetShaderCode()->Frequency, Output.CompiledShaders[0].GetShaderCode()->PlatformData.GetBytes())->Identity);
		EXPECT_TRUE(std::ranges::equal(Library.LoadShaderCode(Loaded[0].GetCodeHash()), Output.CompiledShaders[0].GetShaderCode().GetCode()));
		EXPECT_FALSE((Error = Testing::OpenShaderLibrary(Bytes, EShaderTargetPlatform::Win64,
			EShaderTargetProfile::Game, {}, Library)));
		auto WrongOutput = MakeOutput();
		const FShaderCookedLibraryRecord WrongRecord{
			.Request = Request, .ProductionIdentity = {7, 11}, .Output = WrongOutput};
		EXPECT_FALSE((Error = EncodeShaderCookedLibrary(EShaderTargetPlatform::MacOS,
			EShaderTargetProfile::Game, std::span(&WrongRecord, 1), Bytes)));
	}

	TEST(FShaderDataDomainTests,
		CookedDomainFailsOnMissingLibraryWithoutAuthoringFallback)
	{
		ShutdownShaderData();
		ResetShaderRuntimeInventoryForTesting();
		FShaderOperationResult Error;
		FShaderRuntimeRequest Request = MakeRequest();
		Request.TargetPlatform = EShaderTargetPlatform::Invalid;
		Request.TargetProfile = EShaderTargetProfile::Invalid;
		FShaderRequestRegistration Registration;
		Error = RegisterShaderRuntimeRequest(std::move(Request), EShaderRequestEligibility::GameAndEditor, Registration);
		ASSERT_TRUE(Registration.IsValid()) << std::string(Error.error());
		EXPECT_FALSE((Error = InitializeShaderData(FShaderDataConfiguration::Authored())));
		const std::filesystem::path MissingRoot =
			std::filesystem::absolute("MissingShaderCookRoot").lexically_normal();
		ASSERT_TRUE((Error = InitializeShaderData(FShaderDataConfiguration::Cooked(MissingRoot)))) << std::string(Error.error());
		EXPECT_EQ(GetShaderDataDomain(), EShaderDataDomain::Cooked);
		EXPECT_EQ(GetRuntimeShaderTarget(), VulkanShaderTarget);
		FShaderMapBase Output;
		EXPECT_FALSE((Error = LoadCookedShaderRuntimeRequest("Tests.Primary", {}, Output)));
		ShutdownShaderData();
		ResetShaderRuntimeInventoryForTesting();
	}

	TEST(FShaderDataDomainTests, MacOSCookedDomainKeepsTargetAndReportsMissingLibrary)
	{
		ShutdownShaderData();
		ResetShaderRuntimeInventoryForTesting();
		const std::filesystem::path MissingRoot =
			std::filesystem::absolute("MissingMetalShaderCookRoot").lexically_normal();
		FShaderOperationResult Error;
		ASSERT_TRUE((Error = InitializeShaderData(FShaderDataConfiguration::Cooked(
			MissingRoot, EShaderTargetPlatform::MacOS))))
			<< std::string(Error.error());
		EXPECT_EQ(GetShaderDataDomain(), EShaderDataDomain::Cooked);
		EXPECT_EQ(GetRuntimeShaderTarget(), MetalLibraryShaderTarget);
		FShaderMapBase Output;
		EXPECT_FALSE((Error = LoadCookedShaderRuntimeRequest("Absent", {}, Output)));
		ShutdownShaderData();
		ResetShaderRuntimeInventoryForTesting();
	}
}
