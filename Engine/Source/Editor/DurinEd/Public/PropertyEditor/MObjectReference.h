#pragma once

#include "CoreMinimal.h"
#include "PropertyEditor/ReferenceActions.h"
#include "PropertyEditor/RetainedPropertyLayout.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	class MButton;
	class SMenuAnchor;
	class MEllipsisLabel;
	class AActor;
	class DClass;
}

namespace Durin::PropertyEditor
{
	class MReferenceField;
	class MReferencePopup;
	class MReferencePreview;

	struct FReferencePresentation
	{
		std::string Caption;
		std::string ResetLabel;
	};

	class MObjectReference final : public MVerticalBox
	{
	public:
		using FAssign = std::function<bool(FReferenceValue)>;
		struct FArguments
		{
			std::string Label;
			const DClass* Required;
			FReferenceDisplay Initial;
			FAssign Assign;
			std::function<void()> Load;
			std::function<void(std::string)> Error;
			TObjectKey<AActor> ContextActor;
			std::function<bool()> IsCurrent;
			FReferenceActions Actions;
			FReferenceAssetFilter Filter;
			FReferencePresentation Presentation;
		};
		DURINED_API auto Construct(FArguments Args) -> void;
		DURINED_API auto Display(const FReferenceDisplay& State, std::string_view Hint = {}) -> void;

	private:
		friend class MReferencePopup;
		auto Open() -> void;
		auto Close() -> void;
		auto Clear() -> void;
		DURINED_API auto OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply override;
		DURINED_API auto OnDragOver(const FMonaGeometry& Geometry, const FMonaDragDropEvent& Event) -> FMonaReply override;
		DURINED_API auto OnDrop(const FMonaGeometry& Geometry, const FMonaDragDropEvent& Event) -> FMonaReply override;
		auto Execute(EReferenceAction Action) -> void;
		FReferenceActions Actions;
		FReferenceAssetFilter Filter;
		FReferenceValue Current;
		std::shared_ptr<SMenuAnchor> Menu;
		const DClass* Required = nullptr;
		TObjectKey<AActor> ContextActor;
		FReferenceValue Empty;
		std::function<bool()> IsCurrent;
		bool bCanClear = false, bCanLoad = false;
		FAssign Assign;
		std::function<void(std::string)> Error;
		std::shared_ptr<MReferenceField> Value;
		std::shared_ptr<MEllipsisLabel> NameLabel;
		std::shared_ptr<MReferencePreview> Preview;
		std::shared_ptr<MButton> Reset;
		std::string ResetLabel;
		std::function<void()> Load;
	};
}
