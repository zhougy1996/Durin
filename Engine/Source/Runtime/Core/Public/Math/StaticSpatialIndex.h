#pragma once

#include "Math/Box.h"

namespace Durin
{
	// Packed R-tree with XY Hilbert ordering and full XYZ bounds.
	template<typename ValueType>
	class TStaticSpatialIndexRTree
	{
	public:
		struct FElement
		{
			FBox Bounds;
			ValueType Value;
		};

		// Replace the entire index. Empty, inverted and nonfinite boxes are omitted.
		void Init(std::vector<FElement> InElements)
		{
			FBox Centers;
			std::vector<std::pair<uint32, size_t>> Order;
			Order.reserve(InElements.size());
			for (size_t I = 0; I < InElements.size(); ++I)
			{
				const auto& Box = InElements[I].Bounds;
				if (!Box.bIsValid || !Math::IsFinite(Box.Min) || !Math::IsFinite(Box.Max)
					|| Box.Min.x > Box.Max.x || Box.Min.y > Box.Max.y || Box.Min.z > Box.Max.z) continue;
				Centers.AddPoint(Center(Box));
				Order.emplace_back(0, I);
			}
			for (auto& [Key, Index] : Order) Key = HilbertKey(Center(InElements[Index].Bounds), Centers);
			std::ranges::sort(Order);

			Nodes.clear();
			Elements.clear();
			Elements.reserve(Order.size());
			for (const auto& Entry : Order) Elements.push_back(std::move(InElements[Entry.second]));

			// Leaves span elements. Each subsequent layer spans the preceding nodes.
			AddLayer(Elements, 0, LeafCapacity, true);
			size_t Start = 0;
			while (Nodes.size() - Start > 1)
			{
				const size_t End = Nodes.size();
				AddLayer(Nodes, Start, Fanout, false);
				Start = End;
			}
		}

		// Intersects must accept every ancestor of a matching box. It may ignore Z
		// for projected queries. Visit receives each matching value and box once.
		template<typename Predicate, typename Visitor>
		void ForEachIntersectingElement(Predicate&& Intersects, Visitor&& Visit) const
		{
			if (Nodes.empty()) return;
			auto Traverse = [&](auto& Self, const FNode& Node) -> void {
				if (!Intersects(Node.Bounds)) return;
				if (!Node.bLeaf)
				{
					for (size_t I = Node.First; I < Node.End; ++I) Self(Self, Nodes[I]);
					return;
				}
				for (size_t I = Node.First; I < Node.End; ++I)
				{
					const auto& Element = Elements[I];
					if (Intersects(Element.Bounds)) Visit(Element.Value, Element.Bounds);
				}
			};
			Traverse(Traverse, Nodes.back());
		}

	private:
		static constexpr size_t LeafCapacity = 64;
		static constexpr size_t Fanout = 16;

		struct FNode
		{
			FBox Bounds;
			size_t First, End;
			bool bLeaf;
		};

		template<typename Child>
		void AddLayer(const std::vector<Child>& Children, size_t Start, size_t Capacity, bool bLeaf)
		{
			const size_t End = Children.size();
			for (size_t First = Start; First < End; First += Capacity)
			{
				FNode Node{{}, First, std::min(First + Capacity, End), bLeaf};
				for (size_t I = First; I < Node.End; ++I)
				{
					Node.Bounds.AddPoint(Children[I].Bounds.Min);
					Node.Bounds.AddPoint(Children[I].Bounds.Max);
				}
				Nodes.push_back(Node);
			}
		}

		static FVector3 Center(const FBox& Box) { return Box.Min * .5 + Box.Max * .5; }

		// Map the center range onto a 16-bit square. Quantization only affects packing.
		static uint32 HilbertKey(const FVector3& Center, const FBox& Centers)
		{
			const auto Span = Centers.Max - Centers.Min;
			const double Side = std::max(Span.x, Span.y);
			if (!(Side > 0.) || !std::isfinite(Side)) return 0;
			uint32 X = uint32((Center.x - Centers.Min.x) / Side * 65535.);
			uint32 Y = uint32((Center.y - Centers.Min.y) / Side * 65535.);
			uint32 Key = 0;
			for (uint32 Bit = 1u << 15; Bit; Bit >>= 1)
			{
				const bool Right = (X & Bit) != 0;
				const bool Top = (Y & Bit) != 0;
				Key = (Key << 2) | ((Right ? 3u : 0u) ^ uint32(Top));
				if (!Top)
				{
					if (Right)
					{
						X = ~X;
						Y = ~Y;
					}
					std::swap(X, Y);
				}
			}
			return Key;
		}

		std::vector<FElement> Elements;
		std::vector<FNode> Nodes;
	};
}
