#pragma once

#include "CoreMinimal.h"
#include "Styling/MonaTextStyle.h"
#include "Fonts/MonaTextMetrics.h"

namespace Durin::Mona
{
	// One UI font backend owns the index. Every entry is an independent native
	// layout, so a range cut from a paragraph can match a standalone label.
	class FShapedTextCache
	{
	public:
		FShapedTextCache() = default;
		DURIN_NONCOPYABLE(FShapedTextCache)

		auto Find(std::string_view Text, const FMonaTextStyle& Style) -> FShapedGlyphSequencePtr
		{
			const auto [First, Last] = Index.equal_range(Text);
			for (auto It = First; It != Last; ++It)
			{
				auto Entry = It->second;
				if (!Entry->Style.SameMetrics(Style)) continue;
				Recent.splice(Recent.begin(), Recent, Entry);
				return Entry->Run;
			}
			return {};
		}

		auto Add(const FShapedGlyphSequencePtr& Run, const FMonaTextStyle& Style) -> void
		{
			// Native allocation sizes are opaque. Charge a layout overhead, UTF-8
			// storage, native glyphs and lazy caret data even before the first hit.
			constexpr size_t Budget = 2 * 1024 * 1024;
			const auto Text = Run->GetSourceText();
			if (Text.size() > Budget / 64 || Style.Family.size() > Budget / 4) return;
			const size_t Lines = 1 + std::ranges::count(Text, '\n');
			const size_t Cost = 2048 * Lines + 64 * Text.size() + 4 * Style.Family.size();
			if (Cost > Budget / 4) return;
			while (Recent.size() >= 256 || Used + Cost > Budget)
			{
				auto Old = std::prev(Recent.end());
				const auto [First, Last] = Index.equal_range(Old->Run->GetSourceText());
				Index.erase(std::find_if(First, Last, [Old](const auto& Item) { return Item.second == Old; }));
				Used -= Old->Cost;
				Recent.pop_back();
			}
			Recent.push_front({Run, Style, Cost});
			Index.emplace(Text, Recent.begin());
			Used += Cost;
		}

	private:
		struct FEntry
		{
			FShapedGlyphSequencePtr Run;
			FMonaTextStyle Style;
			size_t Cost;
		};
		size_t Used = 0;
		std::list<FEntry> Recent;
		// Keys borrow immutable storage from the indexed run. Erase before releasing it.
		std::unordered_multimap<std::string_view, std::list<FEntry>::iterator> Index;
	};
}
