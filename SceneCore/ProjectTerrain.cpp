#include "ProjectTerrain.h"
#include "GeoMath.h"
#include "MapImpl.h"
#include <QFile>
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <locale>
#include <sstream>

namespace
{
constexpr std::uint64_t MaxVertices = 262144;
bool Same(double a, double b) { return a == b || (std::isnan(a) && std::isnan(b)); }
bool Number(const std::string& token, double& value)
{
    std::istringstream input(token);
    input.imbue(std::locale::classic());
    input >> value;
    return input && input.peek() == std::char_traits<char>::eof();
}
}

std::shared_ptr<const ProjectTerrain> ProjectTerrain::Create(const VMapTerrain::Grid& grid, std::string& error)
{
    error.clear();
    const auto& meta = grid.metadata;
    if(meta.sourceId.empty() || meta.version == 0 || meta.horizontalCrs != "EPSG:4326" ||
       meta.verticalDatum != "WGS84_ELLIPSOID_METRE")
    { error = "Explicit source, positive version, EPSG:4326 and WGS84_ELLIPSOID_METRE required"; return {}; }
    if(!ValidateSampleLimits(grid, error)) return {};
    auto terrain = std::shared_ptr<ProjectTerrain>(new ProjectTerrain);
    terrain->m_grid = grid;
    terrain->m_sampler = GisMath::TerrainGrid(GisMath::TerrainGridView{
        grid.columns, grid.rows, grid.westCenter, grid.southCenter,
        grid.longitudeStep, grid.latitudeStep, terrain->m_grid.elevations.data(),
        terrain->m_grid.elevations.size(), grid.noData});
    if(!terrain->m_sampler.IsValid())
    { error = "Invalid geographic terrain dimensions, geometry, sample count, elevation or NoData marker"; return {}; }
    const double dx = (grid.columns - 1) * grid.longitudeStep;
    const double dy = (grid.rows - 1) * grid.latitudeStep;
    const double north = grid.southCenter + dy;
    if(grid.longitudeStep < 1e-9 || grid.latitudeStep < 1e-9 ||
       grid.longitudeStep > 0.002 || grid.latitudeStep > 0.002 || dx > 0.5 || dy > 0.5 ||
       grid.southCenter < -85.0 || north > 85.0)
    { error = "Only local grids (span <=0.5 degree per axis, latitude within +/-85, step 1e-9..0.002 degree) supported"; return {}; }
    terrain->m_origin = GeoMath::GeodeticToEcef(grid.westCenter + dx / 2, grid.southCenter + dy / 2, 0.0);
    terrain->m_vertices.reserve(std::uint64_t(grid.columns) * grid.rows);
    for(std::uint32_t row = 0; row < grid.rows; ++row)
        for(std::uint32_t col = 0; col < grid.columns; ++col)
        {
            const auto h = grid.elevations[std::size_t(row) * grid.columns + col];
            const auto p = GisMath::TerrainGrid::IsMissing(h, grid.noData) ? vsg::dvec3{} :
                GeoMath::GeodeticToEcef(grid.westCenter + col * grid.longitudeStep,
                                       north - row * grid.latitudeStep, h) - terrain->m_origin;
            terrain->m_vertices.emplace_back(float(p.x), float(p.y), float(p.z));
        }
    terrain->m_indices = terrain->m_sampler.BuildIndices();
    terrain->m_meshIndex.Build(terrain->m_vertices, terrain->m_indices);
    return terrain;
}

bool ProjectTerrain::ValidateSampleLimits(const VMapTerrain::Grid& grid, std::string& error)
{
    const auto count = std::uint64_t(grid.columns) * grid.rows;
    if(count > MaxVertices || grid.elevations.size() > MaxVertices)
    { error = "VMap local terrain supports at most 262144 samples"; return false; }
    for(double value : grid.elevations)
        if(!GisMath::TerrainGrid::IsMissing(value, grid.noData) && std::abs(value) > 20000.0)
        { error = "Elevation must be finite within +/-20000 metres or explicitly NoData"; return false; }
    error.clear();
    return true;
}

