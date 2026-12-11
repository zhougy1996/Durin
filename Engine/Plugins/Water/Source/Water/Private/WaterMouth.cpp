#include "WaterMouth.h"

#include "Math/Operations.h"

namespace Durin
{
	namespace
	{
		using FEdge = std::pair<FVector2, FVector2>;

		auto Cross(FVector2 A, FVector2 B) -> double { return A.x * B.y - A.y * B.x; }

		auto FindContactEdges(std::span<const FEdge> Banks, const DOceanBodyComponent& Ocean) -> std::vector<FEdge>
		{
			const auto OceanEdges = Ocean.GetCoverageEdges();
			std::vector<FEdge> Contact;
			for (const auto& [A, B] : Banks)
			{
				const FVector2 Along = B - A;
				const double LengthSquared = Math::Dot(Along, Along);
				if (LengthSquared <= 1.e-16) continue;
				std::vector<double> Cuts{0., 1.};
				for (const auto& [C, D] : OceanEdges)
				{
					const FVector2 Across = D - C;
					const double Denominator = Cross(Along, Across);
					if (std::abs(Denominator) <= 1.e-10)
					{
						if (std::abs(Cross(C - A, Along)) <= 1.e-10)
						{
							Cuts.push_back(std::clamp(Math::Dot(C - A, Along) / LengthSquared, 0., 1.));
							Cuts.push_back(std::clamp(Math::Dot(D - A, Along) / LengthSquared, 0., 1.));
						}
						continue;
					}
					const double T = Cross(C - A, Across) / Denominator;
					const double U = Cross(C - A, Along) / Denominator;
					if (T > 0 && T < 1 && U >= 0 && U <= 1) Cuts.push_back(T);
				}
				std::ranges::sort(Cuts);
				for (size_t I = 1; I < Cuts.size(); ++I)
				{
					if (Cuts[I] - Cuts[I - 1] <= 1.e-10) continue;
					if (Ocean.QueryBase(A + Along * std::midpoint(Cuts[I - 1], Cuts[I])))
						Contact.emplace_back(A + Along * Cuts[I - 1], A + Along * Cuts[I]);
				}
			}
			return Contact;
		}
	}

	auto FWaterMouth::Evaluate(FVector2 XY) const -> FWaterMouthWeight
	{
		FWaterMouthWeight Result;
		for (const auto& [A, B] : ContactEdges)
		{
			const FVector2 Edge = B - A;
			const double T = std::clamp(Math::Dot(XY - A, Edge) / Math::Dot(Edge, Edge), 0., 1.);
			const FVector2 Delta = XY - (A + Edge * T);
			const double Distance = Math::Length(Delta);
			if (Distance <= 1.e-8) return {1., FVector2(0)};
			if (Distance >= Width) continue;
			const double X = Distance / Width;
			const double Land = X * X * (3 - 2 * X);
			const FVector2 Gradient = -6 * X * (1 - X) / (Width * Distance) * Delta;
			// Smooth union of the contact edges, including corners where multiple edges meet.
			Result.Gradient = Land * Result.Gradient + (1 - Result.Ocean) * Gradient;
			Result.Ocean += (1 - Result.Ocean) * (1 - Land);
		}
		return Result;
	}

	auto FWaterMouth::BlendBase(FWaterBodySample& Sample, const FWaterMouthWeight& Weight) const -> void
	{
		const double Difference = OceanHeight - Sample.BasePosition.z;
		const auto& N = Sample.BaseNormal;
		const auto NegativeSlope = (1 - Weight.Ocean) * FVector2(N) / N.z - Difference * Weight.Gradient;
		Sample.BasePosition.z = std::lerp(Sample.BasePosition.z, OceanHeight, Weight.Ocean);
		Sample.BaseNormal = Math::Normalize(FVector3(NegativeSlope, 1));
	}

	auto FWaterMouths::Find(const DWaterBodyComponent* River) const -> const FWaterMouth*
	{
		const auto It = std::ranges::find(Entries, River, &FWaterMouth::River);
		return It != Entries.end() ? &*It : nullptr;
	}

	auto BuildWaterMouths(std::span<const DWaterBodyComponent* const> OrderedBodies) -> FWaterMouths
	{
		FWaterMouths Result;
		for (size_t I = 0; I < OrderedBodies.size(); ++I)
		{
			const auto* River = Cast<DRiverBodyComponent>(OrderedBodies[I]);
			if (!River || !std::isfinite(River->GetMouthBlendWidth()) || River->GetMouthBlendWidth() <= 0) continue;
			const auto Banks = River->GetBankEdges();
			if (Banks.empty()) continue;
			const auto& [A, B] = Banks.back();
			for (const auto* Body : OrderedBodies.subspan(I + 1))
			{
				const auto* Ocean = Cast<DOceanBodyComponent>(Body);
				if (!Ocean) continue;
				const auto Sample = Ocean->QueryBase(A + (B - A) * .5);
				const auto Waves = Ocean->GetWaveSpectrum();
				if (!Sample || !Waves) continue;
				auto Contact = FindContactEdges(Banks, *Ocean);
				if (Contact.empty()) continue;
				Result.Entries.push_back({River, River->GetMouthBlendWidth(), Sample->BasePosition.z, *Waves, std::move(Contact)});
				break;
			}
		}
		return Result;
	}
}
