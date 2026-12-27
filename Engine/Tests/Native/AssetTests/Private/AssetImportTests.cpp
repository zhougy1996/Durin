#include <gtest/gtest.h>

#include "AssetForge/Builtins/ImportedScene.h"
#include "AssetForge/Builtins/ImportedDocument.h"
#include "Json/Json.h"
#include "MeshDescription/MeshDescription.h"
#include "Math/Operations.h"
#include "NativeTestSupport.h"

namespace Durin::AssetForge::Builtins
{
	namespace
	{
		auto ExpectVec3Eq(const FVector3f& Expected, const FVector3f& Actual) -> void
		{
			EXPECT_FLOAT_EQ(Expected.x, Actual.x);
			EXPECT_FLOAT_EQ(Expected.y, Actual.y);
			EXPECT_FLOAT_EQ(Expected.z, Actual.z);
		}

		auto ExpectVec2Eq(const FVector2f& Expected, const FVector2f& Actual) -> void
		{
			EXPECT_FLOAT_EQ(Expected.x, Actual.x);
			EXPECT_FLOAT_EQ(Expected.y, Actual.y);
		}

		auto ExpectVec4Eq(const FVector4f& Expected, const FVector4f& Actual) -> void
		{
			EXPECT_FLOAT_EQ(Expected.x, Actual.x);
			EXPECT_FLOAT_EQ(Expected.y, Actual.y);
			EXPECT_FLOAT_EQ(Expected.z, Actual.z);
			EXPECT_FLOAT_EQ(Expected.w, Actual.w);
		}

		auto ExpectTriangleMesh(const FMeshDescriptionSection& Mesh) -> void
		{
			ASSERT_EQ(3u, Mesh.Positions.size());
			ASSERT_EQ(3u, Mesh.Normals.size());
			ASSERT_EQ(3u, Mesh.Tangents.size());
			ASSERT_EQ(3u, Mesh.UVChannels[0].size());
			ASSERT_EQ(3u, Mesh.Indices.size());

			ExpectVec3Eq(FVector3f(0.0f, 0.0f, 0.0f), Mesh.Positions[0]);
			ExpectVec3Eq(FVector3f(1.0f, 0.0f, 0.0f), Mesh.Positions[1]);
			ExpectVec3Eq(FVector3f(0.0f, 1.0f, 0.0f), Mesh.Positions[2]);

			ExpectVec3Eq(FVector3f(0.0f, 0.0f, 1.0f), Mesh.Normals[0]);
			ExpectVec3Eq(FVector3f(0.0f, 0.0f, 1.0f), Mesh.Normals[1]);
			ExpectVec3Eq(FVector3f(0.0f, 0.0f, 1.0f), Mesh.Normals[2]);

			ExpectVec2Eq(FVector2f(0.0f, 1.0f), Mesh.UVChannels[0][0]);
			ExpectVec2Eq(FVector2f(1.0f, 1.0f), Mesh.UVChannels[0][1]);
			ExpectVec2Eq(FVector2f(0.0f, 0.0f), Mesh.UVChannels[0][2]);
			for (const FVector4f& Tangent : Mesh.Tangents)
			{
				EXPECT_NEAR(Math::Length(FVector3f(Tangent)), 1.0f, 1.0e-5f);
				EXPECT_NEAR(std::abs(Tangent.w), 1.0f, 1.0e-5f);
			}

			EXPECT_EQ(0u, Mesh.Indices[0]);
			EXPECT_EQ(1u, Mesh.Indices[1]);
			EXPECT_EQ(2u, Mesh.Indices[2]);
		}

		auto HasDiagnostic(
			const FImportedDocument& Scene,
			EImportDiagnosticSeverity Severity,
			ESceneImportDiagnosticCategory Category,
			std::string_view Subject) -> bool
		{
			return std::ranges::any_of(Scene.Diagnostics, [=](const FSceneImportDiagnostic& Diagnostic) {
				return Diagnostic.Severity == Severity &&
					Diagnostic.Category == Category &&
					Diagnostic.Subject == Subject;
			});
		}

		auto LoadCombinedGeometry(std::string_view Path, FMeshDescription& Geometry,
			const FMeshImportOptions& Options = {}) -> bool
		{
			FImportedDocument Document;
			if (!ImportDocumentFromFile(Path, Document, Options)) return false;
			auto Combined = ExpandImportedDocument(Document);
			if (!Combined) return false;
			Geometry = std::move(*Combined);
			return true;
		}

		auto TestDataPath(std::string_view FileName) -> std::string
		{
			return (std::filesystem::path{DURIN_TEST_DATA_DIR} / std::string(FileName)).string();
		}

		auto ReplaceAll(std::string& Value, std::string_view From, std::string_view To) -> size_t
		{
			size_t Count = 0;
			for (size_t Offset = 0; (Offset = Value.find(From, Offset)) != std::string::npos; ++Count)
			{
				Value.replace(Offset, From.size(), To);
				Offset += To.size();
			}
			return Count;
		}

		auto MakeYUpNegativeZForwardOptions() -> FMeshImportOptions
		{
			FMeshImportOptions Options;
			Options.SourceToEngine = FMatrix4f(0.0f);
			Options.SourceToEngine[2][0] = -1.0f;
			Options.SourceToEngine[0][1] = 1.0f;
			Options.SourceToEngine[1][2] = 1.0f;
			Options.SourceToEngine[3][3] = 1.0f;
			return Options;
		}

