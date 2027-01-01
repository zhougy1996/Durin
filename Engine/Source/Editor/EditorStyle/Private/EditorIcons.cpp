#include "EditorIcons.h"
#include "Containers/ArrayView.h"

namespace Durin
{
	namespace
	{
		constexpr uint8 Pixels[] = {
#include "EditorIconPixels.inl"
		};

		auto LoadIcon(std::string_view Label, uint64 Revision, size_t Offset, size_t Length)
		{
			TConstArrayView64<uint8> Bytes;
			if (Offset <= sizeof(Pixels) && Length <= sizeof(Pixels) - Offset)
				Bytes = TArrayView(Pixels).Slice(Offset, Length);
			return FMonaIconResource::Load(Label, Revision, 16, Bytes);
		}
	}

	auto EditorIcon(EEditorIcon Id, uint32 Tint) -> FMonaBrush
	{
		// A fixed slot owns one source revision at all supported scales.
		static const std::array Catalog{
#define EDITOR_ICON(Name, Label, Revision, Offset, Length) LoadIcon(Label, Revision, Offset, Length),
#include "EditorIcons.inl"
#undef EDITOR_ICON
		};
		static_assert(Catalog.size() == size_t(EEditorIcon::Count));
		return FMonaBrush::Icon(Catalog.at(size_t(Id)), Tint);
	}
}
