#include "MaterialGraphCanvas.h"
#include "Editor/EditorEngine.h"
#include "Materials/MaterialExpressionTextureParameter.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "RenderResource.h"
#include "MaterialGraphCommands.h"
#include "Asset/Asset.h"
#include "Asset/Load.h"
#include "Preview/TexturePreview.h"
#include "Asset/AssetDragDrop.h"
#include "MonaCoreGlobals.h"
#include "MonaUIBackend.h"
#include "Texture/Texture2D.h"

namespace Durin::MaterialEditor
{
	namespace
	{
		struct FRegisteredPreview
		{
			FTexturePreview Preview;
			Mona::IMonaUIBackend* Backend = nullptr;
		};
		// Coalesce bounded built previews across nodes and open documents.
		std::unordered_map<FRHITexture*, std::weak_ptr<FRegisteredPreview>> Registrations;
	}
	struct FMaterialGraphCanvas::FTexturePreviewState
	{
		std::unordered_map<FGuid, std::shared_ptr<FRegisteredPreview>> Nodes;
	};
	auto FMaterialGraphCanvas::UpdateTexturePreviews(DMaterial& Material) -> void
	{
		auto* Backend = Mona::GetActiveUIBackend();
		if (!Backend) { TexturePreviews.reset(); return; }
		if (!TexturePreviews) TexturePreviews = std::make_shared<FTexturePreviewState>();
		std::unordered_map<FGuid, std::shared_ptr<FRegisteredPreview>> Current;
		for (const auto& Expression : Material.GetExpressionCollection().Expressions)
		{
			const auto* Parameter = Cast<DMaterialExpressionTextureParameter>(Expression.Get());
			if (!Parameter || !Parameter->DefaultValue.Texture.IsValid()) continue;
			auto* Asset = Cast<DTexture2D>(Parameter->DefaultValue.Texture.Get());
			if (!Asset) continue;
			if (!Asset->IsAsyncCacheComplete() || Asset->HasPendingRenderResourceInitialization()) continue;
			const auto* Resource = Asset->GetResource();
			if (!Resource || Resource->IsProxy()) continue;
			auto Allocation = Resource->GetTextureRHI_GameThread();
			if (!Allocation) continue;
			auto& Entry = Registrations[Allocation.GetReference()];
			auto Shared = Entry.lock();
			if (!Shared || Shared->Backend != Backend)
			{
				Shared = std::make_shared<FRegisteredPreview>();
				Shared->Backend = Backend;
				Entry = Shared;
			}
			Shared->Preview.SetTexture(Allocation, 256, 256, {.Usage = Asset->GetUsage()});
			Current.emplace(Expression->Id, std::move(Shared));
		}
		TexturePreviews->Nodes = std::move(Current);
		std::erase_if(Registrations, [](const auto& Entry) { return Entry.second.expired(); });
	}
	auto FMaterialGraphCanvas::DrawTexturePreview(const FGuid& NodeId, const ImVec2& Position, float Size) -> void
	{
		if (TexturePreviews)
			if (const auto Found = TexturePreviews->Nodes.find(NodeId); Found != TexturePreviews->Nodes.end())
			{
				auto* Backend = Mona::GetActiveUIBackend();
				auto* Texture = Found->second->Preview.GetTexture();
				if (Backend && Texture)
				{
					const auto Cursor = ImGui::GetCursorScreenPos();
					ImGui::SetCursorScreenPos(Position);
					const bool bDrawn = Backend->DrawImage(Texture, {Size, Size});
					ImGui::SetCursorScreenPos(Cursor);
					ImGui::Dummy({0.0f, 0.0f});
					if (bDrawn) return;
				}
			}
		auto* DrawList = ImGui::GetWindowDrawList();
		DrawList->AddRectFilled(Position, {Position.x + Size, Position.y + Size}, IM_COL32(62, 67, 76, 255), 3);
		auto* Font = ImGui::GetFont();
		const float FontSize = Size * 0.18f;
		const auto LabelSize = Font->CalcTextSizeA(FontSize, FLT_MAX, 0.0f, "Texture");
		DrawList->AddText(Font, FontSize, {Position.x + (Size - LabelSize.x) * 0.5f,
			Position.y + (Size - LabelSize.y) * 0.5f}, IM_COL32(180, 187, 200, 255), "Texture");
	}
	auto FMaterialGraphCanvas::AcceptTextureDrop(DMaterial& Material, DTransactor& Transactions,
		const ImVec2& CanvasMinimum) -> void
	{
		if (GetTransactionEditor() != GEditor || (GEditor && GEditor->GetTransactor() != &Transactions)) return;
		if (!ImGui::BeginDragDropTarget()) return;
		if (const auto* Payload = ImGui::AcceptDragDropPayload(AssetDragDropPayloadType))
			if (Payload->DataSize == sizeof(FAssetDragDropPayload))
			{
				const auto& Asset = *static_cast<const FAssetDragDropPayload*>(Payload->Data);
				FSoftObjectPath Path;
				DTexture2D* Texture = nullptr;
				if (FSoftObjectPath::TryCreate(Asset.AssetPath.data(), Path) && (Texture = LoadObject<DTexture2D>(Path)))
				{
					auto Candidate = Material.GetExpressionCollection();
					{
						TStrongObjectPtr<DMaterialExpressionTextureSampleParameter2D> Expression(
							NewObject<DMaterialExpressionTextureSampleParameter2D>());
						Expression->Id = FGuid::NewGuid();
						Expression->Metadata.Id = FGuid::NewGuid();
						const auto BaseName = Texture->GetName();
						Expression->Metadata.Name = FName(BaseName);
						for (uint32 Suffix = 1; Material.FindParameterDefinition(Expression->Metadata.Name); ++Suffix)
							Expression->Metadata.Name = FName(std::format("{}{}", BaseName, Suffix));
						Expression->Metadata.DisplayName = Expression->Metadata.Name.ToString();
						Expression->DefaultValue.Texture = Texture;
						Expression->TextureUsage = Texture->GetUsage();
						if (Texture->GetUsage() == ETextureUsage::Normal)
							Expression->DefaultValue.TextureFallback = EMaterialTextureFallback::FlatRGNormal;
						const auto Id = Expression->Id;
						Candidate.Expressions.emplace_back(Expression.Get());
						const auto Position = ScreenToGraph(ImGui::GetMousePos(), CanvasMinimum);
						GraphEditInternals::SetNodeLayout(*Expression,
							static_cast<int32>(Position.x), static_cast<int32>(Position.y));
						const auto Result = GraphEditInternals::CommitGraphEdit(Material, true, "Add Texture Sample Parameter", Candidate);
						if (CheckCommand(Result)) SelectionManager.SelectOnly(Id);
					}
				}
				else ReportError("Drop a Texture2D asset to create a sample parameter.");
			}
		ImGui::EndDragDropTarget();
	}
}
