#include "AssetForge/Builtins/ImportedDocument.h"
#include "MeshDescription/MeshDescription.h"
#include "ImportedSceneInternal.h"

namespace Durin::AssetForge::Builtins
{
	auto Private::CollectMaterialSlots(std::span<const FMeshDescriptionSection> Sections) -> std::vector<uint32>
	{
		std::vector<uint32> Slots;
		for (const auto& Section : Sections) Slots.push_back(Section.SourceMaterialIndex);
		std::ranges::sort(Slots);
		Slots.erase(std::ranges::unique(Slots).begin(), Slots.end());
		return Slots;
	}

	namespace
	{
		auto MakeMeshDescription(const FImportedDocument& Document, std::vector<FMeshDescriptionSection> Sections,
			std::span<const uint32> SlotMaterials = {})
			-> std::expected<FMeshDescription, std::string>
		{
			FMeshDescription Geometry{.Sections = std::move(Sections)};
			std::unordered_map<std::string, uint32> Names;
			for (const auto Slot : Private::CollectMaterialSlots(Geometry.Sections))
			{
				if (!SlotMaterials.empty() && Slot >= SlotMaterials.size())
					return std::unexpected("Mesh section references a missing material slot.");
				const auto Index = SlotMaterials.empty() ? Slot : SlotMaterials[Slot];
				if (Index >= Document.Materials.size())
					return std::unexpected("Mesh resource references a missing source material.");
				const auto& Material = Document.Materials[Index];
				Geometry.PolygonGroups.push_back({
					Private::MakeUniqueName(Material.SourceName, Slot, Names), Slot, Material.SourceName});
			}
			return Geometry;
		}

		auto NormalizeSafe(const FVector3f& Value) -> FVector3f
		{
			const auto LengthSquared = glm::dot(Value, Value);
			return LengthSquared > 0 && std::isfinite(LengthSquared)
				? Value / std::sqrt(LengthSquared) : FVector3f(0);
		}
	}

	auto Private::TransformPrimitive(FMeshDescriptionSection& Mesh, const FMatrix4f& Transform,
		std::string& Error) -> bool
	{
		const glm::mat3 Linear(Transform);
		const float Determinant = glm::determinant(Linear);
		if (!std::isfinite(Determinant) || std::abs(Determinant) <= 1.0e-8f)
		{
			Error = "Cannot expand a mesh under a singular or nonfinite transform.";
			return false;
		}
		const auto NormalMatrix = glm::transpose(glm::inverse(Linear));
		for (auto& Position : Mesh.Positions)
		{
			Position = FVector3f(Transform * FVector4f(Position, 1));
			if (!std::isfinite(Position.x) || !std::isfinite(Position.y) || !std::isfinite(Position.z))
			{
				Error = "Combined mesh expansion produced a nonfinite position.";
				return false;
			}
		}
		for (auto& Normal : Mesh.Normals) Normal = NormalizeSafe(NormalMatrix * Normal);
		for (size_t Index = 0; Index < Mesh.Tangents.size(); ++Index)
		{
			auto& Tangent = Mesh.Tangents[Index];
			auto Direction = Linear * FVector3f(Tangent);
			if (Index < Mesh.Normals.size())
				Direction -= Mesh.Normals[Index] * glm::dot(Mesh.Normals[Index], Direction);
			Direction = NormalizeSafe(Direction);
			Tangent = FVector4f(Direction, Tangent.w * (Determinant < 0 ? -1.0f : 1.0f));
		}
		if (Mesh.Indices.size() % 3 != 0)
		{
			Error = "Source primitive does not contain triangle indices.";
			return false;
		}
		if (Determinant < 0)
			for (size_t Index = 0; Index < Mesh.Indices.size(); Index += 3)
				std::swap(Mesh.Indices[Index + 1], Mesh.Indices[Index + 2]);
		return true;
	}

