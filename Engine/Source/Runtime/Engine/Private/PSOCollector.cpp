#include "PSOPrecacheMaterial.h"

#include "Materials/MaterialInterface.h"
#include "Materials/MaterialShaderMap.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
    namespace
    {
        struct FCollectorRegistry
        {
            std::array<PSOCollectorCreateFunction, FPSOCollectorCreateManager::MaxPSOCollectorCount> Factories{};
            int32 Count = 0;
        };

        constinit FCollectorRegistry Registries[static_cast<size_t>(EShadingPath::Num)];

        auto Registry(EShadingPath Path) -> FCollectorRegistry&
        {
            require(Path < EShadingPath::Num);
            return Registries[static_cast<size_t>(Path)];
        }
    }

    FRegisterPSOCollectorCreateFunction::FRegisterPSOCollectorCreateFunction(PSOCollectorCreateFunction Create,
        EShadingPath Path) : ShadingPath(Path)
    {
        auto& R = Registry(Path);
        require(Create && R.Count < FPSOCollectorCreateManager::MaxPSOCollectorCount);
        Index = R.Count++;
        R.Factories[Index] = Create;
    }

    FRegisterPSOCollectorCreateFunction::~FRegisterPSOCollectorCreateFunction()
    {
        Registry(ShadingPath).Factories[Index] = nullptr;
    }

    auto FPSOCollectorCreateManager::GetCreateFunction(EShadingPath Path, int32 Index) -> PSOCollectorCreateFunction
    {
        const auto& R = Registry(Path);
        require(Index >= 0 && Index < R.Count);
        return R.Factories[Index];
    }

    auto FPSOCollectorCreateManager::GetPSOCollectorCount(EShadingPath Path) -> int32
    {
        return Registry(Path).Count;
    }

    auto FMaterialShaderMap::CollectPSOPrecacheData(const FMaterialPSOPrecacheParams& Params) const -> FPSOPrecacheDataArray
    {
        CheckGameThread();
        if (!Params.Material || Params.Material->GetGameThreadShaderMap().get() != this || !IsComplete(RequiredEntries))
            return {};

        FPSOPrecacheDataArray Initializers;
        constexpr auto Path = EShadingPath::Deferred;
        const int32 Count = FPSOCollectorCreateManager::GetPSOCollectorCount(Path);
        for (int32 Index = 0; Index < Count; ++Index) {
            const auto Create = FPSOCollectorCreateManager::GetCreateFunction(Path, Index);
            if (!Create) continue;
            if (auto Collector = Create())
                Collector->CollectPSOInitializers(Params, Initializers);
        }
        return Initializers;
    }
}
