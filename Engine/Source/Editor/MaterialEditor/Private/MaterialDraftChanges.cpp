#include "MaterialDraftChanges.h"

#include "DObject/Archive.h"
#include "DObject/ObjectKey.h"
#include "DObject/Package.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionSnapshot.h"
#include "Materials/MaterialGraphChanges.h"
#include "Materials/MaterialGraphSnapshot.h"

namespace Durin::MaterialEditor
{
	namespace
	{
		struct FReference
		{
			FObjectKey Object;
			FGuid Node;
			std::string Path;

			auto operator==(const FReference& Other) const -> bool
			{
				if (Node.IsValid() || Other.Node.IsValid()) return Node == Other.Node;
				return Object == Other.Object || (!Path.empty() && Path == Other.Path);
			}
		};

		struct FField
		{
			FPropertyValueSnapshotPayload Value;
			std::vector<FReference> References;

			auto operator==(const FField& Other) const -> bool
			{
				if (Value.GetProperty() != Other.Value.GetProperty() || References != Other.References) return false;
				if (Value.GetBytes() == Other.Value.GetBytes()) return true;
				// Preserve reflected value equality for containers with different serialization order.
				return Value.GetReferencedObjectKeys() == Other.Value.GetReferencedObjectKeys() && Value == Other.Value;
			}
		};

		struct FExpression
		{
			DClass* Class = nullptr;
			std::vector<FField> Fields;
			auto operator==(const FExpression&) const -> bool = default;
		};
	}

	struct FMaterialDraftChanges::FSnapshot
	{
		std::vector<FExpression> Expressions;
		FMaterialGraphSnapshot Graph;
		bool bValid = true;

		explicit FSnapshot(DObject& Draft)
		{
			const auto& Collection = CaptureMaterialGraphSnapshot(Draft, Graph);
			Expressions.reserve(Collection.Expressions.size());
			std::vector<FPropertyValueSnapshotPayload> Values;
			for (const auto& Expression : Collection.Expressions)
			{
				if (!Expression) { bValid = false; continue; }
				auto& Captured = Expressions.emplace_back(FExpression{.Class = Expression->GetClass()});
				Values.clear();
				bValid &= CaptureMaterialExpressionProperties(*Expression, Values);
				Captured.Fields.reserve(Values.size());
				for (auto& Value : Values)
				{
					auto& Field = Captured.Fields.emplace_back(FField{.Value = std::move(Value)});
					for (const auto& Key : Field.Value.GetReferencedObjectKeys())
					{
						const auto* Object = Key.ResolveObjectPtr();
						const auto* Node = Cast<DMaterialExpression>(Object);
						if (Node && Node->GetOuter() == &Draft) Field.References.push_back({.Node = Node->Id});
						else Field.References.push_back({.Object = Key, .Path = Object ? Object->GetObjectPath() : std::string{}});
					}
				}
			}
		}

		auto CompareTo(const FSnapshot& Applied) const -> EMaterialDraftChange
		{
			if (!bValid || !Applied.bValid || Graph.Domain != Applied.Graph.Domain || Graph.Properties != Applied.Graph.Properties
				|| Graph.RootInputs != Applied.Graph.RootInputs || Expressions != Applied.Expressions) return EMaterialDraftChange::Semantic;
			if (Graph.Layout != Applied.Graph.Layout) return EMaterialDraftChange::LayoutOnly;
			return EMaterialDraftChange::None;
		}
	};

	auto FMaterialDraftChanges::Read(DObject& Draft) const -> FState
	{
		const auto Revision = GetMaterialGraphChangeSource(Draft).GetEditRevision();
		const bool bDirty = Draft.GetPackage()->IsDirty();
		if (!Current.Snapshot || Current.Revision != Revision || Current.bPackageDirty != bDirty)
		{
			Current.Snapshot = std::make_shared<FSnapshot>(Draft);
			Current.Revision = Revision;
			Current.bPackageDirty = bDirty;
			Current.Change = Applied.Snapshot ? Current.Snapshot->CompareTo(*Applied.Snapshot) : EMaterialDraftChange::None;
		}
		return Current;
	}

	auto FMaterialDraftChanges::RecordApplied(const FState& InApplied) -> void
	{
		Applied = InApplied;
		Current = {};
	}
}
