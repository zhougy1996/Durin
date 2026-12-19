#pragma once

#include "AssetTools/IAssetTools.h"

namespace Durin::AssetToolsPrivate
{
	class FAssetRenameManager
	{
	public:
		auto RenameAssets(std::span<const FAssetRenameData> Requests) -> bool;
		auto OnAssetPostRename() -> TMulticastDelegate<void(std::span<const FAssetRenameData>)>& { return PostRename; }
		auto FixupReferencers(std::span<DAssetRedirector* const> Objects, ERedirectFixupMode Mode) const -> void;
		auto IsFixing() const -> bool { return bFixing; }

	private:
		bool bRenaming = false;
		mutable bool bFixing = false;
		TMulticastDelegate<void(std::span<const FAssetRenameData>)> PostRename;
	};
}
