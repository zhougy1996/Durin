#include "WaterZoneMesh.h"

#include "Math/Operations.h"
#include "WaterBodyComponent.h"
#include "WaterMouth.h"
#include "WaterRiverShading.h"
#include "WaterSurfaceData.h"

namespace Durin
{
	namespace
	{
		namespace Layout = WaterSurfaceData;
		static_assert(Layout::UVCount <= MaxStaticMeshUVChannels);
		constexpr uint32 MaxCoverageEdges = 128;
		constexpr uint32 MaxTriangles = 600000;
		constexpr double Tau = 6.2831853071795864769;
		constexpr double ClipEpsilon = 1.e-10;
		using FPolygon = std::vector<FVector2>;

		struct FCoverageLine
		{
			FVector2 Origin;
			FVector2 Normal;
		};

		struct FZoneBody
		{
			const DWaterBodyComponent* Body;
			const FWaterMouth* Mouth = nullptr;
			std::vector<FVector4f> Waves;
			float Steepness = 0;
			double WaveHeight = 0;
			double ElevationOrigin = 0;
		};

		struct FTileLOD
		{
			std::vector<FVector3f> Positions, Normals;
			std::vector<FVector4f> Tangents;
			std::vector<FVector4f> Colors;
			std::array<std::vector<FVector2f>, MaxStaticMeshUVChannels> UVs;
			std::vector<uint32> Indices;
			FBox Bounds;
		};

		auto FillWaves(FZoneBody& Body, const FWaterWaveSpectrum& Spectrum, FVector2 Center) -> void
		{
			Body.Steepness = Spectrum.Steepness;
			for (const auto& Wave : Spectrum.Waves)
			{
				if (Wave.Amplitude == 0.f) continue;
				const FVector2 Direction(std::cos(double(Wave.Angle)), std::sin(double(Wave.Angle)));
				const auto Phase = float(std::remainder(Wave.Wavenumber * Math::Dot(Direction, Center), Tau));
				Body.Waves.emplace_back(Wave.Angle, Wave.Amplitude, Wave.Wavenumber, Phase);
				Body.WaveHeight += std::abs(Wave.Amplitude);
			}
		}

		// Header, one (offset, count) per body, then distinct zone-relative spectra.
		auto PackWaterData(std::span<const FZoneBody> Bodies) -> std::vector<FVector4f>
		{
			std::vector<FVector4f> Data(Bodies.size() + 1, FVector4f(0.f));
			Data[0].x = float(Bodies.size());
			for (size_t I = 0; I < Bodies.size(); ++I)
			{
				const auto& Waves = Bodies[I].Waves;
				if (Waves.empty()) continue;
				const auto Prior = Bodies.first(I);
				const auto Found = std::ranges::find(Prior, Waves, &FZoneBody::Waves);
				if (Found != Prior.end())
				{
					Data[I + 1] = Data[1 + (Found - Prior.begin())];
					continue;
				}
				Data[I + 1] = FVector4f(float(Data.size()), float(Waves.size()), 0.f, 0.f);
				Data.insert(Data.end(), Waves.begin(), Waves.end());
			}
			return Data;
		}

		auto PartitionTriangle(FPolygon Triangle, std::span<const FCoverageLine> Lines) -> std::vector<FPolygon>
		{
			std::vector<FPolygon> Pieces;
			Pieces.push_back(std::move(Triangle));
			for (const auto& Line : Lines)
			{
				const size_t Count = Pieces.size();
				for (size_t Piece = 0; Piece < Count; ++Piece)
				{
					const auto& Current = Pieces[Piece];
					auto SignedDistance = [&](FVector2 P) { return Math::Dot(P - Line.Origin, Line.Normal); };
					const auto Distances = Current | std::views::transform(SignedDistance);
					const auto Limits = std::ranges::minmax(Distances);
					if (Limits.min >= -ClipEpsilon || Limits.max <= ClipEpsilon) continue;
					FPolygon Positive, Negative;
					for (size_t I = 0; I < Current.size(); ++I)
					{
						const auto A = Current[I], B = Current[(I + 1) % Current.size()];
						const double DA = SignedDistance(A), DB = SignedDistance(B);
						if (DA >= -ClipEpsilon) Positive.push_back(A);
						if (DA <= ClipEpsilon) Negative.push_back(A);
						if (std::min(DA, DB) < -ClipEpsilon && std::max(DA, DB) > ClipEpsilon)
						{
							const auto Crossing = A + (B - A) * (DA / (DA - DB));
							Positive.push_back(Crossing);
							Negative.push_back(Crossing);
						}
					}
					Pieces[Piece] = std::move(Positive);
					Pieces.push_back(std::move(Negative));
				}
			}
			return Pieces;
		}

