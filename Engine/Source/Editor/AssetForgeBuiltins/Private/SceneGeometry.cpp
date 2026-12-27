#include "SceneImportInternal.h"

#include "AssetForge/Builtins/ImportedDocument.h"
#include "MeshDescription/MeshDescription.h"

namespace Durin::AssetForge::Builtins
{
	namespace
	{
		// Magnitudes only. Reflections and nonuniform instance transforms stay on the Actor.
		auto UniformMagnitude(const glm::dmat3& Linear) -> double
		{
			const double Scale = glm::length(Linear[0]);
			if (!std::isfinite(Scale) || Scale <= 0.0) return 0.0;
			for (int Axis = 1; Axis < 3; ++Axis)
				if (std::abs(glm::length(Linear[Axis]) - Scale) > Scale * 1.e-6) return 0.0;
			return Scale;
		}

		struct FMeshFrame
		{
			const FImportedTransformNode* First = nullptr;
			double CommonScale = 0.0;

			auto Include(const FImportedTransformNode& Node) -> void
			{
				const double Scale = UniformMagnitude(glm::dmat3(Node.GlobalTransform));
				if (!First)
				{
					First = &Node;
					CommonScale = Scale;
				}
				else if (std::abs(Scale - CommonScale) > CommonScale * 1.e-6) CommonScale = 0.0;
			}
		};

		auto FindPivot(const FImportedMeshResource& Mesh, const FMeshFrame& Frame, ESceneMeshPivot Mode)
			-> std::expected<FVector3, std::string>
		{
			// Some exporters leave the up-axis correction on a parent. Measure the
			// base in the first instance's orientation, then return to mesh space.
			const bool Bottom = Mode == ESceneMeshPivot::BoundsBottomCenter;
			const glm::dmat3 Basis = Bottom && Frame.First
				? glm::dmat3(Frame.First->GlobalTransform) : glm::dmat3(1.0);
			FVector3 Min(std::numeric_limits<double>::max()), Max(std::numeric_limits<double>::lowest());
			for (const auto& Primitive : Mesh.Primitives)
			{
				if (Private::IsSceneImportCancellationRequested()) return std::unexpected("Pivot calculation canceled.");
				for (const auto& Position : Primitive.Positions)
				{
					const auto Point = Basis * FVector3(Position);
					Min = glm::min(Min, Point);
					Max = glm::max(Max, Point);
				}
			}
			if (Min.x > Max.x) return std::unexpected("Cannot determine the pivot of an empty mesh.");
			auto Center = (Min + Max) * 0.5;
			if (Bottom) Center.z = Min.z;
			const auto Pivot = glm::inverse(Basis) * Center;
			if (!std::isfinite(glm::dot(Pivot, Pivot)))
				return std::unexpected(std::format("Invalid pivot for mesh '{}'.", Mesh.SourceName));
			return Pivot;
		}
	}

	auto PlanSceneGeometry(FAssetImportPlan& Plan, const FAssetImportOptions& Options)
		-> std::expected<void, std::string>
	{
		const auto& Geometry = Options.Geometry;
		const auto& Document = *Plan.Document;
		const auto Unit = Geometry.bConvertSceneUnit ? Document.MetersPerUnit.value_or(1.0) : 1.0;
		const double Scale = Unit * Geometry.UniformScale;
		if (!std::isfinite(Unit) || Unit <= 0 || !std::isfinite(Scale) || Scale <= 0)
			return std::unexpected("Scene units and import scale must be finite and positive.");
		if (Geometry.Pivot > ESceneMeshPivot::BoundsBottomCenter)
			return std::unexpected("Invalid mesh pivot mode.");
		const bool Adjust = Geometry.bBakeUniformScale || Geometry.Pivot != ESceneMeshPivot::Source;
		std::vector<FMeshFrame> Frames;
		if (Adjust)
		{
			if (Options.MeshMode != EAssetImportMeshMode::Split)
				return std::unexpected("Per-mesh pivot and scale baking require separate mesh outputs.");
			auto Nodes = Private::CollectSceneNodes(Document, Options.SelectedScenes);
			if (!Nodes) return std::unexpected(std::move(Nodes.error()));
			Frames.resize(Document.Meshes.size());
			for (const auto Index : *Nodes)
				for (const auto Mesh : Document.Nodes[Index].MeshIndices)
					Frames[Mesh].Include(Document.Nodes[Index]);
		}

		for (auto& Output : Plan.Outputs)
		{
			if (Output.Kind != ESceneOutputKind::StaticMesh) continue;
			auto& Transform = Output.MeshTransform;
			Transform.SceneScale = Scale;
			if (!Adjust) continue;
			const auto& Frame = Frames[Output.SourceIndex];
			if (Geometry.bBakeUniformScale && Frame.CommonScale > 0.0)
				Transform.BakedScale = Frame.CommonScale;
			if (Geometry.Pivot != ESceneMeshPivot::Source)
			{
				auto Pivot = FindPivot(Document.Meshes[Output.SourceIndex], Frame, Geometry.Pivot);
				if (!Pivot) return std::unexpected(std::move(Pivot.error()));
				Transform.Pivot = *Pivot;
			}
		}
		return {};
	}

	auto FSceneMeshTransform::ApplyToGeometry(FMeshDescription& Geometry) const -> std::expected<void, std::string>
	{
		const auto Scale = SceneScale * BakedScale;
		if (Scale == 1.0 && Pivot == FVector3(0.0)) return {};
		for (auto& Section : Geometry.Sections)
			for (auto& Position : Section.Positions)
			{
				Position = FVector3f((FVector3(Position) - Pivot) * Scale);
				if (!std::isfinite(Position.x) || !std::isfinite(Position.y) || !std::isfinite(Position.z))
					return std::unexpected("Scaled mesh position is outside the supported range.");
			}
		return {};
	}

	auto FSceneMeshTransform::PlacementMatrix(const FMatrix4f& Global) const -> FMatrix
	{
		// For M = [A,t], (A / b) * (s*b*(v-p)) + s*(A*p+t) = s*M(v).
		FMatrix Result(Global);
		Result[3] = FVector4(FVector3(Result * FVector4(Pivot, 1.0)) * SceneScale, 1.0);
		for (int Axis = 0; Axis < 3; ++Axis) Result[Axis] /= BakedScale;
		return Result;
	}
}
