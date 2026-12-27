#pragma once

#include "CoreMinimal.h"
#include "DObject/AssetPath.h"

namespace Durin
{
	struct FInFlightPackage;

	// Per-request traversal of shared package events. The open stack contains
	// only uncommitted vertices. Its suffix at a low-link root is one SCC.
	class FPackageLoadGraph
	{
	public:
		struct FVertex
		{
			FPackagePath Path;
			size_t Low;
			FInFlightPackage* Flight = nullptr;
			size_t NextImport = 0;
		};

		explicit FPackageLoadGraph(const FPackagePath& Root) { Visit(Root); }

		auto Current() -> FVertex& { return Open[Frames.back()]; }
		auto IsComplete() const -> bool { return Frames.empty(); }
		auto IsRoot() const -> bool { return Frames.size() == 1; }

		auto Visit(const FPackagePath& Path) -> void
		{
			const auto [It, Added] = Indices.emplace(Path, Open.size());
			if (!Added)
			{
				// Committed dependencies stay pinned until this request releases
				// its inputs. A diamond needs no second traversal or residency check.
				if (It->second != Closed) Current().Low = std::min(Current().Low, It->second);
				return;
			}
			Frames.push_back(Open.size());
			Open.push_back({It->first, It->second});
		}

		auto ReadyComponent() -> std::span<const FVertex>
		{
			if (Current().Low != Frames.back()) return {};
			return std::span<const FVertex>(Open).subspan(Frames.back());
		}

		auto FinishVertex() -> void
		{
			const size_t Index = Frames.back();
			const size_t Low = Current().Low;
			Frames.pop_back();
			if (Low != Index)
			{
				Current().Low = std::min(Current().Low, Low);
				return;
			}
			while (Open.size() > Index)
			{
				Indices.at(Open.back().Path) = Closed;
				Open.pop_back();
			}
		}

	private:
		static constexpr size_t Closed = std::numeric_limits<size_t>::max();
		std::vector<FVertex> Open;
		std::vector<size_t> Frames;
		std::unordered_map<FPackagePath, size_t> Indices;
	};
}
