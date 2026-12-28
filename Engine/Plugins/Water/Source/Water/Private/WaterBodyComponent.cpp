#include "WaterBodyComponent.h"

#include "WaterRiverShading.h"
#include "WaterSubsystem.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "Math/Operations.h"
#include "DObject/Property.h"

namespace Durin
{
	namespace
	{
		auto IsFinite(FVector2 V) -> bool { return std::isfinite(V.x) && std::isfinite(V.y); }
		auto IsFinite(FVector3 V) -> bool { return IsFinite(FVector2(V)) && std::isfinite(V.z); }
		auto CrossXY(FVector2 A, FVector2 B) -> double { return A.x * B.y - A.y * B.x; }
		auto AddRing(std::span<const FVector2> Ring, std::vector<std::pair<FVector2, FVector2>>& Edges) -> void
		{
			for (size_t I = 0; I < Ring.size(); ++I) Edges.emplace_back(Ring[I], Ring[(I + 1) % Ring.size()]);
		}

		auto HasSupportedTransform(const FTransform& Transform) -> bool
		{
			const auto S = Transform.Scale3D;
			const auto Up = Math::RotateVector(Transform.Rotation, FVector3(0, 0, 1));
			return IsFinite(S) && S.x > 1.e-6 && std::abs(S.x - S.y) <= 1.e-8 * S.x
				&& std::abs(S.x - S.z) <= 1.e-8 * S.x && IsFinite(Up)
				&& Math::Length(Up - FVector3(0, 0, 1)) <= 1.e-8 && IsFinite(Transform.Translation);
		}

		auto IsValidBoundary(const FWaterBoundary& Boundary) -> bool
		{
			const auto& Vertices = Boundary.Vertices;
			if (Vertices.size() < 3 || !std::ranges::all_of(Vertices, [](FVector2 V) { return IsFinite(V); })) return false;
			double Area = 0;
			for (size_t I = 1; I + 1 < Vertices.size(); ++I)
				Area += CrossXY(Vertices[I] - Vertices[0], Vertices[I + 1] - Vertices[0]);
			return std::isfinite(Area) && Area != 0;
		}

		auto Contains(const FWaterBoundary& Boundary, FVector2 P) -> bool
		{
			const auto& Vertices = Boundary.Vertices;
			bool bInside = false;
			for (size_t I = 0, J = Vertices.size() - 1; I < Vertices.size(); J = I++)
			{
				const auto A = Vertices[J], B = Vertices[I];
				const auto Edge = B - A;
				const double Length = Math::Length(Edge);
				if (Length > 0 && std::abs(CrossXY(Edge, P - A)) <= Length * 1.e-8
					&& Math::Dot(P - A, P - B) <= 0) return true;
				if ((A.y > P.y) != (B.y > P.y) && P.x < A.x + (P.y - A.y) * Edge.x / Edge.y) bInside = !bInside;
			}
			return bInside;
		}

		auto IsValidRiver(std::span<const FWaterRiverPoint> Points) -> bool
		{
			if (Points.size() < 2) return false;
			for (const auto& Point : Points)
				if (!IsFinite(Point.Position) || !std::isfinite(Point.Width) || Point.Width <= 0
					|| !std::isfinite(Point.Speed) || Point.Speed < 0) return false;
			for (size_t I = 1; I < Points.size(); ++I)
			{
				const auto Delta = FVector2(Points[I].Position - Points[I - 1].Position);
				const double LengthSquared = Math::Dot(Delta, Delta);
				if (!std::isfinite(LengthSquared) || LengthSquared <= 1.e-12) return false;
			}
			return true;
		}

		constexpr double Tau = 6.2831853071795864769;
		struct FGerstnerSample
		{
			FVector3 Offset{0};
			FVector3 TangentX{1, 0, 0};
			FVector3 TangentY{0, 1, 0};
		};

