#pragma once

#include "Actors/SceneOutlinerDragDrop.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Workspace/LevelEditorContext.h"

namespace Durin::LevelEditor
{
	// Process-local ImGui payload. A folder has only the header. Actor keys follow a header with no folder.
	struct FWorldOutlinerDragSnapshot
	{
		TObjectKey<DLevel> Level;
		FGuid Folder;
		uint32 Count = 0;

		static auto CaptureActors(const FLevelEditorContext& Context) -> std::vector<uint8>
		{
			const auto& Selected = Context.GetSelectedActors();
			const FWorldOutlinerDragSnapshot Header{TObjectKey<DLevel>(Context.GetLevel()), {}, static_cast<uint32>(Selected.size())};
			std::vector<uint8> Bytes(sizeof(Header) + Selected.size() * sizeof(TObjectKey<AActor>));
			std::memcpy(Bytes.data(), &Header, sizeof(Header));
			auto* Next = Bytes.data() + sizeof(Header);
			for (const auto& Actor : Selected)
			{
				const TObjectKey<AActor> Key(Actor.Get());
				std::memcpy(Next, &Key, sizeof(Key));
				Next += sizeof(Key);
			}
			return Bytes;
		}

		static auto ActorCount(size_t Size) -> size_t
		{
			return Size > sizeof(FWorldOutlinerDragSnapshot) ? (Size - sizeof(FWorldOutlinerDragSnapshot)) / sizeof(TObjectKey<AActor>) : 0;
		}

		static auto Decode(const void* Data, size_t Size) -> std::shared_ptr<FSceneOutlinerDragDropOp>
		{
			static_assert(std::is_trivially_copyable_v<FWorldOutlinerDragSnapshot> && std::is_trivially_copyable_v<TObjectKey<AActor>>);
			FWorldOutlinerDragSnapshot Header;
			if (!Data || Size < sizeof(Header)) return {};
			std::memcpy(&Header, Data, sizeof(Header));
			if (Header.Folder.IsValid())
			{
				if (Header.Count || Size != sizeof(Header)) return {};
				return std::make_shared<FActorFolderDragDropOp>(Header.Level, Header.Folder, "");
			}
			const auto Count = ActorCount(Size);
			if (!Count || Count != Header.Count || Size != sizeof(Header) + Count * sizeof(TObjectKey<AActor>)) return {};
			std::vector<TObjectKey<AActor>> Actors(Count);
			std::memcpy(Actors.data(), static_cast<const uint8*>(Data) + sizeof(Header), Size - sizeof(Header));
			return std::make_shared<FActorDragDropOp>(Header.Level, std::move(Actors), "");
		}
	};
}
