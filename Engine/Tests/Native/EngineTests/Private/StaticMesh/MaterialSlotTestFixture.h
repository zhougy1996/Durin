#pragma once

#include "CoreMinimal.h"
#include "AssetForge/Builtins/StaticMeshImport.h"
#include "StaticMesh/StaticMesh.h"
#include "StaticMesh/StaticMeshBuild.h"
#include "StaticMeshFactoryTestSupport.h"
#include <gtest/gtest.h>

namespace
{
	auto ReplaceAll(std::string& Text, std::string_view From, std::string_view To) -> void
	{
		size_t Offset = 0;
		while ((Offset = Text.find(From, Offset)) != std::string::npos)
		{
			Text.replace(Offset, From.size(), To);
			Offset += To.size();
		}
	}

	auto WriteStaticMeshSlotVariant(
		const std::filesystem::path& Path,
		std::string_view MaterialDeclarations,
		std::optional<std::pair<std::string_view, std::string_view>> PrimitiveReplacement = std::nullopt,
		bool bReplaceLastOnly = false,
		std::optional<uint32> AppendedMaterialIndex = std::nullopt) -> void
	{
		std::ifstream Input(std::filesystem::path(DURIN_TEST_DATA_DIR) / "MultiSection.gltf");
		ASSERT_TRUE(Input.is_open());
		std::string Text((std::istreambuf_iterator<char>(Input)), std::istreambuf_iterator<char>());
		const size_t MaterialsBegin = Text.find("\"materials\": [");
		const size_t MaterialsEnd = Text.find("],", MaterialsBegin);
		ASSERT_NE(MaterialsBegin, std::string::npos);
		ASSERT_NE(MaterialsEnd, std::string::npos);
		const size_t ContentBegin = Text.find('[', MaterialsBegin) + 1;
		Text.replace(ContentBegin, MaterialsEnd - ContentBegin, MaterialDeclarations);
		if (PrimitiveReplacement)
		{
			if (bReplaceLastOnly)
			{
				const size_t Offset = Text.rfind(PrimitiveReplacement->first);
				ASSERT_NE(Offset, std::string::npos);
				Text.replace(Offset, PrimitiveReplacement->first.size(), PrimitiveReplacement->second);
			}
			else
			{
				ReplaceAll(Text, PrimitiveReplacement->first, PrimitiveReplacement->second);
			}
		}
		if (AppendedMaterialIndex)
		{
			const size_t PrimitiveBegin = Text.find("{ \"attributes\"");
			const size_t PrimitiveEnd = Text.find('\n', PrimitiveBegin);
			ASSERT_NE(PrimitiveBegin, std::string::npos);
			ASSERT_NE(PrimitiveEnd, std::string::npos);
			std::string Primitive = Text.substr(PrimitiveBegin, PrimitiveEnd - PrimitiveBegin);
			if (!Primitive.empty() && Primitive.back() == ',') Primitive.pop_back();
			const size_t MaterialOffset = Primitive.rfind("\"material\": ");
			ASSERT_NE(MaterialOffset, std::string::npos);
			const size_t ValueOffset = MaterialOffset + std::string_view("\"material\": ").size();
			Primitive.replace(ValueOffset, 1, std::to_string(*AppendedMaterialIndex));
			const size_t PrimitivesEnd = Text.find("\n      ]", PrimitiveEnd);
			ASSERT_NE(PrimitivesEnd, std::string::npos);
			Text.insert(PrimitivesEnd, ",\n        " + Primitive);
		}
		std::ofstream Output(Path, std::ios::trunc);
		ASSERT_TRUE(Output.is_open());
		Output << Text;
		ASSERT_TRUE(Output.good());
	}

	// Exercise authored source rebuilds independently of one-time model import receipts.
	auto RebuildMaterialSlotFixture(Durin::DStaticMesh& Mesh,
		const std::filesystem::path& SourcePath) -> ::testing::AssertionResult
	{
		using namespace Durin;
		const auto Imported = AssetForge::Builtins::CreateTransientStaticMeshFromFile(
			SourcePath.generic_string(), nullptr, FGuid::NewGuid().ToString());
		if (!Imported) return ::testing::AssertionFailure()
			<< Imported.error();
		const auto Source = (*Imported)->GetSource();
		(*Imported)->BlockOnAnyAsyncBuild();
		MarkAsGarbage(*Imported);
		const auto Geometry = Source.AcquireGeometry();
		if (!Geometry) return ::testing::AssertionFailure() << FormatStaticMeshSourceError(Geometry.error());
		auto Slots = AssetForge::Builtins::ReconcileStaticMeshMaterialSlots(
			Mesh.GetMaterialSlots(), (*Geometry)->PolygonGroups);
		const auto Built = Mesh.BuildFromSource(EStaticMeshBuildMode::Synchronous,
			{.Source = Source, .PreparedMaterialSlots = std::move(Slots)});
		if (!Built)
		{
			auto Failure = ::testing::AssertionFailure();
			Failure << Built.error();
			return Failure;
		}
		return ::testing::AssertionSuccess();
	}
}