		auto EvaluateGerstner(const FWaterWaveSpectrum& Spectrum, FVector2 WorldXY, double Seconds,
			bool bComputeNormal) -> FGerstnerSample
		{
			FGerstnerSample Result;
			for (const auto& Wave : Spectrum.Waves)
			{
				if (Wave.Amplitude == 0) continue;
				const FVector2 Direction(std::cos(double(Wave.Angle)), std::sin(double(Wave.Angle)));
				const double A = Wave.Amplitude, K = Wave.Wavenumber;
				const double Omega = std::sqrt(9.81 * K);
				const double Phase = std::remainder(K * Math::Dot(Direction, WorldXY), Tau) - std::remainder(Omega * Seconds, Tau);
				const double Sin = std::sin(Phase), Cos = std::cos(Phase), QA = Spectrum.Steepness * A;
				Result.Offset += FVector3(QA * Direction * Cos, A * Sin);
				if (bComputeNormal)
				{
					Result.TangentX += FVector3(-QA * K * Direction * Direction.x * Sin, A * K * Direction.x * Cos);
					Result.TangentY += FVector3(-QA * K * Direction * Direction.y * Sin, A * K * Direction.y * Cos);
				}
			}
			return Result;
		}

		auto SampleGerstner(const FWaterWaveSpectrum& Spectrum, FWaterBodySample& Sample, double Seconds) -> bool
		{
			const FVector2 WorldXY(Sample.BasePosition);
			FVector2 Correction(0);
			for (uint32 Iteration = 0; Iteration < WaterWaveInverseIterations; ++Iteration)
			{
				const FVector2 Next(-EvaluateGerstner(Spectrum, WorldXY + Correction, Seconds, false).Offset);
				if (!IsFinite(Next)) return false;
				Correction = Next;
			}
			const auto Wave = EvaluateGerstner(Spectrum, WorldXY + Correction, Seconds, true);
			Sample.SurfacePosition.z += Wave.Offset.z;
			Sample.SurfaceNormal = Math::Normalize(Math::Cross(Wave.TangentX, Wave.TangentY));
			return IsFinite(Sample.SurfacePosition) && IsFinite(Sample.SurfaceNormal);
		}
	}

	DWaterBodyComponent::DWaterBodyComponent(const FObjectInitializer& Initializer) : Super(Initializer) {}
	DLevelWaterBodyComponent::DLevelWaterBodyComponent(const FObjectInitializer& Initializer) : Super(Initializer) {}
	DOceanBodyComponent::DOceanBodyComponent(const FObjectInitializer& Initializer) : Super(Initializer) {}
	DLakeBodyComponent::DLakeBodyComponent(const FObjectInitializer& Initializer) : Super(Initializer) {}
	DRiverBodyComponent::DRiverBodyComponent(const FObjectInitializer& Initializer) : Super(Initializer) {}

	auto DWaterBodyComponent::OnRegister() -> void
	{
		Super::OnRegister();
		const auto* Owner = GetOwner();
		const auto* Level = Owner ? Owner->GetLevel() : nullptr;
		const auto* World = Level ? Level->GetWorld() : nullptr;
		if (auto* Subsystem = World ? World->GetSubsystem<DWaterSubsystem>() : nullptr)
		{
			RegisteredSubsystem = Subsystem;
			Subsystem->RegisterBody(*this);
		}
	}

	auto DWaterBodyComponent::OnUnregister() -> void
	{
		if (auto* Subsystem = RegisteredSubsystem.Get()) Subsystem->UnregisterBody(*this);
		RegisteredSubsystem = nullptr;
		Super::OnUnregister();
	}

	auto DWaterBodyComponent::SetPriority(int32 Value) -> void
	{
		Priority = Value;
		MarkPackageDirty();
		InvalidateZone();
	}

	auto DWaterBodyComponent::InvalidateZone() const -> void
	{
		if (auto* Water = RegisteredSubsystem.Get()) Water->InvalidateZones();
	}

	auto DWaterBodyComponent::OnUpdateTransform() -> void
	{
		Super::OnUpdateTransform();
		InvalidateZone();
	}

	auto DWaterBodyComponent::PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void
	{
		Super::PostEditChangeProperty(Event);
		InvalidateZone();
	}

