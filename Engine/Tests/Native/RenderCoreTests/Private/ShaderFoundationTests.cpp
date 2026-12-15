#include "Materials/MaterialShaderMap.h"
#include <gtest/gtest.h>
#include "NativeRHIBackendTestSupport.h"
#include "NativeTaskScheduler.h"
#include "RenderingThread.h"
#include "Rendering/SceneInterface.h"
#include "Rendering/SplineMeshSceneProxy.h"
#include "Materials/MaterialRenderProxy.h"

#include "CoreGlobals.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "Shader/IShaderBuildModule.h"
#include "Shader/ShaderCompilingManager.h"
#include "Shader/GlobalShader.h"
#include "Shader/MaterialShader.h"
#include "Shader/Shader.h"
#include "Shader/ShaderParameterSchema.h"
#include "Shader/ShaderParameterMetadataBuilder.h"
#include "Shader/ShaderCompilerCore.h"
#include "RHIResources.h"
#include "ShaderCore.h"
#include "MetalShaderFormat.h"
#include "ShaderBuild/ShaderPaths.h"
#include "Shader/ShaderMapPreparation.h"
#include "RenderResourceCreation.h"
#include "Threading/Runnable.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
    TEST(ShaderParameterBindings, OrdinaryInitializationAdmitsCompleteSemanticSchema)
    {
        const std::array Constants{FShaderConstantMember{"Color", 0, 16}};
        const std::array Members{
            FShaderParameterMemberMetadata{.Name = "Input", .Offset = 0, .Size = 8,
                .Type = ERHIBindingType::Texture, .ShaderType = "Texture2D"},
            FShaderParameterMemberMetadata{.Name = "Params", .Offset = 8, .Size = sizeof(FRHIUniformBufferRange),
                .Type = ERHIBindingType::UniformBuffer, .ConstantBufferSize = 16, .ConstantMembers = Constants},
            FShaderParameterMemberMetadata{.Name = "Unused", .Offset = 0, .Size = 8,
                .Type = ERHIBindingType::Texture, .bOptional = true}};
        const FShaderParametersMetadata Metadata{.StructName = "Ordinary", .StructSize = 8 + sizeof(FRHIUniformBufferRange),
            .StructAlignment = 8, .Members = Members};
        FShaderType Type("OrdinarySchemaAdmission", "/Unit/Schema", EShaderFrequency::Fragment, "Main",
            {}, nullptr, nullptr, nullptr, &Metadata);
        FShaderReflectionData Reflection;
        Reflection.ResourceBindings = {
            {.Name = "Input", .StageFlags = EShaderStageFlags::Fragment, .SetIndex = 2, .BindingIndex = 9,
                .Type = ERHIBindingType::Texture, .ResourceShape = EShaderResourceShape::Texture2D},
            {.Name = "Params", .StageFlags = EShaderStageFlags::Fragment, .SetIndex = 3, .BindingIndex = 4,
                .Type = ERHIBindingType::UniformBuffer, .ConstantBufferSize = 16, .ConstantMembers = {Constants.begin(), Constants.end()}}};
        FShader Shader(&Type, nullptr, Reflection);
        ASSERT_TRUE(Shader.InitializeParameterBindings());
        ASSERT_EQ(Shader.GetParameterBindings().size(), 2u);
        EXPECT_EQ(Shader.GetParameterBindings()[0].BindingIndex, 9u);
        auto Relocated = Reflection;
        Relocated.ResourceBindings[0].BindingIndex = 37;
        FShader Other(&Type, nullptr, Relocated);
        ASSERT_TRUE(Other.InitializeParameterBindings());
        EXPECT_EQ(Other.GetParameterBindings()[0].BindingIndex, 37u);
        EXPECT_EQ(Shader.GetParameterBindings()[0].BindingIndex, 9u);
        const auto Reject = [&](FShaderReflectionData Invalid) {
            FShader Candidate(&Type, nullptr, Invalid);
            EXPECT_FALSE(Candidate.InitializeParameterBindings());
            EXPECT_TRUE(Candidate.GetParameterBindings().empty());
        };
        auto Invalid = Reflection;
        Invalid.ResourceBindings[0].ResourceShape = EShaderResourceShape::TextureCube;
        Reject(Invalid);
        Invalid = Reflection; Invalid.ResourceBindings[1].ConstantMembers[0].Offset = 4; Reject(Invalid);
        Invalid = Reflection; Invalid.ResourceBindings[0].ArraySize = 2; Reject(Invalid);
        Invalid = Reflection; Invalid.ResourceBindings[0].Name = "Extra"; Reject(Invalid);
        Invalid = Reflection; Invalid.ResourceBindings.erase(Invalid.ResourceBindings.begin()); Reject(Invalid);
        FShaderCompileOptions Options(VulkanShaderTarget);
        Type.ModifyCompilationEnvironment({}, Options);
        const auto FirstKey = Options.Macros;
		Options.Macros.front().Value = "0";
		Options.Macros.back().Value = "stale";
		Type.ApplyParameterCompilationEnvironment(Options);
		EXPECT_EQ(Options.Macros.front().Value, FirstKey.front().Value);
		EXPECT_EQ(Options.Macros.back().Value, FirstKey.back().Value);
        auto ChangedMetadata = Metadata;
        auto ChangedMembers = Members;
        ChangedMembers[0].ShaderType = "TextureCube";
        ChangedMetadata.Members = ChangedMembers;
        FShaderType ChangedType("OrdinarySchemaAdmissionChanged", "/Unit/Schema", EShaderFrequency::Fragment,
            "Main", {}, nullptr, nullptr, nullptr, &ChangedMetadata);
        FShaderCompileOptions ChangedOptions(VulkanShaderTarget);
        ChangedType.ModifyCompilationEnvironment({}, ChangedOptions);
        EXPECT_NE(FirstKey.back().Value, ChangedOptions.Macros.back().Value);
    }

	TEST(ShaderParameterMetadataBuilder, OwnsGeneratedNamesAndProducesBindableNestedMetadata)
	{
		auto MakeMetadata = [] {
			FShaderParametersMetadataBuilder Builder;
			const std::string TemporaryName = "Texture";
			EXPECT_TRUE(Builder.AddResourceParameter(TemporaryName, ERHIBindingType::Texture, 2));
			EXPECT_FALSE(Builder.AddResourceParameter(TemporaryName, ERHIBindingType::Texture));
			EXPECT_FALSE(Builder.AddResourceParameter("Invalid", ERHIBindingType::Sampler, 0));
			return Builder.Build("GeneratedMaterial");
		};
		auto Child = MakeMetadata();
		ASSERT_TRUE(Child) << Child.error();
		EXPECT_STREQ((*Child)->Metadata.StructName, "GeneratedMaterial");
		EXPECT_STREQ((*Child)->Metadata.Members[0].Name, "Texture");
		EXPECT_EQ((*Child)->Metadata.StructSize, sizeof(FRHITexture*) * 2);
		FShaderParametersMetadataBuilder Parent;
		ASSERT_TRUE(Parent.AddNestedStruct("Material", (*Child)->Metadata));
		auto Root = Parent.Build("Pass");
		ASSERT_TRUE(Root) << Root.error();
		FShaderParameterMap Map;
		ASSERT_TRUE(Map.AddParameterAllocation("Material_Texture", {2, 7, 2, ERHIBindingType::Texture}));
		FShaderParameterBindings Bindings;
		ASSERT_TRUE(Bindings.Bind(&(*Root)->Metadata, Map));
		ASSERT_EQ(Bindings.GetResources().size(), 1u);
		EXPECT_EQ(Bindings.GetResources()[0].Name, "Material_Texture");
		EXPECT_EQ(Bindings.GetResources()[0].ArraySize, 2u);
	}
	TEST(ShaderParameterBindings, NestedOffsetsAndCompilerLocationsDriveTypedSubmission)
	{
		struct FNested { FRHIStorageBufferRange Buffer; };
		struct FParameters { uint64 Padding = 0; FNested Pass; };
		const std::array Members{MakeShaderParameterMemberMetadata<ERHIBindingType::StorageBuffer,
			decltype(FNested::Buffer)>("Buffer", offsetof(FNested, Buffer))};
		const auto Nested = MakeInlineShaderParametersMetadata<FNested>("Nested", Members);
		const std::array RootMembers{FShaderParameterMemberMetadata{.Name = "Pass",
			.Offset = offsetof(FParameters, Pass), .Size = sizeof(FNested),
			.Kind = EShaderParameterMemberKind::Struct, .StructMetadata = &Nested}};
		const auto Root = MakeInlineShaderParametersMetadata<FParameters>("Root", RootMembers);
		FShaderParameterMap Map;
		ASSERT_TRUE(Map.AddParameterAllocation("Pass_Buffer", {4, 19, 1, ERHIBindingType::StorageBuffer}));
		FShaderParameterBindings Bindings;
		ASSERT_TRUE(Bindings.Bind(&Root, Map));
		ASSERT_EQ(Bindings.GetResources().size(), 1u);
		EXPECT_EQ(Bindings.GetResources()[0].Offset, offsetof(FParameters, Pass) + offsetof(FNested, Buffer));
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("NestedBinding", 64, 4, EBufferUsageFlags::StructuredBuffer));
		FParameters Parameters{.Pass = {.Buffer = {Buffer.GetReference(), 16, 32}}};
		const auto Resources = ResolveShaderParameterResources(Root, Bindings.GetResources(), &Parameters);
		ASSERT_EQ(Resources.size(), 1u);
		EXPECT_EQ(Resources[0].Resource, Buffer.GetReference());
		EXPECT_EQ(Resources[0].SetIndex, 4u);
		EXPECT_EQ(Resources[0].BindingIndex, 19u);
		EXPECT_EQ(Resources[0].Offset, 16u);
		EXPECT_EQ(Resources[0].Size, 32u);
		FShaderParameterMap Other;
		ASSERT_TRUE(Other.AddParameterAllocation("Pass_Buffer", {0, 2, 1, ERHIBindingType::StorageBuffer}));
		ASSERT_TRUE(Bindings.Bind(&Root, Other));
		EXPECT_EQ(Bindings.GetResources()[0].BindingIndex, 2u);
		FShaderParameterMap Missing;
		EXPECT_FALSE(Bindings.Bind(&Root, Missing));
		EXPECT_TRUE(Bindings.GetResources().empty());
	}

	TEST(ShaderParameterMap, RejectsDuplicateNamesLocationsAndZeroArrays)
	{
		FShaderParameterMap Map;
		ASSERT_TRUE(Map.AddParameterAllocation("First", {0, 0, 1, ERHIBindingType::Texture}));
		EXPECT_FALSE(Map.AddParameterAllocation("First", {0, 1, 1, ERHIBindingType::Texture}));
		EXPECT_FALSE(Map.AddParameterAllocation("Other", {0, 0, 1, ERHIBindingType::Sampler}));
		EXPECT_FALSE(Map.AddParameterAllocation("Zero", {0, 2, 0, ERHIBindingType::Texture}));
		EXPECT_TRUE(Map.ContainsParameterAllocation("First"));
		EXPECT_FALSE(Map.ContainsParameterAllocation("Other"));
	}
	TEST(ShaderParameterSchema, CompositionIsCanonicalAndIndependentOfCppOffsets)
	{
		std::array<FShaderParameterMemberMetadata, 2> Members{{
			{.Name = "Pass", .Offset = 0, .Size = 8},
			{.Name = "Scene", .Offset = 8, .Size = 8, .bOptional = true}}};
		FShaderParametersMetadata Metadata{.StructSize = 24, .StructAlignment = 8, .Members = Members};
		const auto First = BuildShaderParameterSchema(Metadata);
		ASSERT_TRUE(First) << First.error();
		std::swap(Members[0], Members[1]);
		Members[0].Offset = 16;
		const auto Second = BuildShaderParameterSchema(Metadata);
		ASSERT_TRUE(Second) << Second.error();
		EXPECT_EQ(First->Identity, Second->Identity);
		EXPECT_EQ(First->Fields, Second->Fields);
		const std::array Schemas{*First, *Second};
		EXPECT_FALSE(ComposeShaderParameterSchemas(Schemas));
		Members[0].ArraySize = 0;
		EXPECT_FALSE(BuildShaderParameterSchema(Metadata));
	}

	TEST(ShaderParameterSchema, NestedFieldsAreQualifiedAndCyclesAreRejected)
	{
		FShaderParameterMemberMetadata Child{.Name = "Texture", .Offset = 0, .Size = 8,
			.Type = ERHIBindingType::Texture};
		FShaderParametersMetadata Nested{.StructSize = 8, .StructAlignment = 8, .Members = std::span(&Child, 1)};
		FShaderParameterMemberMetadata Parent{.Name = "Pass", .Offset = 8, .Size = 8,
			.Kind = EShaderParameterMemberKind::Struct, .StructMetadata = &Nested};
		FShaderParametersMetadata Root{.StructSize = 16, .StructAlignment = 8, .Members = std::span(&Parent, 1)};
		auto Schema = BuildShaderParameterSchema(Root);
		ASSERT_TRUE(Schema) << Schema.error();
		ASSERT_EQ(Schema->Fields.size(), 1u);
		EXPECT_EQ(Schema->Fields[0].QualifiedName, "Pass.Texture");
		EXPECT_EQ(Schema->Fields[0].ShaderName, "Pass_Texture");
		{
			FShaderType Type("NestedRegistrationOffsets", "/Unit/Nested", EShaderFrequency::Fragment,
				"Main", {}, nullptr, nullptr, nullptr, &Root);
			const auto Identity = Type.GetParameterSchemaIdentity();
			ASSERT_TRUE(Identity); EXPECT_EQ(*Identity, Schema->Identity);
			FShaderReflectionData Reflection;
			Reflection.ResourceBindings.push_back({.Name = "Pass_Texture", .StageFlags = EShaderStageFlags::Fragment,
				.SetIndex = 2, .BindingIndex = 37, .Type = ERHIBindingType::Texture});
			FShader Shader(&Type, nullptr, Reflection);
			ASSERT_TRUE(Shader.InitializeParameterBindings());
			ASSERT_EQ(Shader.GetParameterBindings().size(), 1u);
			EXPECT_EQ(Shader.GetParameterBindings()[0].Offset, 8u);
			EXPECT_EQ(Shader.GetParameterBindings()[0].BindingIndex, 37u);
		}
		Nested.IncludedParameters = &Root;
		EXPECT_FALSE(BuildShaderParameterSchema(Root));
		Nested.IncludedParameters = nullptr;
		Parent.Offset = 9;
		EXPECT_FALSE(BuildShaderParameterSchema(Root));
	}

	TEST(ShaderParameterSchema, ConstantLayoutParticipatesInAcceptedAllocationIdentity)
	{
		FShaderParametersMetadataBuilder Builder;
		ASSERT_TRUE(Builder.AddResourceParameter("Constants", ERHIBindingType::UniformBuffer));
		const auto Metadata = Builder.Build("ConstantsOwner");
		ASSERT_TRUE(Metadata);
		const auto Schema = BuildShaderParameterSchema((*Metadata)->Metadata);
		ASSERT_TRUE(Schema);
		FShaderParameterProduct Product{.ShaderType = "ConstantsPass", .Frequency = EShaderFrequency::Fragment};
		FShaderReflectionData Reflection;
		Reflection.ResourceBindings.push_back({.Name = "Constants", .StageFlags = EShaderStageFlags::Fragment,
			.Type = ERHIBindingType::UniformBuffer, .ConstantBufferSize = 32, .ConstantMembers = {{"Value", 0, 16}}});
		const auto First = BuildShaderParameterAllocationMap(*Schema, Product, Reflection);
		ASSERT_TRUE(First);
		Reflection.ResourceBindings[0].ConstantMembers[0].Offset = 16;
		const auto Second = BuildShaderParameterAllocationMap(*Schema, Product, Reflection);
		ASSERT_TRUE(Second);
		EXPECT_NE(First->Identity, Second->Identity);
		EXPECT_FALSE(ValidateShaderParameterAllocationMap(*Schema, Product, *First, Reflection));
		Reflection.ResourceBindings[0].ConstantMembers[0].Offset = 17;
		EXPECT_FALSE(BuildShaderParameterAllocationMap(*Schema, Product, Reflection));
	}

	TEST(ShaderParameterSchema, AllocationUsesCompilerLocationsAndRejectsCrossProductMaps)
	{
		std::array<FShaderParameterMemberMetadata, 2> Members{{
			{.Name = "PassTexture", .Size = 8, .Type = ERHIBindingType::Texture},
			{.Name = "Unused", .Offset = 8, .Size = 8, .Type = ERHIBindingType::Sampler, .bOptional = true}}};
		FShaderParametersMetadata Metadata{.StructSize = 16, .StructAlignment = 8, .Members = Members};
		auto Schema = BuildShaderParameterSchema(Metadata);
		ASSERT_TRUE(Schema) << Schema.error();
		FShaderParameterProduct Product{.ShaderType = "ExtensionPass", .Frequency = EShaderFrequency::Fragment};
		FShaderReflectionData Reflection;
		Reflection.ResourceBindings.push_back({.Name = "PassTexture", .StageFlags = EShaderStageFlags::Fragment,
			.SetIndex = 3, .BindingIndex = 17, .Type = ERHIBindingType::Texture});
		auto First = BuildShaderParameterAllocationMap(*Schema, Product, Reflection);
		ASSERT_TRUE(First) << First.error();
		ASSERT_EQ(First->Parameters.GetParameterAllocations().size(), 1u);
		ASSERT_NE(First->Parameters.FindParameterAllocation("PassTexture"), nullptr);
		EXPECT_EQ(First->Parameters.FindParameterAllocation("PassTexture")->BaseIndex, 17u);
		EXPECT_TRUE(ValidateShaderParameterAllocationMap(*Schema, Product, *First, Reflection));
		Reflection.ResourceBindings[0].BindingIndex = 2;
		auto Second = BuildShaderParameterAllocationMap(*Schema, Product, Reflection);
		ASSERT_TRUE(Second) << Second.error();
		EXPECT_NE(First->Identity, Second->Identity);
		EXPECT_FALSE(ValidateShaderParameterAllocationMap(*Schema, Product, *First, Reflection));
		++Product.PermutationId;
		EXPECT_FALSE(ValidateShaderParameterAllocationMap(*Schema, Product, *Second, Reflection));
		Reflection.ResourceBindings[0].ArraySize = 2;
		EXPECT_FALSE(BuildShaderParameterAllocationMap(*Schema, Product, Reflection));
		Reflection.ResourceBindings.clear();
		EXPECT_FALSE(BuildShaderParameterAllocationMap(*Schema, Product, Reflection));
	}
		namespace
		{
		class FGlobalFixtureVertexShader : public FGlobalShader
		{
		public:
			DURIN_DECLARE_GLOBAL_SHADER(
				FGlobalFixtureVertexShader,
				FGlobalShader,
				"/Engine/Gizmo",
				EShaderFrequency::Vertex,
				"VertexMain");
		};

		class FGlobalFixtureFragmentShader : public FGlobalShader
		{
		public:
			DURIN_DECLARE_GLOBAL_SHADER(
				FGlobalFixtureFragmentShader,
				FGlobalShader,
				"/Engine/Gizmo",
				EShaderFrequency::Fragment,
				"FragmentMain");
		};

		DURIN_IMPLEMENT_GLOBAL_SHADER(FGlobalFixtureVertexShader);
		DURIN_IMPLEMENT_GLOBAL_SHADER(FGlobalFixtureFragmentShader);

		class FMaterialFixtureVertexShader : public FMeshMaterialShader
		{
		public:
			DURIN_DECLARE_MESH_MATERIAL_SHADER(
				FMaterialFixtureVertexShader, FMeshMaterialShader,
				"/Unit/MaterialShader", EShaderFrequency::Vertex, "vertexMain");
		};

		class FMaterialFixtureFragmentShader : public FMaterialShader
		{
		public:
			DURIN_DECLARE_MATERIAL_SHADER(
				FMaterialFixtureFragmentShader, FMaterialShader,
				"/Unit/MaterialShader", EShaderFrequency::Fragment, "fragmentMain");
		};

		DURIN_IMPLEMENT_MESH_MATERIAL_SHADER(FMaterialFixtureVertexShader);
		DURIN_IMPLEMENT_MATERIAL_SHADER(FMaterialFixtureFragmentShader);

		class FStaticVertexShader : public FShader
		{
		public:
			DURIN_DECLARE_SHADER(FStaticVertexShader, FShader, "/Unit/StaticShader", EShaderFrequency::Vertex, "vertexMain");
		};

		class FStaticFragmentShader : public FShader
		{
		public:
			BEGIN_SHADER_PARAMETERS(FStaticFragmentShader)
				SHADER_PARAMETER_TEXTURE(FontTexture);
			END_SHADER_PARAMETERS();

			DURIN_DECLARE_SHADER(FStaticFragmentShader, FShader, "/Unit/StaticShader", EShaderFrequency::Fragment, "fragmentMain");
		};

		class FStorageFragmentShader : public FShader
		{
		public:
			BEGIN_SHADER_PARAMETERS(FStorageFragmentShader)
				SHADER_PARAMETER_STORAGE_BUFFER(DataBuffer);
				SHADER_PARAMETER_STORAGE_IMAGE(OutputImage);
			END_SHADER_PARAMETERS();

			DURIN_DECLARE_SHADER(FStorageFragmentShader, FShader, "/Unit/StorageShader", EShaderFrequency::Fragment, "fragmentMain");
		};

		class FComputePipelineFixtureShader : public FShader
		{
		public:
			BEGIN_SHADER_PARAMETERS(FComputePipelineFixtureShader)
				SHADER_PARAMETER_STORAGE_BUFFER(OutputBuffer);
				SHADER_PARAMETER_STORAGE_IMAGE(OutputImage);
				SHADER_PARAMETER_TEXTURE(SampledInput);
				SHADER_PARAMETER_UNIFORM_BUFFER(Constants);
			END_SHADER_PARAMETERS();

			DURIN_DECLARE_SHADER(FComputePipelineFixtureShader, FShader,
				"/Unit/ComputePipelineFixture", EShaderFrequency::Compute,
				"computeMain");
		};

		class FGraphComposedFixtureShader : public FShader
		{
		public:
			BEGIN_SHADER_PARAMETERS(FGraphComposedFixtureShader)
				SHADER_PARAMETER_GRAPH_TEXTURE(SampledInput);
				SHADER_PARAMETER_GRAPH_STORAGE_IMAGE(OutputImage);
				SHADER_PARAMETER_GRAPH_STORAGE_BUFFER(DataBuffer);
				SHADER_PARAMETER_SAMPLER(InputSampler);
			END_SHADER_PARAMETERS();

			DURIN_DECLARE_SHADER(FGraphComposedFixtureShader, FShader,
				"/Unit/GraphComposedFixture", EShaderFrequency::Compute,
				"computeMain");
		};

		class FArrayFragmentShader : public FShader
		{
		public:
			BEGIN_SHADER_PARAMETERS(FArrayFragmentShader)
				SHADER_PARAMETER_TEXTURE_ARRAY(Textures, 2);
				SHADER_PARAMETER_SAMPLER_ARRAY(Samplers, 2);
			END_SHADER_PARAMETERS();

			DURIN_DECLARE_SHADER(FArrayFragmentShader, FShader,
				"/Unit/ArrayShader", EShaderFrequency::Fragment, "fragmentMain");
		};

		class FIntermediateShader : public FShader
		{
		public:
			DURIN_DECLARE_SHADER(FIntermediateShader, FShader, "/Unit/InheritanceShader", EShaderFrequency::Vertex, "baseMain");
		};

		class FDerivedShaderNoParameters : public FIntermediateShader
		{
		public:
			DURIN_DECLARE_SHADER(FDerivedShaderNoParameters, FIntermediateShader, "/Unit/InheritanceShader", EShaderFrequency::Vertex, "derivedNoParamsMain");
		};

		class FDerivedShaderWithParameters : public FIntermediateShader
		{
		public:
			BEGIN_SHADER_PARAMETERS(FDerivedShaderWithParameters)
				SHADER_PARAMETER_TEXTURE(FontTexture);
			END_SHADER_PARAMETERS();

			DURIN_DECLARE_SHADER(FDerivedShaderWithParameters, FIntermediateShader, "/Unit/InheritanceShader", EShaderFrequency::Fragment, "derivedWithParamsMain");
		};

		class FIncludedParametersShader : public FShader
		{
		public:
			BEGIN_SHADER_PARAMETERS(FIncludedParametersShader)
				SHADER_PARAMETER_TEXTURE(FontTexture);
			END_SHADER_PARAMETERS();

			DURIN_DECLARE_SHADER(FIncludedParametersShader, FShader, "/Unit/IncludeShader", EShaderFrequency::Fragment, "includeBaseMain");
		};

		class FExplicitIncludeOnlyShader : public FIntermediateShader
		{
		public:
			INCLUDE_SHADER_PARAMETERS_FOR(FExplicitIncludeOnlyShader, FIncludedParametersShader);
			DURIN_DECLARE_SHADER(FExplicitIncludeOnlyShader, FIntermediateShader, "/Unit/IncludeShader", EShaderFrequency::Fragment, "includeOnlyMain");
		};

		struct FIncludedSamplerParameters
		{
			BEGIN_SHADER_PARAMETERS(FIncludedSamplerParameters)
				SHADER_PARAMETER_SAMPLER(FontSampler);
			END_SHADER_PARAMETERS()
		};

		struct FConflictingIncludes
		{
			BEGIN_SHADER_PARAMETERS(FConflictingIncludes)
				SHADER_PARAMETER_STRUCT_INCLUDE(FIncludedParametersShader, First);
				SHADER_PARAMETER_STRUCT_INCLUDE(FIncludedParametersShader, Second);
			END_SHADER_PARAMETERS()
		};

		class FExplicitIncludeWithOwnParametersShader : public FIntermediateShader
		{
		public:
			BEGIN_SHADER_PARAMETERS(FExplicitIncludeWithOwnParametersShader)
				SHADER_PARAMETER_STRUCT_INCLUDE(FIncludedParametersShader, Common);
				SHADER_PARAMETER_STRUCT_INCLUDE(FIncludedSamplerParameters, Sampling);
			END_SHADER_PARAMETERS();

			DURIN_DECLARE_SHADER(FExplicitIncludeWithOwnParametersShader, FIntermediateShader, "/Unit/IncludeShader", EShaderFrequency::Fragment, "includeOwnMain");
		};

		class FNamedShaderAlias : public FShader
		{
		public:
			DURIN_DECLARE_SHADER_NAMED(FNamedShaderAlias, FShader, "ExplicitNamedShader", "/Unit/NamedShader", EShaderFrequency::Fragment, "namedMain");
		};

		template<typename ParameterStruct, size_t N>
		auto MakeTestParametersMetadata(const std::array<FShaderParameterMemberMetadata, N>& Members) -> FShaderParametersMetadata
		{
			return MakeInlineShaderParametersMetadata<ParameterStruct>("FParameters", Members);
		}

		auto MakeCode(uint8 Seed) -> FSharedByteBuffer
		{
			const std::array<uint32, 6> Code{0x07230203u, 0x00010500u, Seed, 2, 0, Seed};
			return FSharedByteBuffer::Copy(std::as_bytes(std::span(Code)));
		}

		auto MakeCompiledShader(
			EShaderFrequency Frequency,
			std::string SourceEntryPoint,
			std::string DebugName,
			uint8 CodeSeed,
			FShaderReflectionData Reflection = {},
			std::string BinaryEntryPoint = "main"
		) -> FShaderCode
		{
			FShaderCode CompiledShader;
			CompiledShader.Frequency = Frequency;
			CompiledShader.SourceEntryPoint = std::move(SourceEntryPoint);
			CompiledShader.BinaryEntryPoint = std::move(BinaryEntryPoint);
			CompiledShader.DebugName = std::move(DebugName);
			CompiledShader.Code = MakeCode(CodeSeed);
			CompiledShader.CodeHash = FXxHash128::HashBuffer(CompiledShader.Code);
			CompiledShader.Reflection = std::move(Reflection);
			return CompiledShader;
		}

		auto MakeMetalFixtureArtifact(FShaderCode& Shader) -> void
		{
			Shader.Target = MetalShaderTarget;
			Shader.CodeFormat = EShaderCodeFormat::Msl20Source;
			const std::string Source = "#include <metal_stdlib>\nusing namespace metal;\nvoid " + Shader.BinaryEntryPoint + "() {}\n";
			Shader.Code = FSharedByteBuffer::Copy(std::as_bytes(std::span(Source)));
			Shader.CodeHash = FXxHash128::HashBuffer(Shader.Code);
			const auto Map = ShaderFormat::BuildMetalBindingMap(Shader.Frequency, ShaderFormat::BuildLogicalBindings(Shader.Reflection), !Shader.Reflection.PushConstantRanges.empty()).value();
			Shader.PlatformData = ShaderFormat::EncodeMetalMetadata(Shader.Frequency,
				{Map.Bindings, Map.PushConstantBufferSlot, Map.Identity}).value();
		}

		auto ExpectShaderEqual(const FShaderCode& Actual, const FShaderCode& Expected) -> void
		{
			ASSERT_EQ(Actual.Frequency, Expected.Frequency);
			EXPECT_EQ(Actual.SourceEntryPoint, Expected.SourceEntryPoint);
			EXPECT_EQ(Actual.BinaryEntryPoint, Expected.BinaryEntryPoint);
			EXPECT_EQ(Actual.DebugName, Expected.DebugName);
			EXPECT_EQ(Actual.CodeHash, Expected.CodeHash);
			ASSERT_TRUE(!Actual.Code.IsEmpty());
			ASSERT_TRUE(!Expected.Code.IsEmpty());
			ASSERT_EQ(Actual.Code.size(), Expected.Code.size());
			EXPECT_EQ(std::memcmp(Actual.Code.data(), Expected.Code.data(), Actual.Code.size()), 0);
			ASSERT_EQ(Actual.Reflection.ResourceBindings.size(), Expected.Reflection.ResourceBindings.size());
			for (size_t Index = 0; Index < Actual.Reflection.ResourceBindings.size(); ++Index)
			{
				EXPECT_EQ(Actual.Reflection.ResourceBindings[Index], Expected.Reflection.ResourceBindings[Index]);
			}
			ASSERT_EQ(Actual.Reflection.PushConstantRanges.size(), Expected.Reflection.PushConstantRanges.size());
			for (size_t Index = 0; Index < Actual.Reflection.PushConstantRanges.size(); ++Index)
			{
				EXPECT_EQ(Actual.Reflection.PushConstantRanges[Index].StageFlags, Expected.Reflection.PushConstantRanges[Index].StageFlags);
				EXPECT_EQ(Actual.Reflection.PushConstantRanges[Index].Offset, Expected.Reflection.PushConstantRanges[Index].Offset);
				EXPECT_EQ(Actual.Reflection.PushConstantRanges[Index].Size, Expected.Reflection.PushConstantRanges[Index].Size);
			}
		}

	}

	class FShaderFoundationTests : public ::testing::Test
	{
	protected:
		Testing::FScopedRHIBackendOverride Backend{"vulkan"};
	};

	TEST_F(FShaderFoundationTests, MaterialShaderTypesRegisterInTheirOwnCategory)
	{
		const auto& Types = FMaterialShaderType::GetTypeList();
		EXPECT_NE(std::ranges::find(
			Types, &FMaterialFixtureVertexShader::StaticType()), Types.end());
		EXPECT_NE(std::ranges::find(
			Types, &FMaterialFixtureFragmentShader::StaticType()), Types.end());
		const auto& MeshTypes = FMeshMaterialShaderType::GetTypeList();
		EXPECT_NE(std::ranges::find(
			MeshTypes, &FMaterialFixtureVertexShader::StaticType()), MeshTypes.end());
		const auto& GlobalTypes = FGlobalShaderType::GetTypeList();
		EXPECT_EQ(std::ranges::find_if(
			GlobalTypes, [](const FGlobalShaderType* Type) {
				return static_cast<const FShaderType*>(Type)
					== static_cast<const FShaderType*>(
						&FMaterialFixtureVertexShader::StaticType());
			}),
			GlobalTypes.end());
	}

	TEST_F(FShaderFoundationTests, MaterialShaderIdentityIsDeterministicAndOrdered)
	{
		FMaterialShaderPermutationIdentity First{
			.Material = {
				.ProgramIdentity = {.Digest = {.HashLow = 1, .HashHigh = 2}},
				.BlendMode = FMaterialShaderBlendModeKey(1),
				.ShadingModel = FMaterialShaderShadingModelKey(0)},
			.ShaderType = "Fixture",
			.EntryPoint = "fragmentMain",
			.Target = Durin::VulkanShaderTarget,
			.PermutationId = 3,
			.Frequency = EShaderFrequency::Fragment};
		FMaterialShaderPermutationIdentity Same = First;
		FMaterialShaderPermutationIdentity Later = First;
		Later.PermutationId = 4;
		EXPECT_EQ(GetMaterialShaderIdentityHash(First),
			GetMaterialShaderIdentityHash(Same));
		EXPECT_NE(GetMaterialShaderIdentityHash(First),
			GetMaterialShaderIdentityHash(Later));
		EXPECT_TRUE(MaterialShaderIdentityLess(First, Later));
		EXPECT_FALSE(GetMaterialShaderIdentityText(First).empty());
		auto NewPass = First; NewPass.PassContractVersion = MaterialProgramFormatVersion;
		EXPECT_NE(GetMaterialShaderIdentityHash(First), GetMaterialShaderIdentityHash(NewPass));
		EXPECT_TRUE(MaterialShaderIdentityLess(First, NewPass));
		auto NewOutput = NewPass; NewOutput.OutputLayout.Id = FGuid(1, 2, 3, 4);
		EXPECT_NE(GetMaterialShaderIdentityHash(NewPass), GetMaterialShaderIdentityHash(NewOutput));
		EXPECT_TRUE(MaterialShaderIdentityLess(NewPass, NewOutput));
	}

	TEST_F(FShaderFoundationTests, MaterialShaderTypesIndexByFrequency)
	{
		FMaterialShaderTypes Types;
		Types.AddShaderType<FComputePipelineFixtureShader>(11);
		EXPECT_EQ(Types.GetShaderType(EShaderFrequency::Compute), &FComputePipelineFixtureShader::StaticType());
		EXPECT_EQ(Types.GetPermutationId(EShaderFrequency::Compute), 11u);
		EXPECT_EQ(Types.GetShaderType(EShaderFrequency::Vertex), nullptr);
		EXPECT_EQ(Types.GetShaderType(EShaderFrequency::Fragment), nullptr);
	}

	TEST_F(FShaderFoundationTests, MaterialShaderMapRetainsTypedRefsAndStableSetIdentity)
	{
		FShaderType& VertexType = FMaterialFixtureVertexShader::StaticType();
		FShaderType& FragmentType = FMaterialFixtureFragmentShader::StaticType();
		static const FVertexFactoryType VertexFactoryType("FixtureVertexFactory");
		const FMeshMaterialShaderMapIdentity Identity{
			.ProgramIdentity = {.Digest = {.HashLow = 11, .HashHigh = 12}},
			.BlendMode = FMaterialShaderBlendModeKey(0),
			.ShadingModel = FMaterialShaderShadingModelKey(1)};
		auto Accepted = std::make_shared<FMaterialShaderMap>();
		Accepted->ShaderMapId = Identity.ProgramIdentity;
		Accepted->Target = Durin::VulkanShaderTarget;
		const std::array<const FShaderType*, 2> TypesA{&VertexType, &FragmentType};
		for (const auto* Type : TypesA)
			Accepted->CompilationOutput.Entries.push_back({.Shader = {.Material = Identity, .ShaderType = std::string(Type->GetName()),
				.EntryPoint = std::string(Type->GetEntryPoint()), .Target = Accepted->Target, .Frequency = Type->GetFrequency(),
				.PassContractVersion = MaterialProgramFormatVersion}});
		Accepted->CompiledShaders = {
			{MakeCompiledShader(EShaderFrequency::Vertex, "vertexMain", "MaterialVertex", 51), std::string(VertexType.GetName())},
			{MakeCompiledShader(EShaderFrequency::Fragment, "fragmentMain", "MaterialFragment", 52), std::string(FragmentType.GetName())}};
		// Permutation 8 overlaps this range. Selection must still succeed before pipeline validation.
		Accepted->CompiledShaders[0].Reflection.PushConstantRanges.push_back({EShaderStageFlags::Vertex, 0, 8});
		Accepted->CompilationOutput.Entries[0].Shader.PermutationId = 3;
		Accepted->CompiledShaders[0].Variant.PermutationId = 3;
		Accepted->CompilationOutput.Entries[1].Shader.PermutationId = 7;
		Accepted->CompiledShaders[1].Variant.PermutationId = 7;
		// Publish both permutations together. Their reflection distinguishes the selected code.
		auto Alternate = Accepted->CompilationOutput.Entries[1];
		Alternate.Shader.PermutationId = 8;
		Accepted->CompilationOutput.Entries.push_back(Alternate);
		auto Code = MakeCompiledShader(EShaderFrequency::Fragment, "fragmentMain", "AlternateFragment", 53);
		Code.Reflection.PushConstantRanges.push_back({EShaderStageFlags::Fragment, 0, 4});
		Accepted->CompiledShaders.push_back({std::move(Code), std::string(FragmentType.GetName())});
		Accepted->CompiledShaders.back().Variant.PermutationId = 8;
		ASSERT_TRUE(Accepted->FinalizeContent());
		FMaterialShaderQuery Input{.Identity = Identity, .VertexFactoryType = &VertexFactoryType};
		Input.Types.AddShaderType<FMaterialFixtureVertexShader>(3);
		Input.Types.AddShaderType<FMaterialFixtureFragmentShader>(7);
		FMaterialShaders MapA, MapB;
		FShaderMapQueryResult Error;
		ASSERT_TRUE((Error = FMaterialShaderMap::TryGetShaders(Accepted, Input, MapA))) << Error.Error;
		FMaterialShaderTypes Reversed;
		Reversed.AddShaderType(&FragmentType, 7);
		Reversed.AddShaderType(&VertexType, 3);
		EXPECT_EQ(Input.Types, Reversed);
		Input.Types = Reversed;
		ASSERT_TRUE((Error = FMaterialShaderMap::TryGetShaders(Accepted, Input, MapB))) << Error.Error;
		EXPECT_TRUE(MapA.MatchesShaderTypes(Reversed));
		const TMaterialShaderRef<FMaterialFixtureVertexShader> Vertex(MapA);
		ASSERT_TRUE(Vertex);
		EXPECT_EQ(Vertex.GetShader(), TMaterialShaderRef<FMaterialFixtureVertexShader>(MapB).GetShader());

		Input.Types = {};
		Input.Types.AddShaderType(&VertexType, 3);
		Input.Types.AddShaderType(&FragmentType, 9);
		EXPECT_NE(Input.Types, Reversed);
		EXPECT_FALSE(FMaterialShaderMap::TryGetShaders(Accepted, Input, MapB));
		Input.Types = {};
		Input.Types.AddShaderType(&VertexType, 3);
		Input.Types.AddShaderType(&FragmentType, 8);
		ASSERT_TRUE((Error = FMaterialShaderMap::TryGetShaders(Accepted, Input, MapB))) << Error.Error;
		EXPECT_FALSE(MapB.MatchesShaderTypes(Reversed));
		TMaterialShaderRef<FMaterialFixtureFragmentShader> Fragment(MapA);
		TMaterialShaderRef<FMaterialFixtureFragmentShader> Other(MapB);
		EXPECT_EQ(Vertex.GetShader(), TMaterialShaderRef<FMaterialFixtureVertexShader>(MapB).GetShader());
		EXPECT_NE(Fragment.GetShader(), Other.GetShader());
		MapA = {};
		MapB = {};
		Accepted.reset();
		ASSERT_TRUE(Fragment);
		ASSERT_TRUE(Other);
		EXPECT_EQ(Fragment.GetIdentity(), Identity);
		EXPECT_TRUE(Fragment.GetReflection().PushConstantRanges.empty());
		ASSERT_EQ(Other.GetReflection().PushConstantRanges.size(), 1u);
		EXPECT_EQ(Other.GetReflection().PushConstantRanges.front().Size, 4u);
		const auto& VertexLayout = Vertex.GetShader()->GetBindingLayout();
		const auto& FragmentLayout = Fragment.GetShader()->GetBindingLayout();
		const auto First = FragmentLayout.GetGraphicsPipelineLayout(VertexLayout);
		ASSERT_TRUE(First);
		ASSERT_EQ((*First)->PushConstantRanges.size(), 1u);
		EXPECT_FALSE(Other.GetShader()->GetBindingLayout().GetGraphicsPipelineLayout(VertexLayout));
		EXPECT_EQ(FragmentLayout.GetGraphicsPipelineLayout(VertexLayout), First);
		EXPECT_EQ(Fragment.GetShader()->GetType(), &FragmentType);
	}

	TEST_F(FShaderFoundationTests, MaterialShaderMapRejectsWrongProgramAndEntryPoint)
	{
		FShaderType& FragmentType = FMaterialFixtureFragmentShader::StaticType();
		FMaterialShaderTypes Types;
		Types.AddShaderType(&FragmentType);
		auto Accepted = std::make_shared<FMaterialShaderMap>();
		Accepted->ShaderMapId = {.Digest = {.HashLow = 2, .HashHigh = 2}};
		Accepted->Target = Durin::VulkanShaderTarget;
		const FMeshMaterialShaderMapIdentity Identity{.ProgramIdentity = Accepted->ShaderMapId};
		Accepted->CompilationOutput.Entries.push_back({.Shader = {.Material = Identity, .ShaderType = std::string(FragmentType.GetName()),
			.EntryPoint = "fragmentMain", .Target = Accepted->Target, .Frequency = EShaderFrequency::Fragment}});
		Accepted->CompiledShaders = {{MakeCompiledShader(EShaderFrequency::Fragment, "fragmentMain", "MaterialFragment", 61), std::string(FragmentType.GetName())}};
		FMaterialShaderQuery Input{.Types = Types, .Identity = Identity};
		FMaterialShaders Map;
		EXPECT_FALSE(FMaterialShaderMap::Register(Accepted));
		ASSERT_TRUE(Accepted->FinalizeContent());
		ASSERT_EQ(FMaterialShaderMap::Register(Accepted, true), Accepted);
		Input.Identity.ProgramIdentity.Digest.HashLow ^= 1;
		EXPECT_FALSE(FMaterialShaderMap::TryGetShaders(Accepted, Input, Map));
		auto Broken = std::make_shared<FMaterialShaderMap>(*Accepted);
		Broken->CompiledShaders.front().SourceEntryPoint = "missingMain";
		EXPECT_FALSE(Broken->FinalizeContent());
		EXPECT_FALSE(FMaterialShaderMap::Register(Broken, true));
		EXPECT_EQ(FMaterialShaderMap::FindId(Accepted->ShaderMapId), Accepted);
		FMaterialShaderMap::ClearCache();
	}

	TEST_F(FShaderFoundationTests, ShaderMapLookupByTypeIsStable)
	{
		FShaderType VertexShaderType("UnitVertexShader", "/Unit/TestShader", EShaderFrequency::Vertex, "vertexMain");
		FShaderType FragmentShaderType("UnitFragmentShader", "/Unit/TestShader", EShaderFrequency::Fragment, "fragmentMain");

		FShaderCompilerOutput Output;
		Output.Status = EShaderBuildStatus::Ok;
		Output.CompiledShaders = {
			MakeCompiledShader(EShaderFrequency::Vertex, "vertexMain", "UnitVertexShader", 1),
			MakeCompiledShader(EShaderFrequency::Fragment, "fragmentMain", "UnitFragmentShader", 21)
		};

		std::array<const FShaderType*, 2> ShaderTypes = {&VertexShaderType, &FragmentShaderType};
		FShaderMapBase ShaderMap;
		FShaderOperationResult ErrorMessage;
		ASSERT_TRUE((ErrorMessage = ShaderMap.Initialize(ShaderTypes, Output))) << std::string(ErrorMessage.error());

		const uint32* VertexIndex = ShaderMap.FindShaderIndex(&VertexShaderType);
		const uint32* FragmentIndex = ShaderMap.FindShaderIndex(&FragmentShaderType);
		ASSERT_NE(VertexIndex, nullptr);
		ASSERT_NE(FragmentIndex, nullptr);
		EXPECT_EQ(*VertexIndex, 0u);
		EXPECT_EQ(*FragmentIndex, 1u);

		auto* FragmentShader = ShaderMap.GetShader(&FragmentShaderType);
		ASSERT_NE(FragmentShader, nullptr);
		TShaderRef<FShader> FragmentShaderRef(FragmentShader, &ShaderMap);
		ASSERT_TRUE(FragmentShaderRef);
		EXPECT_EQ(FragmentShaderRef.GetShader()->GetType(), &FragmentShaderType);
	}

	TEST_F(FShaderFoundationTests,
		ComputeShaderTypePublishesTypedStorageAndInputParameters)
	{
		FShaderType& Type = FComputePipelineFixtureShader::StaticType();
		EXPECT_EQ(Type.GetFrequency(), EShaderFrequency::Compute);
		const FShaderParametersMetadata* Metadata =
			FComputePipelineFixtureShader::GetOwnParametersMetadata();
		ASSERT_NE(Metadata, nullptr);
		ASSERT_EQ(Metadata->Members.size(), 4u);
		EXPECT_EQ(Metadata->Members[0].Type,
			ERHIBindingType::StorageBuffer);
		EXPECT_EQ(Metadata->Members[1].Type,
			ERHIBindingType::StorageImage);
		EXPECT_EQ(Metadata->Members[2].Type,
			ERHIBindingType::Texture);
		EXPECT_EQ(Metadata->Members[3].Type,
			ERHIBindingType::UniformBuffer);
	}

	TEST_F(FShaderFoundationTests,
		GraphShaderMacrosMarkOnlyReflectedGraphResourceBindings)
	{
		const auto* Metadata =
			FGraphComposedFixtureShader::GetOwnParametersMetadata();
		ASSERT_NE(Metadata, nullptr);
		ASSERT_EQ(Metadata->Members.size(), 4u);
		EXPECT_TRUE(Metadata->Members[0].bGraphResource);
		EXPECT_TRUE(Metadata->Members[1].bGraphResource);
		EXPECT_TRUE(Metadata->Members[2].bGraphResource);
		EXPECT_FALSE(Metadata->Members[3].bGraphResource);
		FShaderReflectionData Reflection;
		Reflection.ResourceBindings = {
			{.Name = "SampledInput", .StageFlags = EShaderStageFlags::Compute,
				.SetIndex = 0, .BindingIndex = 0,
				.Type = ERHIBindingType::Texture, .ArraySize = 1},
			{.Name = "OutputImage", .StageFlags = EShaderStageFlags::Compute,
				.SetIndex = 0, .BindingIndex = 1,
				.Type = ERHIBindingType::StorageImage, .ArraySize = 1},
			{.Name = "DataBuffer", .StageFlags = EShaderStageFlags::Compute,
				.SetIndex = 0, .BindingIndex = 2,
				.Type = ERHIBindingType::StorageBuffer, .ArraySize = 1, .ResourceShape = EShaderResourceShape::Buffer},
			{.Name = "InputSampler", .StageFlags = EShaderStageFlags::Compute,
				.SetIndex = 0, .BindingIndex = 3,
				.Type = ERHIBindingType::Sampler, .ArraySize = 1}};
		std::vector<FShaderParameterBinding> Bindings;
		FShaderOperationResult Error;
		ASSERT_TRUE((Error = BuildShaderParameterBindings(Metadata, Reflection, Bindings))) << std::string(Error.error());
		ASSERT_EQ(Bindings.size(), 4u);
		EXPECT_TRUE(Bindings[0].bGraphResource);
		EXPECT_TRUE(Bindings[1].bGraphResource);
		EXPECT_TRUE(Bindings[2].bGraphResource);
		EXPECT_FALSE(Bindings[3].bGraphResource);

		Reflection.ResourceBindings.erase(Reflection.ResourceBindings.begin());
		ASSERT_TRUE(BuildShaderParameterBindings(Metadata, Reflection, Bindings));
		ASSERT_EQ(Bindings.size(), 3u);
		EXPECT_EQ(Bindings.front().Name, "OutputImage");

		const auto Schema = BuildShaderParameterSchema(*Metadata);
		ASSERT_TRUE(Schema);
		const auto Allocations = BuildShaderParameterMapFromSchema(*Schema,
			EShaderFrequency::Compute, Reflection);
		ASSERT_TRUE(Allocations) << Allocations.error();
		EXPECT_EQ(Allocations->FindParameterAllocation("SampledInput"), nullptr);
	}

	TEST_F(FShaderFoundationTests, ShaderMapInitializeReusesCachedResourcesForEquivalentIdentity)
	{
		FShaderType VertexShaderType("UnitVertexShader", "/Unit/TestShader", EShaderFrequency::Vertex, "vertexMain");
		FShaderType FragmentShaderType("UnitFragmentShader", "/Unit/TestShader", EShaderFrequency::Fragment, "fragmentMain");

		FShaderCompilerOutput Output;
		Output.Status = EShaderBuildStatus::Ok;
		Output.CompiledShaders = {
			MakeCompiledShader(EShaderFrequency::Vertex, "vertexMain", "UnitVertexShader", 1),
			MakeCompiledShader(EShaderFrequency::Fragment, "fragmentMain", "UnitFragmentShader", 21)
		};

		FShaderCompileOptions CompileOptions(VulkanShaderTarget);
		CompileOptions.VirtualShaderPath = "/Unit/TestShader";
		CompileOptions.EntryPoints = {"vertexMain", "fragmentMain"};
		CompileOptions.Frequencies = {EShaderFrequency::Vertex, EShaderFrequency::Fragment};

		std::array<const FShaderType*, 2> ShaderTypes = {&VertexShaderType, &FragmentShaderType};
		FShaderMapBase ShaderMapA;
		FShaderMapBase ShaderMapB;
		FShaderOperationResult ErrorMessage;
		ASSERT_TRUE((ErrorMessage = ShaderMapA.Initialize(ShaderTypes, Output, CompileOptions))) << std::string(ErrorMessage.error());
		ASSERT_TRUE((ErrorMessage = ShaderMapB.Initialize(ShaderTypes, Output, CompileOptions))) << std::string(ErrorMessage.error());

		EXPECT_FALSE(ShaderMapA.GetCacheKey().IsZero());
		EXPECT_EQ(ShaderMapA.GetCacheKey(), ShaderMapB.GetCacheKey());
		EXPECT_EQ(ShaderMapA.GetCode(), ShaderMapB.GetCode());
		EXPECT_EQ(ShaderMapA.GetResource(), ShaderMapB.GetResource());
		ASSERT_EQ(ShaderMapA.GetMergedPipelineLayout().BindingLayouts.size(), ShaderMapB.GetMergedPipelineLayout().BindingLayouts.size());
		ASSERT_EQ(ShaderMapA.GetMergedPipelineLayout().PushConstantRanges.size(), ShaderMapB.GetMergedPipelineLayout().PushConstantRanges.size());
	}

	TEST_F(FShaderFoundationTests, ShaderMapResourceCacheReleasesExpiredEntries)
	{
		const auto Baseline = GetShaderMapResourceCacheStats().LiveEntryCount;
		FShaderType ShaderType("ReclaimableShader", "/Unit/ReclaimableShader", EShaderFrequency::Vertex, "vertexMain");
		const std::array<const FShaderType*, 1> ShaderTypes = {&ShaderType};
		FShaderCompilerOutput Output;
		Output.Status = EShaderBuildStatus::Ok;
		Output.CompiledShaders = {MakeCompiledShader(EShaderFrequency::Vertex, "vertexMain", "ReclaimableShader", 77)};
		FShaderCompileOptions Options(VulkanShaderTarget);
		Options.VirtualShaderPath = "/Unit/ReclaimableShader";
		Options.EntryPoints = {"vertexMain"};
		Options.Frequencies = {EShaderFrequency::Vertex};

		{
			FShaderMapBase ShaderMap;
			FShaderOperationResult ErrorMessage;
			ASSERT_TRUE((ErrorMessage = ShaderMap.Initialize(ShaderTypes, Output, Options))) << std::string(ErrorMessage.error());
			const FShaderMapResourceCacheStats Stats = GetShaderMapResourceCacheStats();
			EXPECT_EQ(Stats.EntryCount, Baseline + 1);
			EXPECT_EQ(Stats.LiveEntryCount, Baseline + 1);
		}

		const FShaderMapResourceCacheStats ReleasedStats = GetShaderMapResourceCacheStats();
		EXPECT_EQ(ReleasedStats.EntryCount, Baseline);
		EXPECT_EQ(ReleasedStats.LiveEntryCount, Baseline);
	}

	TEST_F(FShaderFoundationTests, ShaderMapInitializeSeparatesCachedResourcesForMacroOrBytecodeChanges)
	{
		FShaderType VertexShaderType("UnitVertexShader", "/Unit/TestShader", EShaderFrequency::Vertex, "vertexMain");
		FShaderType FragmentShaderType("UnitFragmentShader", "/Unit/TestShader", EShaderFrequency::Fragment, "fragmentMain");
		std::array<const FShaderType*, 2> ShaderTypes = {&VertexShaderType, &FragmentShaderType};

		FShaderCompilerOutput OutputA;
		OutputA.Status = EShaderBuildStatus::Ok;
		OutputA.CompiledShaders = {
			MakeCompiledShader(EShaderFrequency::Vertex, "vertexMain", "UnitVertexShader", 2),
			MakeCompiledShader(EShaderFrequency::Fragment, "fragmentMain", "UnitFragmentShader", 22)
		};

		FShaderCompilerOutput OutputB = OutputA;
		OutputB.CompiledShaders[1] = MakeCompiledShader(EShaderFrequency::Fragment, "fragmentMain", "UnitFragmentShaderVariant", 23);

		FShaderCompileOptions BaseOptions(VulkanShaderTarget);
		BaseOptions.VirtualShaderPath = "/Unit/TestShader";
		BaseOptions.EntryPoints = {"vertexMain", "fragmentMain"};
		BaseOptions.Frequencies = {EShaderFrequency::Vertex, EShaderFrequency::Fragment};

		FShaderCompileOptions MacroOptions = BaseOptions;
		MacroOptions.Macros.emplace_back("USE_VARIANT");

		FShaderMapBase ShaderMapBaseIdentity;
		FShaderMapBase ShaderMapMacroVariant;
		FShaderMapBase ShaderMapBytecodeVariant;
		FShaderOperationResult ErrorMessage;
		ASSERT_TRUE((ErrorMessage = ShaderMapBaseIdentity.Initialize(ShaderTypes, OutputA, BaseOptions))) << std::string(ErrorMessage.error());
		ASSERT_TRUE((ErrorMessage = ShaderMapMacroVariant.Initialize(ShaderTypes, OutputA, MacroOptions))) << std::string(ErrorMessage.error());
		ASSERT_TRUE((ErrorMessage = ShaderMapBytecodeVariant.Initialize(ShaderTypes, OutputB, BaseOptions))) << std::string(ErrorMessage.error());

		EXPECT_NE(ShaderMapBaseIdentity.GetCacheKey(), ShaderMapMacroVariant.GetCacheKey());
		EXPECT_NE(ShaderMapBaseIdentity.GetResource(), ShaderMapMacroVariant.GetResource());
		EXPECT_NE(ShaderMapBaseIdentity.GetCacheKey(), ShaderMapBytecodeVariant.GetCacheKey());
		EXPECT_NE(ShaderMapBaseIdentity.GetResource(), ShaderMapBytecodeVariant.GetResource());
	}

	TEST_F(FShaderFoundationTests, ShaderMacroDefinitionPreservesPresenceOnlyAndExplicitValueSemantics)
	{
		const FShaderMacroDefinition PresenceOnlyMacro("USE_VARIANT");
		EXPECT_EQ(PresenceOnlyMacro.Name, "USE_VARIANT");
		EXPECT_FALSE(PresenceOnlyMacro.HasValue());
		EXPECT_FALSE(PresenceOnlyMacro.Value.has_value());

		const std::string MacroName = "QUALITY_LEVEL";
		const std::string MacroValue = "2";
		const FShaderMacroDefinition ExplicitValueMacro(MacroName, MacroValue);
		EXPECT_EQ(ExplicitValueMacro.Name, MacroName);
		ASSERT_TRUE(ExplicitValueMacro.HasValue());
		EXPECT_EQ(*ExplicitValueMacro.Value, MacroValue);
		EXPECT_EQ(MacroName, "QUALITY_LEVEL");
		EXPECT_EQ(MacroValue, "2");
	}

	TEST_F(FShaderFoundationTests, ShaderMapCacheKeyDistinguishesPresenceOnlyMacroFromExplicitValue)
	{
		FShaderType VertexShaderType("UnitVertexShader", "/Unit/TestShader", EShaderFrequency::Vertex, "vertexMain");
		std::array<const FShaderType*, 1> ShaderTypes = {&VertexShaderType};

		FShaderCompilerOutput Output;
		Output.Status = EShaderBuildStatus::Ok;
		Output.CompiledShaders = {
			MakeCompiledShader(EShaderFrequency::Vertex, "vertexMain", "UnitVertexShader", 5)
		};

		FShaderCompileOptions PresenceOnlyOptions(VulkanShaderTarget);
		PresenceOnlyOptions.VirtualShaderPath = "/Unit/TestShader";
		PresenceOnlyOptions.EntryPoints = {"vertexMain"};
		PresenceOnlyOptions.Frequencies = {EShaderFrequency::Vertex};
		PresenceOnlyOptions.Macros.emplace_back("USE_VARIANT");

		FShaderCompileOptions ExplicitValueOptions = PresenceOnlyOptions;
		ExplicitValueOptions.Macros.clear();
		ExplicitValueOptions.Macros.emplace_back("USE_VARIANT", "1");

		FShaderMapBase PresenceOnlyShaderMap;
		FShaderMapBase ExplicitValueShaderMap;
		FShaderOperationResult ErrorMessage;
		ASSERT_TRUE((ErrorMessage = PresenceOnlyShaderMap.Initialize(ShaderTypes, Output, PresenceOnlyOptions))) << std::string(ErrorMessage.error());
		ASSERT_TRUE((ErrorMessage = ExplicitValueShaderMap.Initialize(ShaderTypes, Output, ExplicitValueOptions))) << std::string(ErrorMessage.error());

		EXPECT_NE(PresenceOnlyShaderMap.GetCacheKey(), ExplicitValueShaderMap.GetCacheKey());
	}

	TEST_F(FShaderFoundationTests, MakeShaderCreateDescPreservesFrequencyHashAndUsesBackendEntryPoint)
	{
		auto CompiledShader = MakeCompiledShader(EShaderFrequency::Fragment, "fragmentMain", "UnitFragmentShader", 7);
		CompiledShader.Reflection.ResourceBindings.push_back({"Texture", EShaderStageFlags::Fragment, 0, 2, ERHIBindingType::Texture, 1});
		CompiledShader.Reflection.PushConstantRanges.push_back({EShaderStageFlags::Fragment, 0, 4});
		MakeMetalFixtureArtifact(CompiledShader);
		const FRHIShaderCreateDesc CreateDesc = MakeShaderCreateDesc(CompiledShader);

		EXPECT_EQ(CreateDesc.Frequency, EShaderFrequency::Fragment);
		EXPECT_EQ(CreateDesc.Hash, CompiledShader.CodeHash);
		EXPECT_EQ(CreateDesc.Target, MetalShaderTarget);
		EXPECT_EQ(CreateDesc.CodeFormat, EShaderCodeFormat::Msl20Source);
		const auto Map = ShaderFormat::DecodeMetalMetadata(CompiledShader.Frequency, CompiledShader.PlatformData.GetBytes());
		ASSERT_TRUE(Map);
		EXPECT_EQ(CreateDesc.ShaderIdentity, CreateDesc.CodeOwner->ShaderIdentity);
		EXPECT_TRUE(std::ranges::equal(CreateDesc.CodeOwner->PlatformData, CompiledShader.PlatformData));
		ASSERT_TRUE(CreateDesc.CodeOwner);
		const auto Retained = CreateDesc.CodeOwner;
		auto RenamedInterface = CompiledShader;
		RenamedInterface.Reflection.ResourceBindings[0].Name = "OtherTexture";
		const auto RenamedArtifact = ShareShaderCode(RenamedInterface);
		ASSERT_TRUE(RenamedArtifact);
		EXPECT_NE(Retained->ShaderIdentity, RenamedArtifact->ShaderIdentity);
		EXPECT_STREQ(CreateDesc.EntryPoint, "main");
		EXPECT_STREQ(CreateDesc.DebugName, "UnitFragmentShader");
		ASSERT_EQ(CreateDesc.Code.size(), CompiledShader.Code.size());
		EXPECT_EQ(std::memcmp(CreateDesc.Code.data(), CompiledShader.Code.data(), CreateDesc.Code.size_bytes()), 0);
		CompiledShader = {};
		EXPECT_STREQ(CreateDesc.EntryPoint, "main");
		EXPECT_STREQ(CreateDesc.DebugName, "UnitFragmentShader");
		EXPECT_FALSE(Retained->PlatformData.IsEmpty());
	}

	TEST_F(FShaderFoundationTests, ShaderMapPublishesOneImmutableCodeOwnerForCreation)
	{
		auto Source = MakeCompiledShader(EShaderFrequency::Fragment, "fragmentMain", "SharedCode", 7);
		Source.Reflection.ResourceBindings = {
			{"Texture", EShaderStageFlags::Fragment, 3, 7, ERHIBindingType::Texture, 2},
			{"Sampler", EShaderStageFlags::Fragment, 0, 2, ERHIBindingType::Sampler, 1}};
		const auto Identity = ShaderFormat::ComputeShaderIdentity(Source);
		auto Reordered = Source;
		std::ranges::reverse(Reordered.Reflection.ResourceBindings);
		EXPECT_EQ(Identity, ShaderFormat::ComputeShaderIdentity(Reordered));

		FShaderMapResourceCode Resource;
		const auto Index = Resource.AddCompiledShader(Source);
		const auto Owner = Resource.GetSharedShaderCode(Index);
		const auto First = MakeShaderCreateDesc(Owner);
		const auto Second = MakeShaderCreateDesc(Owner);
		EXPECT_EQ(&Resource.GetCompiledShader(Index), Owner.get());
		EXPECT_EQ(First.CodeOwner, Owner);
		EXPECT_EQ(Second.CodeOwner, Owner);
		EXPECT_TRUE(Owner->Code.SharesStorageWith(Source.Code));
		EXPECT_EQ(First.Code.data(), Source.Code.data());
		EXPECT_EQ(First.EntryPoint, Second.EntryPoint);
		EXPECT_EQ(First.ShaderIdentity, Identity);
		Source.Reflection.ResourceBindings.front().Name = "ChangedAfterPublication";
		Source.Code = {};
		EXPECT_EQ(Owner->Reflection.ResourceBindings.front().Name, "Texture");
		EXPECT_TRUE(ShaderFormat::ValidateShaderCreateDesc(First));
		EXPECT_TRUE(ShaderFormat::ValidateShaderCreateDesc(Second));
	}

	TEST_F(FShaderFoundationTests, ShaderMapRejectsWrongTargetAndSeparatesIdenticalCode)
	{
		FShaderType Type("TargetVertexShader", "/Unit/TargetShader",
			EShaderFrequency::Vertex, "vertexMain");
		std::array<const FShaderType*, 1> Types = {&Type};
		FShaderCompilerOutput VulkanOutput;
		VulkanOutput.Status = EShaderBuildStatus::Ok;
		VulkanOutput.CompiledShaders = {
			MakeCompiledShader(EShaderFrequency::Vertex, "vertexMain", "TargetVertexShader", 5)};
		FShaderCompileOptions VulkanOptions(VulkanShaderTarget);
		VulkanOptions.VirtualShaderPath = "/Unit/TargetShader";
		VulkanOptions.EntryPoints = {"vertexMain"};
		VulkanOptions.Frequencies = {EShaderFrequency::Vertex};
		FShaderMapBase VulkanMap;
		FShaderOperationResult Error;
		ASSERT_TRUE((Error = VulkanMap.Initialize(Types, VulkanOutput, VulkanOptions)))
			<< std::string(Error.error());
		auto MetalOptions = VulkanOptions;
		MetalOptions.Target = MetalShaderTarget;
		FShaderMapBase RejectedMap;
		EXPECT_FALSE((Error = RejectedMap.Initialize(Types, VulkanOutput, MetalOptions)));
		auto MetalOutput = VulkanOutput;
		MakeMetalFixtureArtifact(MetalOutput.CompiledShaders[0]);
		FShaderMapBase MetalMap;
		ASSERT_TRUE((Error = MetalMap.Initialize(Types, MetalOutput, MetalOptions)))
			<< std::string(Error.error());
		EXPECT_NE(VulkanMap.GetCacheKey(), MetalMap.GetCacheKey());
	}

	TEST_F(FShaderFoundationTests, BuildPipelineLayoutFromShadersMergesBindingsAndPushConstants)
	{
		FShaderReflectionData VertexReflection;
		VertexReflection.ResourceBindings.push_back({
			.Name = "SceneUniform",
			.StageFlags = EShaderStageFlags::Vertex,
			.SetIndex = 0,
			.BindingIndex = 0,
			.Type = ERHIBindingType::UniformBuffer,
			.ArraySize = 1
		});
		VertexReflection.PushConstantRanges.push_back({
			.StageFlags = EShaderStageFlags::Vertex,
			.Offset = 0,
			.Size = 16
		});

		FShaderReflectionData FragmentReflection;
		FragmentReflection.ResourceBindings.push_back({
			.Name = "SceneUniform",
			.StageFlags = EShaderStageFlags::Fragment,
			.SetIndex = 0,
			.BindingIndex = 0,
			.Type = ERHIBindingType::UniformBuffer,
			.ArraySize = 1
		});
		FragmentReflection.ResourceBindings.push_back({
			.Name = "FontTexture",
			.StageFlags = EShaderStageFlags::Fragment,
			.SetIndex = 0,
			.BindingIndex = 1,
			.Type = ERHIBindingType::Texture,
			.ArraySize = 1
		});
		FragmentReflection.ResourceBindings.push_back({
			.Name = "FontSampler",
			.StageFlags = EShaderStageFlags::Fragment,
			.SetIndex = 0,
			.BindingIndex = 2,
			.Type = ERHIBindingType::Sampler,
			.ArraySize = 1
		});

		std::vector<FShaderCode> CompiledShaders = {
			MakeCompiledShader(EShaderFrequency::Vertex, "vertexMain", "UnitVertexShader", 3, VertexReflection),
			MakeCompiledShader(EShaderFrequency::Fragment, "fragmentMain", "UnitFragmentShader", 4, FragmentReflection)
		};

		FPipelineLayoutDesc PipelineLayout;
		FShaderOperationResult ErrorMessage;
		ASSERT_TRUE((ErrorMessage = BuildPipelineLayoutFromShaders(CompiledShaders, PipelineLayout))) << std::string(ErrorMessage.error());
		ASSERT_EQ(PipelineLayout.BindingLayouts.size(), 1u);
		ASSERT_EQ(PipelineLayout.BindingLayouts[0].BindingLayouts.size(), 3u);

		EXPECT_EQ(PipelineLayout.BindingLayouts[0].BindingLayouts[0].Slot, 0u);
		EXPECT_EQ(PipelineLayout.BindingLayouts[0].BindingLayouts[0].Type, ERHIBindingType::UniformBuffer);
		EXPECT_EQ(PipelineLayout.BindingLayouts[0].BindingLayouts[0].StageFlags, EShaderStageFlags::Vertex | EShaderStageFlags::Fragment);

		EXPECT_EQ(PipelineLayout.BindingLayouts[0].BindingLayouts[1].Slot, 1u);
		EXPECT_EQ(PipelineLayout.BindingLayouts[0].BindingLayouts[1].Type, ERHIBindingType::Texture);
		EXPECT_EQ(PipelineLayout.BindingLayouts[0].BindingLayouts[1].StageFlags, EShaderStageFlags::Fragment);

		EXPECT_EQ(PipelineLayout.BindingLayouts[0].BindingLayouts[2].Slot, 2u);
		EXPECT_EQ(PipelineLayout.BindingLayouts[0].BindingLayouts[2].Type, ERHIBindingType::Sampler);
		EXPECT_EQ(PipelineLayout.BindingLayouts[0].BindingLayouts[2].StageFlags, EShaderStageFlags::Fragment);

		ASSERT_EQ(PipelineLayout.PushConstantRanges.size(), 1u);
		EXPECT_EQ(PipelineLayout.PushConstantRanges[0].Offset, 0u);
		EXPECT_EQ(PipelineLayout.PushConstantRanges[0].Size, 16u);
		EXPECT_EQ(PipelineLayout.PushConstantRanges[0].StageFlags, EShaderStageFlags::Vertex);
	}

	TEST_F(FShaderFoundationTests, BuildPipelineLayoutFromShadersRejectsConflictingBindings)
	{
		FShaderReflectionData VertexReflection;
		VertexReflection.ResourceBindings.push_back({
			.Name = "ResourceA",
			.StageFlags = EShaderStageFlags::Vertex,
			.SetIndex = 0,
			.BindingIndex = 0,
			.Type = ERHIBindingType::UniformBuffer,
			.ArraySize = 1
		});

		FShaderReflectionData FragmentReflection;
		FragmentReflection.ResourceBindings.push_back({
			.Name = "ResourceA",
			.StageFlags = EShaderStageFlags::Fragment,
			.SetIndex = 0,
			.BindingIndex = 0,
			.Type = ERHIBindingType::Texture,
			.ArraySize = 1
		});

		std::vector<FShaderCode> CompiledShaders = {
			MakeCompiledShader(EShaderFrequency::Vertex, "vertexMain", "UnitVertexShader", 8, VertexReflection),
			MakeCompiledShader(EShaderFrequency::Fragment, "fragmentMain", "UnitFragmentShader", 9, FragmentReflection)
		};

		FPipelineLayoutDesc PipelineLayout;
		FShaderOperationResult ErrorMessage;
		EXPECT_FALSE((ErrorMessage = BuildPipelineLayoutFromShaders(CompiledShaders, PipelineLayout)));
	}

	TEST_F(FShaderFoundationTests, BuildShaderParameterBindingsResolvesReflectionSlots)
	{
		struct FParameters
		{
			FRHITexture* FontTexture = nullptr;
			FRHISampler* FontSampler = nullptr;
		};

		const std::array Metadata = {
			MakeShaderParameterMemberMetadata<ERHIBindingType::Texture, decltype(FParameters::FontTexture)>("FontTexture", static_cast<uint32>(offsetof(FParameters, FontTexture))),
			MakeShaderParameterMemberMetadata<ERHIBindingType::Sampler, decltype(FParameters::FontSampler)>("FontSampler", static_cast<uint32>(offsetof(FParameters, FontSampler)))
		};

		FShaderReflectionData Reflection;
		Reflection.ResourceBindings.push_back({
			.Name = "FontTexture",
			.StageFlags = EShaderStageFlags::Fragment,
			.SetIndex = 2,
			.BindingIndex = 4,
			.Type = ERHIBindingType::Texture,
			.ArraySize = 1
		});
		Reflection.ResourceBindings.push_back({
			.Name = "FontSampler",
			.StageFlags = EShaderStageFlags::Fragment,
			.SetIndex = 2,
			.BindingIndex = 5,
			.Type = ERHIBindingType::Sampler,
			.ArraySize = 1
		});

		std::vector<FShaderParameterBinding> Bindings;
		FShaderOperationResult ErrorMessage;
		const FShaderParametersMetadata ParametersMetadata = MakeTestParametersMetadata<FParameters>(Metadata);
		ASSERT_TRUE((ErrorMessage = BuildShaderParameterBindings(&ParametersMetadata, Reflection, Bindings))) << std::string(ErrorMessage.error());
		ASSERT_EQ(Bindings.size(), 2u);
		EXPECT_EQ(Bindings[0].Name, "FontTexture");
		EXPECT_EQ(Bindings[0].Offset, offsetof(FParameters, FontTexture));
		EXPECT_EQ(Bindings[0].SetIndex, 2u);
		EXPECT_EQ(Bindings[0].BindingIndex, 4u);
		EXPECT_EQ(Bindings[0].Type, ERHIBindingType::Texture);
		EXPECT_EQ(Bindings[1].Name, "FontSampler");
		EXPECT_EQ(Bindings[1].SetIndex, 2u);
		EXPECT_EQ(Bindings[1].BindingIndex, 5u);
		EXPECT_EQ(Bindings[1].Type, ERHIBindingType::Sampler);
	}

	TEST_F(FShaderFoundationTests, FixedResourceArraysPreserveMetadataAndReflectionCount)
	{
		const FShaderParametersMetadata* Metadata =
			FArrayFragmentShader::GetOwnParametersMetadata();
		ASSERT_NE(Metadata, nullptr);
		ASSERT_EQ(Metadata->Members.size(), 2u);
		EXPECT_EQ(Metadata->Members[0].ArraySize, 2u);
		EXPECT_EQ(Metadata->Members[0].Size, sizeof(std::array<FRHITexture*, 2>));
		EXPECT_EQ(Metadata->Members[1].ArraySize, 2u);

		FShaderReflectionData Reflection;
		Reflection.ResourceBindings.push_back({
			.Name = "Textures", .StageFlags = EShaderStageFlags::Fragment,
			.SetIndex = 0, .BindingIndex = 1, .Type = ERHIBindingType::Texture,
			.ArraySize = 2});
		Reflection.ResourceBindings.push_back({
			.Name = "Samplers", .StageFlags = EShaderStageFlags::Fragment,
			.SetIndex = 0, .BindingIndex = 2, .Type = ERHIBindingType::Sampler,
			.ArraySize = 2});
		std::vector<FShaderParameterBinding> Bindings;
		FShaderOperationResult Error;
		ASSERT_TRUE((Error = BuildShaderParameterBindings(Metadata, Reflection, Bindings))) << std::string(Error.error());
		ASSERT_EQ(Bindings.size(), 2u);
		EXPECT_EQ(Bindings[0].ArraySize, 2u);
		EXPECT_EQ(Bindings[1].ArraySize, 2u);
	}

	TEST_F(FShaderFoundationTests, BuildShaderParameterBindingsResolvesStorageResources)
	{
		struct FParameters
		{
			FRHIStorageBufferRange DataBuffer;
			FRHITexture* OutputImage = nullptr;
		};

		const std::array Metadata = {
			MakeShaderParameterMemberMetadata<ERHIBindingType::StorageBuffer, decltype(FParameters::DataBuffer)>("DataBuffer", static_cast<uint32>(offsetof(FParameters, DataBuffer))),
			MakeShaderParameterMemberMetadata<ERHIBindingType::StorageImage, decltype(FParameters::OutputImage)>("OutputImage", static_cast<uint32>(offsetof(FParameters, OutputImage)))
		};

		FShaderReflectionData Reflection;
		Reflection.ResourceBindings.push_back({
			.Name = "DataBuffer",
			.StageFlags = EShaderStageFlags::Fragment,
			.SetIndex = 1,
			.BindingIndex = 2,
			.Type = ERHIBindingType::StorageBuffer,
			.ArraySize = 1
		});
		Reflection.ResourceBindings.push_back({
			.Name = "OutputImage",
			.StageFlags = EShaderStageFlags::Fragment,
			.SetIndex = 1,
			.BindingIndex = 3,
			.Type = ERHIBindingType::StorageImage,
			.ArraySize = 1
		});

		std::vector<FShaderParameterBinding> Bindings;
		FShaderOperationResult ErrorMessage;
		const FShaderParametersMetadata ParametersMetadata = MakeTestParametersMetadata<FParameters>(Metadata);
		ASSERT_TRUE((ErrorMessage = BuildShaderParameterBindings(&ParametersMetadata, Reflection, Bindings))) << std::string(ErrorMessage.error());
		ASSERT_EQ(Bindings.size(), 2u);
		EXPECT_EQ(Bindings[0].Type, ERHIBindingType::StorageBuffer);
		EXPECT_EQ(Bindings[0].SetIndex, 1u);
		EXPECT_EQ(Bindings[0].BindingIndex, 2u);
		EXPECT_EQ(Bindings[1].Type, ERHIBindingType::StorageImage);
		EXPECT_EQ(Bindings[1].SetIndex, 1u);
		EXPECT_EQ(Bindings[1].BindingIndex, 3u);
	}

	TEST_F(FShaderFoundationTests, BuildShaderParameterBindingsAllowsDynamicUniformMetadataForConstantBufferReflection)
	{
		struct FParameters
		{
			FRHIUniformBufferRange SceneUniform;
		};

		const std::array Metadata = {
			MakeShaderParameterMemberMetadata<ERHIBindingType::UniformBufferDynamic, decltype(FParameters::SceneUniform)>("SceneUniform", static_cast<uint32>(offsetof(FParameters, SceneUniform)))
		};

		FShaderReflectionData Reflection;
		Reflection.ResourceBindings.push_back({
			.Name = "SceneUniform",
			.StageFlags = EShaderStageFlags::Vertex,
			.SetIndex = 1,
			.BindingIndex = 2,
			.Type = ERHIBindingType::UniformBuffer,
			.ArraySize = 1
		});

		std::vector<FShaderParameterBinding> Bindings;
		FShaderOperationResult ErrorMessage;
		const FShaderParametersMetadata ParametersMetadata = MakeTestParametersMetadata<FParameters>(Metadata);
		ASSERT_TRUE((ErrorMessage = BuildShaderParameterBindings(&ParametersMetadata, Reflection, Bindings))) << std::string(ErrorMessage.error());
		ASSERT_EQ(Bindings.size(), 1u);
		EXPECT_EQ(Bindings[0].Type, ERHIBindingType::UniformBufferDynamic);
		EXPECT_EQ(Bindings[0].SetIndex, 1u);
		EXPECT_EQ(Bindings[0].BindingIndex, 2u);
		EXPECT_EQ(Bindings[0].Offset, offsetof(FParameters, SceneUniform));
	}

	TEST_F(FShaderFoundationTests, PreparedBufferRangesRetainTheirResourcesAndOffsets)
	{
		struct FParameters
		{
			FRHIUniformBufferRange Uniform;
			std::array<FRHIStorageBufferRange, 2> Storage;
		};
		const std::array Metadata{
			MakeShaderParameterMemberMetadata<ERHIBindingType::UniformBufferDynamic, decltype(FParameters::Uniform)>(
				"Uniform", static_cast<uint32>(offsetof(FParameters, Uniform))),
			MakeShaderParameterMemberMetadata<ERHIBindingType::StorageBuffer, decltype(FParameters::Storage)>(
				"Storage", static_cast<uint32>(offsetof(FParameters, Storage)))};
		const auto ParametersMetadata = MakeTestParametersMetadata<FParameters>(Metadata);
		FShaderReflectionData Reflection;
		Reflection.ResourceBindings = {
			{.Name = "Uniform", .StageFlags = EShaderStageFlags::Vertex, .BindingIndex = 0,
				.Type = ERHIBindingType::UniformBuffer, .ArraySize = 1},
			{.Name = "Storage", .StageFlags = EShaderStageFlags::Vertex, .BindingIndex = 1,
				.Type = ERHIBindingType::StorageBuffer, .ArraySize = 2}};
		std::vector<FShaderParameterBinding> Bindings;
		ASSERT_TRUE(BuildShaderParameterBindings(&ParametersMetadata, Reflection, Bindings));
		ASSERT_EQ(Bindings.size(), 2u);
		FRHICommandList Commands;
		auto Uniform = Commands.CreateUniformBuffer({64},
			ERHIBufferLifetimeUsage::MultiFrame, FByteBuffer(64));
		auto Storage = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("ShaderStorage", 32, 4, EBufferUsageFlags::StructuredBuffer));
		ASSERT_TRUE(Uniform && Storage);
		FParameters Parameters{{Uniform.GetReference(), 16, 16},
			{{{Storage.GetReference(), 0, 16}, {Storage.GetReference(), 16, 16}}}};
		const auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Vertex, FXxHash128{}));
		const auto Batch = PrepareShaderParametersImpl(Shader, ParametersMetadata, Bindings, &Parameters);
		ASSERT_TRUE(Batch);
		Parameters = {};
		ASSERT_EQ(Batch->GetParameters().size(), 3u);
		for (uint32 Index = 0; Index < 3; ++Index)
		{
			const auto& Parameter = Batch->GetParameters()[Index];
			if (Index == 0)
			{
				EXPECT_EQ(Parameter.Resource, Uniform.GetReference());
				EXPECT_EQ(Parameter.Offset, 16u);
				EXPECT_EQ(Parameter.Size, 16u);
			}
			else
			{
				EXPECT_EQ(Parameter.Resource, Storage.GetReference());
				EXPECT_EQ(Parameter.Offset, Index == 2 ? 16u : 0u);
				EXPECT_EQ(Parameter.Size, 16u);
			}
		}
		EXPECT_EQ(Commands.WaitAndGetNumRecordedCommands(), 0u);
		EXPECT_FALSE(PrepareShaderParametersImpl(Shader, ParametersMetadata, Bindings, &Parameters));
	}

	TEST_F(FShaderFoundationTests, PreparedTypedParametersSnapshotDynamicUniformArrays)
	{
		struct FParameters { std::array<FRHIUniformBufferRange, 2> Transforms; };
		const std::array Metadata = {
			MakeShaderParameterMemberMetadata<ERHIBindingType::UniformBufferDynamic, decltype(FParameters::Transforms)>(
				"Transforms", static_cast<uint32>(offsetof(FParameters, Transforms)))};
		const auto ParametersMetadata = MakeTestParametersMetadata<FParameters>(Metadata);
		FShaderReflectionData Reflection;
		Reflection.ResourceBindings.push_back({.Name = "Transforms",
			.StageFlags = EShaderStageFlags::Vertex, .SetIndex = 1, .BindingIndex = 3,
			.Type = ERHIBindingType::UniformBuffer, .ArraySize = 2});
		std::vector<FShaderParameterBinding> Bindings;
		ASSERT_TRUE(BuildShaderParameterBindings(&ParametersMetadata, Reflection, Bindings));
		const auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create(
			"PreparedTransforms", 128, 16, EBufferUsageFlags::UniformBuffer));
		const auto Shader = MakeRefCount<FRHIShader>(FRHIShaderDesc(EShaderFrequency::Vertex, FXxHash128{}));
		FParameters Parameters{{FRHIUniformBufferRange{Buffer.GetReference(), 16, 32},
			FRHIUniformBufferRange{Buffer.GetReference(), 64, 32}}};
		const auto Batch = PrepareShaderParametersImpl(Shader.GetReference(), ParametersMetadata, Bindings, &Parameters);
		ASSERT_TRUE(Batch);
		Parameters.Transforms = {};
		ASSERT_EQ(Batch->GetParameters().size(), 2u);
		for (uint32 Index = 0; Index < 2; ++Index)
		{
			const auto& Resource = Batch->GetParameters()[Index];
			EXPECT_EQ(Resource.SetIndex, 1u);
			EXPECT_EQ(Resource.BindingIndex, 3u);
			EXPECT_EQ(Resource.ArrayElement, Index);
			EXPECT_EQ(Resource.Offset, Index == 0 ? 16u : 64u);
			EXPECT_EQ(Resource.Resource, Buffer.GetReference());
			EXPECT_EQ(Resource.Size, 32u);
		}
		EXPECT_FALSE(PrepareShaderParametersImpl(Shader.GetReference(), ParametersMetadata, Bindings, &Parameters));
	}

	TEST_F(FShaderFoundationTests, ShaderMapInitializeUsesDynamicUniformMetadataInPipelineLayout)
	{
		struct FNested { FRHIUniformBufferRange SceneUniform; };
		struct FParameters { FNested Pass; };

		const std::array Metadata = {
			MakeShaderParameterMemberMetadata<ERHIBindingType::UniformBufferDynamic, decltype(FNested::SceneUniform)>("SceneUniform", static_cast<uint32>(offsetof(FNested, SceneUniform)))
		};
		const auto Nested = MakeTestParametersMetadata<FNested>(Metadata);
		const std::array RootMembers{FShaderParameterMemberMetadata{.Name = "Pass", .Offset = offsetof(FParameters, Pass),
			.Size = sizeof(FNested), .Kind = EShaderParameterMemberKind::Struct, .StructMetadata = &Nested}};
		const auto ParametersMetadata = MakeTestParametersMetadata<FParameters>(RootMembers);
		FShaderType VertexShaderType(
			"UnitDynamicUniformVertexShader",
			"/Unit/TestShader",
			EShaderFrequency::Vertex,
			"vertexMain",
			{},
			nullptr,
			nullptr,
			nullptr,
			&ParametersMetadata
		);
		std::array<const FShaderType*, 1> ShaderTypes = {&VertexShaderType};

		FShaderReflectionData Reflection;
		Reflection.ResourceBindings.push_back({
			.Name = "Pass_SceneUniform",
			.StageFlags = EShaderStageFlags::Vertex,
			.SetIndex = 0,
			.BindingIndex = 0,
			.Type = ERHIBindingType::UniformBuffer,
			.ArraySize = 1
		});

		FShaderCompilerOutput Output;
		Output.Status = EShaderBuildStatus::Ok;
		Output.CompiledShaders = {
			MakeCompiledShader(EShaderFrequency::Vertex, "vertexMain", "UnitDynamicUniformVertexShader", 14, Reflection)
		};

		FShaderMapBase ShaderMap;
		FShaderOperationResult ErrorMessage;
		ASSERT_TRUE((ErrorMessage = ShaderMap.Initialize(ShaderTypes, Output))) << std::string(ErrorMessage.error());
		ASSERT_EQ(ShaderMap.GetMergedPipelineLayout().BindingLayouts.size(), 1u);
		ASSERT_EQ(ShaderMap.GetMergedPipelineLayout().BindingLayouts[0].BindingLayouts.size(), 1u);
		EXPECT_EQ(ShaderMap.GetMergedPipelineLayout().BindingLayouts[0].BindingLayouts[0].Type, ERHIBindingType::UniformBufferDynamic);
	}

	TEST_F(FShaderFoundationTests, BuildShaderParameterBindingsRejectsMissingReflectionBinding)
	{
		struct FParameters
		{
			FRHITexture* MissingTexture = nullptr;
		};

		const std::array Metadata = {
			MakeShaderParameterMemberMetadata<ERHIBindingType::Texture, decltype(FParameters::MissingTexture)>("MissingTexture", 0)
		};

		FShaderReflectionData Reflection;
		std::vector<FShaderParameterBinding> Bindings;
		FShaderOperationResult ErrorMessage;
		const FShaderParametersMetadata ParametersMetadata = MakeTestParametersMetadata<FParameters>(Metadata);
		EXPECT_FALSE((ErrorMessage = BuildShaderParameterBindings(&ParametersMetadata, Reflection, Bindings)));
		EXPECT_TRUE(Bindings.empty());
	}

	TEST_F(FShaderFoundationTests, BuildShaderParameterBindingsAllowsMissingOptionalReflectionBinding)
	{
		struct FParameters
		{
			FRHIUniformBufferRange Material;
			FRHITexture* OptimizedTexture = nullptr;
		};

		const std::array Metadata = {
			MakeShaderParameterMemberMetadata<ERHIBindingType::UniformBufferDynamic,
				decltype(FParameters::Material)>("Material",
				static_cast<uint32>(offsetof(FParameters, Material))),
			MakeShaderParameterMemberMetadata<ERHIBindingType::Texture,
				decltype(FParameters::OptimizedTexture), true>("OptimizedTexture",
				static_cast<uint32>(offsetof(FParameters, OptimizedTexture)))
		};
		FShaderReflectionData Reflection;
		Reflection.ResourceBindings.push_back({
			.Name = "Material",
			.StageFlags = EShaderStageFlags::Fragment,
			.SetIndex = 0,
			.BindingIndex = 2,
			.Type = ERHIBindingType::UniformBuffer,
			.ArraySize = 1
		});

		std::vector<FShaderParameterBinding> Bindings;
		FShaderOperationResult ErrorMessage;
		const FShaderParametersMetadata ParametersMetadata =
			MakeTestParametersMetadata<FParameters>(Metadata);
		ASSERT_TRUE((ErrorMessage = BuildShaderParameterBindings(&ParametersMetadata, Reflection, Bindings))) << std::string(ErrorMessage.error());
		ASSERT_EQ(Bindings.size(), 1u);
		EXPECT_EQ(Bindings.front().Name, "Material");
		EXPECT_EQ(Bindings.front().BindingIndex, 2u);
	}

	TEST_F(FShaderFoundationTests, BuildShaderParameterBindingsRejectsTypeMismatch)
	{
		struct FParameters
		{
			FRHITexture* FontTexture = nullptr;
		};

		const std::array Metadata = {
			MakeShaderParameterMemberMetadata<ERHIBindingType::Texture, decltype(FParameters::FontTexture)>("FontTexture", 0)
		};

		FShaderReflectionData Reflection;
		Reflection.ResourceBindings.push_back({
			.Name = "FontTexture",
			.StageFlags = EShaderStageFlags::Fragment,
			.SetIndex = 0,
			.BindingIndex = 0,
			.Type = ERHIBindingType::Sampler,
			.ArraySize = 1
		});

		std::vector<FShaderParameterBinding> Bindings;
		FShaderOperationResult ErrorMessage;
		const FShaderParametersMetadata ParametersMetadata = MakeTestParametersMetadata<FParameters>(Metadata);
		EXPECT_FALSE((ErrorMessage = BuildShaderParameterBindings(&ParametersMetadata, Reflection, Bindings)));
		EXPECT_TRUE(Bindings.empty());
	}

	TEST_F(FShaderFoundationTests, ShaderMapInitializeCachesParameterBindingsOnShaderInstance)
	{
		struct FParameters
		{
			FRHITexture* FontTexture = nullptr;
		};

		const std::array Metadata = {
			MakeShaderParameterMemberMetadata<ERHIBindingType::Texture, decltype(FParameters::FontTexture)>("FontTexture", static_cast<uint32>(offsetof(FParameters, FontTexture)))
		};
		const FShaderParametersMetadata ParametersMetadata = MakeTestParametersMetadata<FParameters>(Metadata);
		FShaderType FragmentShaderType(
			"UnitFragmentShader",
			"/Unit/TestShader",
			EShaderFrequency::Fragment,
			"fragmentMain",
			{},
			nullptr,
			nullptr,
			nullptr,
			&ParametersMetadata
		);
		std::array<const FShaderType*, 1> ShaderTypes = {&FragmentShaderType};

		FShaderReflectionData Reflection;
		Reflection.ResourceBindings.push_back({
			.Name = "FontTexture",
			.StageFlags = EShaderStageFlags::Fragment,
			.SetIndex = 0,
			.BindingIndex = 3,
			.Type = ERHIBindingType::Texture,
			.ArraySize = 1
		});

		FShaderCompilerOutput Output;
		Output.Status = EShaderBuildStatus::Ok;
		Output.CompiledShaders = {
			MakeCompiledShader(EShaderFrequency::Fragment, "fragmentMain", "UnitFragmentShader", 13, Reflection)
		};

		FShaderMapBase ShaderMap;
		FShaderOperationResult ErrorMessage;
		ASSERT_TRUE((ErrorMessage = ShaderMap.Initialize(ShaderTypes, Output))) << std::string(ErrorMessage.error());
		const FShader* Shader = ShaderMap.GetShader(&FragmentShaderType);
		ASSERT_NE(Shader, nullptr);

		const auto FirstBindings = Shader->GetParameterBindings();
		const auto SecondBindings = Shader->GetParameterBindings();
		ASSERT_EQ(FirstBindings.size(), 1u);
		EXPECT_EQ(FirstBindings.data(), SecondBindings.data());
		EXPECT_EQ(FirstBindings[0].BindingIndex, 3u);
		EXPECT_EQ(FirstBindings[0].Offset, offsetof(FParameters, FontTexture));
	}

	TEST_F(FShaderFoundationTests, ShaderDeclarationMacrosCreateStaticTypesAndParameterMetadata)
	{
		FShaderType& VertexShaderType = FStaticVertexShader::StaticType();
		FShaderType& FragmentShaderType = FStaticFragmentShader::StaticType();

		EXPECT_EQ(&FStaticVertexShader::StaticType(), &VertexShaderType);
		EXPECT_EQ(VertexShaderType.GetName(), "FStaticVertexShader");
		EXPECT_EQ(VertexShaderType.GetVirtualShaderPath(), "/Unit/StaticShader");
		EXPECT_EQ(VertexShaderType.GetEntryPoint(), "vertexMain");

		const auto ParameterMetadata = FragmentShaderType.GetParameterMetadata();
		ASSERT_EQ(ParameterMetadata.size(), 1u);
		EXPECT_STREQ(ParameterMetadata[0].Name, "FontTexture");
		EXPECT_EQ(ParameterMetadata[0].Kind, EShaderParameterMemberKind::Resource);
		EXPECT_EQ(ParameterMetadata[0].Size, sizeof(decltype(FStaticFragmentShader::FParameters::FontTexture)));
		EXPECT_EQ(FragmentShaderType.GetParametersMetadata()->StructSize, sizeof(FStaticFragmentShader::FParameters));

		FShaderReflectionData Reflection;
		Reflection.ResourceBindings.push_back({
			.Name = "FontTexture",
			.StageFlags = EShaderStageFlags::Fragment,
			.SetIndex = 0,
			.BindingIndex = 2,
			.Type = ERHIBindingType::Texture,
			.ArraySize = 1
		});

		FShaderCompilerOutput Output;
		Output.Status = EShaderBuildStatus::Ok;
		Output.CompiledShaders = {
			MakeCompiledShader(EShaderFrequency::Vertex, "vertexMain", "StaticVertexShader", 3),
			MakeCompiledShader(EShaderFrequency::Fragment, "fragmentMain", "StaticFragmentShader", 7, Reflection)
		};

		std::array<const FShaderType*, 2> ShaderTypes = {&VertexShaderType, &FragmentShaderType};
		FShaderMapBase ShaderMap;
		FShaderOperationResult ErrorMessage;
		ASSERT_TRUE((ErrorMessage = ShaderMap.Initialize(ShaderTypes, Output))) << std::string(ErrorMessage.error());

		const auto* FragmentShader = static_cast<const FStaticFragmentShader*>(ShaderMap.GetShader(&FragmentShaderType));
		ASSERT_NE(FragmentShader, nullptr);
		const auto Bindings = FragmentShader->GetParameterBindings();
		ASSERT_EQ(Bindings.size(), 1u);
		EXPECT_EQ(Bindings[0].BindingIndex, 2u);
		EXPECT_EQ(Bindings[0].Offset, offsetof(FStaticFragmentShader::FParameters, FontTexture));
	}

	TEST_F(FShaderFoundationTests, GlobalShaderDeclarationRegistersExactlyOneTypedImplementation)
	{
		FGlobalShaderType& VertexType = FGlobalFixtureVertexShader::StaticType();
		EXPECT_EQ(&VertexType, &FGlobalFixtureVertexShader::StaticType());
		EXPECT_EQ(VertexType.GetName(), "FGlobalFixtureVertexShader");
		EXPECT_EQ(VertexType.GetVirtualShaderPath(), "/Engine/Gizmo");
		EXPECT_EQ(VertexType.GetFrequency(), EShaderFrequency::Vertex);
		EXPECT_NE(std::ranges::find(
			FGlobalShaderType::GetTypeList(), &VertexType),
			FGlobalShaderType::GetTypeList().end());
	}

	class FCompletionShaderStub final : public IShaderBuildModule
	{
	public:
		struct FCompletedRequest final : IShaderBuildRequest
		{
			uint32* WaitCalls = nullptr;
			uint32* CancelCalls = nullptr;
			std::vector<EShaderBuildPriority>* Priorities = nullptr;
			std::function<void(EShaderBuildPriority)>* OnPriority = nullptr;
			auto RequestCancel() -> bool override { if (CancelCalls) ++*CancelCalls; return false; }
			auto SetPriority(EShaderBuildPriority Priority) -> void override { if (OnPriority && *OnPriority) (*OnPriority)(Priority); if (Priorities) Priorities->push_back(Priority); }
			auto Wait() -> EShaderBuildWaitResult override { if (WaitCalls) ++*WaitCalls; return EShaderBuildWaitResult::Completed; }
			auto IsComplete() const -> bool override { return true; }

		};
		uint32 Compiles = 0;
		uint32 Waits = 0;
		uint32 Cancels = 0;
		std::vector<EShaderBuildPriority> Priorities;
		std::function<void(EShaderBuildPriority)> OnPriority;
		bool LastInlineExecution = false;
		bool Defer = false;
		bool DeferMounted = false;
		std::vector<std::string> MountedEntryPoints;
		std::vector<std::function<void()>> Pending;
		FShaderCompilerOutput Completion{.Status = EShaderBuildStatus::Canceled};
		auto GetBuildVersion() const -> uint64 override { return 1; }
		auto GetCompileAdapterVersion() const -> FShaderCompileAdapterVersion override { return {}; }
		auto CompileMounted(std::string_view, const FShaderCompileOptions& Input, FShaderBuildRequestOptions Options, FShaderBuildCompletion Callback)
			-> FShaderBuildHandle override
		{
			auto Job = std::make_shared<FCompletedRequest>();
			Job->WaitCalls = &Waits;
			Job->CancelCalls = &Cancels;
			Job->Priorities = &Priorities; Job->OnPriority = &OnPriority;
			MountedEntryPoints.assign(Input.EntryPoints.begin(), Input.EntryPoints.end());
			LastInlineExecution = Options.bInlineExecution;
			++Compiles;
			auto Deliver = [Callback = std::move(Callback), Output = Completion]() mutable { Callback(std::move(Output)); };
			if (DeferMounted) Pending.push_back(std::move(Deliver)); else Deliver();
			return FShaderBuildHandle(std::move(Job));
		}
		auto CompileGenerated(FGeneratedShaderCompileRequest Request, FShaderBuildRequestOptions, FShaderBuildCompletion Callback)
			-> FShaderBuildHandle override
		{
			auto Job = std::make_shared<FCompletedRequest>();
			++Compiles; auto Output = Completion;
			for (auto& Shader : Output.CompiledShaders) Shader.DebugName = Request.VirtualPath;
			auto Deliver = [Callback = std::move(Callback), Output = std::move(Output)]() mutable { Callback(std::move(Output)); };
			if (Defer) Pending.push_back(std::move(Deliver)); else Deliver();
			return FShaderBuildHandle(std::move(Job));
		}
		auto GetCompilerEnvironmentIdentity() -> std::string override { return {}; }
		auto GetCookInputIdentity(std::string&, const std::function<bool()>&) -> FShaderCompletion override
		{ return FShaderCompletion::Failure("Unsupported fixture operation."); }
		auto BuildSourceDependencyManifest(std::string_view, const FShaderCompileOptions&,
			std::vector<FShaderSourceDependencyFingerprint>&) -> FShaderOperationResult override
		{ return std::unexpected(std::string("ShaderBuild module is unavailable.")); }
		auto BuildSourceTree(std::string_view, const FShaderCompileOptions&)
			-> std::expected<std::shared_ptr<const FShaderSourceTree>, std::string> override
		{ return std::unexpected(std::string("ShaderBuild module is unavailable.")); }
		auto GetStats() const -> FShaderBuildStats override { return {}; }
		auto BuildCookedLibrary(EShaderTargetPlatform, EShaderTargetProfile, FByteBuffer&,
			std::shared_ptr<const FShaderSourceArtifacts>, const std::function<bool()>&, const Durin::FMaterialShaderCodeTable&) -> FShaderCompletion override
		{ return FShaderCompletion::Failure("Unsupported fixture operation."); }
	};

	auto InitializeGlobalShaderFixture() -> bool
	{
		if (!GIsGameThreadIdInitialized)
		{
			GGameThreadId = FPlatformLTS::GetCurrentThreadId();
			GIsGameThreadIdInitialized = true;
		}
		auto& Manager = FModuleManager::Get();
		if (Manager.IsModuleLoaded("ShaderBuild")) return true;
		const auto Cache = std::filesystem::temp_directory_path() / "DurinGlobalShaderFoundationCache";
		std::filesystem::create_directories(Cache);
		FShaderPaths::RegisterMountPoint("/Engine/", DURIN_ENGINE_SHADER_SOURCE_DIR, Cache.generic_string());
		return Manager.LoadModule("ShaderBuild") != nullptr;
	}
	struct FScopedShaderCompletionStub
	{
		FModuleManager::FModuleInfoPtr Info = FModuleManager::Get().FindModule("ShaderBuild");
		EModuleState State = Info->State.load();
		std::unique_ptr<IModuleInterface> Original = std::move(Info->Module);
		FCompletionShaderStub* Stub = nullptr;
		FScopedShaderCompletionStub()
		{
			auto Module = std::make_unique<FCompletionShaderStub>(); Stub = Module.get();
			Info->Module = std::move(Module); Info->State = EModuleState::Active;
			Stub->Completion = {.Status = EShaderBuildStatus::Ok};
			Stub->Completion.CompiledShaders.emplace_back();
		}
		~FScopedShaderCompletionStub()
		{
			for (size_t Index = 0; Index < Stub->Pending.size(); ++Index)
				if (auto Callback = std::move(Stub->Pending[Index])) Callback();
			FShaderCompilingManager::Get().FinishAllCompilation();
			Info->Module = std::move(Original); Info->State = State;
		}
	};

	TEST_F(FShaderFoundationTests, FixedMaterialStagePublishesOnceAcrossConsumersAndRejectsRetiredWork)
	{
		ASSERT_TRUE(InitializeGlobalShaderFixture());
		FScopedShaderCompletionStub Backend;
		struct FDependentScene final : FSceneInterface
		{
			uint32 Updates = 0;
			void UpdateStaticDrawListsForMaterials(std::span<FMaterialRenderProxy* const> Proxies) override
			{
				EXPECT_TRUE(IsInRenderingThread());
				EXPECT_EQ(Proxies.size(), 1u);
				++Updates;
			}
			void AddPrimitive(DPrimitiveComponent*) override {}
			void RemovePrimitive(DPrimitiveComponent*) override {}
			void AddLight(DLightComponent*) override {}
			void RemoveLight(DLightComponent*) override {}
			void AddSkyLight(DSkyLightComponent*) override {}
			void RemoveSkyLight(DSkyLightComponent*) override {}
			void AddVolumetricCloud(DVolumetricCloudComponent*) override {}
			void RemoveVolumetricCloud(DVolumetricCloudComponent*) override {}
			void UpdateSkyLighting() override {}
			void Release() override {}
			void UpdatePrimitiveTransform(FPrimitiveComponentId, const FMatrix&) override {}
			void UpdatePrimitiveVisibility(FPrimitiveComponentId, bool) override {}
			void UpdatePrimitiveMaterialBinding(FPrimitiveComponentId, const FMaterialRenderProxyBindingUpdate&) override {}
			void UpdateMaterialParameterCollection(std::shared_ptr<const FMaterialParameterCollectionSnapshot>) override {}
			void UpdatePrimitiveCustomData(FPrimitiveComponentId, FPrimitiveCustomData) override {}
			void UpdateInstancedStaticMeshInstances(FPrimitiveComponentId, FStaticMeshRenderInstances) override {}
			void RemoveMaterialParameterCollection(FGuid) override {}
			void UpdateSplineMeshDynamicData(FPrimitiveComponentId, FSplineMeshRenderDynamicData) override {}
		} Scene;
		Testing::FScopedTestTaskScheduler Scheduler;
		InitRenderingThread();
		const auto Proxy = MakeRefCount<FMaterialRenderProxy>();
		EnqueueRenderCommand("SubscribeFixedMaterial", [&](FRHICommandListImmediate&) { Proxy->AddSceneReference(Scene); });
		FlushRenderingCommands();
		struct FCleanup
		{
			FMaterialRenderProxy& Proxy;
			FSceneInterface& Scene;
			~FCleanup()
			{
				EnqueueRenderCommand("ReleaseFixedMaterial", [this](FRHICommandListImmediate&) {
					Proxy.RemoveSceneReference(Scene);
					FMaterialShaderMap::ReleaseFixedShaders();
				});
				ShutdownRenderingThread();
			}
		} Cleanup{*Proxy, Scene};
		static const FVertexFactoryType Factory("FixedPublicationFixture");
		FMaterialShaderQuery Query{.VertexFactoryType = &Factory};
		Query.Types.AddShaderType<FMaterialFixtureVertexShader>();
		Backend.Stub->DeferMounted = true;
		Backend.Stub->Completion.CompiledShaders.front() = MakeCompiledShader(EShaderFrequency::Vertex, "vertexMain", "FixedVertex", 51);
		FMaterialShaders First, Second;
		auto Select = [&](FMaterialShaders& Out) { return FMaterialShaderMap::TryGetShaders({}, Query, Out, Proxy.GetReference()); };
		EXPECT_EQ(Select(First).Status, ERenderResourceAvailability::Pending);
		EXPECT_EQ(Select(Second).Status, ERenderResourceAvailability::Pending);
		EXPECT_FALSE(First);
		ASSERT_EQ(Backend.Stub->Pending.size(), 1u);
		auto Complete = [&](size_t Index) { auto Deliver = std::move(Backend.Stub->Pending.at(Index)); Deliver(); };
		FlushRenderingCommands();
		EXPECT_EQ(Scene.Updates, 0u);
		Complete(0);
		FlushRenderingCommands();
		EXPECT_EQ(Scene.Updates, 1u);
		ASSERT_TRUE(Select(First));
		ASSERT_TRUE(Select(Second));
		const auto* Vertex = First.GetShader(EShaderFrequency::Vertex);
		ASSERT_NE(Vertex, nullptr);
		EXPECT_EQ(Vertex, Second.GetShader(EShaderFrequency::Vertex));
		EXPECT_EQ(Backend.Stub->Compiles, 1u);

		InvalidateShaderMapPreparations();
		EXPECT_EQ(Select(Second).Status, ERenderResourceAvailability::Pending);
		InvalidateShaderMapPreparations();
		EXPECT_EQ(Select(Second).Status, ERenderResourceAvailability::Pending);
		ASSERT_EQ(Backend.Stub->Pending.size(), 3u);
		Complete(1);
		EXPECT_EQ(Select(Second).Status, ERenderResourceAvailability::Pending);
		Complete(2);
		FlushRenderingCommands();
		EXPECT_EQ(Scene.Updates, 2u);
		ASSERT_TRUE(Select(Second));
		EXPECT_NE(Vertex, Second.GetShader(EShaderFrequency::Vertex));
		EXPECT_EQ(Vertex, First.GetShader(EShaderFrequency::Vertex));
		EXPECT_EQ(Backend.Stub->Waits, 0u);

		Backend.Stub->DeferMounted = false;
		InvalidateShaderMapPreparations();
		Backend.Stub->Completion = FShaderCompilerOutput::Failure("fixed stage failure");
		const auto Failure = Select(Second);
		EXPECT_EQ(Failure.Status, ERenderResourceAvailability::Failed);
		EXPECT_NE(Failure.Error.find("fixed stage failure"), std::string::npos);
		EXPECT_FALSE(Second);
		EXPECT_EQ(Select(Second).Error, Failure.Error);
		EXPECT_EQ(Backend.Stub->Compiles, 4u);
		InvalidateShaderMapPreparations();
		Backend.Stub->Completion = {.Status = EShaderBuildStatus::Canceled};
		EXPECT_EQ(Select(Second).Status, ERenderResourceAvailability::Canceled);
		FlushRenderingCommands();
		EXPECT_EQ(Scene.Updates, 2u);
	}

	TEST_F(FShaderFoundationTests, CallbackWaitsAreScopedToTheirOwnRequest)
	{
		ASSERT_TRUE(InitializeGlobalShaderFixture()); FScopedShaderCompletionStub Backend;
		auto& Manager = FShaderCompilingManager::Get();
		auto First = Manager.PrepareJobs("/Engine/Gizmo", FShaderCompileOptions(VulkanShaderTarget), {.bInlineExecution = true}, [](auto) {});
		Manager.SubmitJobs(First); EXPECT_TRUE(First.IsComplete());
		FShaderBuildHandle Second; uint32 Calls = 0;
		Second = Manager.PrepareJobs("/Engine/Gizmo", FShaderCompileOptions(VulkanShaderTarget), {.bInlineExecution = true}, [&](auto) {
			EXPECT_EQ(First.Wait(), EShaderBuildWaitResult::Completed);
			EXPECT_EQ(Second.Wait(), EShaderBuildWaitResult::WouldBlock); ++Calls;
		});
		Manager.SubmitJobs(Second); EXPECT_EQ(Second.Wait(), EShaderBuildWaitResult::Completed); EXPECT_EQ(Calls, 1u);
	}

	TEST_F(FShaderFoundationTests, PublishedJobPriorityConvergesAfterReentrantUpdate)
	{
		ASSERT_TRUE(InitializeGlobalShaderFixture()); FScopedShaderCompletionStub Backend;
		Backend.Stub->DeferMounted = true;
		auto& Manager = FShaderCompilingManager::Get(); uint32 Calls = 0;
		auto Group = Manager.PrepareJobs("/Engine/Gizmo", FShaderCompileOptions(VulkanShaderTarget), {.Priority = EShaderBuildPriority::Low}, [&](auto) { ++Calls; });
		bool Raised = false;
		Backend.Stub->OnPriority = [&](auto) { if (!std::exchange(Raised, true)) Group.SetPriority(EShaderBuildPriority::High); };
		Manager.SubmitJobs(Group);
		ASSERT_TRUE(Raised); ASSERT_FALSE(Backend.Stub->Priorities.empty());
		EXPECT_EQ(Backend.Stub->Priorities.back(), EShaderBuildPriority::High);
		Backend.Stub->OnPriority = {};
		for (auto& Pending : Backend.Stub->Pending) if (auto Callback = std::move(Pending)) Callback();
		EXPECT_EQ(Group.Wait(), EShaderBuildWaitResult::Completed); EXPECT_EQ(Calls, 1u);
	}

	TEST_F(FShaderFoundationTests, ExplicitSyncIsHostOnlyAndRenderWaitsNeverBlock)
	{
		ASSERT_TRUE(InitializeGlobalShaderFixture());
		ClearShaderMapPreparations();
		FScopedShaderCompletionStub Backend;
		Backend.Stub->Completion = FShaderCompilerOutput::Failure("explicit sync diagnostic");
		const FShaderType* Types[] = {&FGlobalFixtureVertexShader::StaticType()};
		FShaderMapBase Map;
		const auto Sync = InitializeShaderMapFromTypesSync(Map, Types, FShaderCompileOptions(VulkanShaderTarget));
		EXPECT_EQ(Sync.Error, "explicit sync diagnostic");
		EXPECT_TRUE(Backend.Stub->LastInlineExecution);
		EXPECT_EQ(Backend.Stub->Compiles, 1u);
		{
			FPreparedShaderMapScope Capture;
			EXPECT_EQ(InitializeShaderMapFromTypesSync(Map, Types, FShaderCompileOptions(VulkanShaderTarget)).Status, EShaderBuildStatus::Error);
			EXPECT_EQ(Backend.Stub->Compiles, 1u);
		}
		Backend.Stub->DeferMounted = true;
		// A host-side ordinary demand must remain nonblocking too.
		EXPECT_EQ(InitializeShaderMapFromTypes(Map, Types, FShaderCompileOptions(VulkanShaderTarget)).Status, ERenderResourceAvailability::Pending);
		EXPECT_FALSE(Backend.Stub->LastInlineExecution);
		EXPECT_EQ(Backend.Stub->Waits, 1u);
		auto& Manager = FShaderCompilingManager::Get();
		auto Unsubmitted = Manager.PrepareJobs("/Engine/Gizmo", FShaderCompileOptions(VulkanShaderTarget), {}, [](auto) {});
		class FRenderInvocation final : public FRunnable
		{
		public:
			std::function<void()> Function;
			auto Run() -> uint32 override { Function(); return 0; }
		} Invocation;
		Invocation.Function = [&] {
			EXPECT_EQ(Manager.CompileMountedSync("/Engine/Gizmo", FShaderCompileOptions(VulkanShaderTarget)).Status, EShaderBuildStatus::Error);
			EXPECT_EQ(Manager.CompileGeneratedSync({}).Status, EShaderBuildStatus::Error);
			EXPECT_EQ(InitializeShaderMapFromTypesSync(Map, Types, FShaderCompileOptions(VulkanShaderTarget)).Status, EShaderBuildStatus::Error);
			EXPECT_EQ(Unsubmitted.Wait(), EShaderBuildWaitResult::WouldBlock);
			EXPECT_EQ(Manager.FinishCompilation(Unsubmitted), EShaderBuildWaitResult::WouldBlock);
			uint32 Delivered = 0;
			auto Inline = Manager.PrepareJobs("/Engine/Gizmo", FShaderCompileOptions(VulkanShaderTarget), {.bInlineExecution = true}, [&](auto Output) {
				EXPECT_EQ(Output.Status, EShaderBuildStatus::Error);
				EXPECT_NE(FormatShaderCompilerErrors(Output.Errors).find("rendering thread"), std::string::npos);
				++Delivered;
			});
			Manager.SubmitJobs(Inline);
			EXPECT_EQ(Delivered, 1u);
			EXPECT_EQ(Backend.Stub->Compiles, 2u);
		};
		std::unique_ptr<FRunnableThread> Thread(FRunnableThread::Create(&Invocation, "ShaderSyncContract", 0,
			EThreadPriority::Normal, EThreadRole::RenderingThread));
		ASSERT_NE(Thread, nullptr);
		Thread->WaitForCompletion();
		Unsubmitted.RequestCancel();
		for (auto& Pending : Backend.Stub->Pending) if (auto Callback = std::move(Pending)) Callback();
		ClearShaderMapPreparations();
	}

	TEST_F(FShaderFoundationTests, PendingResourceSlotPollsSharedShaderWorkAndRetriesAfterInvalidation)
	{
		ASSERT_TRUE(InitializeGlobalShaderFixture());
		ClearShaderMapPreparations();
		FScopedShaderCompletionStub Backend;
		struct FPreparationCleanup
		{
			FCompletionShaderStub& Stub;
			~FPreparationCleanup()
			{
				for (auto& Pending : Stub.Pending) if (auto Callback = std::move(Pending)) Callback();
				ClearShaderMapPreparations();
			}
		} Cleanup{*Backend.Stub};
		Backend.Stub->DeferMounted = true;
		Backend.Stub->Completion = {.Status = EShaderBuildStatus::Canceled};
		const FShaderType* Types[] = {&FGlobalFixtureVertexShader::StaticType()};
		TRenderResourceCreationSlot<int> Slot;
		using FResult = TRenderResourceCreateResult<int>;
		uint32 Attempts = 0;
		auto Factory = [&] {
			++Attempts;
			FShaderMapBase Map;
			const auto Completion = InitializeShaderMapFromTypes(Map, Types, FShaderCompileOptions(VulkanShaderTarget));
			if (Completion.Status == ERenderResourceAvailability::Pending) return FResult::Pending();
			EXPECT_EQ(Completion.Status, ERenderResourceAvailability::Canceled);
			return FResult::Canceled();
		};
		auto Report = [](const auto&) { ADD_FAILURE() << "Cancellation must remain observable without failure diagnostics"; };
		for (uint32 Index = 0; Index < 15; ++Index) EXPECT_EQ(Slot.Resolve({}, Factory, Report), nullptr);
		EXPECT_EQ(Attempts, 1u);
		EXPECT_EQ(Backend.Stub->Compiles, 1u);
		// A preparation epoch can change without the slot's render generation changing.
		InvalidateShaderMapPreparations();
		EXPECT_EQ(Slot.Resolve({}, Factory, Report), nullptr);
		EXPECT_EQ(Attempts, 2u);
		EXPECT_EQ(Backend.Stub->Compiles, 2u);
		for (auto& Pending : Backend.Stub->Pending) if (auto Callback = std::move(Pending)) Callback();
		EXPECT_EQ(Slot.Resolve({}, Factory, Report), nullptr);
		EXPECT_EQ(Attempts, 3u);
		EXPECT_EQ(Slot.GetAvailability(), ERenderResourceAvailability::Canceled);
		EXPECT_EQ(Backend.Stub->Waits, 0u);
	}

	TEST_F(FShaderFoundationTests, FixedShaderPreparationReportsCanceledBuild)
	{
		ASSERT_TRUE(InitializeGlobalShaderFixture());
		ClearShaderMapPreparations();
		FScopedShaderCompletionStub Backend;
		Backend.Stub->Completion = {.Status = EShaderBuildStatus::Canceled};
		FShaderProgramRegistration Registration("CanceledPreparation", "Shader", EShaderRequestEligibility::EditorOnly,
			{&FGlobalFixtureVertexShader::StaticType()});
		ASSERT_TRUE(Registration.IsValid());
		auto Preparation = FShaderMapPreparation::Request("CanceledPreparation", {"Shader"});
		EXPECT_EQ(Preparation.Poll().Status, ERenderResourceAvailability::Canceled);
	}

	TEST_F(FShaderFoundationTests, CompletedPreparationOutputLivesOnlyWhileAnExplicitOwnerNeedsIt)
	{
		ASSERT_TRUE(InitializeGlobalShaderFixture());
		ClearShaderMapPreparations();
		FScopedShaderCompletionStub Backend;
		struct FPreparationCleanup { ~FPreparationCleanup() { ClearShaderMapPreparations(); } } Cleanup;
		auto Bytes = std::make_shared<const FByteBuffer>(4096);
		std::weak_ptr<const FByteBuffer> Lifetime = Bytes;
		Backend.Stub->Completion.CompiledShaders.front().Code = FSharedByteBuffer::Share(Bytes);
		FShaderProgramRegistration Registration("PreparationLifetime", "Shader", EShaderRequestEligibility::EditorOnly,
			{&FGlobalFixtureVertexShader::StaticType()});
		ASSERT_TRUE(Registration.IsValid());
		auto First = FShaderMapPreparation::Request("PreparationLifetime", {"Shader"});
		auto Second = FShaderMapPreparation::Request("PreparationLifetime", {"Shader"});
		ASSERT_TRUE(First.Poll().Status == ERenderResourceAvailability::Ready);
		ASSERT_TRUE(Second.Poll().Status == ERenderResourceAvailability::Ready);
		EXPECT_EQ(Backend.Stub->Compiles, 1u);
		Backend.Stub->Completion.CompiledShaders.clear();
		Bytes.reset();
		First = {};
		EXPECT_FALSE(Lifetime.expired());
		Second = {};
		EXPECT_TRUE(Lifetime.expired());
		const FShaderType* Types[] = {&FGlobalFixtureVertexShader::StaticType()};
		FPreparedShaderMapScope Capture;
		FShaderMapBase Map;
		EXPECT_EQ(InitializeShaderMapFromTypes(Map, Types, FShaderCompileOptions(VulkanShaderTarget)).Status, ERenderResourceAvailability::Pending);
		EXPECT_EQ(Backend.Stub->Compiles, 1u);
	}

	TEST_F(FShaderFoundationTests, DroppingOnePreparationOwnerKeepsSharedWorkAndDroppingTheLastCancelsIt)
	{
		ASSERT_TRUE(InitializeGlobalShaderFixture());
		ClearShaderMapPreparations();
		FScopedShaderCompletionStub Backend;
		Backend.Stub->DeferMounted = true;
		FShaderProgramRegistration Registration("PreparationAbandonment", "Shader", EShaderRequestEligibility::EditorOnly,
			{&FGlobalFixtureVertexShader::StaticType()});
		ASSERT_TRUE(Registration.IsValid());
		auto First = FShaderMapPreparation::Request("PreparationAbandonment", {"Shader"});
		auto Second = FShaderMapPreparation::Request("PreparationAbandonment", {"Shader"});
		EXPECT_EQ(Backend.Stub->Compiles, 1u);
		const auto Cancels = Backend.Stub->Cancels;
		First = {};
		EXPECT_EQ(Backend.Stub->Cancels, Cancels);
		Second = {};
		EXPECT_GT(Backend.Stub->Cancels, Cancels);
		EXPECT_EQ(Backend.Stub->Waits, 0u);
	}

	TEST_F(FShaderFoundationTests, CaptureLookupDoesNotCreateOrReprioritizeSharedPreparations)
	{
		ASSERT_TRUE(InitializeGlobalShaderFixture());
		ClearShaderMapPreparations();
		FScopedShaderCompletionStub Backend;
		struct FPreparationCleanup
		{
			FCompletionShaderStub& Stub;
			~FPreparationCleanup()
			{
				for (auto& Pending : Stub.Pending) if (auto Callback = std::move(Pending)) Callback();
				ClearShaderMapPreparations();
			}
		} Cleanup{*Backend.Stub};
		Backend.Stub->DeferMounted = true;
		Backend.Stub->Completion = {.Status = EShaderBuildStatus::Canceled};
		FShaderProgramRegistration Registration("ReadOnlyPreparation", "Shader", EShaderRequestEligibility::EditorOnly,
			{&FGlobalFixtureVertexShader::StaticType()});
		ASSERT_TRUE(Registration.IsValid());
		auto Preparation = FShaderMapPreparation::Request("ReadOnlyPreparation", {"Shader"}, EShaderBuildPriority::Low);
		const auto PrioritiesBefore = Backend.Stub->Priorities;
		const FShaderType* Types[] = {&FGlobalFixtureVertexShader::StaticType()};
		{
			FPreparedShaderMapScope Capture;
			FShaderMapBase Map;
			const auto Result = InitializeShaderMapFromTypes(Map, Types, FShaderCompileOptions(VulkanShaderTarget));
			EXPECT_EQ(Result.Status, ERenderResourceAvailability::Pending);
			EXPECT_TRUE(Result.Error.empty());
		}
		EXPECT_EQ(Backend.Stub->Compiles, 1u);
		EXPECT_EQ(Backend.Stub->Waits, 0u);
		EXPECT_EQ(Backend.Stub->Priorities, PrioritiesBefore);
		auto HighPriority = FShaderMapPreparation::Request("ReadOnlyPreparation", {"Shader"}, EShaderBuildPriority::High);
		EXPECT_EQ(Backend.Stub->Compiles, 1u);
		ASSERT_FALSE(Backend.Stub->Priorities.empty());
		EXPECT_EQ(Backend.Stub->Priorities.back(), EShaderBuildPriority::High);
		InvalidateShaderMapPreparations();
		{
			FPreparedShaderMapScope Capture;
			FShaderMapBase Map;
			EXPECT_EQ(InitializeShaderMapFromTypes(Map, Types, FShaderCompileOptions(VulkanShaderTarget)).Status, ERenderResourceAvailability::Pending);
		}
		EXPECT_EQ(Backend.Stub->Compiles, 1u);
	}

	TEST_F(FShaderFoundationTests, AppendingPreparedProgramsKeepsExistingRequestsUntilInvalidation)
	{
		ASSERT_TRUE(InitializeGlobalShaderFixture());
		ClearShaderMapPreparations();
		FScopedShaderCompletionStub Backend;
		struct FPreparationCleanup { ~FPreparationCleanup() { ClearShaderMapPreparations(); } } Cleanup;
		Backend.Stub->Completion = {.Status = EShaderBuildStatus::Ok};
		auto First = std::make_unique<FShaderProgramRegistration>("IncrementalPreparation", "First",
			EShaderRequestEligibility::EditorOnly, std::initializer_list<const FShaderType*>{&FGlobalFixtureVertexShader::StaticType()});
		FShaderProgramRegistration Second("IncrementalPreparation", "Second", EShaderRequestEligibility::EditorOnly,
			{&FGlobalFixtureFragmentShader::StaticType()});
		ASSERT_TRUE(First->IsValid());
		ASSERT_TRUE(Second.IsValid());
		auto Preparation = FShaderMapPreparation::Request("IncrementalPreparation", {"First"});
		ASSERT_TRUE(Preparation.Poll().Status == ERenderResourceAvailability::Ready);
		EXPECT_EQ(Backend.Stub->Compiles, 1u);
		// Removing registration makes any unintended re-resolution observable.
		First.reset();
		Preparation.Add("IncrementalPreparation", {"Second"});
		EXPECT_TRUE(Preparation.Poll().Status == ERenderResourceAvailability::Ready);
		EXPECT_EQ(Backend.Stub->Compiles, 2u);
		EXPECT_EQ(Backend.Stub->Waits, 0u);
		InvalidateShaderMapPreparations();
		EXPECT_EQ(Preparation.Poll().Status, ERenderResourceAvailability::Failed);
		EXPECT_EQ(Backend.Stub->Compiles, 2u);
		First = std::make_unique<FShaderProgramRegistration>("IncrementalPreparation", "First",
			EShaderRequestEligibility::EditorOnly, std::initializer_list<const FShaderType*>{&FGlobalFixtureVertexShader::StaticType()});
		// A prior resolution error is retried in full, including both old entries.
		Preparation.Add("IncrementalPreparation", {});
		EXPECT_TRUE(Preparation.Poll().Status == ERenderResourceAvailability::Ready);
		EXPECT_EQ(Backend.Stub->Compiles, 4u);
	}

	TEST_F(FShaderFoundationTests, RenderDemandSharesAsyncPreparationAndPreservesCaptureAndFailureSemantics)
	{
		ASSERT_TRUE(InitializeGlobalShaderFixture());
		ClearShaderMapPreparations();
		FScopedShaderCompletionStub Backend;
		struct FPreparationCleanup
		{
			FCompletionShaderStub& Stub;
			~FPreparationCleanup()
			{
				for (auto& Pending : Stub.Pending) if (auto Callback = std::move(Pending)) Callback();
				ClearShaderMapPreparations();
			}
		} Cleanup{*Backend.Stub};
		Backend.Stub->DeferMounted = true;
		Backend.Stub->Completion = FShaderCompilerOutput::Failure("Expected asynchronous shader failure.");
		class FRenderInvocation final : public FRunnable
		{
		public:
			std::function<void()> Function;
			auto Run() -> uint32 override { Function(); return 0; }
		};
		auto OnRenderThread = [](std::function<void()> Function) {
			FRenderInvocation Invocation;
			Invocation.Function = std::move(Function);
			std::unique_ptr<FRunnableThread> Thread(FRunnableThread::Create(&Invocation, "ShaderDemandContract", 0,
				EThreadPriority::Normal, EThreadRole::RenderingThread));
			require(Thread != nullptr);
			Thread->WaitForCompletion();
		};
		const FShaderType* Types[] = {&FGlobalFixtureVertexShader::StaticType()};
		TRenderResourceCreationSlot<int> Slot;
		FRenderResourceGeneration Generation;
		uint32 Diagnostics = 0;
		auto Resolve = [&] {
			return Slot.Resolve(Generation, [&] {
				FShaderMapBase Map;
				const auto Completion = InitializeShaderMapFromTypes(Map, Types, FShaderCompileOptions(VulkanShaderTarget));
				EXPECT_FALSE(Completion);
				if (Completion.Status == ERenderResourceAvailability::Pending) return TRenderResourceCreateResult<int>::Pending();
				return TRenderResourceCreateResult<int>::Failure({.Category = ERenderResourceCreateErrorCategory::ShaderCompile,
					.Cause = Completion.Error});
			}, [&](const FRenderResourceCreateDiagnostic&) { ++Diagnostics; });
		};
		OnRenderThread([&] {
			FPreparedShaderMapScope Capture;
			EXPECT_EQ(Resolve(), nullptr);
			EXPECT_EQ(Slot.GetAvailability(), ERenderResourceAvailability::Pending);
		});
		EXPECT_EQ(Backend.Stub->Compiles, 0u);
		OnRenderThread([&] {
			EXPECT_EQ(Resolve(), nullptr);
			EXPECT_EQ(Resolve(), nullptr);
			EXPECT_EQ(Slot.GetAvailability(), ERenderResourceAvailability::Pending);
			EXPECT_FALSE(Slot.GetFailure());
		});
		EXPECT_EQ(Diagnostics, 0u);
		EXPECT_EQ(Backend.Stub->Compiles, 1u);
		EXPECT_EQ(Backend.Stub->Waits, 0u);
		EXPECT_FALSE(Backend.Stub->LastInlineExecution);
		ASSERT_EQ(Backend.Stub->Pending.size(), 1u);
		auto Complete = std::move(Backend.Stub->Pending.front());
		Complete();
		OnRenderThread([&] {
			EXPECT_EQ(Resolve(), nullptr);
			EXPECT_EQ(Slot.GetAvailability(), ERenderResourceAvailability::Failed);
			EXPECT_EQ(Resolve(), nullptr);
		});
		EXPECT_EQ(Diagnostics, 1u);
		EXPECT_EQ(Backend.Stub->Compiles, 1u);
		EXPECT_EQ(Backend.Stub->Waits, 0u);
		InvalidateShaderMapPreparations();
		Backend.Stub->DeferMounted = false;
		Backend.Stub->Completion = {.Status = EShaderBuildStatus::Canceled};
		OnRenderThread([&] {
			FShaderMapBase Map;
			EXPECT_EQ(InitializeShaderMapFromTypes(Map, Types, FShaderCompileOptions(VulkanShaderTarget)).Status, ERenderResourceAvailability::Canceled);
		});
		EXPECT_EQ(Backend.Stub->Compiles, 2u);
		EXPECT_EQ(Backend.Stub->Waits, 0u);
	}

	TEST_F(FShaderFoundationTests, PreparedMountedJobOwnsEntryPointNames)
	{
		ASSERT_TRUE(InitializeGlobalShaderFixture());
		FScopedShaderCompletionStub Scope;
		auto& Manager = FShaderCompilingManager::Get();
		std::string Name = "VertexMain";
		auto Job = [&] {
			FShaderCompileOptions Options(VulkanShaderTarget);
			Options.EntryPoints = {Name.c_str(), "PixelMain"};
			Options.Frequencies = {EShaderFrequency::Vertex, EShaderFrequency::Fragment};
			return Manager.PrepareJobs("/Mounted", Options, {.bInlineExecution = true}, [](auto) {});
		}();
		Name.front() = 'X';
		Manager.SubmitJobs(Job);
		ASSERT_EQ(Manager.FinishCompilation(Job), EShaderBuildWaitResult::Completed);
		EXPECT_EQ(Scope.Stub->MountedEntryPoints, (std::vector<std::string>{"VertexMain", "PixelMain"}));
	}

	TEST_F(FShaderFoundationTests, ShaderJobGroupsPreserveSubmissionOrderAcrossOutOfOrderCompletion)
	{
		ASSERT_TRUE(InitializeGlobalShaderFixture());
		FScopedShaderCompletionStub Scope; Scope.Stub->Defer = true;
		FShaderCompilerOutput Output; uint32 Calls = 0;
		auto& Manager = FShaderCompilingManager::Get();
		Scope.Stub->Completion.AddDiagnostics("warning from stage");
		auto Group = Manager.PrepareJobs({{.VirtualPath = "A"}, {.VirtualPath = "B"}, {.VirtualPath = "C"}},
			1024 * 1024, {.bInlineExecution = true}, [&](auto Result) { Output = std::move(Result); ++Calls; });
		EXPECT_TRUE(Scope.Stub->Pending.empty());
		FShaderCompilingManager::Get().SubmitJobs(Group);
		ASSERT_EQ(Scope.Stub->Pending.size(), 2u);
		auto Deliver = [&](size_t Index) { auto Callback = std::move(Scope.Stub->Pending[Index]); Callback(); };
		Deliver(1); ASSERT_EQ(Scope.Stub->Pending.size(), 3u); Deliver(2); Deliver(0);
		EXPECT_EQ(Manager.FinishCompilation(Group), EShaderBuildWaitResult::Completed);
		ASSERT_TRUE(Output);
		ASSERT_EQ(Output.Errors.size(), 3u);
		for (const auto& Warning : Output.Errors) EXPECT_EQ(Warning.StrippedErrorMessage, "warning from stage");
		ASSERT_EQ(Output.CompiledShaders.size(), 3u); EXPECT_EQ(Calls, 1u);
		for (size_t Index = 0; Index < 3; ++Index) EXPECT_EQ(Output.CompiledShaders[Index].DebugName, std::string(1, char('A' + Index)));
		auto Mounted = Manager.PrepareJobs("/Mounted", FShaderCompileOptions(VulkanShaderTarget), {.bInlineExecution = true}, [&](auto Result) { EXPECT_TRUE(Result); ++Calls; });
		FShaderCompilingManager::Get().SubmitJobs(Mounted);
		Manager.SubmitJobs(Mounted);
		EXPECT_EQ(Manager.FinishCompilation(Mounted), EShaderBuildWaitResult::Completed);
		EXPECT_EQ(Calls, 2u); EXPECT_EQ(Scope.Stub->Compiles, 4u);
	}

	TEST_F(FShaderFoundationTests, ShaderJobGroupCollectsAllStartedJobDiagnosticsInRequestOrder)
	{
		ASSERT_TRUE(InitializeGlobalShaderFixture()); FScopedShaderCompletionStub Scope;
		Scope.Stub->Defer = true; Scope.Stub->Completion = FShaderCompilerOutput::Failure("first error\nsecond error");
		FShaderCompilerOutput Output;
		auto Group = FShaderCompilingManager::Get().PrepareJobs({{.VirtualPath = "A"}, {.VirtualPath = "B"}, {.VirtualPath = "C"}},
			1024 * 1024, {.bInlineExecution = true}, [&](auto Result) { Output = std::move(Result); });
		FShaderCompilingManager::Get().SubmitJobs(Group);
		ASSERT_EQ(Scope.Stub->Pending.size(), 2u);
		auto Second = std::move(Scope.Stub->Pending[1]); auto First = std::move(Scope.Stub->Pending[0]);
		Second(); First();
		EXPECT_EQ(Group.Wait(), EShaderBuildWaitResult::Completed); EXPECT_FALSE(Output);
		ASSERT_EQ(Output.Errors.size(), 4u); EXPECT_TRUE(Output.CompiledShaders.empty()); EXPECT_EQ(Scope.Stub->Compiles, 2u);
		EXPECT_EQ(Output.Errors[0].StrippedErrorMessage, "first error"); EXPECT_EQ(Output.Errors[3].StrippedErrorMessage, "second error");
	}

	TEST_F(FShaderFoundationTests, ShaderJobGroupBudgetRejectsOversizedResultsBeforeFurtherDispatch)
	{
		ASSERT_TRUE(InitializeGlobalShaderFixture());
		FScopedShaderCompletionStub Scope;
		Scope.Stub->Completion.CompiledShaders[0].Code = FSharedByteBuffer::Take(FByteBuffer(1024));
		FShaderCompilerOutput Output; uint32 Calls = 0;
		auto Group = FShaderCompilingManager::Get().PrepareJobs({{.VirtualPath = "A"}, {.VirtualPath = "B"}},
			32, {.bInlineExecution = true}, [&](auto Result) { Output = std::move(Result); ++Calls; });
		FShaderCompilingManager::Get().SubmitJobs(Group);
		EXPECT_EQ(Group.Wait(), EShaderBuildWaitResult::Completed);
		EXPECT_EQ(Output.Status, EShaderBuildStatus::Error); EXPECT_TRUE(Output.CompiledShaders.empty());
		EXPECT_FALSE(Output.Errors.empty());
		EXPECT_EQ(Calls, 1u); EXPECT_EQ(Scope.Stub->Compiles, 1u);
	}

	TEST_F(FShaderFoundationTests, AssetCompilerInterfaceCountsAndDrainsGlobalJobGroups)
	{
		ASSERT_TRUE(InitializeGlobalShaderFixture());
		FScopedShaderCompletionStub Scope;
		Scope.Stub->Defer = true;
		auto& Manager = FShaderCompilingManager::Get();
		IAssetCompilingManager& Compiler = Manager;
		uint32 Calls = 0;
		auto Group = Manager.PrepareJobs({{.VirtualPath = "GlobalA"}, {.VirtualPath = "GlobalB"}},
			1024 * 1024, {.bInlineExecution = true}, [&](auto Output) { EXPECT_TRUE(Output); ++Calls; });
		FShaderCompilingManager::Get().SubmitJobs(Group);
		ASSERT_EQ(Scope.Stub->Pending.size(), 2u);
		EXPECT_EQ(Compiler.GetNumRemainingAssets(), 1u);
		Compiler.ProcessAsyncTasks({});
		EXPECT_EQ(Compiler.GetNumRemainingAssets(), 1u);
		for (auto& Pending : Scope.Stub->Pending) { auto Callback = std::move(Pending); Callback(); }
		Compiler.FinishAllCompilation();
		EXPECT_EQ(Calls, 1u);
		EXPECT_TRUE(Group.IsComplete());
		EXPECT_EQ(Compiler.GetNumRemainingAssets(), 0u);
	}

	TEST_F(FShaderFoundationTests, ShaderJobGroupCancellationDoesNotCancelAnotherGroup)
	{
		ASSERT_TRUE(InitializeGlobalShaderFixture());
		FScopedShaderCompletionStub Scope; Scope.Stub->Defer = true;
		std::array<FShaderCompilerOutput, 2> Outputs; std::array<uint32, 2> Calls{};
		auto& Manager = FShaderCompilingManager::Get();
		uint32 PreparedCanceled = 0;
		auto Prepared = Manager.PrepareJobs({{.VirtualPath = "Prepared"}}, 1024 * 1024, {},
			[&](auto Output) { EXPECT_EQ(Output.Status, EShaderBuildStatus::Canceled); ++PreparedCanceled; });
		EXPECT_TRUE(Scope.Stub->Pending.empty());
		Prepared.RequestCancel();
		EXPECT_TRUE(Prepared.IsComplete());
		EXPECT_EQ(PreparedCanceled, 1u);
		EXPECT_EQ(Scope.Stub->Compiles, 0u);
		FShaderCompilingManager::Get().SubmitJobs(Prepared);
		FShaderCompilingManager::Get().SubmitJobs(Prepared);
		EXPECT_EQ(Prepared.Wait(), EShaderBuildWaitResult::Completed);
		EXPECT_EQ(PreparedCanceled, 1u);
		EXPECT_TRUE(Scope.Stub->Pending.empty());
		auto First = Manager.PrepareJobs({{.VirtualPath = "A"}}, 1024 * 1024, {.bInlineExecution = true},
			[&](auto Output) { Outputs[0] = std::move(Output); ++Calls[0]; });
		FShaderCompilingManager::Get().SubmitJobs(First);
		auto Second = Manager.PrepareJobs({{.VirtualPath = "B"}}, 1024 * 1024, {.bInlineExecution = true},
			[&](auto Output) { Outputs[1] = std::move(Output); ++Calls[1]; });
		FShaderCompilingManager::Get().SubmitJobs(Second);
		First.RequestCancel();
		ASSERT_EQ(Scope.Stub->Pending.size(), 2u);
		for (auto& Pending : Scope.Stub->Pending) { auto Callback = std::move(Pending); Callback(); }
		EXPECT_EQ(First.Wait(), EShaderBuildWaitResult::Completed); EXPECT_EQ(Second.Wait(), EShaderBuildWaitResult::Completed);
		EXPECT_EQ(Outputs[0].Status, EShaderBuildStatus::Canceled); EXPECT_TRUE(Outputs[1]);
		EXPECT_EQ(Calls[0], 1u); EXPECT_EQ(Calls[1], 1u);
	}

	TEST_F(FShaderFoundationTests, RegisteredGlobalShadersStayPublishedUntilACompleteReload)
	{
		ASSERT_TRUE(InitializeGlobalShaderFixture());
		auto& Map = GetGlobalShaderMap();
		Map.Shutdown_RenderThread();
		const auto& Type = FGlobalFixtureVertexShader::StaticType();
		const auto& FragmentType = FGlobalFixtureFragmentShader::StaticType();
		const FShaderType* Types[] = {&FragmentType, &Type};
		FGlobalShaderSetRegistration Set("Tests", "Tests.Published", EShaderRequestEligibility::GameAndEditor, {&Type, &FragmentType});
		FShaderMapBase Prepared;
		ASSERT_TRUE(InitializeShaderMapFromTypesSync(Prepared, Types, FShaderCompileOptions(VulkanShaderTarget)));
		FScopedShaderCompletionStub Backend;
		Backend.Stub->Completion.CompiledShaders.clear();
		for (const auto* Stage : Types)
			Backend.Stub->Completion.CompiledShaders.push_back(Prepared.GetCode()->GetCompiledShader(*Prepared.FindShaderIndex(Stage)));
		class FInvocation final : public FRunnable
		{
		public:
			std::function<void()> Execute;
			auto Run() -> uint32 override { Execute(); return 0; }
		} Invocation;
		Invocation.Execute = [&] {
			CompileGlobalShaderMap();
			const auto Original = Map.GetShader<FGlobalFixtureVertexShader>();
			ASSERT_TRUE(Original);
			const auto Fragment = Map.GetShader<FGlobalFixtureFragmentShader>();
			ASSERT_TRUE(Fragment);
			EXPECT_FALSE(Fragment.GetPipelineLayout().BindingLayouts.empty());
			Backend.Stub->DeferMounted = true;
			CompileGlobalShaderMap();
			Map.ProcessCompilationResults_RenderThread();
			EXPECT_EQ(Map.GetShader<FGlobalFixtureVertexShader>().GetShader(), Original.GetShader());
			EXPECT_EQ(Map.GetShader<FGlobalFixtureFragmentShader>().GetShader(), Fragment.GetShader());
			ASSERT_EQ(Backend.Stub->Pending.size(), 1u);
			auto Deliver = std::move(Backend.Stub->Pending.front());
			Deliver();
			Map.ProcessCompilationResults_RenderThread();
			const auto Updated = Map.GetShader<FGlobalFixtureVertexShader>();
			ASSERT_TRUE(Updated);
			const auto UpdatedFragment = Map.GetShader<FGlobalFixtureFragmentShader>();
			ASSERT_TRUE(UpdatedFragment);
			EXPECT_NE(UpdatedFragment.GetShader(), Fragment.GetShader());
			EXPECT_NE(Original.GetShader(), Updated.GetShader());
			Backend.Stub->DeferMounted = false;
			const auto GoodOutput = Backend.Stub->Completion;
			Backend.Stub->Completion = FShaderCompilerOutput::Failure("failed replacement");
			InvalidateShaderMapPreparations();
			CompileGlobalShaderMap();
			EXPECT_EQ(Map.GetShader<FGlobalFixtureVertexShader>().GetShader(), Updated.GetShader());
			EXPECT_EQ(Map.GetShader<FGlobalFixtureFragmentShader>().GetShader(), UpdatedFragment.GetShader());
			Backend.Stub->Completion.Status = EShaderBuildStatus::Canceled;
			CompileGlobalShaderMap();
			EXPECT_EQ(Map.GetShader<FGlobalFixtureVertexShader>().GetShader(), Updated.GetShader());
			EXPECT_EQ(Backend.Stub->Compiles, 4u);
			// The first section can initialize, but the later one rejects the two-stage output.
			FGlobalShaderSetRegistration Partial("Tests", "Tests.VertexOnly", EShaderRequestEligibility::GameAndEditor, {&Type});
			Backend.Stub->Completion = GoodOutput;
			CompileGlobalShaderMap();
			EXPECT_EQ(Map.GetShader<FGlobalFixtureFragmentShader>().GetShader(), UpdatedFragment.GetShader());
			EXPECT_EQ(Map.GetShader<FGlobalFixtureVertexShader>().GetShader(), Updated.GetShader());
			Map.Shutdown_RenderThread();
			EXPECT_FALSE(Map.HasShader(Type));
			EXPECT_FALSE(Map.GetShader<FGlobalFixtureFragmentShader>());
			EXPECT_FALSE(Fragment.GetPipelineLayout().BindingLayouts.empty());
		};
		std::unique_ptr<FRunnableThread> Thread(FRunnableThread::Create(&Invocation, "GlobalShaderReload", 0,
			EThreadPriority::Normal, EThreadRole::RenderingThread));
		ASSERT_TRUE(Thread);
		Thread->WaitForCompletion();
		Map.Shutdown_RenderThread();
	}

	TEST_F(FShaderFoundationTests, StorageShaderParameterMacrosCreateTypedMetadata)
	{
		FShaderType& ShaderType = FStorageFragmentShader::StaticType();
		const auto ParameterMetadata = ShaderType.GetParameterMetadata();
		ASSERT_EQ(ParameterMetadata.size(), 2u);
		EXPECT_STREQ(ParameterMetadata[0].Name, "DataBuffer");
		EXPECT_EQ(ParameterMetadata[0].Type, ERHIBindingType::StorageBuffer);
		EXPECT_EQ(ParameterMetadata[0].Size, sizeof(FRHIStorageBufferRange));
		EXPECT_STREQ(ParameterMetadata[1].Name, "OutputImage");
		EXPECT_EQ(ParameterMetadata[1].Type, ERHIBindingType::StorageImage);
		EXPECT_EQ(ParameterMetadata[1].Size, sizeof(FRHITexture*));
	}

	TEST_F(FShaderFoundationTests, ShaderDeclarationMacrosUseDefaultAndExplicitTypeNames)
	{
		FShaderType& DefaultNamedShaderType = FStaticVertexShader::StaticType();
		FShaderType& ExplicitNamedShaderType = FNamedShaderAlias::StaticType();

		EXPECT_EQ(DefaultNamedShaderType.GetName(), "FStaticVertexShader");
		EXPECT_EQ(ExplicitNamedShaderType.GetName(), "ExplicitNamedShader");
	}

	TEST_F(FShaderFoundationTests, DerivedShaderDeclarationUsesExplicitSuperAndDoesNotImplicitlyInheritParameters)
	{
		FShaderType& BaseShaderType = FIntermediateShader::StaticType();
		FShaderType& DerivedNoParametersType = FDerivedShaderNoParameters::StaticType();
		FShaderType& DerivedWithParametersType = FDerivedShaderWithParameters::StaticType();

		EXPECT_EQ(BaseShaderType.GetName(), "FIntermediateShader");
		EXPECT_EQ(DerivedNoParametersType.GetName(), "FDerivedShaderNoParameters");
		EXPECT_EQ(DerivedWithParametersType.GetName(), "FDerivedShaderWithParameters");
		EXPECT_TRUE(DerivedNoParametersType.GetParameterMetadata().empty());
		ASSERT_NE(DerivedWithParametersType.GetParametersMetadata(), nullptr);
		ASSERT_EQ(DerivedWithParametersType.GetParameterMetadata().size(), 1u);
		EXPECT_STREQ(DerivedWithParametersType.GetParameterMetadata()[0].Name, "FontTexture");

		FShaderReflectionData BaseReflection;
		FShaderReflectionData DerivedWithParametersReflection;
		DerivedWithParametersReflection.ResourceBindings.push_back({
			.Name = "FontTexture",
			.StageFlags = EShaderStageFlags::Fragment,
			.SetIndex = 1,
			.BindingIndex = 7,
			.Type = ERHIBindingType::Texture,
			.ArraySize = 1
		});

		FShaderCompilerOutput Output;
		Output.Status = EShaderBuildStatus::Ok;
		Output.CompiledShaders = {
			MakeCompiledShader(EShaderFrequency::Vertex, "baseMain", "FIntermediateShader", 31, BaseReflection),
			MakeCompiledShader(EShaderFrequency::Vertex, "derivedNoParamsMain", "FDerivedShaderNoParameters", 32, BaseReflection),
			MakeCompiledShader(EShaderFrequency::Fragment, "derivedWithParamsMain", "FDerivedShaderWithParameters", 33, DerivedWithParametersReflection)
		};

		std::array<const FShaderType*, 3> ShaderTypes = {&BaseShaderType, &DerivedNoParametersType, &DerivedWithParametersType};
		FShaderMapBase ShaderMap;
		FShaderOperationResult ErrorMessage;
		ASSERT_TRUE((ErrorMessage = ShaderMap.Initialize(ShaderTypes, Output))) << std::string(ErrorMessage.error());

		const auto* BaseShader = static_cast<const FIntermediateShader*>(ShaderMap.GetShader(&BaseShaderType));
		const auto* DerivedNoParametersShader = static_cast<const FDerivedShaderNoParameters*>(ShaderMap.GetShader(&DerivedNoParametersType));
		const auto* DerivedWithParametersShader = static_cast<const FDerivedShaderWithParameters*>(ShaderMap.GetShader(&DerivedWithParametersType));
		ASSERT_NE(BaseShader, nullptr);
		ASSERT_NE(DerivedNoParametersShader, nullptr);
		ASSERT_NE(DerivedWithParametersShader, nullptr);
		EXPECT_TRUE(BaseShader->GetParameterBindings().empty());
		EXPECT_TRUE(DerivedNoParametersShader->GetParameterBindings().empty());
		ASSERT_EQ(DerivedWithParametersShader->GetParameterBindings().size(), 1u);
		EXPECT_EQ(DerivedWithParametersShader->GetParameterBindings()[0].BindingIndex, 7u);
		EXPECT_EQ(DerivedWithParametersShader->GetParameterBindings()[0].Offset, offsetof(FDerivedShaderWithParameters::FParameters, FontTexture));
	}

	TEST_F(FShaderFoundationTests, DuplicateIncludedBindingsReportBothMemberPaths)
	{
		const auto* Metadata = GetShaderParametersMetadataOrNull<FConflictingIncludes>();
		const auto Schema = BuildShaderParameterSchema(*Metadata);
		ASSERT_FALSE(Schema);
		EXPECT_NE(Schema.error().find("First.FontTexture"), std::string::npos);
		EXPECT_NE(Schema.error().find("Second.FontTexture"), std::string::npos);

		FShaderParameterMap Map;
		ASSERT_TRUE(Map.AddParameterAllocation("FontTexture", {0, 3, 1, ERHIBindingType::Texture}));
		FShaderParameterBindings Bindings;
		const auto Result = Bindings.Bind(Metadata, Map);
		ASSERT_FALSE(Result);
		EXPECT_NE(Result.error().find("First.FontTexture"), std::string::npos);
		EXPECT_NE(Result.error().find("Second.FontTexture"), std::string::npos);
		EXPECT_TRUE(Bindings.GetResources().empty());
	}

	TEST_F(FShaderFoundationTests, FieldIncludesPreserveShaderNamesAndHostOffsets)
	{
		FShaderType& IncludedParametersType = FIncludedParametersShader::StaticType();
		FShaderType& IncludeOnlyType = FExplicitIncludeOnlyShader::StaticType();
		FShaderType& IncludeWithOwnType = FExplicitIncludeWithOwnParametersShader::StaticType();

		ASSERT_NE(IncludedParametersType.GetParametersMetadata(), nullptr);
		ASSERT_NE(IncludeOnlyType.GetParametersMetadata(), nullptr);
		ASSERT_NE(IncludeWithOwnType.GetParametersMetadata(), nullptr);
		ASSERT_EQ(IncludeOnlyType.GetParameterMetadata().size(), 1u);
		EXPECT_STREQ(IncludeOnlyType.GetParameterMetadata()[0].Name, "FontTexture");
		ASSERT_EQ(IncludeWithOwnType.GetParameterMetadata().size(), 2u);
		EXPECT_STREQ(IncludeWithOwnType.GetParameterMetadata()[0].Name, "Common");
		EXPECT_STREQ(IncludeWithOwnType.GetParameterMetadata()[1].Name, "Sampling");
		EXPECT_EQ(IncludeWithOwnType.GetParametersMetadata()->IncludedParameters, nullptr);
		EXPECT_TRUE(BuildShaderParameterSchema(*IncludeWithOwnType.GetParametersMetadata()));

		FShaderReflectionData Reflection;
		Reflection.ResourceBindings.push_back({
			.Name = "FontTexture",
			.StageFlags = EShaderStageFlags::Fragment,
			.SetIndex = 0,
			.BindingIndex = 4,
			.Type = ERHIBindingType::Texture,
			.ArraySize = 1
		});
		Reflection.ResourceBindings.push_back({
			.Name = "FontSampler",
			.StageFlags = EShaderStageFlags::Fragment,
			.SetIndex = 0,
			.BindingIndex = 5,
			.Type = ERHIBindingType::Sampler,
			.ArraySize = 1
		});

        auto IncludedReflection = Reflection;
        IncludedReflection.ResourceBindings.pop_back();
		FShaderCompilerOutput Output;
		Output.Status = EShaderBuildStatus::Ok;
		Output.CompiledShaders = {
			MakeCompiledShader(EShaderFrequency::Fragment, "includeBaseMain", "FIncludedParametersShader", 41, IncludedReflection),
			MakeCompiledShader(EShaderFrequency::Fragment, "includeOnlyMain", "FExplicitIncludeOnlyShader", 42, IncludedReflection),
			MakeCompiledShader(EShaderFrequency::Fragment, "includeOwnMain", "FExplicitIncludeWithOwnParametersShader", 43, Reflection)
		};

		std::array<const FShaderType*, 3> ShaderTypes = {&IncludedParametersType, &IncludeOnlyType, &IncludeWithOwnType};
		FShaderMapBase ShaderMap;
		FShaderOperationResult ErrorMessage;
		ASSERT_TRUE((ErrorMessage = ShaderMap.Initialize(ShaderTypes, Output))) << std::string(ErrorMessage.error());

		const auto* IncludeOnlyShader = static_cast<const FExplicitIncludeOnlyShader*>(ShaderMap.GetShader(&IncludeOnlyType));
		const auto* IncludeWithOwnShader = static_cast<const FExplicitIncludeWithOwnParametersShader*>(ShaderMap.GetShader(&IncludeWithOwnType));
		ASSERT_NE(IncludeOnlyShader, nullptr);
		ASSERT_NE(IncludeWithOwnShader, nullptr);
		ASSERT_EQ(IncludeOnlyShader->GetParameterBindings().size(), 1u);
		EXPECT_EQ(IncludeOnlyShader->GetParameterBindings()[0].BindingIndex, 4u);
		ASSERT_EQ(IncludeWithOwnShader->GetParameterBindings().size(), 2u);
		EXPECT_EQ(IncludeWithOwnShader->GetParameterBindings()[0].BindingIndex, 4u);
		EXPECT_EQ(IncludeWithOwnShader->GetParameterBindings()[1].BindingIndex, 5u);
		using FParameters = FExplicitIncludeWithOwnParametersShader::FParameters;
		static_assert(offsetof(FParameters, Sampling) > 0);
		EXPECT_EQ(IncludeWithOwnShader->GetParameterBindings()[1].Offset,
			offsetof(FParameters, Sampling) + offsetof(FIncludedSamplerParameters::FParameters, FontSampler));
	}

	TEST_F(FShaderFoundationTests, ShaderMapInitializeRejectsMismatchedSourceEntryPoint)
	{
		FShaderType VertexShaderType("UnitVertexShader", "/Unit/TestShader", EShaderFrequency::Vertex, "vertexMain");
		std::array<const FShaderType*, 1> ShaderTypes = {&VertexShaderType};

		FShaderCompilerOutput Output;
		Output.Status = EShaderBuildStatus::Ok;
		Output.CompiledShaders = {
			MakeCompiledShader(EShaderFrequency::Vertex, "unexpectedMain", "UnitVertexShader", 12)
		};

		FShaderMapBase ShaderMap;
		FShaderOperationResult ErrorMessage;
		EXPECT_FALSE((ErrorMessage = ShaderMap.Initialize(ShaderTypes, Output)));
	}

	TEST_F(FShaderFoundationTests, UnmountedShaderCacheFallsBackUnderDerivedDataCache)
	{
		const std::string MetaPath = FShaderPaths::MetaPath("/Unit/TestShader", "00112233445566778899aabbccddeeff");
		const std::string OtherMetaPath = FShaderPaths::MetaPath("/Other/TestShader", "00112233445566778899aabbccddeeff");
		EXPECT_TRUE(MetaPath.starts_with(FPaths::DerivedDataCacheDir() + "Shaders/SPIR-V/"));
		EXPECT_EQ(MetaPath.find("ShaderCache"), std::string::npos);
		EXPECT_NE(std::filesystem::path(MetaPath).parent_path().parent_path(), std::filesystem::path(OtherMetaPath).parent_path().parent_path());
	}


	TEST_F(FShaderFoundationTests, PipelineLayoutsUseEffectiveBindingsAndRetainNoVertexOwner)
	{
		auto Raw = std::make_shared<FShaderReflectionData>();
		Raw->ResourceBindings.push_back({.StageFlags = EShaderStageFlags::Vertex, .Type = ERHIBindingType::UniformBuffer});
		auto Pixel = std::make_shared<FShaderReflectionData>();
		Pixel->ResourceBindings.push_back({.StageFlags = EShaderStageFlags::Fragment, .Type = ERHIBindingType::UniformBufferDynamic});
		FRHIShaderBindingLayout Fragment(Pixel, {});
		EXPECT_FALSE(Fragment.GetGraphicsPipelineLayout(FRHIShaderBindingLayout(Raw, {})));

		std::weak_ptr<const FShaderReflectionData> Lifetime;
		std::shared_ptr<const FPipelineLayoutDesc> Retained;
		{
			const FShaderParameterBinding Override{.Type = ERHIBindingType::UniformBufferDynamic};
			const FRHIShaderBindingLayout Vertex(Raw, std::span(&Override, 1));
			EXPECT_EQ(Raw->ResourceBindings[0].Type, ERHIBindingType::UniformBuffer);
			const auto Resolve = [&] { return Fragment.GetGraphicsPipelineLayout(Vertex); };
			auto Worker = std::async(std::launch::async, Resolve);
			const auto First = Resolve();
			ASSERT_TRUE(First);
			EXPECT_EQ(Worker.get(), First);
			Retained = *First;
			ASSERT_EQ(Retained->BindingLayouts.size(), 1u);
			ASSERT_EQ(Retained->BindingLayouts[0].BindingLayouts.size(), 1u);
			const auto& Binding = Retained->BindingLayouts[0].BindingLayouts.front();
			EXPECT_EQ(Binding.Type, ERHIBindingType::UniformBufferDynamic);
			EXPECT_EQ(Binding.StageFlags, EShaderStageFlags::Vertex | EShaderStageFlags::Fragment);
		}
		auto Replacement = std::make_shared<FShaderReflectionData>();
		Replacement->PushConstantRanges.push_back({EShaderStageFlags::Vertex, 0, 8});
		Lifetime = Replacement;
		const auto Updated = Fragment.GetGraphicsPipelineLayout(FRHIShaderBindingLayout(Replacement, {}));
		ASSERT_TRUE(Updated);
		Replacement.reset();
		EXPECT_TRUE(Lifetime.expired());
		EXPECT_EQ((*Updated)->PushConstantRanges.size(), 1u);
		EXPECT_TRUE(Retained->PushConstantRanges.empty());
	}

	TEST_F(FShaderFoundationTests, ShaderLayoutValidationRejectsConflictingBindingsAndRanges)
	{
		std::array<FShaderReflectionData, 2> Reflections;
		Reflections[0].ResourceBindings.push_back({
			.Name = "Textures", .SetIndex = 2, .BindingIndex = 7,
			.Type = ERHIBindingType::Texture, .ArraySize = 3});
		Reflections[1] = Reflections[0];
		Reflections[1].ResourceBindings[0].ArraySize = 5;
		FPipelineLayoutDesc Layout;
		Layout.BindingLayouts.resize(1);
		const auto BindingResult = BuildPipelineLayoutFromReflection(Reflections, Layout);
		ASSERT_FALSE(BindingResult);
		EXPECT_TRUE(Layout.BindingLayouts.empty());

		for (auto& Reflection : Reflections) Reflection.ResourceBindings.clear();
		Reflections[0].PushConstantRanges.push_back({EShaderStageFlags::Vertex, 0, 16});
		Reflections[1].PushConstantRanges.push_back({EShaderStageFlags::Fragment, 8, 16});
		const auto RangeResult = BuildPipelineLayoutFromReflection(Reflections, Layout);
		ASSERT_FALSE(RangeResult);
		EXPECT_TRUE(Layout.PushConstantRanges.empty());
	}

	TEST_F(FShaderFoundationTests, CompilerOutputPreservesMultipleDiagnosticsAndWarningsOnSuccess)
	{
		FShaderCompilerOutput Output{.Status = EShaderBuildStatus::Ok};
		FShaderCompilerError Warning{"unused value"}; Warning.ErrorVirtualFilePath = "/Test/Main.slang"; Warning.ErrorLineString = "12";
		Output.Errors.push_back(Warning); Output.Errors.emplace_back("second warning");
		EXPECT_TRUE(Output); ASSERT_EQ(Output.Errors.size(), 2u);
		EXPECT_EQ(Output.Errors[0].GetErrorString(), "/Test/Main.slang(12): unused value");
		Output.AddError("compile failed"); EXPECT_FALSE(Output); EXPECT_EQ(Output.Errors.size(), 3u);
	}

	TEST_F(FShaderFoundationTests, CompilerDiagnosticsOwnMessagesAndBoundExternalText)
	{
		std::string Text(8192, 'x'); FShaderCompilerError Error{Text}; Text.clear();
		EXPECT_EQ(Error.StrippedErrorMessage.size(), ShaderBuildDiagnosticMaxBytes);
		FShaderCompilerOutput Output; Output.Errors = {Error, Error};
		EXPECT_EQ(FormatShaderCompilerErrors(Output.Errors).size(), ShaderBuildDiagnosticMaxBytes);
	}

	TEST_F(FShaderFoundationTests, CompletionSeparatesCancellationAndDiagnostics)
	{
		const auto Canceled = FShaderCompletion::Canceled();
		EXPECT_EQ(Canceled.Status, EShaderBuildStatus::Canceled); EXPECT_TRUE(Canceled.Error.empty());
		const auto Failed = FShaderCompletion::Failure(std::string(8192, 'x'));
		EXPECT_EQ(Failed.Status, EShaderBuildStatus::Error); EXPECT_EQ(Failed.Error.size(), ShaderBuildDiagnosticMaxBytes);
	}

	TEST_F(FShaderFoundationTests, CompileOptionsRequireAnExplicitTarget)
	{
		static_assert(!std::is_default_constructible_v<FShaderCompileOptions>);
		EXPECT_EQ(FShaderCompileOptions(MetalShaderTarget).Target, MetalShaderTarget);
		EXPECT_EQ(FShaderCompileOptions(MetalLibraryShaderTarget).Target, MetalLibraryShaderTarget);
		EXPECT_EQ(FShaderCompileOptions(VulkanShaderTarget).Target, VulkanShaderTarget);
	}

} // namespace Durin