		auto AppendPolygon(FTileLOD& Mesh, const FPolygon& Polygon, const FWaterBodySample& Sample,
			const FZoneBody& Body, FVector2 Center, FVector2 TileOrigin) -> void
		{
			const auto Plane = Sample.BaseNormal;
			FRiverShadingPatch Flow;
			const auto* River = Cast<DRiverBodyComponent>(Body.Body);
			const bool bHasFlow = River && River->GetShadingPatch(FVector2(Sample.BasePosition), Flow);
			const auto Start = uint32(Mesh.Positions.size());
			for (const auto XY : Polygon)
			{
				const auto WorldXY = XY + Center;
				const auto Delta = WorldXY - FVector2(Sample.BasePosition);
				const double Z = Sample.BasePosition.z - (Plane.x * Delta.x + Plane.y * Delta.y) / Plane.z;
				FWaterBodySample Vertex{.BasePosition = FVector3(WorldXY, Z), .BaseNormal = Plane};
				const auto Weight = Body.Mouth ? Body.Mouth->Evaluate(WorldXY) : FWaterMouthWeight{};
				if (Body.Mouth && Weight.Ocean > 0) Body.Mouth->BlendBase(Vertex, Weight);
				const auto N = Vertex.BaseNormal;
				const FVector4f Tangent(Math::Normalize(FVector3(1, 0, -N.x / N.z)), 1);
				const auto Bitangent = Math::Cross(N, FVector3(Tangent));
				const FVector3 P(XY - TileOrigin, Vertex.BasePosition.z - Body.ElevationOrigin);
				Mesh.Positions.emplace_back(P);
				Mesh.Normals.emplace_back(N);
				Mesh.Tangents.push_back(Tangent);
				Mesh.Colors.push_back(Body.Mouth
					? Layout::PackMouth(float(Weight.Ocean), FVector2f(Weight.Gradient)) : FVector4f(1));
				Mesh.UVs[Layout::ZoneXY].emplace_back(XY);
				const auto [DistanceTimeSpeed, FlowXY] = bHasFlow ? Flow.Evaluate(WorldXY)
					: std::pair{FVector3(0), FVector2(0)};
				const FVector3 AlongSurface(FlowXY, -(N.x * FlowXY.x + N.y * FlowXY.y) / N.z);
				auto& Wave = Mesh.UVs[Layout::SteepnessAndTravelTime].emplace_back();
				Wave[Layout::Steepness] = Body.Steepness;
				Wave[Layout::TravelTime] = float(DistanceTimeSpeed.y);
				auto& RiverData = Mesh.UVs[Layout::DistanceAndSpeed].emplace_back();
				RiverData[Layout::Distance] = float(DistanceTimeSpeed.x);
				RiverData[Layout::Speed] = float(DistanceTimeSpeed.z);
				Mesh.UVs[Layout::TangentFlow].emplace_back(
					float(Math::Dot(AlongSurface, FVector3(Tangent))), float(Math::Dot(AlongSurface, Bitangent)));
				Mesh.Bounds.AddPoint(P - FVector3(0, 0, Body.WaveHeight));
				Mesh.Bounds.AddPoint(P + FVector3(0, 0, Body.WaveHeight));
			}
			for (uint32 I = 1; I + 1 < Polygon.size(); ++I)
				Mesh.Indices.insert(Mesh.Indices.end(), {Start, Start + I, Start + I + 1});
		}

