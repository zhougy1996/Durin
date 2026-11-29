#include "RoadPartitionSurface.h"

#if DURIN_WITH_EDITORONLY_DATA
#include "RoadPreviewIntervals.h"
#include "Actors/StaticMeshActor.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/Level.h"
#include "StaticMesh/StaticMeshCompilation.h"
#include "StaticMesh/StaticMeshGeometry.h"
#include "StaticMesh/StaticMeshResources.h"
#include "Materials/MaterialInterface.h"
#include "Serialization/BinaryFormat.h"

namespace Durin::RoadNet
{
	namespace
	{
		struct FVertex
		{
			FVector3 Position, Normal;
			FVector4 Tangent, Color;
			std::array<FVector2, MaxStaticMeshUVChannels> UV{};
		};

		FVertex Interpolate(const FVertex& A, const FVertex& B, double T)
		{
			FVertex V{glm::mix(A.Position, B.Position, T), glm::mix(A.Normal, B.Normal, T),
				glm::mix(A.Tangent, B.Tangent, T), glm::mix(A.Color, B.Color, T)};
			for (size_t I = 0; I < V.UV.size(); ++I) V.UV[I] = glm::mix(A.UV[I], B.UV[I], T);
			return V;
		}

		// Sutherland-Hodgman in world XY. Snap the cut coordinate exactly to the shared plane.
		void Clip(std::vector<FVertex>& Polygon, int Axis, double Plane, bool KeepAbove)
		{
			if (Polygon.empty()) return;
			std::vector<FVertex> Result;
			auto Previous = Polygon.back();
			for (const auto& Current : Polygon)
			{
				const double A = Previous.Position[Axis] - Plane, B = Current.Position[Axis] - Plane;
				if ((A < 0. && B > 0.) || (A > 0. && B < 0.))
				{
					auto Cut = Interpolate(Previous, Current, A / (A - B));
					Cut.Position[Axis] = Plane;
					Result.push_back(Cut);
				}
				if (KeepAbove ? B >= 0. : B <= 0.) Result.push_back(Current);
				Previous = Current;
			}
			Polygon = std::move(Result);
		}

		struct FTriangle
		{
			std::array<FVertex, 3> Vertices;
			uint32 Slot;
			FBox Bounds;
		};

		struct FBakedRoadSurface
		{
			FName Name;
			FBox Bounds;
			std::vector<FTriangle> Triangles;
			std::vector<FMeshMaterialSlotDefinition> Slots;
			uint32 UVCount;
			bool HasColors;

			FWorldPartitionFragment Cut(const FPartitionBounds& Cell) const
			{
				FMeshDescription Geometry;
				for (const auto& Slot : Slots)
				{
					Geometry.PolygonGroups.push_back({Slot.Name.ToString(), Slot.SourceMaterialIndex, Slot.SourceName});
					auto& Section = Geometry.Sections.emplace_back();
					Section.Name = Slot.Name.ToString();
					Section.SourceMaterialIndex = Slot.SourceMaterialIndex;
				}
				const FVector3 Origin(Cell.Min, Bounds.Min.z);
				FBox LocalBounds;
				for (const auto& Tri : Triangles)
				{
					if (Tri.Bounds.Max.x < Cell.Min.x || Tri.Bounds.Min.x > Cell.Max.x
						|| Tri.Bounds.Max.y < Cell.Min.y || Tri.Bounds.Min.y > Cell.Max.y) continue;
					// A face lying exactly on an internal plane belongs to the positive-side cell.
					if ((Tri.Bounds.Min.x == Cell.Max.x && Cell.Max.x < Bounds.Max.x)
						|| (Tri.Bounds.Min.y == Cell.Max.y && Cell.Max.y < Bounds.Max.y)) continue;
					std::vector<FVertex> Polygon(Tri.Vertices.begin(), Tri.Vertices.end());
					for (int Axis = 0; Axis < 2; ++Axis)
					{
						Clip(Polygon, Axis, Cell.Min[Axis], true);
						Clip(Polygon, Axis, Cell.Max[Axis], false);
					}
					auto& Section = Geometry.Sections[Tri.Slot];
					for (size_t I = 2; I < Polygon.size(); ++I)
					{
						const auto Cross = glm::cross(Polygon[I-1].Position - Polygon[0].Position,
							Polygon[I].Position - Polygon[0].Position);
						if (glm::dot(Cross, Cross) <= 1.e-20) continue;
						for (size_t Index : {size_t(0), I-1, I})
						{
							const auto& V = Polygon[Index];
							Section.Indices.push_back(static_cast<uint32>(Section.Positions.size()));
							Section.Positions.emplace_back(V.Position - Origin);
							LocalBounds.AddPoint(FVector3(Section.Positions.back()));
							Section.Normals.emplace_back(V.Normal);
							Section.Tangents.emplace_back(V.Tangent);
							for (uint32 UV = 0; UV < UVCount; ++UV) Section.UVChannels[UV].emplace_back(V.UV[UV]);
							if (HasColors) Section.Colors.emplace_back(V.Color);
						}
					}
				}
				if (!LocalBounds.bIsValid) return {};
				std::erase_if(Geometry.Sections, [](const auto& Section){ return Section.Indices.empty(); });
				FStaticMeshSource Source;
				if (const auto Initialized = Source.Initialize(std::move(Geometry)); !Initialized)
					throw std::runtime_error(FormatStaticMeshSourceError(Initialized.error()));
				FBinaryWriter Key;
				Key.WriteString("road-surface/1");
				Key.WriteString(Name.ToString());
				Key.WriteHash128(Source.GetIdentity());
				Key.WriteDouble(Origin.x);
				Key.WriteDouble(Origin.y);
				Key.WriteDouble(Origin.z);
				for (const auto& Slot : Slots)
					Key.WriteString(Slot.DefaultMaterial ? Slot.DefaultMaterial->GetObjectPath() : "");
				return {FXxHash128::HashBuffer(Key.GetBytes()), [Source, Slots = Slots, Name = Name, LocalBounds, Origin](DLevel& Level)
				{
					auto* Actor = Level.SpawnActor<AStaticMeshActor>(Name);
					if (!Actor) throw std::runtime_error("Cannot place partitioned road surface.");
					// Keep immutable geometry beside the source World. Streaming duplicates the World
					// and its actors; each instance borrows the prepared mesh from the cell owner.
					auto* CellOwner = Level.GetOuter()->GetOuter();
					auto* Mesh = NewObject<DStaticMesh>(CellOwner, FName(Name.ToString() + "_Surface"));
					const auto Norm = GetStaticMeshPositionNormalization(LocalBounds, Mesh->GetNormalizedSize());
					if (!Norm) throw std::runtime_error("Invalid clipped road mesh bounds.");
					const auto Built = Mesh->BuildFromSource(EStaticMeshBuildMode::Synchronous,
						{.Source = Source, .PreparedMaterialSlots = Slots, .bMarkPackageDirty = false});
					if (!Built) throw std::runtime_error(Built.error());
					FTransform Transform;
					Transform.Translation = Origin + FVector3(Norm->Center);
					Transform.Scale3D = FVector3(1. / Norm->Scale);
					if (!Actor->SetActorTransform(Transform)) throw std::runtime_error("Cannot place clipped road mesh.");
					Actor->GetStaticMeshComponent()->SetStaticMesh(Mesh);
					Actor->GetStaticMeshComponent()->SetCollisionEnabled(ECollisionEnabled::NoCollision);
				}};
			}
		};
	}

