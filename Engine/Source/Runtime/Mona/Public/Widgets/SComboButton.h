#pragma once

#include "CoreMinimal.h"
#include "MonaAPI.h"
#include "Widgets/MWidget.h"
#include "Widgets/SMenuAnchor.h"

namespace Durin
{
	class SComboButton : public SMenuAnchor
	{
	public:
		struct FArguments
		{
			std::optional<TAttribute<std::string>> Caption;
			std::shared_ptr<MWidget> Content;
			FOnGetContent OnGetMenuContent;
			FOnIsOpenChanged OnMenuOpenChanged;
		};
		MONA_API auto Construct(FArguments Args) -> void;
	};
}