	auto DWaterBodyComponent::GetCoverageEdges() const -> std::vector<std::pair<FVector2, FVector2>>
	{
		const auto& Transform = GetWorldTransform();
		if (!HasSupportedTransform(Transform)) return {};
		std::vector<std::pair<FVector2, FVector2>> Edges;
		GatherLocalEdges(Edges);
		const auto Matrix = Transform.ToMatrix();
		for (auto& [A, B] : Edges)
		{
			A = FVector2(Matrix * FVector4(A, 0, 1));
			B = FVector2(Matrix * FVector4(B, 0, 1));
		}
		return Edges;
	}

	auto DWaterBodyComponent::QueryBase(FVector2 WorldXY) const -> std::optional<FWaterBodySample>
	{
		const auto& Transform = GetWorldTransform();
		if (!HasSupportedTransform(Transform)) return {};
		const auto ToWorld = Transform.ToMatrix();
		const FVector3 Relative(WorldXY - FVector2(Transform.Translation), 0);
		const FVector2 Local(Math::RotateVector(glm::conjugate(Transform.Rotation), Relative) / Transform.Scale3D.x);
		if (!IsFinite(Local)) return {};
		auto Sample = SampleBase(Local);
		if (!Sample) return {};
		Sample->Body = this;
		Sample->BasePosition = FVector3(WorldXY, (ToWorld * FVector4(Sample->BasePosition, 1)).z);
		Sample->BaseNormal = Math::RotateVector(Transform.Rotation, Sample->BaseNormal);
		Sample->SurfacePosition = Sample->BasePosition;
		Sample->SurfaceNormal = Sample->BaseNormal;
		Sample->FlowVelocity = Math::RotateVector(Transform.Rotation, Sample->FlowVelocity);
		if (!IsFinite(Sample->BasePosition)) return {};
		return Sample;
	}

	auto DWaterBodyComponent::QueryWater(FVector3 WorldPoint, double Seconds) const -> std::optional<FWaterBodySample>
	{
		const float MaterialSeconds = float(Seconds);
		if (!IsFinite(WorldPoint) || !std::isfinite(MaterialSeconds)) return {};
		auto Sample = QueryBase(FVector2(WorldPoint));
		if (!Sample) return {};
		const auto Spectrum = GetWaveSpectrum();
		if (!Spectrum || (Spectrum->HasWaves() && !SampleGerstner(*Spectrum, *Sample, MaterialSeconds))) return {};
		return Sample;
	}

	auto DLevelWaterBodyComponent::SetWaveAsset(DWaterWaves* Value) -> void
	{
		WaveSource = Value;
		if (IsRegistered()) BindWaveSource();
		MarkPackageDirty();
		InvalidateZone();
	}

	auto DLevelWaterBodyComponent::BindWaveSource() -> void
	{
		UnbindWaveSource();
		RegisteredWaveSource = WaveSource.Get();
		if (auto* Asset = RegisteredWaveSource.Get())
			WavesChanged = Asset->OnWavesChanged().AddLambda([Weak = TWeakObjectPtr<DLevelWaterBodyComponent>(this)] {
				if (auto* Body = Weak.Get()) Body->InvalidateZone();
			});
	}

	auto DLevelWaterBodyComponent::UnbindWaveSource() -> void
	{
		if (auto* Asset = RegisteredWaveSource.Get()) Asset->OnWavesChanged().Remove(WavesChanged);
		RegisteredWaveSource = nullptr;
		WavesChanged = {};
	}

	auto DLevelWaterBodyComponent::OnRegister() -> void
	{
		Super::OnRegister();
		BindWaveSource();
	}

	auto DLevelWaterBodyComponent::OnUnregister() -> void
	{
		UnbindWaveSource();
		Super::OnUnregister();
	}

	auto DLevelWaterBodyComponent::PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void
	{
		Super::PostEditChangeProperty(Event);
		if (IsRegistered()) BindWaveSource();
	}