		auto WriteMaterialSlotFixture(
			std::string_view FileName,
			const std::vector<std::string>& MaterialNames,
			const std::vector<uint32>& PrimitiveMaterialIndices) -> std::filesystem::path
		{
			const std::filesystem::path Root = Durin::Testing::GetTestWorkDirectory() / "MaterialSlotFixtures";
			std::filesystem::create_directories(Root);
			const std::filesystem::path Path = Root / FileName;
			std::ofstream Stream(Path, std::ios::trunc);
			EXPECT_TRUE(Stream.is_open());
			Stream << R"({
  "asset": { "version": "2.0" },
  "buffers": [{
    "byteLength": 224,
    "uri": "data:application/octet-stream;base64,AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAAAAAAAAAAAAAAAIA/AAAAAAAAAAAAAIA/AAAAAAAAAAAAAIA/AACAPwAAAAAAAAAAAACAPwAAgD8AAAAAAAAAAAAAgD8AAIA/AAAAAAAAAAAAAIA/AAAAAAAAAAAAAIA/AAAAAAAAAAAAAIA/zczMPc3MTD6amZk+zczMPgAAAD+amRk/AACAPwAAAAAAAAAAAACAPwAAAAAAAIA/AAAAAAAAAD8AAAAAAAAAAAAAgD8AAIA+AAABAAIAAAA="
  }],
  "bufferViews": [
    { "buffer": 0, "byteOffset": 0, "byteLength": 36, "target": 34962 },
    { "buffer": 0, "byteOffset": 36, "byteLength": 36, "target": 34962 },
    { "buffer": 0, "byteOffset": 72, "byteLength": 48, "target": 34962 },
    { "buffer": 0, "byteOffset": 120, "byteLength": 24, "target": 34962 },
    { "buffer": 0, "byteOffset": 144, "byteLength": 24, "target": 34962 },
    { "buffer": 0, "byteOffset": 168, "byteLength": 48, "target": 34962 },
    { "buffer": 0, "byteOffset": 216, "byteLength": 8, "target": 34963 }
  ],
  "accessors": [
    { "bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3", "min": [0, 0, 0], "max": [1, 1, 0] },
    { "bufferView": 1, "componentType": 5126, "count": 3, "type": "VEC3" },
    { "bufferView": 2, "componentType": 5126, "count": 3, "type": "VEC4" },
    { "bufferView": 3, "componentType": 5126, "count": 3, "type": "VEC2" },
    { "bufferView": 4, "componentType": 5126, "count": 3, "type": "VEC2" },
    { "bufferView": 5, "componentType": 5126, "count": 3, "type": "VEC4" },
    { "bufferView": 6, "componentType": 5123, "count": 3, "type": "SCALAR" }
  ],
  "materials": [)";
			for (size_t Index = 0; Index < MaterialNames.size(); ++Index)
			{
				if (Index != 0) Stream << ',';
				Stream << "\n    { \"name\": \"" << MaterialNames[Index] << "\" }";
			}
			Stream << R"(
  ],
  "meshes": [{
    "name": "MaterialSlots",
    "primitives": [)";
			for (size_t Index = 0; Index < PrimitiveMaterialIndices.size(); ++Index)
			{
				if (Index != 0) Stream << ',';
				Stream << "\n      { \"attributes\": { \"POSITION\": 0, \"NORMAL\": 1, \"TANGENT\": 2, \"TEXCOORD_0\": 3, \"TEXCOORD_1\": 4, \"COLOR_0\": 5 }, \"indices\": 6, \"material\": "
					<< PrimitiveMaterialIndices[Index] << " }";
			}
			Stream << R"(
    ]
  }],
  "nodes": [{ "name": "MaterialSlots", "mesh": 0 }],
  "scenes": [{ "nodes": [0] }],
  "scene": 0
}
)";
			EXPECT_TRUE(Stream.good());
			return Path;
		}
	}

	TEST(FAssetImportTests, CombinedGeometryLoadsTriangleMesh)
	{
		FMeshDescription Scene;

		ASSERT_TRUE(LoadCombinedGeometry(TestDataPath("Triangle.obj"), Scene));
		ASSERT_EQ(1u, Scene.Sections.size());
		ASSERT_FALSE(Scene.PolygonGroups.empty());

		ExpectTriangleMesh(Scene.Sections[0]);
	}

	TEST(FAssetImportTests, ImportsMaterialsMultipleUVsColorsAndNodeInstances)
	{
		FMeshDescription Scene;
		ASSERT_TRUE(LoadCombinedGeometry(TestDataPath("MultiSection.gltf"), Scene));
		ASSERT_EQ(Scene.PolygonGroups.size(), 2u);
		EXPECT_EQ(Scene.PolygonGroups[0].Name, "Red");
		EXPECT_EQ(Scene.PolygonGroups[1].Name, "Blue");
		ASSERT_EQ(Scene.Sections.size(), 4u);

		for (const FMeshDescriptionSection& Mesh : Scene.Sections)
		{
			EXPECT_EQ(Mesh.Positions.size(), 3u);
			EXPECT_EQ(Mesh.Normals.size(), 3u);
			EXPECT_EQ(Mesh.Tangents.size(), 3u);
			EXPECT_EQ(Mesh.UVChannels[0].size(), 3u);
			EXPECT_EQ(Mesh.UVChannels[1].size(), 3u);
			EXPECT_TRUE(Mesh.UVChannels[2].empty());
			EXPECT_TRUE(Mesh.UVChannels[3].empty());
			ASSERT_EQ(Mesh.Colors.size(), 3u);
			ExpectVec4Eq(FVector4f(0.0f, 1.0f, 0.0f, 0.5f), Mesh.Colors[1]);
			for (size_t VertexIndex = 0; VertexIndex < Mesh.Tangents.size(); ++VertexIndex)
			{
				EXPECT_NEAR(Math::Length(FVector3f(Mesh.Tangents[VertexIndex])), 1.0f, 1.0e-5f);
				EXPECT_NEAR(
					Math::Dot(Mesh.Normals[VertexIndex], FVector3f(Mesh.Tangents[VertexIndex])), 0.0f, 1.0e-5f);
			}
		}

		EXPECT_EQ(Scene.Sections[0].SourceMaterialIndex, Scene.PolygonGroups[0].SourceMaterialIndex);
		EXPECT_EQ(Scene.Sections[1].SourceMaterialIndex, Scene.PolygonGroups[1].SourceMaterialIndex);
		ExpectVec3Eq(FVector3f(1.0f, 2.0f, 3.0f), Scene.Sections[0].Positions[0]);
		ExpectVec3Eq(FVector3f(3.0f, 2.0f, 3.0f), Scene.Sections[0].Positions[1]);
		EXPECT_EQ(Scene.Sections[2].Indices, (std::vector<uint32>{0, 2, 1}));
		EXPECT_FLOAT_EQ(Scene.Sections[2].Tangents[0].w, 1.0f);
	}

	TEST(FAssetImportTests, RejectsSkeletalOrAnimatedGltfBeforeProducingStaticOutputs)
	{
		const std::filesystem::path Root =
			Durin::Testing::GetTestWorkDirectory() / "UnsupportedSceneFeatures";
		std::filesystem::create_directories(Root);
		for (const std::string_view Feature : {"skins", "animations"})
		{
			SCOPED_TRACE(Feature);
			const std::filesystem::path Path = Root / std::format("{}.gltf", Feature);
			std::ofstream Stream(Path, std::ios::trunc);
			ASSERT_TRUE(Stream.is_open());
			Stream << std::format(
				R"({{"asset":{{"version":"2.0"}},"materials":[{{"name":"MustNotPublish"}}],"{}":[]}})",
				Feature);
			Stream.close();

			FImportedDocument Scene;
			EXPECT_FALSE(ImportDocumentFromFile(Path.generic_string(), Scene));
			EXPECT_TRUE(Scene.Meshes.empty());
			EXPECT_TRUE(Scene.Materials.empty());
			EXPECT_TRUE(Scene.Nodes.empty());
			EXPECT_TRUE(std::ranges::any_of(Scene.Diagnostics, [](const FSceneImportDiagnostic& Diagnostic) {
				return Diagnostic.Severity == EImportDiagnosticSeverity::Error
					&& Diagnostic.Category == ESceneImportDiagnosticCategory::UnsupportedFeature;
			}));
		}
	}

	TEST(FAssetImportTests, MaterialSlotFixturesCharacterizeNamesOrderAndSourceIndices)
	{
		struct FCase
		{
			std::string FileName;
			std::vector<std::string> MaterialNames;
			std::vector<uint32> PrimitiveMaterialIndices;
			std::vector<FMeshPolygonGroup> ExpectedSlots;
		};
		const std::vector<FCase> Cases = {
			{"Base.gltf", {"Red", "Blue"}, {0, 1}, {{"Red", 0}, {"Blue", 1}}},
			{"Reordered.gltf", {"Blue", "Red"}, {0, 1}, {{"Blue", 0}, {"Red", 1}}},
			{"Renamed.gltf", {"Crimson", "Blue"}, {0, 1}, {{"Crimson", 0}, {"Blue", 1}}},
			{"Duplicate.gltf", {"Shared", "Shared"}, {0, 1}, {{"Shared", 0}, {"Shared_1", 1}}},
			{"Added.gltf", {"Red", "Green", "Blue"}, {0, 1, 2}, {{"Red", 0}, {"Green", 1}, {"Blue", 2}}},
			{"Removed.gltf", {"Blue"}, {0}, {{"Blue", 0}}},
			{"Filtered.gltf", {"Unused", "Red", "Blue"}, {1, 2}, {{"Red", 1}, {"Blue", 2}}},
			{"UnusedDuplicate.gltf", {"Shared", "Shared", "Red"}, {1, 2}, {{"Shared", 1}, {"Red", 2}}},
			{"ExactNames.gltf", {"", " red ", "Red"}, {0, 1, 2}, {{"Material_0", 0}, {" red ", 1}, {"Red", 2}}},
		};

		for (const FCase& Case : Cases)
		{
			SCOPED_TRACE(Case.FileName);
			const std::filesystem::path Fixture = WriteMaterialSlotFixture(
				Case.FileName, Case.MaterialNames, Case.PrimitiveMaterialIndices);
			FMeshDescription Scene;
			ASSERT_TRUE(LoadCombinedGeometry(Fixture.generic_string(), Scene));
			ASSERT_EQ(Scene.PolygonGroups.size(), Case.ExpectedSlots.size());
			for (size_t Index = 0; Index < Case.ExpectedSlots.size(); ++Index)
			{
				EXPECT_EQ(Scene.PolygonGroups[Index].Name, Case.ExpectedSlots[Index].Name);
				EXPECT_EQ(Scene.PolygonGroups[Index].SourceMaterialIndex, Case.ExpectedSlots[Index].SourceMaterialIndex);
				EXPECT_EQ(Scene.PolygonGroups[Index].SourceName, Case.MaterialNames[Case.PrimitiveMaterialIndices[Index]]);
			}
		}
	}

	TEST(FAssetImportTests, SceneMaterialContractFixturesRemainImportable)
	{
		struct FCase
		{
			std::string FileName;
			size_t ExpectedMeshCount;
			std::vector<std::string> ExpectedUsedMaterialNames;
		};
		const std::vector<FCase> Cases = {
			{"StaticModelMaterials/MaterialContract.gltf", 3, {"Shared", "Shared_1", "Blend"}},
			{"StaticModelMaterials/DataUriImage.gltf", 1, {"DataUri"}},
			{"StaticModelMaterials/EmbeddedImage.glb", 1, {"Embedded"}},
			{"StaticModelMaterials/OptionalExtension.gltf", 1, {"OptionalExtension"}},
			{"StaticModelMaterials/PhongMaterial.fbx", 1, {"phong1"}},
		};

		for (const FCase& Case : Cases)
		{
			SCOPED_TRACE(Case.FileName);
			FMeshDescription Scene;
			ASSERT_TRUE(LoadCombinedGeometry(TestDataPath(Case.FileName), Scene));
			ASSERT_EQ(Scene.Sections.size(), Case.ExpectedMeshCount);
			ASSERT_EQ(Scene.PolygonGroups.size(), Case.ExpectedUsedMaterialNames.size());
			for (size_t Index = 0; Index < Case.ExpectedUsedMaterialNames.size(); ++Index)
			{
				EXPECT_EQ(Scene.PolygonGroups[Index].Name, Case.ExpectedUsedMaterialNames[Index]);
			}
		}
	}

	TEST(FAssetImportTests, GltfPrimitiveProjectionPreservesMaterialsAcrossNodeInstances)
	{
		FMeshDescription Scene;
		ASSERT_TRUE(LoadCombinedGeometry(
			TestDataPath("StaticModelMaterials/PrimitiveProjection.gltf"), Scene));

		ASSERT_EQ(Scene.Sections.size(), 4u);
		const std::array<uint32, 4> ExpectedInstanceMaterials = {1, 2, 0, 1};
		for (size_t Index = 0; Index < ExpectedInstanceMaterials.size(); ++Index)
		{
			EXPECT_EQ(Scene.Sections[Index].SourceMaterialIndex, ExpectedInstanceMaterials[Index]);
		}

		ASSERT_EQ(Scene.PolygonGroups.size(), 3u);
		EXPECT_EQ(Scene.PolygonGroups[0].Name, "Zero");
		EXPECT_EQ(Scene.PolygonGroups[0].SourceMaterialIndex, 0u);
		EXPECT_EQ(Scene.PolygonGroups[1].Name, "One");
		EXPECT_EQ(Scene.PolygonGroups[1].SourceMaterialIndex, 1u);
		EXPECT_EQ(Scene.PolygonGroups[2].Name, "Two");
		EXPECT_EQ(Scene.PolygonGroups[2].SourceMaterialIndex, 2u);
		EXPECT_TRUE(std::ranges::none_of(
			Scene.PolygonGroups,
			[](const FMeshPolygonGroup& Slot) { return Slot.SourceName == "Unused"; }));
	}

	TEST(FAssetImportTests, DocumentSeparatesSourceResourcesFromInstances)
	{
		FImportedDocument Document;
		ASSERT_TRUE(ImportDocumentFromFile(TestDataPath("StaticModelMaterials/ResourceInstances.gltf"), Document));
		ASSERT_EQ(Document.Meshes.size(), 2u);
		ASSERT_EQ(Document.Meshes[0].Primitives.size(), 2u);
		ASSERT_EQ(Document.Meshes[1].Primitives.size(), 1u);
		EXPECT_EQ(Document.Meshes[0].SourceName, "TwoThenZero");
		EXPECT_EQ(Document.Meshes[0].Primitives[0].SourceMaterialIndex, 2u);
		EXPECT_EQ(Document.Meshes[0].Primitives[1].SourceMaterialIndex, 0u);
		EXPECT_EQ(Document.Meshes[1].Primitives[0].SourceMaterialIndex, 1u);
		const auto& Primitive = Document.Meshes[0].Primitives[0];
		ExpectVec3Eq({0, 0, 0}, Primitive.Positions[0]);
		ExpectVec3Eq({1, 0, 0}, Primitive.Positions[1]);
		ExpectVec3Eq({0, 1, 0}, Primitive.Positions[2]);
		ExpectVec2Eq({0, 0}, Primitive.UVChannels[0][0]);
		ExpectVec2Eq({1, 0}, Primitive.UVChannels[0][1]);
		ExpectVec2Eq({0, 1}, Primitive.UVChannels[0][2]);
		ASSERT_EQ(Document.Nodes.size(), 4u);
		EXPECT_EQ(Document.Nodes[1].MeshIndices, (std::vector<uint32>{0}));
		EXPECT_EQ(Document.Nodes[2].MeshIndices, Document.Nodes[1].MeshIndices);
		EXPECT_EQ(Document.Nodes[1].ParentNodeIndex, 0);
		ExpectVec3Eq({11, 22, 33}, FVector3f(Document.Nodes[1].GlobalTransform[3]));
		ExpectVec3Eq({1, 2, 3}, FVector3f(Document.Nodes[1].LocalTransform[3]));
		ASSERT_EQ(Document.Scenes.size(), 2u);
		EXPECT_EQ(Document.Scenes[0].RootNodeIndices, (std::vector<uint32>{0}));
		EXPECT_EQ(Document.Scenes[1].RootNodeIndices, (std::vector<uint32>{3}));
	}

	TEST(FAssetImportTests, DocumentConjugatesTransformsAndConvertsLocalGeometryOnce)
	{
		FImportedDocument Document;
		const auto Options = MakeYUpNegativeZForwardOptions();
		ASSERT_TRUE(ImportDocumentFromFile(TestDataPath("StaticModelMaterials/ResourceInstances.gltf"), Document, Options));
		const auto& Primitive = Document.Meshes[0].Primitives[0];
		ExpectVec3Eq({0, 0, 0}, Primitive.Positions[0]);
		ExpectVec3Eq({0, 1, 0}, Primitive.Positions[1]);
		ExpectVec3Eq({0, 0, 1}, Primitive.Positions[2]);
		ExpectVec3Eq({-1, 0, 0}, Primitive.Normals[0]);
		EXPECT_EQ(Primitive.Indices, (std::vector<uint32>{0, 2, 1}));
		const auto& Transform = Document.Nodes[1].GlobalTransform;
		ExpectVec3Eq({-33, 11, 22}, FVector3f(Transform * FVector4f(Primitive.Positions[0], 1)));
		ExpectVec3Eq({-33, 9, 22}, FVector3f(Transform * FVector4f(Primitive.Positions[1], 1)));
		ExpectVec3Eq({-33, 11, 25}, FVector3f(Transform * FVector4f(Primitive.Positions[2], 1)));
	}

	TEST(FAssetImportTests, DocumentRejectsMalformedHierarchyAndUnsupportedPrimitives)
	{
		const auto Directory = Durin::Testing::CreateTestFixtureDirectory("DocumentFailures");
		for (const auto Case : {"cycle", "multiple-parent", "sparse", "morph", "line", "matrix-trs", "bad-material"})
		{
			SCOPED_TRACE(Case);
			FJsonDocument Source;
			ASSERT_TRUE(Source.LoadFromFile(TestDataPath("StaticModelMaterials/ResourceInstances.gltf")));
			auto Root = Source.GetMutableRoot();
			Root.GetRef("buffers").GetRef(size_t(0)).SetChildValue("uri", "Triangle.bin");
			std::filesystem::copy_file(TestDataPath("StaticModelMaterials/Triangle.bin"),
				Directory / "Triangle.bin", std::filesystem::copy_options::overwrite_existing);
			const std::string_view Name(Case);
			if (Name == "cycle") Root.GetRef("nodes").GetRef(size_t(1)).AddArray("children").AppendValue(uint32(0));
			if (Name == "multiple-parent") Root.GetRef("nodes").GetRef(size_t(2)).AddArray("children").AppendValue(uint32(1));
			if (Name == "sparse") Root.GetRef("accessors").GetRef(size_t(0)).AddObject("sparse");
			if (Name == "morph") Root.GetRef("meshes").GetRef(size_t(0)).GetRef("primitives").GetRef(size_t(0)).AddArray("targets");
			if (Name == "line") Root.GetRef("meshes").GetRef(size_t(0)).GetRef("primitives").GetRef(size_t(0)).SetChildValue("mode", uint32(1));
			if (Name == "bad-material") Root.GetRef("meshes").GetRef(size_t(0)).GetRef("primitives").GetRef(size_t(0)).SetChildValue("material", uint32(99));
			if (Name == "matrix-trs") Root.GetRef("nodes").GetRef(size_t(0)).AddArray("matrix").AppendValue(1);
			const auto Path = Directory / (std::string(Name) + ".gltf");
			{ std::ofstream Stream(Path); Stream << Source.ToString(); }
			FImportedDocument Document;
			Document.Meshes.emplace_back();
			EXPECT_FALSE(ImportDocumentFromFile(Path.generic_string(), Document));
			EXPECT_TRUE(Document.Meshes.empty());
			EXPECT_TRUE(Document.Nodes.empty());
			EXPECT_TRUE(Document.Scenes.empty());
			EXPECT_TRUE(Document.Materials.empty());
			EXPECT_TRUE(Document.Images.empty());
			EXPECT_TRUE(Document.Dependencies.empty());
			ASSERT_FALSE(Document.Diagnostics.empty());
			EXPECT_EQ(Document.Diagnostics.back().Severity, EImportDiagnosticSeverity::Error);
		}
	}

	TEST(FAssetImportTests, CombinedGeometryAppliesBasisOnceToAllInstances)
	{
		const auto Options = MakeYUpNegativeZForwardOptions();
		const glm::mat3 Basis(Options.SourceToEngine);
		for (const auto File : {"StaticModelMaterials/ResourceInstances.gltf", "StaticModelMaterials/PhongMaterial.fbx"})
		{
			SCOPED_TRACE(File);
			FMeshDescription Original, Converted;
			ASSERT_TRUE(LoadCombinedGeometry(TestDataPath(File), Original));
			ASSERT_TRUE(LoadCombinedGeometry(TestDataPath(File), Converted, Options));
			ASSERT_EQ(Original.Sections.size(), Converted.Sections.size());
			for (size_t Index = 0; Index < Original.Sections.size(); ++Index)
			{
				const auto& Expected = Original.Sections[Index];
				const auto& Actual = Converted.Sections[Index];
				EXPECT_EQ(Actual.SourceMaterialIndex, Expected.SourceMaterialIndex);
				auto Indices = Expected.Indices;
				ASSERT_EQ(Indices.size() % 3, 0u);
				for (size_t I = 0; I < Indices.size(); I += 3) std::swap(Indices[I + 1], Indices[I + 2]);
				EXPECT_EQ(Actual.Indices, Indices);
				ASSERT_EQ(Actual.Positions.size(), Expected.Positions.size());
				for (size_t Vertex = 0; Vertex < Actual.Positions.size(); ++Vertex)
				{
					ExpectVec3Eq(Basis * Expected.Positions[Vertex], Actual.Positions[Vertex]);
				}
				ASSERT_EQ(Actual.Tangents.size(), Expected.Tangents.size());
				ASSERT_EQ(Actual.GetVertexInstanceCount(), Expected.GetVertexInstanceCount());
				for (size_t Vertex = 0; Vertex < Expected.GetVertexInstanceCount(); ++Vertex)
				{
					ExpectVec3Eq(Basis * Expected.Normals[Vertex], Actual.Normals[Vertex]);
					if (!Expected.Tangents.empty())
					{
						const auto& Tangent = Expected.Tangents[Vertex];
						ExpectVec4Eq(FVector4f(Basis * FVector3f(Tangent), -Tangent.w), Actual.Tangents[Vertex]);
					}
					ExpectVec2Eq(Expected.UVChannels[0][Vertex], Actual.UVChannels[0][Vertex]);
				}
			}
		}
	}

	TEST(FAssetImportTests, DocumentSelectionUsesLocalResourcesAndExplicitSceneRoots)
	{
		FImportedDocument Document;
		ASSERT_TRUE(ImportDocumentFromFile(TestDataPath("StaticModelMaterials/ResourceInstances.gltf"), Document));
		auto Local = SelectImportedMeshResource(Document, 0);
		ASSERT_TRUE(Local) << Local.error();
		ASSERT_EQ(Local->Sections.size(), 2u);
		EXPECT_EQ(Local->PolygonGroups.size(), 2u);
		ExpectVec3Eq({0, 0, 0}, Local->Sections[0].Positions[0]);
		Local->Sections[0].Positions[0].x = 42;
		ExpectVec3Eq({0, 0, 0}, Document.Meshes[0].Primitives[0].Positions[0]);
		const std::array<uint32, 1> OtherScene{1};
		const auto Combined = ExpandImportedDocument(Document, OtherScene);
		ASSERT_TRUE(Combined) << Combined.error();
		ASSERT_EQ(Combined->Sections.size(), 1u);
		EXPECT_EQ(Combined->Sections[0].SourceMaterialIndex, 1u);
		EXPECT_FALSE(SelectImportedMeshResource(Document, 99));
	}

	TEST(FAssetImportTests, FbxMaterialPartsBelongToSourceGeometryAcrossInstances)
	{
		FImportedDocument Document;
		ASSERT_TRUE(ImportDocumentFromFile(TestDataPath("StaticModelMaterials/SharedGeometry.fbx"), Document))
			<< Document.Diagnostics.back().Message;
		ASSERT_EQ(Document.Meshes.size(), 2u);
		EXPECT_TRUE(HasDiagnostic(Document, EImportDiagnosticSeverity::Warning,
			ESceneImportDiagnosticCategory::UnsupportedFeature, "Animation"));
		const auto Pair = std::ranges::find(Document.Nodes, "Pair", &FImportedTransformNode::SourceName);
		const auto Copy = std::ranges::find(Document.Nodes, "Copy", &FImportedTransformNode::SourceName);
		ASSERT_NE(Pair, Document.Nodes.end());
		ASSERT_NE(Copy, Document.Nodes.end());
		ASSERT_EQ(Pair->MeshIndices.size(), 2u);
		ASSERT_EQ(Copy->MeshIndices.size(), 1u);
		const auto Shared = Copy->MeshIndices.front();
		EXPECT_TRUE(std::ranges::contains(Pair->MeshIndices, Shared));
		EXPECT_NE(Pair->MeshIndices.front(), Pair->MeshIndices.back());
		EXPECT_EQ(Document.Meshes.front().SourceName, Document.Meshes.back().SourceName);
		const auto Geometry = SelectImportedMeshResource(Document, Shared);
		ASSERT_TRUE(Geometry);
		ASSERT_EQ(Geometry->Sections.size(), 2u);
		ASSERT_EQ(Geometry->PolygonGroups.size(), 2u);
		EXPECT_EQ(Geometry->PolygonGroups[0].SourceName, "Red");
		EXPECT_EQ(Geometry->PolygonGroups[1].SourceName, "Blue");
		const auto Combined = ExpandImportedDocument(Document);
		ASSERT_TRUE(Combined);
		EXPECT_EQ(Combined->Sections.size(), 5u);
		EXPECT_EQ(Combined->PolygonGroups.size(), 3u);
		EXPECT_EQ(Document.Materials[Combined->Sections[3].SourceMaterialIndex].SourceName, "Green");
		ExpectVec3Eq({10, 0, 0}, FVector3f(Pair->GlobalTransform[3]));
		ExpectVec3Eq({20, 0, 0}, FVector3f(Copy->GlobalTransform[3]));
	}

	TEST(FAssetImportTests, CombinedGeometryRetainsInstanceTransformsAndOrigin)
	{
		FMeshDescription Scene;
		ASSERT_TRUE(LoadCombinedGeometry(TestDataPath("StaticModelMaterials/ResourceInstances.gltf"), Scene));
		ASSERT_EQ(Scene.Sections.size(), 4u);
		const auto& Mirrored = Scene.Sections[0];
		ASSERT_EQ(Mirrored.Positions.size(), 3u);
		ExpectVec3Eq({11, 22, 33}, Mirrored.Positions[0]);
		ExpectVec3Eq({9, 22, 33}, Mirrored.Positions[1]);
		ExpectVec3Eq({11, 25, 33}, Mirrored.Positions[2]);
		EXPECT_EQ(Mirrored.Indices, (std::vector<uint32>{0, 2, 1}));
		ExpectVec3Eq({0, 0, 1}, Mirrored.Normals[0]);
		EXPECT_FLOAT_EQ(Mirrored.Tangents[0].w, -Scene.Sections[2].Tangents[0].w);
		ExpectVec3Eq({9, 20, 32}, Scene.Sections[2].Positions[0]);
		EXPECT_EQ(Scene.Sections[0].SourceMaterialIndex, 2u);
		EXPECT_EQ(Scene.Sections[1].SourceMaterialIndex, 0u);
		EXPECT_EQ(Scene.PolygonGroups.size(), 2u);
	}

	TEST(FAssetImportTests, SharedImageKeepsIndependentUsageUvAndSamplerBindings)
	{
		FImportedDocument Scene;
		ASSERT_TRUE(ImportDocumentFromFile(TestDataPath("StaticModelMaterials/SharedImageUsage.gltf"), Scene));
		ASSERT_EQ(Scene.Images.size(), 1u);
		ASSERT_EQ(Scene.Materials[0].TextureBindings.size(), 2u);
		const auto& Color = Scene.Materials[0].TextureBindings[0];
		const auto& Data = Scene.Materials[0].TextureBindings[1];
		EXPECT_EQ(Color.ImageIndex, Data.ImageIndex);
		EXPECT_EQ(Color.Semantic, EImportedTextureSemantic::BaseColor);
		EXPECT_EQ(Data.Semantic, EImportedTextureSemantic::MetallicRoughness);
		EXPECT_EQ(Color.UVChannel, 0u);
		EXPECT_EQ(Data.UVChannel, 1u);
		EXPECT_EQ(Color.Sampler.WrapU, EImportedSamplerWrap::ClampToEdge);
		EXPECT_EQ(Color.Sampler.WrapV, EImportedSamplerWrap::MirroredRepeat);
		EXPECT_EQ(Data.Sampler.WrapU, EImportedSamplerWrap::Repeat);
		EXPECT_EQ(Color.Sampler.MagFilter, EImportedSamplerFilter::Nearest);
		EXPECT_EQ(Data.Sampler.MagFilter, EImportedSamplerFilter::Linear);
	}

	TEST(FAssetImportTests, SceneGoldenSnapshotFreezesRequiredAndOptionalCases)
	{
		for (const std::string_view FileName : {
			"StaticModelMaterials/RequiredExtension.gltf",
			"StaticModelMaterials/OptionalExtension.gltf"})
		{
			SCOPED_TRACE(FileName);
			const std::filesystem::path Path = TestDataPath(FileName);
			ASSERT_TRUE(std::filesystem::is_regular_file(Path));
			EXPECT_GT(std::filesystem::file_size(Path), 0u);
		}

		FJsonDocument Contract;
		const auto Loaded = Contract.LoadFromFile(TestDataPath("StaticModelMaterials/ExpectedNormalized.json"));
		ASSERT_TRUE(Loaded) << Loaded.error().ToString();
		const FJsonNodeView Root = Contract.GetRootView();
		EXPECT_EQ(Root.GetView("contractVersion").GetInt(), 1);
		const FJsonNodeView Fixtures = Root.GetView("fixtures");
		ASSERT_TRUE(Fixtures.IsObject());
		EXPECT_EQ(Fixtures.GetView("RequiredExtension.gltf").GetView("result").GetString(), "failure");
		EXPECT_EQ(Fixtures.GetView("OptionalExtension.gltf").GetView("result").GetString(), "success");
		EXPECT_EQ(
			Fixtures.GetView("MaterialContract.gltf").GetView("usedSlots").Num(),
			3u);
		EXPECT_EQ(
			Fixtures.GetView("PrimitiveProjection.gltf").GetView("sourcePrimitiveMaterials").Num(),
			3u);
		EXPECT_EQ(
			Fixtures.GetView("PrimitiveProjection.gltf").GetView("requiredInstancedMeshMaterials").Num(),
			4u);
		EXPECT_EQ(
			Fixtures.GetView("PrimitiveProjection.gltf").GetView("importedMeshMaterials").Num(),
			4u);
		EXPECT_EQ(
			Fixtures.GetView("EmbeddedImage.glb").GetView("images").GetView(0).GetView("identity").GetString(),
			"glb-buffer-view:4");
	}

	TEST(FAssetImportTests, ImportsFrozenGltfMaterialImageAndDependencyContract)
	{
		FImportedDocument Scene;
		FMeshImportOptions Options;
		Options.RootSourcePath = "/Game/Models/MaterialContract.gltf";
		ASSERT_TRUE(ImportDocumentFromFile(
			TestDataPath("StaticModelMaterials/MaterialContract.gltf"), Scene, Options));

		ASSERT_EQ(Scene.Dependencies.size(), 3u);
		EXPECT_EQ(Scene.Dependencies[0].Role, EImportedDependencyRole::RootScene);
		EXPECT_EQ(Scene.Dependencies[0].StableIdentity, "root");
		EXPECT_EQ(Scene.Dependencies[0].SourcePath, "/Game/Models/MaterialContract.gltf");
		EXPECT_EQ(Scene.Dependencies[1].Role, EImportedDependencyRole::GeometryBuffer);
		EXPECT_EQ(Scene.Dependencies[1].StableIdentity, "buffer:Triangle.bin");
		EXPECT_EQ(Scene.Dependencies[1].SourcePath, "/Game/Models/Triangle.bin");
		EXPECT_EQ(Scene.Dependencies[2].Role, EImportedDependencyRole::Image);
		EXPECT_EQ(Scene.Dependencies[2].StableIdentity, "image:Red.png");
		EXPECT_EQ(Scene.Dependencies[2].SourcePath, "/Game/Models/Red.png");
		for (const FImportedDependency& Dependency : Scene.Dependencies)
		{
			EXPECT_GT(Dependency.ByteCount, 0u);
			EXPECT_FALSE(Dependency.ContentHash.IsZero());
		}

		ASSERT_EQ(Scene.Images.size(), 1u);
		EXPECT_EQ(Scene.Images[0].StableIdentity, "external:Red.png");
		EXPECT_EQ(Scene.Images[0].SuggestedName, "RedPixel");
		EXPECT_EQ(Scene.Images[0].Encoding, EImportedImageEncoding::Png);
		EXPECT_EQ(Scene.Images[0].EncodedByteCount, 68u);
		ASSERT_TRUE(Scene.Images[0].ExternalDependencyIndex.has_value());
		EXPECT_EQ(*Scene.Images[0].ExternalDependencyIndex, 2u);
		EXPECT_TRUE(Scene.Images[0].EmbeddedEncodedBytes.empty());

		ASSERT_EQ(Scene.Materials.size(), 4u);
		const FImportedMaterial& Shared = Scene.Materials[0];
		EXPECT_EQ(Shared.SourceName, "Shared");
		ExpectVec4Eq({0.8f, 0.6f, 0.4f, 0.5f}, Shared.BaseColorFactor);
		EXPECT_FLOAT_EQ(Shared.MetallicFactor, 0.25f);
		EXPECT_FLOAT_EQ(Shared.RoughnessFactor, 0.75f);
		EXPECT_TRUE(Shared.bDoubleSided);
		ASSERT_EQ(Shared.TextureBindings.size(), 1u);
		const FImportedTextureBinding& SharedColor = Shared.TextureBindings[0];
		EXPECT_EQ(SharedColor.Semantic, EImportedTextureSemantic::BaseColor);
		EXPECT_EQ(SharedColor.ImageIndex, 0u);
		EXPECT_EQ(SharedColor.UVChannel, 1u);
		ExpectVec2Eq({0.1f, 0.2f}, SharedColor.Offset);
		ExpectVec2Eq({2.0f, 3.0f}, SharedColor.Scale);
		EXPECT_EQ(SharedColor.Sampler.MinFilter, EImportedSamplerFilter::LinearMipmapLinear);
		EXPECT_EQ(SharedColor.Sampler.MagFilter, EImportedSamplerFilter::Linear);
		EXPECT_EQ(SharedColor.Sampler.WrapU, EImportedSamplerWrap::Repeat);
		EXPECT_EQ(SharedColor.Sampler.WrapV, EImportedSamplerWrap::Repeat);

		const FImportedMaterial& Masked = Scene.Materials[1];
		EXPECT_EQ(Masked.SourceName, "Shared");
		EXPECT_EQ(Masked.AlphaMode, EImportedAlphaMode::Mask);
		EXPECT_FLOAT_EQ(Masked.AlphaCutoff, 0.33f);
		ASSERT_EQ(Masked.TextureBindings.size(), 1u);
		EXPECT_EQ(Masked.TextureBindings[0].Sampler.MinFilter, EImportedSamplerFilter::Nearest);
		EXPECT_EQ(Masked.TextureBindings[0].Sampler.MagFilter, EImportedSamplerFilter::Nearest);
		EXPECT_EQ(Masked.TextureBindings[0].Sampler.WrapU, EImportedSamplerWrap::ClampToEdge);
		EXPECT_EQ(Masked.TextureBindings[0].Sampler.WrapV, EImportedSamplerWrap::MirroredRepeat);

		EXPECT_EQ(Scene.Materials[2].AlphaMode, EImportedAlphaMode::Blend);
		EXPECT_EQ(Scene.Materials[3].SourceName, "Unused");
		const auto Geometry = ExpandImportedDocument(Scene);
		ASSERT_TRUE(Geometry) << Geometry.error();
		ASSERT_EQ(Geometry->PolygonGroups.size(), 3u);
		EXPECT_EQ(Geometry->PolygonGroups[0].Name, "Shared");
		EXPECT_EQ(Geometry->PolygonGroups[1].Name, "Shared_1");
		EXPECT_EQ(Geometry->PolygonGroups[2].Name, "Blend");
		EXPECT_TRUE(HasDiagnostic(Scene, EImportDiagnosticSeverity::Warning,
			ESceneImportDiagnosticCategory::UnsupportedOptionalExtension, "EXT_fixture_optional"));
	}

	TEST(FAssetImportTests, ImportsFrozenEmbeddedImageForms)
	{
		for (const auto& [FileName, Identity, SuggestedName] : {
			std::tuple{"StaticModelMaterials/DataUriImage.gltf", "data-uri:0", "InlinePixel"},
			std::tuple{"StaticModelMaterials/EmbeddedImage.glb", "glb-buffer-view:4", "EmbeddedPixel"}})
		{
			SCOPED_TRACE(FileName);
			FImportedDocument Scene;
			ASSERT_TRUE(ImportDocumentFromFile(TestDataPath(FileName), Scene));
			ASSERT_EQ(Scene.Images.size(), 1u);
			EXPECT_EQ(Scene.Images[0].StableIdentity, Identity);
			EXPECT_EQ(Scene.Images[0].SuggestedName, SuggestedName);
			EXPECT_EQ(Scene.Images[0].Encoding, EImportedImageEncoding::Png);
			EXPECT_FALSE(Scene.Images[0].ExternalDependencyIndex.has_value());
			EXPECT_EQ(Scene.Images[0].EmbeddedEncodedBytes.size(), Scene.Images[0].EncodedByteCount);
			ASSERT_EQ(Scene.Dependencies.size(), 1u);
			EXPECT_EQ(Scene.Dependencies[0].Role, EImportedDependencyRole::RootScene);
		}
	}

	TEST(FAssetImportTests, RejectsRequiredExtensionAndMissingDccDependencyWithoutPartialOutput)
	{
		struct FCase
		{
			std::string FileName;
			ESceneImportDiagnosticCategory Category;
			std::string Subject;
		};
		for (const FCase& Case : {
			FCase{"StaticModelMaterials/RequiredExtension.gltf",
				ESceneImportDiagnosticCategory::UnsupportedRequiredExtension, "EXT_fixture_required"},
			FCase{"StaticModelMaterials/UnsupportedDccMaterial.fbx",
				ESceneImportDiagnosticCategory::MissingDependency, "Textures/albedo.png"}})
		{
			SCOPED_TRACE(Case.FileName);
			FImportedDocument Scene;
			EXPECT_FALSE(ImportDocumentFromFile(TestDataPath(Case.FileName), Scene));
			EXPECT_TRUE(Scene.Images.empty());
			EXPECT_TRUE(Scene.Materials.empty());
			EXPECT_TRUE(Scene.Nodes.empty());
			EXPECT_TRUE(Scene.Meshes.empty());
			EXPECT_TRUE(HasDiagnostic(Scene, EImportDiagnosticSeverity::Error, Case.Category, Case.Subject));
		}
	}

	TEST(FAssetImportTests, ReportsStructuredFallbackForUnsupportedFbxShading)
	{
		FImportedDocument Scene;
		EXPECT_FALSE(ImportDocumentFromFile(
			TestDataPath("StaticModelMaterials/UnsupportedDccMaterial.fbx"), Scene));
		EXPECT_TRUE(HasDiagnostic(
			Scene,
			EImportDiagnosticSeverity::Warning,
			ESceneImportDiagnosticCategory::UnsupportedMaterialProperty,
			"3dsMax|main|specular_map"));
		EXPECT_TRUE(HasDiagnostic(
			Scene,
			EImportDiagnosticSeverity::Error,
			ESceneImportDiagnosticCategory::MissingDependency,
			"Textures/albedo.png"));
	}

	TEST(FAssetImportTests, MapsFbxDiffuseAndOpacity)
	{
		FImportedDocument Scene;
		ASSERT_TRUE(ImportDocumentFromFile(TestDataPath("StaticModelMaterials/PhongMaterial.fbx"), Scene));
		ASSERT_FALSE(Scene.Materials.empty());
		const auto It = std::ranges::find(Scene.Materials, std::string("phong1"), &FImportedMaterial::SourceName);
		ASSERT_NE(It, Scene.Materials.end());
		ExpectVec4Eq({0.5f, 0.25f, 0.25f, 0.5f}, It->BaseColorFactor);
		EXPECT_TRUE(HasDiagnostic(Scene, EImportDiagnosticSeverity::Warning,
			ESceneImportDiagnosticCategory::UnsupportedMaterialProperty, "Phong"));
	}

	TEST(FAssetImportTests, RejectsMalformedReferenceAndMaterialBudgetBeforeAssimpPublication)
	{
		const std::filesystem::path Root =
			Durin::Testing::GetTestWorkDirectory() / "NormalizedImportFailures";
		std::filesystem::create_directories(Root);

		const std::filesystem::path InvalidReference = Root / "InvalidReference.gltf";
		{
			std::ofstream Stream(InvalidReference, std::ios::trunc);
			Stream << R"({
				"asset":{"version":"2.0"},
				"images":[],
				"textures":[{"source":12}],
				"materials":[{"pbrMetallicRoughness":{"baseColorTexture":{"index":0}}}]
			})";
		}
		FImportedDocument InvalidScene;
		EXPECT_FALSE(ImportDocumentFromFile(InvalidReference.generic_string(), InvalidScene));
		EXPECT_TRUE(InvalidScene.Images.empty());
		EXPECT_TRUE(InvalidScene.Materials.empty());
		EXPECT_TRUE(HasDiagnostic(InvalidScene, EImportDiagnosticSeverity::Error,
			ESceneImportDiagnosticCategory::InvalidReference, "material:0:baseColorTexture"));

		const std::filesystem::path OverBudget = Root / "OverBudget.gltf";
		{
			std::ofstream Stream(OverBudget, std::ios::trunc);
			Stream << R"({"asset":{"version":"2.0"},"materials":[)";
			for (uint32 Index = 0; Index <= MaxImportedSourceMaterials; ++Index)
			{
				if (Index != 0) Stream << ',';
				Stream << "{}";
			}
			Stream << "]}";
		}
		FImportedDocument OverBudgetScene;
		EXPECT_FALSE(ImportDocumentFromFile(OverBudget.generic_string(), OverBudgetScene));
		EXPECT_TRUE(OverBudgetScene.Materials.empty());
		EXPECT_TRUE(HasDiagnostic(OverBudgetScene, EImportDiagnosticSeverity::Error,
			ESceneImportDiagnosticCategory::ResourceLimitExceeded, "materials"));
	}

	TEST(FAssetImportTests, AppliesSourceCoordinateSystemToAllMeshAttributes)
	{
		FMeshDescription Scene;
		ASSERT_TRUE(LoadCombinedGeometry(TestDataPath("AsymmetricAxes.obj"), Scene, MakeYUpNegativeZForwardOptions()));
		ASSERT_EQ(Scene.Sections.size(), 1u);
		const FMeshDescriptionSection& Mesh = Scene.Sections[0];
		ASSERT_EQ(Mesh.Positions.size(), 3u);
		ASSERT_EQ(Mesh.Normals.size(), 3u);
		ASSERT_EQ(Mesh.Tangents.size(), 3u);

		ExpectVec3Eq(FVector3f(0.0f, 0.0f, 0.0f), Mesh.Positions[0]);
		ExpectVec3Eq(FVector3f(0.0f, 1.0f, 0.0f), Mesh.Positions[1]);
		ExpectVec3Eq(FVector3f(0.0f, 0.0f, 1.0f), Mesh.Positions[2]);
		for (size_t VertexIndex = 0; VertexIndex < Mesh.Positions.size(); ++VertexIndex)
		{
			ExpectVec3Eq(FVector3f(-1.0f, 0.0f, 0.0f), Mesh.Normals[VertexIndex]);
			ExpectVec3Eq(FVector3f(0.0f, 1.0f, 0.0f), FVector3f(Mesh.Tangents[VertexIndex]));
			EXPECT_FLOAT_EQ(Mesh.Tangents[VertexIndex].w, -1.0f);
		}
		EXPECT_EQ(Mesh.Indices, (std::vector<uint32>{0, 2, 1}));
	}

}