	auto PrepareRoadSurface(const ARoadNetActor& Host, DStaticMesh& Mesh) -> FWorldPartitionFragmentSource
	{
		Mesh.FinishCompilation();
		// Headless Cook can load the authored mesh without scheduling an editor preview build.
		if (!Mesh.GetRenderData())
			if (auto Built = Mesh.Build(EStaticMeshBuildMode::Synchronous, {.bMarkPackageDirty = false}); !Built)
				throw std::runtime_error("Cannot build road preview mesh " + Mesh.GetObjectPath() + ": " + Built.error());
		const auto& LOD = Mesh.GetRenderData()->LODResources.at(0);
		const auto& Buffers = LOD.VertexBuffers;
		const auto Positions = Buffers.PositionVertexBuffer.GetPositions();
		const auto& Basis = Buffers.StaticMeshVertexBuffer.TangentsVertexBuffer;
		const auto UV = Buffers.StaticMeshVertexBuffer.TexCoordVertexBuffer.GetTexCoords();
		const auto Colors = Buffers.ColorVertexBuffer.GetColors();
		const auto Placement = Host.GetActorTransform();
		auto Surface = std::make_shared<FBakedRoadSurface>();
		Surface->Name = Host.GetFName();
		Surface->Slots.assign(Mesh.GetMaterialSlots().begin(), Mesh.GetMaterialSlots().end());
		Surface->UVCount = LOD.NumTexCoords;
		Surface->HasColors = LOD.bHasColorVertexData;
		std::vector<FRoadPreviewInterval> Intervals;
		std::vector<std::shared_ptr<const FRoadAlignment>> Alignments;
		BuildRoadPreviewIntervals(*Host.GetRoadNet(), LOD.LocalBounds, Intervals, Alignments);
		for (const auto& Interval : Intervals)
		{
			std::vector<FVertex> Vertices;
			for (size_t I = 0; I < Positions.size(); ++I)
			{
				const FVector3 P(Positions[I]);
				const auto& T = Basis.GetTangents()[I];
				const auto Frame = FSplineMeshDeformer::DeformTangentBasis(Interval.Params, P, Basis.GetNormals()[I], FVector3(T), T.w);
				auto& V = Vertices.emplace_back();
				V.Position = Placement.Translation + Placement.Rotation * FSplineMeshDeformer::DeformPosition(Interval.Params, P);
				V.Normal = Placement.Rotation * Frame.Normal;
				V.Tangent = FVector4(Placement.Rotation * Frame.Tangent, Frame.Handedness);
				V.Color = Surface->HasColors ? Colors[I] : FVector4f(1.f);
				for (uint32 Channel = 0; Channel < LOD.NumTexCoords; ++Channel) V.UV[Channel] = UV[Channel][I];
			}
			for (const auto& Section : LOD.Sections)
				for (uint32 I = 0; I < Section.IndexCount; I += 3)
				{
					auto& Tri = Surface->Triangles.emplace_back();
					Tri.Slot = Section.MaterialSlotIndex;
					for (uint32 K = 0; K < 3; ++K)
					{
						auto& V = Tri.Vertices[K] = Vertices.at(LOD.IndexBuffer.GetIndices()[Section.FirstIndex + I + K]);
						Tri.Bounds.AddPoint(V.Position);
						Surface->Bounds.AddPoint(V.Position);
					}
				}
		}
		if (!Surface->Bounds.bIsValid) throw std::runtime_error("Empty road surface.");
		return {{FVector2(Surface->Bounds.Min), FVector2(Surface->Bounds.Max)},
			[Surface](const FPartitionBounds& Cell){ return Surface->Cut(Cell); }};
	}
}
#else
namespace Durin::RoadNet
{
	auto PrepareRoadSurface(const ARoadNetActor&, DStaticMesh&) -> FWorldPartitionFragmentSource
	{ throw std::runtime_error("Road surface generation requires mesh authoring data."); }
}
#endif
