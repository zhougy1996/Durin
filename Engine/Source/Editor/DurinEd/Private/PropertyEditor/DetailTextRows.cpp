#include "PropertyEditor/DetailTextRows.h"
#include "PropertyEditor/DetailLayoutBuilder.h"
#include "MonaImGui.h"
#include "Widgets/MonaImGuiPropertyTable.h"

namespace Durin
{
	auto AddDetailTextRows(IDetailCategoryBuilder& Category, std::string_view Keywords, FDetailTextReader Read) -> void
	{
		Category.AddCustomRow(Keywords, [Read](auto&, const auto&) {
			Read([](const char* Label, std::string_view Value) {
				MonaImGui::PropertyEdit::BeginRow(Label, true);
				ImGui::TextUnformatted(Value.data(), Value.data() + Value.size());
				MonaImGui::PropertyEdit::EndRow(true);
			});
			return false;
		}).WholeRowContent([Read](const FDetailWidgetContext&) {
			return FDetailWidgetContent::Text([Read] {
				std::string Text;
				Read([&](const char* Label, std::string_view Value) {
					if (!Text.empty()) Text += '\n';
					Text += std::format("{}  {}", Label, Value);
				});
				return Text;
			});
		});
	}
}