bool ProjectTerrain::Intersect(const vsg::dvec3& worldOrigin, const vsg::dvec3& direction, vsg::dvec3& hit) const
{
    const auto localOrigin = worldOrigin - m_origin;
    double nearest = std::numeric_limits<double>::infinity();
    if(!m_meshIndex.Intersect(m_vertices, m_indices,
        std::array<double, 3>{localOrigin.x, localOrigin.y, localOrigin.z},
        std::array<double, 3>{direction.x, direction.y, direction.z}, nearest)) return false;
    hit = worldOrigin + nearest * direction;
    return true;
}

VMapTerrain::Sample ProjectTerrain::Query(double lon, double lat) const
{
    const auto value = m_sampler.Sample(lon, lat);
    VMapTerrain::Sample sample;
    sample.metadata = Metadata();
    sample.height = value.height;
    switch(value.status)
    {
    case GisMath::TerrainGridStatus::Valid: sample.status = VMapTerrain::Status::Valid; break;
    case GisMath::TerrainGridStatus::OutsideCoverage: sample.status = VMapTerrain::Status::OutsideCoverage; break;
    case GisMath::TerrainGridStatus::NoData: sample.status = VMapTerrain::Status::NoData; break;
    case GisMath::TerrainGridStatus::InvalidCoordinate: sample.status = VMapTerrain::Status::InvalidCoordinate; break;
    case GisMath::TerrainGridStatus::InvalidGrid: sample.status = VMapTerrain::Status::NotConfigured; break;
    }
    return sample;
}

double ProjectTerrain::Height(double lon, double lat) const
{
    return m_sampler.Height(lon, lat);
}

double ProjectTerrain::LegacyHeight(float lon, float lat) const
{
    double x = lon, y = lat;
    const double east = m_grid.westCenter + (m_grid.columns - 1) * m_grid.longitudeStep;
    const double north = m_grid.southCenter + (m_grid.rows - 1) * m_grid.latitudeStep;
    if(lon == float(m_grid.westCenter)) x = m_grid.westCenter;
    else if(lon == float(east)) x = east;
    if(lat == float(m_grid.southCenter)) y = m_grid.southCenter;
    else if(lat == float(north)) y = north;
    return Height(x, y);
}

bool ProjectTerrain::Equals(const ProjectTerrain& other) const
{
    const auto& a = m_grid; const auto& b = other.m_grid;
    return a.metadata.projectId == b.metadata.projectId && a.metadata.sourceId == b.metadata.sourceId && a.metadata.version == b.metadata.version &&
        a.columns == b.columns && a.rows == b.rows && a.westCenter == b.westCenter && a.southCenter == b.southCenter &&
        a.longitudeStep == b.longitudeStep && a.latitudeStep == b.latitudeStep && a.noData.has_value() == b.noData.has_value() &&
        (!a.noData || Same(*a.noData, *b.noData)) &&
        std::equal(a.elevations.begin(), a.elevations.end(), b.elevations.begin(), b.elevations.end(), Same);
}

