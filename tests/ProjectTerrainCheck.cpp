#include <ISceneCore.h>
#include <Plot/Map/IMap.h>
#include <Plot/Map/ProjectTerrain.h>
#include <Plot/Map/WaterVolumes.h>
#include <Plot/Map/IMapCoverImage.h>
#include <QApplication>
#include <QFile>
#include <QTemporaryDir>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <thread>

namespace
{
VMapTerrain::Grid Fixture()
{
    VMapTerrain::Grid grid;
    grid.metadata = {"survey-A", 1, "EPSG:4326", "WGS84_ELLIPSOID_METRE"};
    grid.columns = grid.rows = 2;
    grid.westCenter = 110.0; grid.southCenter = 30.0;
    grid.longitudeStep = grid.latitudeStep = 0.001;
    grid.noData = -9999.0;
    grid.elevations = {-10.0, 0.0, 10.0, 20.0};
    return grid;
}
bool Write(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}
}

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    if(!CheckPC(argv)) return 2;
    auto* core = GetSceneCore();
    if(!core) return 2;
    auto* manager = core->GetSceneGraphManager();
    auto* scene = manager->CreateSceneGraph(ISceneGraph::SCENEGRAPH_3D);
    auto* other = manager->CreateSceneGraph(ISceneGraph::SCENEGRAPH_2D);
    auto* custom = manager->CreateSceneGraph(ISceneGraph::SCENEGRAPH_USER_EARTH);
    if(!scene || !other || !custom || !scene->GetMap() || !other->GetMap() || !custom->GetMap())
    { CloseSceneCore(); return 2; }
    auto* map = scene->GetMap();
    int failures = 0;
    const auto check = [&](bool condition, const char* label)
    {
        if(!condition) { ++failures; std::fprintf(stderr, "FAIL: %s\n", label); }
    };
    const auto height = [&](double lon, double lat, double expected, const char* label)
    {
        const auto sample = VMapTerrain::Query(map, lon, lat);
        check(sample.status == VMapTerrain::Status::Valid && std::abs(sample.height - expected) < 1e-7, label);
    };
    check(VMapTerrain::Query(map, 110, 30).status == VMapTerrain::Status::NotConfigured &&
          !VMapTerrain::Source(map), "no engineering source is explicit");
    check(std::isfinite(map->GetHeight(0, 0)) && std::isfinite(map->getEvelation(0, 0)), "legacy background remains available");
    auto grid = Fixture();
    std::string error;
    check(VMapTerrain::SetGrid(map, grid, &error) && error.empty(), "public IMap engineering import");
    height(110, 30.001, -10, "negative north-west vertex");
    height(110.001, 30.001, 0, "real zero north-east vertex");
    height(110, 30, 10, "south-west vertex / north-first rows");
    height(110.001, 30, 20, "south-east vertex");
    height(110.00025, 30.00025, 7.5, "NW-SW-SE interpolation");
    height(110.00075, 30.00075, 2.5, "NW-SE-NE interpolation");
    height(110.0005, 30.0005, 5, "diagonal interpolation");
    height(110, 30.0005, 0, "west boundary");
    height(110.001, 30.0005, 10, "east boundary");
    height(110.0005, 30.001, -5, "north boundary");
    height(110.0005, 30, 15, "south boundary");
    check(map->GetHeight(110.001f, 30.001f) == 0.0f, "legacy float boundary rounding preserves real zero");
    check(map->getEvelation(110, 30.001) == -10.0, "legacy double delegates authoritative negative value");
    check(VMapTerrain::Query(map, 110.002, 30).status == VMapTerrain::Status::OutsideCoverage &&
          std::isnan(map->getEvelation(110.002, 30)), "outside engineering coverage never uses background");
    check(VMapTerrain::Query(map, std::numeric_limits<double>::infinity(), 30).status == VMapTerrain::Status::InvalidCoordinate,
          "non-finite coordinate rejected");
    check(VMapTerrain::SetGrid(map, grid), "exact repeat is idempotent");
    auto invalid = grid;
    invalid.elevations[0] = 999;
    check(!VMapTerrain::SetGrid(map, invalid, &error) && !error.empty(), "same source/version with different data rejected");
    height(110, 30.001, -10, "failed import retains previous immutable source");
    invalid = grid; invalid.metadata.verticalDatum = "unknown";
    check(!VMapTerrain::SetGrid(map, invalid), "unknown vertical datum rejected");
    invalid = grid; invalid.metadata.horizontalCrs = "EPSG:3857";
    check(!VMapTerrain::SetGrid(map, invalid), "unsupported CRS rejected");
    invalid = grid; invalid.metadata.version = 0;
    check(!VMapTerrain::SetGrid(map, invalid), "zero version rejected");
    invalid = grid; invalid.elevations[1] = std::numeric_limits<double>::quiet_NaN();
    check(!VMapTerrain::SetGrid(map, invalid), "undeclared NaN rejected");
    invalid = grid; invalid.longitudeStep = 0.1;
    check(!VMapTerrain::SetGrid(map, invalid), "coarse cell visual chord error bounded by explicit limit");
    invalid = grid; invalid.elevations.pop_back();
    check(!VMapTerrain::SetGrid(map, invalid), "sample count mismatch rejected");
    check(!VMapTerrain::SetGrid(custom->GetMap(), grid), "user map scene rejects project terrain");
    check(VMapTerrain::Query(other->GetMap(), 110, 30).status == VMapTerrain::Status::NotConfigured,
          "per-map state isolation");
    grid.metadata.version = 2;
    grid.elevations[2] = -9999;
    check(VMapTerrain::SetGrid(map, grid), "newer source version replaces snapshot");
    check(VMapTerrain::Query(map, 110, 30).status == VMapTerrain::Status::NoData &&
          std::isnan(map->GetHeight(110.0f, 30.0f)), "declared NoData remains unknown in old and new API");
    check(VMapTerrain::Query(map, 110.00025, 30.00025).status == VMapTerrain::Status::NoData,
          "triangle with missing corner is not bridged");
    height(110.00075, 30.00075, 2.5, "valid neighbouring triangle survives missing corner");
    height(110.0005, 30.0005, 5, "shared diagonal may use valid adjacent triangle");
    check(!VMapTerrain::SetGrid(map, Fixture()), "older version rejected");
    grid.metadata.version = 3;
    grid.elevations = {-9999, 0, -9999, -9999};
    check(VMapTerrain::SetGrid(map, grid), "isolated survey vertex accepted");
    height(110.001, 30.001, 0, "isolated valid zero is not lost");
    check(VMapTerrain::Query(map, 110.0005, 30.0005).status == VMapTerrain::Status::NoData, "no face from isolated samples");
    grid.metadata.version = 4; grid.elevations.assign(4, -9999);
    check(VMapTerrain::SetGrid(map, grid) && VMapTerrain::Query(map, 110, 30).status == VMapTerrain::Status::NoData,
          "all-NoData source is explicit empty coverage");
    grid.metadata.version = 5; grid.elevations.assign(4, 0);
    grid.longitudeStep = grid.latitudeStep = 0.002;
    check(VMapTerrain::SetGrid(map, grid), "largest supported cell");
    height(110.001, 30.001, 0, "flat real zero cell center has no ellipsoid chord error");
    grid = Fixture(); grid.metadata.version = 6;
    grid.columns = 3; grid.longitudeStep = 0.0005; grid.latitudeStep = 0.001;
    grid.elevations = {0, 1, 2, 10, 11, 12};
    check(VMapTerrain::SetGrid(map, grid), "non-square angular resolution memory grid");
    height(110.00025, 30.00075, 3, "different resolution interpolation");
    check(VMapTerrain::Source(map)->version == 6, "source metadata updated");

    QTemporaryDir temporary;
    check(temporary.isValid(), "temporary fixture directory");
    const auto ascii = temporary.filePath("survey.asc");
    check(Write(ascii, "ncols 2\nnrows 2\nxllcorner 110\nyllcorner 30\ncellsize 0.001\nNODATA_value -9999\n-10 0\n-9999 20\n"), "write ASCII fixture");
    auto meta = grid.metadata; meta.sourceId = "ascii"; meta.version = 1; meta.projectId = "ascii-project";
    check(VMapTerrain::LoadAsciiGrid(map, ascii.toStdString(), meta, &error), "ASCII corner import");
    height(110.0005, 30.0015, -10, "ASCII corner becomes sample center");
    height(110.0015, 30.0015, 0, "ASCII north-first real zero");
    check(VMapTerrain::Query(map, 110.0005, 30.0005).status == VMapTerrain::Status::NoData, "ASCII declared NoData");
    check(VMapTerrain::Query(map, 110, 30).status == VMapTerrain::Status::OutsideCoverage, "ASCII outer half cell not extrapolated");
    check(!map->LoadUserMap(ascii.toStdString(), false), "active project terrain excludes user-map request");
    check(Write(ascii, "ncols 2\nnrows 2\nxllcenter 110\nyllcenter 30\ncellsize 0.001\n-1 0 1 2\n"), "write center fixture");
    meta.version = 2;
    check(VMapTerrain::LoadAsciiGrid(map, ascii.toStdString(), meta), "ASCII center import without NoData header");
    height(110, 30.001, -1, "ASCII center coordinate unchanged");
    VMapTerrain::Grid asciiSnapshot;
    check(VMapTerrain::SnapshotGrid(map, asciiSnapshot) && asciiSnapshot.metadata.projectId == "ascii-project" &&
          asciiSnapshot.metadata.version == 2 && asciiSnapshot.elevations == std::vector<double>({-1, 0, 1, 2}),
          "real ASCII import exports a verified previous epoch");
    check(Write(ascii, "ncols 2\nnrows 2\nxllcenter 110\nyllcenter 30\ncellsize 0.001\n1 2 3\n"), "write truncated fixture");
    meta.version = 3;
    check(!VMapTerrain::LoadAsciiGrid(map, ascii.toStdString(), meta) && VMapTerrain::Source(map)->version == 2,
          "truncated import leaves current version intact");
    check(Write(ascii, "ncols 2\nnrows 2\nxllcorner 110\nyllcenter 30\ncellsize 0.001\n1 2 3 4\n"), "write mixed-origin fixture");
    check(!VMapTerrain::LoadAsciiGrid(map, ascii.toStdString(), meta, &error) && !error.empty() &&
          VMapTerrain::Source(map)->version == 2, "mixed corner/center origin rejected without replacing source");
    height(110, 30.001, -1, "mixed-origin failure preserves source data");
    check(VMapTerrain::Clear(map) && !VMapTerrain::Source(map), "clear removes engineering authority");
    check(VMapTerrain::Query(map, 110, 30).status == VMapTerrain::Status::NotConfigured &&
          std::isfinite(map->getEvelation(0, 0)), "clear restores legacy background compatibility");
    check(map->LoadUserMap(ascii.toStdString(), false), "clear restores user-map requests");
    check(!VMapTerrain::SetGrid(map, Fixture()), "pending user world blocks project activation");
    map->ChangeMapType(MAP_2D);
    check(VMapTerrain::SetGrid(map, Fixture()), "default-map request cancels pending user world");
    map->ChangeMapType(MAP_3D);
    height(110, 30.001, -10, "dimension request preserves engineering source");

    const auto domainFor = [](const VMapTerrain::Grid& survey)
    {
        // Explicit synthetic per-face plan areas exercise API plumbing; these
        // values are not inferred survey areas from longitude/latitude.
        return Hydrology::Domain{survey.metadata.projectId, "test-boundary", 1, "synthetic-test-areas", 1, "m2",
            {survey.columns, survey.rows, survey.westCenter, survey.southCenter, survey.longitudeStep,
             survey.latitudeStep, survey.metadata.horizontalCrs}, {{true, 3.0, 6.0}}};
    };
    std::atomic_bool stop{false}, consistent{true};
    std::atomic<int> samples{0};
    auto concurrent = Fixture(); concurrent.metadata.sourceId = "concurrent";
    concurrent.metadata.projectId = "concurrent-project";
    concurrent.elevations.assign(4, 1);
    const auto concurrentDomain = domainFor(concurrent);
    const Hydrology::Levels concurrentLevels{"concurrent-project", "synthetic-concurrent-levels", 1,
        "WGS84_ELLIPSOID_METRE", "m", {50.0}};
    auto concurrentPrevious = concurrent;
    concurrentPrevious.metadata.sourceId = "concurrent-previous";
    concurrentPrevious.elevations.assign(4, 0.0);
    bool waterConsistent = true; // Only the reader writes; main reads after join.
    check(VMapTerrain::SetGrid(map, concurrent), "concurrency fixture");
    std::thread reader([&]
    {
        while(!stop.load())
        {
            const auto sample = VMapTerrain::Query(map, 110.0005, 30.0005);
            if(sample.status != VMapTerrain::Status::Valid || std::abs(sample.height - double(sample.metadata.version)) > 1e-9) consistent = false;
            VMapTerrain::Grid exported;
            if(!VMapTerrain::SnapshotGrid(map, exported) || exported.metadata.sourceId != "concurrent" ||
               exported.metadata.projectId != "concurrent-project" || exported.metadata.version < 1 || exported.metadata.version > 30 ||
               exported.elevations.size() != 4 ||
               !std::all_of(exported.elevations.begin(), exported.elevations.end(),
                   [&](double value) { return value == double(exported.metadata.version); })) waterConsistent = false;
            const auto volume = VMapWater::Storage(map, concurrentDomain, concurrentLevels);
            if(volume.status == Hydrology::Status::StaleSource)
            {
                if(!volume.points.empty()) waterConsistent = false;
            }
            else if(volume.status != Hydrology::Status::Complete || volume.current.sourceId != "concurrent" ||
                    volume.current.projectId != "concurrent-project" || volume.current.version < 1 || volume.current.version > 30 ||
                    volume.points.size() != 1 || volume.points[0].levelM != 50.0 ||
                    volume.points[0].waterAreaM2 != 9.0 ||
                    std::abs(volume.points[0].volumeM3 - 9.0 * (50.0 - double(volume.current.version))) > 1e-9)
                waterConsistent = false;
            const auto difference = VMapWater::Compare(map, concurrentPrevious, concurrentDomain);
            if(difference.status == Hydrology::Status::StaleSource)
            {
                if(difference.covered || !difference.vertexChangeM.empty() || !difference.indices.empty()) waterConsistent = false;
            }
            else if(difference.status != Hydrology::Status::Complete || difference.current.sourceId != "concurrent" ||
                    difference.current.projectId != "concurrent-project" || difference.current.version < 1 || difference.current.version > 30 ||
                    difference.previous.sourceId != "concurrent-previous" || difference.previous.version != 1 || !difference.covered ||
                    std::abs(difference.covered->depositionM3 - 9.0 * double(difference.current.version)) > 1e-9 ||
                    std::abs(difference.covered->netM3 - 9.0 * double(difference.current.version)) > 1e-9 ||
                    difference.covered->erosionM3 != 0.0 || difference.vertexChangeM.size() != 4 || difference.indices.size() != 6 ||
                    !std::all_of(difference.vertexChangeM.begin(), difference.vertexChangeM.end(),
                        [&](double value) { return value == double(difference.current.version); })) waterConsistent = false;
            ++samples;
        }
    });
    while(samples.load() == 0) std::this_thread::yield();
    for(std::uint64_t version = 2; version <= 30; ++version)
    {
        concurrent.metadata.version = version; concurrent.elevations.assign(4, double(version));
        check(VMapTerrain::SetGrid(map, concurrent), "concurrent immutable replacement");
        std::this_thread::yield();
    }
    stop = true; reader.join();
    check(consistent && samples > 0, "concurrent sample height and metadata use one snapshot");
    check(waterConsistent && samples > 0, "concurrent grid export and water quantities match their source versions or return empty StaleSource");
    check(VMapTerrain::Clear(map) && VMapTerrain::Clear(map), "clear is idempotent");
    check(!VMapTerrain::SetGrid(nullptr, Fixture()) && !VMapTerrain::Clear(nullptr), "null map is rejected");

    auto currentWater = Fixture();
    currentWater.metadata = {"water-survey", 2, "EPSG:4326", "WGS84_ELLIPSOID_METRE", "water-project"};
    currentWater.elevations.assign(4, 0.0);
    const auto domain = domainFor(currentWater);
    const Hydrology::Levels levels{"water-project", "synthetic-test-levels", 1, "WGS84_ELLIPSOID_METRE", "m", {0, 1, 2}};
    const auto unconfigured = VMapWater::Storage(map, domain, levels);
    check(unconfigured.status == Hydrology::Status::InvalidInput && unconfigured.points.empty(), "storage requires configured terrain");
    auto unchanged = Fixture();
    check(!VMapTerrain::SnapshotGrid(map, unchanged) && unchanged.elevations == Fixture().elevations,
          "failed snapshot export preserves caller data");
    check(VMapTerrain::SetGrid(map, currentWater), "water current survey import");
    auto storage = VMapWater::Storage(map, domain, levels);
    check(storage.status == Hydrology::Status::Complete && storage.current.projectId == "water-project" &&
          storage.current.sourceId == "water-survey" && storage.current.version == 2 && storage.points.size() == 3,
          "storage records exact current source identity");
    check(storage.metadata.waterLevels && storage.metadata.waterLevels->sourceId == "synthetic-test-levels" &&
          storage.metadata.waterLevels->values == levels.values && storage.metadata.domain.boundaryId == "test-boundary" &&
          storage.metadata.domain.areaSourceId == "synthetic-test-areas" && storage.metadata.volumeUnit == "m3",
          "storage owns supplied boundary, area and level provenance");
    if(storage.points.size() == 3)
        check(storage.points[0].volumeM3 == 0 && storage.points[1].volumeM3 == 9 && storage.points[2].volumeM3 == 18,
              "public storage uses supplied plan areas and level order");
    auto tamperedProject = currentWater; tamperedProject.metadata.projectId = "changed-project";
    check(!VMapTerrain::SetGrid(map, tamperedProject) && VMapTerrain::Source(map)->projectId == "water-project",
          "same source version cannot change project identity");
    auto previousWater = currentWater; previousWater.metadata.version = 1; previousWater.elevations.assign(4, -2.0);
    auto* waterCover = dynamic_cast<IMapCoverImage*>(scene->GetPlot()->CreateSceneNode("IMapCoverImage"));
    auto* foreignCover = dynamic_cast<IMapCoverImage*>(other->GetPlot()->CreateSceneNode("IMapCoverImage"));
    check(waterCover && foreignCover, "create independent water layers through public factory");
    auto snapshotBeforeRangeImport = currentWater;
    check(VMapTerrain::SnapshotGrid(map, snapshotBeforeRangeImport), "capture current survey before range imports");
    for(const double elevation : {-32768.0, 20001.0})
    {
        auto outsideRange = previousWater;
        outsideRange.metadata.sourceId = elevation < 0 ? "range-negative" : "range-positive";
        outsideRange.metadata.version = 3;
        outsideRange.elevations.assign(4, elevation);
        const bool imported = VMapTerrain::SetGrid(map, outsideRange);
        check(!imported, "terrain import rejects undeclared out-of-range elevations");
        auto after = Fixture();
        check(VMapTerrain::SnapshotGrid(map, after) && after.metadata.sourceId == snapshotBeforeRangeImport.metadata.sourceId &&
              after.metadata.version == snapshotBeforeRangeImport.metadata.version &&
              after.elevations == snapshotBeforeRangeImport.elevations, "rejected import preserves current snapshot");
        auto rejected = VMapWater::Compare(map, outsideRange, domain, waterCover);
        if(rejected.status != Hydrology::Status::InvalidInput || rejected.covered ||
           !rejected.indices.empty() || !rejected.vertexChangeM.empty())
            std::fprintf(stderr, "out-of-range compare status=%d netM3=%g\n", static_cast<int>(rejected.status),
                         rejected.covered ? rejected.covered->netM3 : std::numeric_limits<double>::quiet_NaN());
        check(rejected.status == Hydrology::Status::InvalidInput && !rejected.covered &&
              rejected.indices.empty() && rejected.vertexChangeM.empty(),
              "comparison rejects undeclared out-of-range elevations without results");
    }
    auto allNoData = previousWater;
    allNoData.noData = -32768.0;
    allNoData.elevations.assign(4, -32768.0);
    auto change = VMapWater::Compare(map, allNoData, domain, waterCover);
    check(change.status == Hydrology::Status::NoCoverage && !change.covered &&
          change.indices.empty() && change.vertexChangeM.empty(), "all declared no-data has no coverage");
    auto localNoData = previousWater;
    localNoData.noData = -32768.0;
    localNoData.elevations = {-2.0, -32768.0, -2.0, -2.0};
    change = VMapWater::Compare(map, localNoData, domain, waterCover);
    check(change.status == Hydrology::Status::Partial && change.covered && change.covered->depositionM3 == 6 &&
          change.coverage.validAreaM2 == 3 && change.coverage.missingAreaM2 == 6 && change.indices.size() == 3 &&
          change.vertexChangeM.size() == 4 && change.vertexChangeM[0] == 2 &&
          std::isnan(change.vertexChangeM[1]) && change.vertexChangeM[2] == 2 && change.vertexChangeM[3] == 2,
          "local declared no-data retains aligned vertex results and covered subtotal");
    for(const double elevation : {-20000.0, 20000.0})
    {
        auto limit = previousWater;
        limit.elevations.assign(4, elevation);
        change = VMapWater::Compare(map, limit, domain, waterCover);
        check(change.status == Hydrology::Status::Complete && change.covered && change.indices.size() == 6 &&
              change.vertexChangeM == std::vector<double>({-elevation, -elevation, -elevation, -elevation}) &&
              (elevation < 0 ? change.covered->depositionM3 : change.covered->erosionM3) == 180000,
              "both legal elevation limits remain calculable");
    }
    change = VMapWater::Compare(map, previousWater, domain, waterCover);
    check(change.status == Hydrology::Status::Complete && change.previous.version == 1 && change.current.version == 2 &&
          change.covered && change.covered->depositionM3 == 18 && change.covered->erosionM3 == 0 &&
          change.vertexChangeM == std::vector<double>({2,2,2,2}) && change.indices.size() == 6,
          "public compare retains signed change, faces, sources and deposition subtotal");
    if(foreignCover)
        check(VMapWater::Compare(map, previousWater, domain, foreignCover).status == Hydrology::Status::InvalidInput,
              "cross-map thematic target rejected");
    auto incompletePrevious = previousWater; incompletePrevious.elevations[1] = -9999;
    change = VMapWater::Compare(map, incompletePrevious, domain, waterCover);
    check(change.status == Hydrology::Status::Partial && change.covered && change.covered->depositionM3 == 6 &&
          change.coverage.validAreaM2 == 3 && change.coverage.missingAreaM2 == 6 && change.indices.size() == 3,
          "partial comparison reports only common valid area, not a complete total");
    auto wrongProject = previousWater; wrongProject.metadata.projectId = "other-project";
    change = VMapWater::Compare(map, wrongProject, domain, waterCover);
    check(change.status == Hydrology::Status::Incompatible && !change.covered && change.indices.empty(),
          "different engineering project is rejected without pseudo-results");
    incompletePrevious.elevations.assign(4, -9999);
    change = VMapWater::Compare(map, incompletePrevious, domain, waterCover);
    check(change.status == Hydrology::Status::NoCoverage && !change.covered && change.indices.empty(),
          "empty common coverage has no result geometry or quantity");
    currentWater.metadata.version = 3; currentWater.elevations.assign(4, -4.0);
    check(VMapTerrain::SetGrid(map, currentWater), "replace water current epoch");
    change = VMapWater::Compare(map, previousWater, domain, waterCover);
    check(change.status == Hydrology::Status::Complete && change.current.version == 3 && change.covered &&
          change.covered->depositionM3 == 0 && change.covered->erosionM3 == 18,
          "replacement is recalculated against current immutable epoch");
    check(storage.current.version == 2 && storage.points.size() == 3 && storage.points[1].volumeM3 == 9,
          "returned storage result remains an identified historical value after replacement");
    if(waterCover)
    {
        CoverInfo ordinary; ordinary.nXNum = ordinary.nYNum = 2;
        ordinary.vPosInfo = {{110,30.001,1},{110.001,30.001,1},{110,30,1},{110.001,30,1}};
        waterCover->SetCoverInfo(ordinary);
        check(VMapWater::Compare(map, previousWater, domain, waterCover).status == Hydrology::Status::InvalidInput,
              "explicit ordinary cover input is preserved rather than overwritten");
    }
    auto noProject = currentWater; noProject.metadata.version = 4; noProject.metadata.projectId.clear();
    check(VMapTerrain::SetGrid(map, noProject), "legacy terrain API still permits absent project metadata");
    check(VMapWater::Storage(map, domain, levels).status == Hydrology::Status::InvalidInput,
          "professional water API requires project metadata");
    auto currentAscii = asciiSnapshot; ++currentAscii.metadata.version;
    for(auto& elevation : currentAscii.elevations) elevation += 1.0;
    check(VMapTerrain::SetGrid(map, currentAscii), "bind later epoch from exported ASCII survey");
    change = VMapWater::Compare(map, asciiSnapshot, domainFor(currentAscii));
    check(change.status == Hydrology::Status::Complete && change.covered && change.covered->depositionM3 == 9 &&
          change.previous.sourceId == "ascii" && change.previous.version == 2 && change.current.version == 3,
          "real ASCII snapshot is reusable as the previous survey without a second parser");
    check(VMapTerrain::Clear(map), "water test cleanup");
    CloseSceneCore();
    std::fprintf(stdout, "ProjectTerrainCheck: %d failure(s)\n", failures);
    return failures ? 1 : 0;
}