	auto DLevelWaterBodyComponent::GetWaveSpectrum() const -> std::optional<FWaterWaveSpectrum>
	{
		FWaterWaveSpectrum Spectrum;
		if (!WaveSource) return Spectrum;
		const auto& Group = WaveSource->GetWaveGroup();
		if (!Group) return {};
		// Keep the horizontal map contractive for every accepted spectrum.
		double SlopeBound = 0;
		for (size_t I = 0; I < Group->Waves.size(); ++I)
		{
			const auto& Wave = Group->Waves[I];
			auto& Params = Spectrum.Waves[I];
			Params.Angle = float(std::atan2(Wave.Direction.y, Wave.Direction.x));
			Params.Amplitude = Group->BaseAmplitude * Wave.AmplitudeRatio;
			Params.Wavenumber = float(Tau * Wave.WavenumberRatio / Group->BaseWavelength);
			SlopeBound += double(Params.Amplitude) * Params.Wavenumber;
		}
		Spectrum.Steepness = float(.5 / std::max(SlopeBound, .5 / .3));
		return Spectrum;
	}

	auto DOceanBodyComponent::SetCoverage(FVector2 InExtent, std::vector<FWaterBoundary> InExclusions) -> bool
	{
		if (!IsFinite(InExtent) || InExtent.x <= 0 || InExtent.y <= 0
			|| !std::ranges::all_of(InExclusions, IsValidBoundary)) return false;
		Extent = InExtent;
		Exclusions = std::move(InExclusions);
		MarkPackageDirty();
		InvalidateZone();
		return true;
	}

	auto DOceanBodyComponent::GatherLocalEdges(std::vector<std::pair<FVector2, FVector2>>& Edges) const -> void
	{
		if (!IsFinite(Extent) || Extent.x <= 0 || Extent.y <= 0 || !std::ranges::all_of(Exclusions, IsValidBoundary)) return;
		const auto H = Extent * .5;
		const std::array Ring{FVector2(-H.x, -H.y), FVector2(H.x, -H.y), FVector2(H.x, H.y), FVector2(-H.x, H.y)};
		AddRing(Ring, Edges);
		for (const auto& Exclusion : Exclusions) AddRing(Exclusion.Vertices, Edges);
	}

	auto DOceanBodyComponent::SampleBase(FVector2 P) const -> std::optional<FWaterBodySample>
	{
		if (!IsFinite(Extent) || Extent.x <= 0 || Extent.y <= 0 || std::abs(P.x) > Extent.x * .5 || std::abs(P.y) > Extent.y * .5) return {};
		for (const auto& Exclusion : Exclusions)
			if (!IsValidBoundary(Exclusion) || Contains(Exclusion, P)) return {};
		return FWaterBodySample{.BasePosition = FVector3(P, 0)};
	}

	auto DLakeBodyComponent::SetBoundary(FWaterBoundary Value) -> bool
	{
		if (!IsValidBoundary(Value)) return false;
		Boundary = std::move(Value);
		MarkPackageDirty();
		InvalidateZone();
		return true;
	}

	auto DLakeBodyComponent::GatherLocalEdges(std::vector<std::pair<FVector2, FVector2>>& Edges) const -> void
	{
		if (IsValidBoundary(Boundary)) AddRing(Boundary.Vertices, Edges);
	}

	auto DLakeBodyComponent::SampleBase(FVector2 P) const -> std::optional<FWaterBodySample>
	{
		if (!IsValidBoundary(Boundary) || !Contains(Boundary, P)) return {};
		return FWaterBodySample{.BasePosition = FVector3(P, 0)};
	}