		auto FinishTile(std::array<FTileLOD, 2> Meshes) -> std::unique_ptr<FStaticMeshRenderData>
		{
			auto Data = std::make_unique<FStaticMeshRenderData>();
			Data->MaterialSlots.push_back({"Water", 0});
			Data->LODResources.resize(2);
			Data->LODVertexFactories.resize(2);
			for (uint32 I = 0; I < Meshes.size(); ++I)
			{
				auto& Mesh = Meshes[I];
				auto& LOD = Data->LODResources[I];
				const uint32 Count = uint32(Mesh.Positions.size()), IndexCount = uint32(Mesh.Indices.size());
				LOD.ScreenSize = I == 0 ? .25f : 0.f;
				LOD.VertexBuffers.PositionVertexBuffer.Init(std::move(Mesh.Positions));
				LOD.VertexBuffers.StaticMeshVertexBuffer.TangentsVertexBuffer.Init(std::move(Mesh.Normals), std::move(Mesh.Tangents));
				LOD.VertexBuffers.StaticMeshVertexBuffer.TexCoordVertexBuffer.Init(std::move(Mesh.UVs), Count, Layout::UVCount);
				LOD.VertexBuffers.ColorVertexBuffer.Init(std::move(Mesh.Colors), Count);
				LOD.VertexBuffers.Finalize(LOD.NumTexCoords, LOD.bHasColorVertexData);
				LOD.IndexBuffer.Init(std::move(Mesh.Indices));
				LOD.LocalBounds = FBox(Mesh.Bounds.Min - FVector3(.0001), Mesh.Bounds.Max + FVector3(.0001));
				LOD.Sections.push_back({.Name = "Water", .FirstIndex = 0, .IndexCount = IndexCount,
					.MinVertexIndex = 0, .MaxVertexIndex = Count - 1, .MaterialSlotIndex = 0, .LocalBounds = LOD.LocalBounds});
				Data->LocalBounds.AddPoint(LOD.LocalBounds.Min);
				Data->LocalBounds.AddPoint(LOD.LocalBounds.Max);
			}
			return Data;
		}
	}

	auto ValidateWaterZoneSettings(const FWaterZoneSettings& S) -> bool
	{
		return S.TilesPerAxis >= 1 && S.TilesPerAxis <= 16 && std::isfinite(S.TileSize)
			&& S.TileSize >= .25 && S.TileSize <= 512 && S.CellsPerTile >= 4 && S.CellsPerTile <= 32
			&& std::has_single_bit(S.CellsPerTile);
	}

