#include "PropertyEditor/MDetailsViewBase.h"

namespace Durin
{
	class MDetailsView final : public MDetailsViewBase
	{
	public:
		using MDetailsViewBase::MDetailsViewBase;

	private:
		auto UpdatePropertyMaps(std::span<DObject* const> Objects) -> void override
		{
			for (auto* Object : Objects)
			{
				auto Layout = CreateDetailLayoutBuilder({}, Args.CreateHostContext ? Args.CreateHostContext() : nullptr);
				Layout->ApplyRegisteredCustomizations(Object);
				if (Args.CustomizeLayout) Args.CustomizeLayout(*Layout);
				Layout->AddDefaultProperties(Object, Args.bIncludeTransient);
				if (Args.bShowFunctions) Layout->AddDefaultFunctions();
				DetailLayouts.Builders.push_back(std::move(Layout));
			}
		}
	};

	auto CreateDetailView(FDetailsViewArgs Args) -> std::shared_ptr<IMonaDetailsView>
	{
		return MNew<MDetailsView>(std::move(Args));
	}
}
