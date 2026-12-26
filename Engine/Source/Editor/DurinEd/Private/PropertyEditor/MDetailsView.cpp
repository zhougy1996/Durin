#include "PropertyEditor/MDetailsViewBase.h"

namespace Durin
{
	class MDetailsView final : public MDetailsViewBase
	{
	public:
		using MDetailsViewBase::MDetailsViewBase;

	private:
		auto UpdatePropertyMaps(IMonaDetailsHost& Owner, std::span<DObject* const> Objects) -> void override
		{
			for (auto* Object : Objects)
			{
				auto Layout = CreateDetailLayoutBuilder({}, Owner.CreateHostContext());
				Layout->ApplyRegisteredCustomizations(Object);
				Layout->AddDefaultProperties(Object, false);
				DetailLayouts.push_back(std::move(Layout));
			}
		}
	};

	auto CreateDetailView(std::weak_ptr<IMonaDetailsHost> Host, DTransactor& History,
		const FEditorHistoryCommands& Commands, FDetailsProjection Project) -> std::shared_ptr<IMonaDetailsView>
	{
		auto View = std::make_shared<MDetailsView>(std::move(Host), Commands, Project);
		View->Construct(History);
		return View;
	}
}
