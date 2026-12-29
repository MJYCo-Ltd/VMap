#include <Plot/Map/WaterVolumes.h>
#include "MapImpl.h"
#include "ProjectTerrain.h"
#include "ExtraNodes.h"
#include <algorithm>
#include <cmath>

namespace
{
Hydrology::Survey Survey(const VMapTerrain::Grid& grid)
{
    const auto& meta = grid.metadata;
    return {{meta.projectId, meta.sourceId, meta.version, meta.horizontalCrs, meta.verticalDatum, "m"},
        {grid.columns, grid.rows, grid.westCenter, grid.southCenter, grid.longitudeStep, grid.latitudeStep,
         grid.elevations.data(), grid.elevations.size(), grid.noData}};
}
}

namespace VMapWater
{
Hydrology::StorageResult Storage(IMap* map, const Hydrology::Domain& domain, const Hydrology::Levels& levels)
{
    auto* impl = dynamic_cast<CMapImpl*>(map);
    const auto terrain = impl ? impl->ProjectTerrainSnapshot() : nullptr;
    Hydrology::StorageResult result;
    if(!terrain)
    {
        result.status = Hydrology::Status::InvalidInput;
        result.error = "No verified engineering terrain is configured for this map";
        return result;
    }
    result = Hydrology::Storage(Survey(terrain->Grid()), domain, levels);
    if(impl->ProjectTerrainSnapshot() != terrain)
    {
        result = {};
        result.status = Hydrology::Status::StaleSource;
        result.error = "Engineering terrain changed during storage calculation";
    }
    return result;
}

Hydrology::ChangeResult Compare(IMap* map, const VMapTerrain::Grid& previous,
    const Hydrology::Domain& domain, IMapCoverImage* cover)
{
    auto* impl = dynamic_cast<CMapImpl*>(map);
    auto* layer = dynamic_cast<CMapCoverImageImpl*>(cover);
    Hydrology::ChangeResult result;
    if(cover && (!impl || !layer || cover->GetBoundSceneGraph() != map->GetBoundSceneGraph()))
    {
        result.status = Hydrology::Status::InvalidInput;
        result.error = "Water cover must be a VMap layer belonging to this map";
        return result; // Never mutate another map's layer.
    }
    const auto state = layer ? layer->WaterInput() : WaterCoverInput{};
    if(layer && !state.acceptsWater)
    {
        result.status = Hydrology::Status::InvalidInput;
        result.error = "Use an independent blank water layer; ordinary cover data is preserved";
        return result;
    }
    const auto fail = [&](Hydrology::Status status, const char* error)
    {
        if(layer) layer->DisableWaterCover(state.generation);
        Hydrology::ChangeResult failed;
        failed.status = status;
        failed.error = error;
        return failed;
    };
    const auto terrain = impl ? impl->ProjectTerrainSnapshot() : nullptr;
    if(!terrain) return fail(Hydrology::Status::InvalidInput, "No verified engineering terrain is configured for this map");
    std::string validationError;
    if(!ProjectTerrain::ValidateSampleLimits(previous, validationError))
        return fail(Hydrology::Status::InvalidInput, validationError.c_str());
    result = Hydrology::Compare(Survey(previous), Survey(terrain->Grid()), domain);
    if(impl->ProjectTerrainSnapshot() != terrain)
        return fail(Hydrology::Status::StaleSource, "Engineering terrain changed during change calculation");
    if(result.status != Hydrology::Status::Complete && result.status != Hydrology::Status::Partial)
    {
        if(layer) layer->DisableWaterCover(state.generation);
        return result;
    }
    if(layer)
    {
        const auto& grid = terrain->Grid();
        CoverInfo info;
        info.nXNum = int(grid.columns); info.nYNum = int(grid.rows);
        double maximum = 0.0;
        for(auto index : result.indices)
        {
            const double change = result.vertexChangeM[index];
            if(std::isfinite(change)) maximum = std::max(maximum, std::abs(change));
        }
        // A symmetric display range keeps new-minus-old signs comparable.
        if(maximum == 0.0) maximum = 1.0;
        info.dMin = -maximum; info.dMax = maximum;
        info.vPosInfo.reserve(result.vertexChangeM.size());
        const double north = grid.southCenter + (grid.rows - 1) * grid.latitudeStep;
        for(std::uint32_t row = 0; row < grid.rows; ++row)
            for(std::uint32_t col = 0; col < grid.columns; ++col)
                info.vPosInfo.push_back({grid.westCenter + col * grid.longitudeStep, north - row * grid.latitudeStep,
                    result.vertexChangeM[std::size_t(row) * grid.columns + col]});
        auto water = std::make_shared<WaterCoverData>();
        water->terrain = terrain;
        water->indices = result.indices;
        if(!layer->SetWaterCover(std::move(info), std::move(water), state.generation))
            return fail(Hydrology::Status::StaleSource, "Water layer input changed during calculation");
        if(impl->ProjectTerrainSnapshot() != terrain)
        {
            layer->DisableWaterCover(state.generation + 1);
            return fail(Hydrology::Status::StaleSource, "Engineering terrain changed before water layer publication completed");
        }
    }
    return result;
}
}
