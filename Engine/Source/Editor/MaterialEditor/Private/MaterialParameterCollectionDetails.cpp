#include "MaterialParameterCollectionDetails.h"
#include "DObject/Object.h"
#include "Materials/MaterialParameterCollection.h"

namespace Durin::MaterialEditor
{
	namespace
	{
		// Places collection declarations in the shared layout without replacing their editor.
		class FMaterialParameterCollectionDetails final : public IDetailCustomization
		{
		public:
			auto CustomizeDetails(IDetailLayoutBuilder& Builder) -> void override
			{
				if (!Cast<DMaterialParameterCollection>(Builder.GetObject())) return;
				Builder.EditCategory("Parameters").AddProperty(Builder.GetProperty("Declarations"));
			}
		};
	}

	auto CreateMaterialParameterCollectionDetails() -> std::shared_ptr<IDetailCustomization>
	{
		return std::make_shared<FMaterialParameterCollectionDetails>();
	}
}