	auto DRiverBodyComponent::GetRiverTriangles() const -> const std::vector<FRiverTriangle>&
	{
		if (RiverTriangles) return *RiverTriangles;
		if (!IsValidRiver(Points)) return RiverTriangles.emplace();

		auto Left = [](FVector2 Along) { return Math::Normalize(FVector2(-Along.y, Along.x)); };
		std::vector<FVector3> Offsets;
		std::vector<FVector2> ShadingDirections;
		Offsets.reserve(Points.size());
		ShadingDirections.reserve(Points.size());
		for (size_t I = 0; I < Points.size(); ++I)
		{
			const auto Previous = Left(FVector2(Points[std::max<size_t>(1, I)].Position - Points[std::max<size_t>(1, I) - 1].Position));
			const size_t Next = std::min(I + 1, Points.size() - 1);
			const auto Following = Left(FVector2(Points[Next].Position - Points[Next - 1].Position));
			const auto Sum = Previous + Following;
			const auto Bisector = Math::Dot(Sum, Sum) > 1.e-12 ? Math::Normalize(Sum) : Following;
			Offsets.emplace_back(Bisector * (.5 * Points[I].Width / std::max(.5, Math::Dot(Bisector, Following))), 0);
			ShadingDirections.emplace_back(Bisector.y, -Bisector.x);
		}
		std::vector<FRiverTriangle> Triangles;
		Triangles.reserve((Points.size() - 1) * 2);
		FVector3 Start(0, 0, Points.front().Speed);
		for (size_t I = 1; I < Points.size(); ++I)
		{
			const auto& A = Points[I - 1];
			const auto& B = Points[I];
			const auto Delta = B.Position - A.Position;
			const double Length = Math::Length(Delta);
			const auto Direction = Math::Normalize(Delta);
			const auto AL = A.Position + Offsets[I - 1], AR = A.Position - Offsets[I - 1];
			const auto BL = B.Position + Offsets[I], BR = B.Position - Offsets[I];
			// Accumulate travel time through the reach. The finite floor keeps still sections well defined.
			const double Seconds = Length * .5 * (1. / std::max(.15, A.Speed) + 1. / std::max(.15, B.Speed));
			const FVector3 End(Start.x + Length, Start.y + Seconds, B.Speed);
			const auto DirA = ShadingDirections[I - 1], DirB = ShadingDirections[I];
			Triangles.push_back({{AR, BR, BL}, {Start, End, End}, {DirA, DirB, DirB}, Direction});
			Triangles.push_back({{AR, BL, AL}, {Start, End, Start}, {DirA, DirB, DirA}, Direction});
			Start = End;
		}
		return RiverTriangles.emplace(std::move(Triangles));
	}

	auto DRiverBodyComponent::SetPoints(std::vector<FWaterRiverPoint> Value) -> bool
	{
		if (!IsValidRiver(Value)) return false;
		Points = std::move(Value);
		RiverTriangles.reset();
		MarkPackageDirty();
		InvalidateZone();
		return true;
	}

	auto DRiverBodyComponent::PostLoad() -> void
	{
		RiverTriangles.reset();
		Super::PostLoad();
		InvalidateZone();
	}

	auto DRiverBodyComponent::PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void
	{
		if (!Event.MemberProperty || Event.MemberProperty->NamePrivate == FName("Points")) RiverTriangles.reset();
		Super::PostEditChangeProperty(Event);
	}

	auto DRiverBodyComponent::PostEditUndo() -> void
	{
		RiverTriangles.reset();
		Super::PostEditUndo();
	}

	auto DRiverBodyComponent::GatherLocalEdges(std::vector<std::pair<FVector2, FVector2>>& Edges) const -> void
	{
		for (const auto& Triangle : GetRiverTriangles())
		{
			const auto& V = Triangle.Positions;
			const std::array Ring{FVector2(V[0]), FVector2(V[1]), FVector2(V[2])};
			AddRing(Ring, Edges);
		}
	}