	auto SelectImportedMeshResource(const FImportedDocument& Document, uint32 MeshIndex)
		-> std::expected<FMeshDescription, std::string>
	{
		if (MeshIndex >= Document.Meshes.size())
			return std::unexpected("Requested mesh resource is outside the source table.");
		const auto& Mesh = Document.Meshes[MeshIndex];
		return MakeMeshDescription(Document, Mesh.Primitives, Mesh.SlotMaterials);
	}

	auto Private::CollectSceneNodes(const FImportedDocument& Document, std::span<const uint32> SceneIndices)
		-> std::expected<std::vector<uint32>, std::string>
	{
		std::vector<uint32> Nodes;
		if (SceneIndices.empty() && !Document.Scenes.empty())
			SceneIndices = std::span{&Document.DefaultSceneIndex, size_t(1)};
		std::vector<uint32> Pending;
		for (const auto SceneIndex : SceneIndices)
		{
			if (SceneIndex >= Document.Scenes.size())
				return std::unexpected("Requested source scene is outside the source table.");
			const auto& Roots = Document.Scenes[SceneIndex].RootNodeIndices;
			Pending.insert(Pending.end(), Roots.rbegin(), Roots.rend());
		}
		std::vector<std::vector<uint32>> Children(Document.Nodes.size());
		for (uint32 Index = 0; Index < Document.Nodes.size(); ++Index)
		{
			const auto Parent = Document.Nodes[Index].ParentNodeIndex;
			if (Parent < -1 || Parent >= static_cast<int32>(Document.Nodes.size()))
				return std::unexpected("Source node has an invalid parent.");
			if (Parent >= 0) Children[Parent].push_back(Index);
		}
		std::vector<bool> Seen(Document.Nodes.size());
		while (!Pending.empty())
		{
			if (IsSceneImportCancellationRequested())
				return std::unexpected("Mesh instance expansion canceled.");
			const auto Index = Pending.back(); Pending.pop_back();
			if (Index >= Document.Nodes.size())
				return std::unexpected("Source scene references an invalid node.");
			if (Seen[Index]) continue; // Shared roots across selected scenes expand once.
			Seen[Index] = true;
			const auto& Meshes = Document.Nodes[Index].MeshIndices;
			for (const auto Mesh : Meshes)
				if (Mesh >= Document.Meshes.size())
					return std::unexpected("Source node references a missing mesh resource.");
			if (!Meshes.empty()) Nodes.push_back(Index);
			Pending.insert(Pending.end(), Children[Index].rbegin(), Children[Index].rend());
		}
		return Nodes;
	}

	auto ExpandImportedDocument(const FImportedDocument& Document, std::span<const uint32> SceneIndices,
		std::span<const uint32> MeshIndices) -> std::expected<FMeshDescription, std::string>
	{
		auto Nodes = Private::CollectSceneNodes(Document, SceneIndices);
		if (!Nodes) return std::unexpected(std::move(Nodes.error()));
		std::vector<FMeshDescriptionSection> Sections;
		for (const auto Index : *Nodes)
		{
			if (Private::IsSceneImportCancellationRequested()) return std::unexpected("Mesh instance expansion canceled.");
			const auto& Node = Document.Nodes[Index];
			for (const auto MeshIndex : Node.MeshIndices)
			{
				if (!MeshIndices.empty() && !std::ranges::contains(MeshIndices, MeshIndex)) continue;
				for (const auto& Primitive : Document.Meshes[MeshIndex].Primitives)
				{
					std::string Error;
					auto& Section = Sections.emplace_back(Primitive);
					Section.SourceMaterialIndex = Document.Meshes[MeshIndex].MaterialIndex(Primitive.SourceMaterialIndex, Node.SlotMaterials);
					if (!Private::TransformPrimitive(Section, Node.GlobalTransform, Error))
						return std::unexpected(std::move(Error));
				}
			}
		}
		return MakeMeshDescription(Document, std::move(Sections));
	}
}
