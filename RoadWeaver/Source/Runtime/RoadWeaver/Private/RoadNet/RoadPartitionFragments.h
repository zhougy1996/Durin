#pragma once

#include "WorldPartition/WorldPartitionCook.h"
#include "RoadNet/RoadNetActor.h"
#include "Engine/Level.h"
#include "DObject/Archive.h"
#include "DObject/Property.h"
#include "DObject/Class.h"
#include "Serialization/BinaryFormat.h"
#include "StaticMesh/StaticMesh.h"

namespace Durin::RoadNet
{
	// Produces road geometry for an engine-selected intersection. The qualification
	// road is straight and aligned to X. Its full width must fit a grid row.
	class FRoadPartitionFragments final : public IWorldPartitionFragmentProvider
	{
	public:
		auto Supports(const AActor& Actor) const -> bool override { return Actor.IsA(ARoadNetActor::StaticClass()); }

		auto GetWorldBounds(const AActor& Actor) const -> FPartitionBounds override
		{
			const auto& Host = static_cast<const ARoadNetActor&>(Actor);
			const auto* Net = Host.GetRoadNet();
			if (!Net || !Host.PreviewMesh || Net->GetDefinition().Planet.bRadialUp
				|| Net->GetRoads().size() != 1 || !Net->GetJunctions().empty())
				throw std::runtime_error("Road partitioning requires one planar road and preview mesh.");
			const auto& Road = Net->GetRoads().front();
			const auto& Points = Road.ReferenceLine.GetPoints();
			const auto Transform = Actor.GetActorTransform();
			if (Points.size() != 2 || Points.front().Position != FVector3(0.) || Points.back().Position.y != 0.
				|| Points.back().Position.z != 0. || Points.back().Position.x <= 0.
				|| Transform.Rotation != FQuatConstants::Identity || Transform.Scale3D != FVector3(1.))
				throw std::runtime_error("Road fragments require an axis-aligned +X corridor.");
			std::shared_ptr<const FRoadAlignment> Alignment;
			FRoadSample Sample;
			std::string Error;
			if (!FRoadAlignment::Build(Road, Net->GetDefinition().Planet, Alignment, Error)
				|| !Alignment->Sample(0., Sample, Error) || std::abs(Alignment->GetLengthMeters() - Points.back().Position.x) > 1.e-6)
				throw std::runtime_error("Invalid straight road: " + Error);
			FPartitionBounds B{FVector2(Transform.Translation), FVector2(Transform.Translation) + FVector2(Points.back().Position)};
			for (const auto& Lane : Sample.Lanes)
			{
				B.Min.y = std::min(B.Min.y, Transform.Translation.y + Lane.MinimumMeters);
				B.Max.y = std::max(B.Max.y, Transform.Translation.y + Lane.MaximumMeters);
			}
			return B;
		}

		auto Describe(const FWorldPartitionActorDesc& Desc, const FPartitionBounds& Intersection) const
			-> FWorldPartitionFragment override
		{
			const auto& Host = *static_cast<ARoadNetActor*>(Desc.Actor.Get());
			const auto Bounds = GetWorldBounds(Host);
			if (Intersection.Min.y != Bounds.Min.y || Intersection.Max.y != Bounds.Max.y)
				throw std::runtime_error("Lateral road clipping across grid rows is unsupported.");
			const auto* Net = Host.GetRoadNet();
			FDefinition Fragment;
			Fragment.Planet = Net->GetDefinition().Planet;
			auto& Part = Fragment.Roads.emplace_back(Net->GetRoads().front());
			const auto Placement = Host.GetActorTransform();
			const double Start = Intersection.Min.x - Placement.Translation.x;
			const double End = Intersection.Max.x - Placement.Translation.x;
			auto CutId = [&](double Station) {
				FBinaryWriter Bytes;
				Bytes.WriteGuid(Desc.ActorId);
				Bytes.WriteDouble(Station);
				const auto Hash = FXxHash128::HashBuffer(Bytes.GetBytes());
				return FGuid(uint32(Hash.HashHigh >> 32), uint32(Hash.HashHigh), uint32(Hash.HashLow >> 32), uint32(Hash.HashLow));
			};
			if (Intersection.Min.x != Bounds.Min.x) Part.StartNodeId = CutId(Start);
			if (Intersection.Max.x != Bounds.Max.x) Part.EndNodeId = CutId(End);
			Fragment.Nodes = {{.Id = Part.StartNodeId, .Position = {Start,0,0}}, {.Id = Part.EndNodeId, .Position = {End,0,0}}};
			Part.ReferenceLine.SetPoints({FSplinePoint({Start,0,0}), FSplinePoint({End,0,0})});
			std::erase_if(Part.LaneSections, [&](const FLaneSection& Section) {
				return Section.EndDistanceMeters <= Start || Section.StartDistanceMeters >= End;
			});
			std::set<FGuid> LocalLanes;
			for (auto& Section : Part.LaneSections)
			{
				Section.StartDistanceMeters = std::max(Start, Section.StartDistanceMeters) - Start;
				Section.EndDistanceMeters = std::min(End, Section.EndDistanceMeters) - Start;
				for (const auto& Lane : Section.Lanes) LocalLanes.insert(Lane.Id);
			}
			std::erase_if(Part.SectionTransitions, [&](const FSectionTransition& Transition) {
				return !LocalLanes.contains(Transition.IncomingLaneId) || !LocalLanes.contains(Transition.OutgoingLaneId);
			});

			FByteBuffer Payload;
			FObjectMemoryWriter Archive(Payload);
			for (auto* Field = FDefinition::StaticStruct()->GetChildProperties(); Field; Field = Field->GetNext())
				SerializeReflectedPropertyValue(Archive, *static_cast<FProperty*>(Field), &Fragment);
			if (Archive.IsError()) throw std::runtime_error("Cannot fingerprint RoadWeaver fragment.");
			const auto Name = Host.GetFName();
			auto* Mesh = Host.PreviewMesh.Get();
			FBinaryWriter Key;
			Key.WriteString("road-fragment/1");
			Key.WriteString(Name.ToString());
			Key.WriteString(Mesh->GetObjectPath());
			Key.WriteDouble(Placement.Translation.x);
			Key.WriteDouble(Placement.Translation.y);
			Key.WriteDouble(Placement.Translation.z);
			Key.WriteHash128(FXxHash128::HashBuffer(Payload));
			return {FXxHash128::HashBuffer(Key.GetBytes()),
				[Fragment = std::move(Fragment), Name, Mesh, Placement](DLevel& Level) {
					auto* Actor = Level.SpawnActor<ARoadNetActor>(Name);
					if (!Actor || !Actor->SetActorTransform(Placement)) throw std::runtime_error("Cannot place cell road.");
					auto* Asset = NewObject<DRoadNet>(Actor, "Fragment");
					std::string Error;
					if (!Asset->SetDefinition(Fragment, Error)) throw std::runtime_error(Error);
					Actor->RoadNet = Asset;
					Actor->PreviewMesh = Mesh;
				}};
		}
	};
}