bool ProjectTerrain::ReadAscii(const std::string& path, const VMapTerrain::Metadata& meta, VMapTerrain::Grid& grid, std::string& error)
{
    QFile file(QString::fromUtf8(path.data(), int(path.size())));
    if(!file.open(QIODevice::ReadOnly) || file.size() > 32 * 1024 * 1024)
    { error = "Cannot read ASCII grid or file exceeds 32 MiB"; return false; }
    std::istringstream input(file.readAll().toStdString());
    input.imbue(std::locale::classic());
    VMapTerrain::Grid parsed;
    parsed.metadata = meta;
    std::string key, token;
    bool columns = false, rows = false, x = false, y = false, cell = false, nodata = false;
    bool cornerX = false, cornerY = false;
    for(int field = 0; field < 6; ++field)
    {
        if(!(input >> key)) { error = "Incomplete ASCII grid header"; return false; }
        double value;
        if(columns && rows && x && y && cell && Number(key, value))
        { parsed.elevations.push_back(value); break; }
        std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        if(!(input >> token) || !Number(token, value) || !std::isfinite(value))
        { error = "Invalid ASCII grid header value"; return false; }
        if(key == "ncols" && !columns && value >= 2 && value <= MaxVertices && value == std::floor(value))
        { parsed.columns = std::uint32_t(value); columns = true; }
        else if(key == "nrows" && !rows && value >= 2 && value <= MaxVertices && value == std::floor(value))
        { parsed.rows = std::uint32_t(value); rows = true; }
        else if((key == "xllcorner" || key == "xllcenter") && !x)
        { parsed.westCenter = value; cornerX = key == "xllcorner"; x = true; }
        else if((key == "yllcorner" || key == "yllcenter") && !y)
        { parsed.southCenter = value; cornerY = key == "yllcorner"; y = true; }
        else if(key == "cellsize" && !cell && value > 0)
        { parsed.longitudeStep = parsed.latitudeStep = value; cell = true; }
        else if(key == "nodata_value" && !nodata)
        { parsed.noData = value; nodata = true; }
        else { error = "Unsupported or duplicate ASCII grid header field"; return false; }
    }
    const auto count = std::uint64_t(parsed.columns) * parsed.rows;
    if(!columns || !rows || !x || !y || !cell || count > MaxVertices)
    { error = "Incomplete or oversized ASCII grid"; return false; }
    if(cornerX != cornerY)
    { error = "ASCII grid must pair xllcorner/yllcorner or xllcenter/yllcenter"; return false; }
    if(cornerX) parsed.westCenter += parsed.longitudeStep / 2.0;
    if(cornerY) parsed.southCenter += parsed.latitudeStep / 2.0;
    while(input >> token)
    {
        double value;
        if(parsed.elevations.size() >= count || !Number(token, value))
        { error = "Invalid ASCII grid sample or extra data"; return false; }
        parsed.elevations.push_back(value);
    }
    if(parsed.elevations.size() != count) { error = "ASCII grid sample count mismatch"; return false; }
    grid = std::move(parsed);
    return true;
}

namespace VMapTerrain
{
bool SetGrid(IMap* map, const Grid& grid, std::string* error)
{
    std::string message;
    auto terrain = ProjectTerrain::Create(grid, message);
    auto* impl = dynamic_cast<CMapImpl*>(map);
    bool success = terrain && impl && impl->SetProjectTerrain(std::move(terrain), message);
    if(!impl) message = "Map is not a VMap implementation";
    if(error) *error = message;
    return success;
}
bool LoadAsciiGrid(IMap* map, const std::string& path, const Metadata& meta, std::string* error)
{
    Grid grid;
    std::string message;
    if(!ProjectTerrain::ReadAscii(path, meta, grid, message)) { if(error) *error = message; return false; }
    return SetGrid(map, grid, error);
}
bool Clear(IMap* map)
{
    auto* impl = dynamic_cast<CMapImpl*>(map);
    if(!impl) return false;
    std::string unused;
    return impl->SetProjectTerrain({}, unused);
}
Sample Query(IMap* map, double lon, double lat)
{
    auto* impl = dynamic_cast<CMapImpl*>(map);
    const auto terrain = impl ? impl->ProjectTerrainSnapshot() : nullptr;
    return terrain ? terrain->Query(lon, lat) : Sample{};
}
std::optional<Metadata> Source(IMap* map)
{
    auto* impl = dynamic_cast<CMapImpl*>(map);
    const auto terrain = impl ? impl->ProjectTerrainSnapshot() : nullptr;
    return terrain ? std::optional<Metadata>(terrain->Metadata()) : std::nullopt;
}
bool SnapshotGrid(IMap* map, Grid& out)
{
    auto* impl = dynamic_cast<CMapImpl*>(map);
    const auto terrain = impl ? impl->ProjectTerrainSnapshot() : nullptr;
    if(!terrain) return false;
    out = terrain->Grid();
    return true;
}
}