	auto DRiverBodyComponent::GetBankEdges() const -> std::vector<std::pair<FVector2, FVector2>>
	{
		const auto& Transform = GetWorldTransform();
		if (!HasSupportedTransform(Transform)) return {};
		const auto& Triangles = GetRiverTriangles();
		if (Triangles.empty()) return {};
		std::vector<std::pair<FVector2, FVector2>> Edges;
		Edges.reserve(Triangles.size() + 2);
		const auto Matrix = Transform.ToMatrix();
		const auto XY = [&](FVector3 V) { return FVector2(Matrix * FVector4(FVector2(V), 0, 1)); };
		Edges.emplace_back(XY(Triangles[1].Positions[2]), XY(Triangles[0].Positions[0]));
		for (size_t I = 0; I < Triangles.size(); I += 2)
		{
			const auto& [AR, BR, BL] = Triangles[I].Positions;
			Edges.emplace_back(XY(AR), XY(BR));
			Edges.emplace_back(XY(BL), XY(Triangles[I + 1].Positions[2]));
		}
		const auto& End = Triangles[Triangles.size() - 2].Positions;
		Edges.emplace_back(XY(End[1]), XY(End[2])); // Downstream cap, used to identify the receiving ocean.
		return Edges;
	}

	auto DRiverBodyComponent::FindRiverTriangle(FVector2 P, FVector3& Weights) const -> const FRiverTriangle*
	{
		for (const auto& Triangle : GetRiverTriangles())
		{
			const auto& [A, B, C] = Triangle.Positions;
			const auto AB = B - A, AC = C - A;
			const double Area = CrossXY(FVector2(AB), FVector2(AC));
			if (std::abs(Area) < 1.e-12) continue;
			const auto Relative = P - FVector2(A);
			const double V = CrossXY(Relative, FVector2(AC)) / Area;
			const double W = CrossXY(FVector2(AB), Relative) / Area;
			const double U = 1 - V - W;
			if (std::min({U, V, W}) < -1.e-8) continue;
			Weights = {U, V, W};
			return &Triangle;
		}
		return nullptr;
	}

	auto DRiverBodyComponent::SampleBase(FVector2 P) const -> std::optional<FWaterBodySample>
	{
		FVector3 Weight;
		const auto* Triangle = FindRiverTriangle(P, Weight);
		if (!Triangle) return {};
		const auto& [A, B, C] = Triangle->Positions;
		const auto Normal = Math::Cross(B - A, C - A);
		const auto& Flow = Triangle->DistanceTimeSpeed;
		return FWaterBodySample{
			.BasePosition = FVector3(P, Weight.x * A.z + Weight.y * B.z + Weight.z * C.z),
			.BaseNormal = Math::Normalize(Normal) * (Normal.z > 0 ? 1. : -1.),
			.FlowVelocity = Triangle->FlowDirection * (Weight.x * Flow[0].z + Weight.y * Flow[1].z + Weight.z * Flow[2].z)};
	}

	auto DRiverBodyComponent::GetShadingPatch(FVector2 WorldXY, FRiverShadingPatch& Patch) const -> bool
	{
		// The zone has already validated this transform and found river coverage at the same XY.
		const auto& Transform = GetWorldTransform();
		const double Scale = Transform.Scale3D.x;
		const FVector2 Translation(Transform.Translation);
		const auto Local = Math::RotateVector(glm::conjugate(Transform.Rotation), FVector3(WorldXY - Translation, 0)) / Scale;
		FVector3 Weights;
		const auto* Triangle = FindRiverTriangle(FVector2(Local), Weights);
		if (!Triangle) return false;
		const auto& [A, B, C] = Triangle->Positions;
		const auto Rotate = [&](FVector3 V) { return FVector2(Math::RotateVector(Transform.Rotation, V)); };
		const auto AB = Rotate(B - A) * Scale, AC = Rotate(C - A) * Scale;
		const double Area = CrossXY(AB, AC);
		Patch.Origin = Translation + Rotate(A) * Scale;
		Patch.GradientB = FVector2(AC.y, -AC.x) / Area;
		Patch.GradientC = FVector2(-AB.y, AB.x) / Area;
		for (size_t I = 0; I < Triangle->Positions.size(); ++I)
		{
			Patch.DistanceTimeSpeed[I] = Triangle->DistanceTimeSpeed[I] * FVector3(Scale, Scale, 1);
			Patch.Directions[I] = Rotate(FVector3(Triangle->ShadingDirections[I], 0));
		}
		return true;
	}
}