	auto BuildWaterZoneMesh(const FWaterZoneSettings& S, FVector2 Center,
		std::span<const DWaterBodyComponent* const> Bodies) -> std::expected<FWaterZoneMesh, std::string>
	{
		if (!ValidateWaterZoneSettings(S) || !std::isfinite(Center.x) || !std::isfinite(Center.y))
			return std::unexpected("Water Zone requires 1–16 tiles per axis, tile size .25–512, and 4–32 power-of-two cells per tile.");
		const auto Mouths = BuildWaterMouths(Bodies);
		FWaterZoneMesh Result;
		std::vector<FZoneBody> Records;
		std::vector<FCoverageLine> Lines;
		const double HalfExtent = S.TileSize * S.TilesPerAxis * .5;
		for (auto* Body : Bodies)
		{
			const auto Spectrum = Body->GetWaveSpectrum();
			if (!Spectrum) continue;
			const auto Edges = Body->GetCoverageEdges();
			if (Edges.empty()) continue;
			FBox CoverageBounds;
			for (const auto& [A, B] : Edges)
			{
				CoverageBounds.AddPoint(FVector3(A - Center, 0));
				CoverageBounds.AddPoint(FVector3(B - Center, 0));
			}
			if (!CoverageBounds.bIsValid || CoverageBounds.Min.x > HalfExtent || CoverageBounds.Min.y > HalfExtent
				|| CoverageBounds.Max.x < -HalfExtent || CoverageBounds.Max.y < -HalfExtent) continue;
			const auto* Mouth = Mouths.Find(Body);
			FillWaves(Records.emplace_back(FZoneBody{.Body = Body, .Mouth = Mouth, .ElevationOrigin = Body->GetWorldTransform().Translation.z}),
				Mouth ? Mouth->Waves : *Spectrum, Center);
			for (const auto& [A, B] : Edges)
			{
				const FVector2 Delta = B - A;
				if (Math::Dot(Delta, Delta) <= 1.e-16) continue;
				const auto Normal = Math::Normalize(FVector2(-Delta.y, Delta.x));
				const auto Origin = A - Center;
				if (std::abs(Math::Dot(Normal, Origin)) > HalfExtent * (std::abs(Normal.x) + std::abs(Normal.y))) continue;
				Lines.push_back({Origin, Normal});
			}
		}
		if (Records.empty()) return Result;
		if (Lines.size() > MaxCoverageEdges) return std::unexpected("Water Zone coverage exceeds its edge budget.");
		const int Cells = int(S.CellsPerTile);
		const double Spacing = S.TileSize / Cells;
		std::vector<std::pair<FVector2, FVector2>> ContactBounds;
		for (const auto& Body : Records)
			if (Body.Mouth)
				for (const auto& [A, B] : Body.Mouth->ContactEdges)
					ContactBounds.emplace_back(Math::Min(A, B) - Center, Math::Max(A, B) - Center);
		uint32 TotalTriangles = 0;
		for (uint32 TileY = 0; TileY < S.TilesPerAxis; ++TileY)
		for (uint32 TileX = 0; TileX < S.TilesPerAxis; ++TileX)
		{
			const FVector2 TileOrigin = S.TileSize * FVector2(TileX, TileY) - FVector2(HalfExtent);
			const auto Point = [&](int X, int Y) { return Spacing * (FVector2(TileX, TileY) * double(Cells) + FVector2(X, Y)) - FVector2(HalfExtent); };
			std::vector<std::array<FTileLOD, 2>> Meshes(Records.size());
			auto Emit = [&](uint32 LOD, FVector2 A, FVector2 B, FVector2 C) {
				for (const auto& Polygon : PartitionTriangle({A, B, C}, Lines))
				{
					FVector2 P(0);
					for (const auto Vertex : Polygon) P += Vertex;
					P = Center + P / double(Polygon.size());
					for (size_t Body = 0; Body < Records.size(); ++Body)
					{
						if (const auto Sample = Records[Body].Body->QueryBase(P))
						{
							AppendPolygon(Meshes[Body][LOD], Polygon, *Sample, Records[Body], Center, TileOrigin);
							TotalTriangles += uint32(Polygon.size() - 2);
							break;
						}
					}
				}
			};
			const auto EmitFineCell = [&](uint32 LOD, int X, int Y) {
				const auto A = Point(X, Y), B = Point(X + 1, Y), C = Point(X + 1, Y + 1), D = Point(X, Y + 1);
				Emit(LOD, A, B, C);
				Emit(LOD, A, C, D);
			};
			for (int Y = 0; Y < Cells; ++Y)
			for (int X = 0; X < Cells; ++X) EmitFineCell(0, X, Y);

			// Body sections within a tile can choose different LODs. Both use the fine lattice at ocean contact.
			const int CoarseCells = Cells / 2;
			std::vector<uint8> FineContactCells(CoarseCells * CoarseCells);
			const auto Index = [CoarseCells](int X, int Y) { return (Y / 2) * CoarseCells + X / 2; };
			for (int Y = 0; Y < Cells; Y += 2)
			for (int X = 0; X < Cells; X += 2)
			{
				const auto Low = Point(X, Y), High = Point(X + 2, Y + 2);
				FineContactCells[Index(X, Y)] = std::ranges::any_of(ContactBounds, [&](const auto& Bound) {
					const auto& [Min, Max] = Bound;
					return Min.x <= High.x && Min.y <= High.y && Max.x >= Low.x && Max.y >= Low.y;
				});
			}
			const auto FineBorder = [&](int X, int Y) {
				return X < 0 || Y < 0 || X >= Cells || Y >= Cells || FineContactCells[Index(X, Y)] != 0;
			};
			for (int Y = 0; Y < Cells; Y += 2)
			for (int X = 0; X < Cells; X += 2)
			{
				if (FineContactCells[Index(X, Y)])
				{
					EmitFineCell(1, X, Y);
					EmitFineCell(1, X + 1, Y);
					EmitFineCell(1, X, Y + 1);
					EmitFineCell(1, X + 1, Y + 1);
					continue;
				}
				const auto A = Point(X, Y), B = Point(X + 2, Y), C = Point(X + 2, Y + 2), D = Point(X, Y + 2);
				const auto Middle = Point(X + 1, Y + 1);
				auto Edge = [&](FVector2 First, FVector2 Last, bool bBoundary) {
					if (bBoundary)
					{
						const auto Midpoint = (First + Last) * .5;
						Emit(1, Middle, First, Midpoint);
						Emit(1, Middle, Midpoint, Last);
					}
					else Emit(1, Middle, First, Last);
				};
				Edge(A, B, FineBorder(X, Y - 2));
				Edge(B, C, FineBorder(X + 2, Y));
				Edge(C, D, FineBorder(X, Y + 2));
				Edge(D, A, FineBorder(X - 2, Y));
			}
			if (TotalTriangles > MaxTriangles) return std::unexpected("Water Zone coverage exceeds its triangle budget.");
			for (size_t Body = 0; Body < Records.size(); ++Body)
			{
				if (Meshes[Body][0].Indices.empty() || Meshes[Body][1].Indices.empty()) continue;
				Result.Tiles.push_back({FVector3(Center + TileOrigin, Records[Body].ElevationOrigin), FinishTile(std::move(Meshes[Body])),
					static_cast<uint32>(Body + 1)});
			}
		}
		if (!Result.Tiles.empty()) Result.WaterData = PackWaterData(Records);
		return Result;
	}
}
