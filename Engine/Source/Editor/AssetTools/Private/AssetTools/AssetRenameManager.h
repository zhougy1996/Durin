#pragma once

#include "AssetTools/IAssetTools.h"

namespace Durin::AssetToolsPrivate
{
	class FAssetReferenceFixup;
	struct FAssetRenameDataWithReferencers;

	class FAssetRenameManager
	{
	public:
		auto RenameAssets(std::span<const FAssetRenameData> Requests) -> bool;
		static auto RenameAndPersist(FAssetRenameDataWithReferencers& Item, FAssetReferenceFixup& Facts,
			bool SaveHardReferencers = false) -> bool;
		auto OnAssetPostRename() -> TMulticastDelegate<void(std::span<const FAssetRenameData>)>& { return PostRename; }
		auto FixupReferencers(std::span<DAssetRedirector* const> Objects, ERedirectFixupMode Mode) const -> void;
		auto IsFixing() const -> bool { return bFixing; }
		static auto SaveRenamed(DObject* Asset) -> bool;

	private:
		bool bRenaming = false;
		mutable bool bFixing = false;
		TMulticastDelegate<void(std::span<const FAssetRenameData>)> PostRename;
	};
}
