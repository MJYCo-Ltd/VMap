#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <ISceneCore.h>
#include <Plot/IPlot.h>
#include <Plot/Map/IMap.h>
#include <Plot/Map/IMapLayer.h>
#include <Plot/Map/IMapObserver.h>
#include <Plot/Map/IMapPoint.h>
#include <Plot/Map/IMapLocation.h>
#include <Plot/Map/SpaceEnv/ISpaceEnv.h>
#include <Plot/SatelliteShow/ISatellite.h>
#include <Plot/SceneShape/ISensor.h>
#include <Plot/SceneShape/ILabel.h>
#include <array>
#include <atomic>
#include <barrier>
#include <cstdio>
#include <thread>
#include <vector>
#include "../SceneCore/QtSceneGraph.h"

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    if(!CheckPC(argv)) return 2;
    auto* core = GetSceneCore();
    if(!core) return 2;
    auto* manager = core->GetSceneGraphManager();
    auto* scene = manager->CreateSceneGraph(ISceneGraph::SCENEGRAPH_3D);
    if(!scene) return 2;
    auto* plot = scene->GetPlot();
    auto* map = scene->GetMap();
    auto structure = [scene] { return static_cast<QtSceneGraph*>(scene)->StructureRevision(); };
    int failures = 0;
    auto check = [&](bool ok, const char* message)
    {
        if(!ok) { std::fprintf(stderr, "FAIL: %s\n", message); ++failures; }
    };
    // Isolated names prevent replacing application assets; QTemporaryDir owns cleanup.
    QTemporaryDir local;
    QTemporaryDir data(QString::fromStdString(GetDataPath()) + "vmap-path-XXXXXX");
    {
        check(local.isValid() && data.isValid(), "resource path temporary directories");
        if(local.isValid() && data.isValid())
        {
            auto create = [&](const QString& path)
            {
                QFile file(path);
                return file.open(QIODevice::WriteOnly) && file.write("v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n") > 0;
            };
            const QString absolute = local.filePath(QString::fromUtf8("路径.obj"));
            const QString dataFile = data.filePath("relative.obj");
            const QString earth = local.filePath("unsupported.EaRtH");
            check(create(absolute) && create(dataFile) && create(earth), "resource path fixtures");
            check(map->LoadUserMap(absolute.toStdString(), true), "absolute user map with reference flag");
            check(map->LoadUserMap(absolute.toStdString(), false), "absolute user map without reference flag");
            const auto relativeData = QDir(QString::fromStdString(GetDataPath())).relativeFilePath(dataFile).toStdString();
            check(map->LoadUserMap(relativeData, true), "user map relative to Data");
            const QString previous = QDir::currentPath();
            check(QDir::setCurrent(local.path()), "set resource test current directory");
            check(map->LoadUserMap(QFileInfo(absolute).fileName().toStdString(), false), "user map relative to current directory");
            check(!map->LoadUserMap(QFileInfo(absolute).fileName().toStdString(), true), "reference flag does not search current directory");
            check(QDir::setCurrent(previous), "restore resource test current directory");
            check(!map->LoadUserMap("", true), "reject empty user map");
            check(!map->LoadUserMap(local.filePath("missing.obj").toStdString(), true), "reject missing user map");
            check(!map->LoadUserMap(earth.toStdString(), true), "reject earth user map");
            check(plot->LoadSceneNode("", true) == nullptr, "reject empty model path");

        }
    }
    std::vector<ISceneGroup*> containers;
    for(auto type : {STANDARD_GROUP, FLASH_GROUP, SCALE_GROUP, LOD_GROUP,
                     CAMERA_GROUP, ATTITUDE_GROUP, SCREEN_GROUP, VISUAL_GROUP})
        containers.push_back(plot->CreateSceneGroup(type));
    containers.push_back(map);
    containers.push_back(map->GetSpaceEnv());
    containers.push_back(dynamic_cast<ISatellite*>(plot->CreateSceneNode("ISatellite")));
    auto* foreignScene = manager->CreateSceneGraph(ISceneGraph::SCENEGRAPH_3D);
    auto* foreignGroup = foreignScene->GetPlot()->CreateSceneGroup(STANDARD_GROUP);
    auto* foreignPoint = dynamic_cast<IMapPoint*>(foreignScene->GetPlot()->CreateSceneNode("IMapPoint"));
    auto* foreignSensor = dynamic_cast<ISensor*>(foreignScene->GetPlot()->CreateSceneNode("IConeSensor"));
    const auto foreignRevision = static_cast<QtSceneGraph*>(foreignScene)->StructureRevision();
    {
        auto localChanges = static_cast<QtSceneGraph*>(scene)->PlotChanges().Subscribe();
        auto foreignChanges = static_cast<QtSceneGraph*>(foreignScene)->PlotChanges().Subscribe();
        const auto revision = structure();
        foreignPoint->SetVisible(false);
        foreignPoint->SetVisible(true);
        check(localChanges->Take().empty() && !foreignChanges->Take().empty(),
              "real plot Touch publications are coalesced and isolated by owning scene");
        auto* localPoint = dynamic_cast<IMapPoint*>(plot->CreateSceneNode("IMapPoint"));
        localChanges->Take();
        localPoint->SetVisible(false);
        check(!localChanges->Take().empty() && foreignChanges->Take().empty(),
              "real local plot mutation reaches its renderer inbox only");
        check(structure() == revision, "property notifications do not invalidate structural topology");
        auto* boundLabel = dynamic_cast<ILabel*>(plot->CreateSceneNode("ILabel"));
        check(boundLabel && boundLabel->SetAttachNode(localPoint) && boundLabel->AttachNode() == localPoint,
              "public label attachment reports its valid local host");
        localChanges->Take();
        check(boundLabel && !boundLabel->SetAttachNode(foreignPoint) && boundLabel->AttachNode() == localPoint &&
              localChanges->Take().empty() && foreignChanges->Take().empty(),
              "cross-scene label attachment is rejected without replacing or notifying its valid binding");
    }
    {
        auto changes = static_cast<QtSceneGraph*>(scene)->PlotChanges().Subscribe();
        const auto revision = structure();
        for(auto* container : containers)
        {
            changes->Take();
            container->SetVisible(false);
            check(!changes->Take().empty(), "ordinary and functional group visibility publishes frame invalidation");
            container->SetVisible(true);
            check(!changes->Take().empty(), "group visibility recovery publishes frame invalidation");
            if(auto* common = container->AsCommonSceneNode())
            {
                common->AlwasOnTop(true);
                check(!changes->Take().empty(), "group on-top transition publishes without a structural edit");
                common->AlwasOnTop(false);
                check(!changes->Take().empty(), "group on-top restoration publishes without a structural edit");
                auto* ability = common->GetOrCreateAbility(FLASH_ABILITY);
                check(ability && !changes->Take().empty(), "capability insertion publishes after its owner can observe it");
                check(common->RemoveAbility(FLASH_ABILITY), "remove test flash capability");
                check(!changes->Take().empty(), "capability removal publishes the restoration transition");
            }
        }
        check(structure() == revision, "group and capability notifications retain the structural topology");
    }
    for(auto* container : containers)
    {
        check(container != nullptr, "public factory container");
        if(!container) continue;
        auto* child = plot->CreateSceneGroup(STANDARD_GROUP);
        auto revision = structure();
        check(!container->AddSceneNode(nullptr), "reject null");
        check(!container->AddSceneNode(container), "reject self");
        check(container->ContainsSceneNode(container), "contains self compatibility");
        check(!container->ContainsSceneNode(nullptr), "null is not a child");
        check(!container->AddSceneNode(foreignGroup) && !container->ContainsSceneNode(foreignGroup),
              "all container factories reject cross-scene attachments");
        check(structure() == revision, "rejected attachments do not publish structure");
        check(container->AddSceneNode(child), "first attach");
        check(structure() == ++revision, "effective container attachment publishes once");
        check(container->ContainsSceneNode(child), "query attached child");
        check(!container->AddSceneNode(child), "reject duplicate");
        check(!child->AddSceneNode(container), "reject reverse edge cycle");
        check(structure() == revision, "duplicate and cycle do not invalidate topology");
        check(container->RemoveSceneNode(child), "remove attached child");
        check(structure() == ++revision, "effective container removal publishes once");
        check(!container->ContainsSceneNode(child), "query removed child");
        check(!container->RemoveSceneNode(child), "remove absent child");
        check(structure() == revision, "absent removal preserves topology");

        // Business-only nodes can be attached concurrently without initializing
        // engine resources; the renderer projects these links independently.
        std::barrier ready(8);
        std::atomic<int> added{0};
        std::vector<std::thread> threads;
        for(int i = 0; i != 8; ++i) threads.emplace_back([&]
        {
            ready.arrive_and_wait();
            if(container->AddSceneNode(child)) ++added;
        });
        for(auto& thread : threads) thread.join();
        check(added == 1, "concurrent duplicate has exactly one winner");
        check(structure() == ++revision, "concurrent duplicate publishes only the winning edge");
        check(container->RemoveSceneNode(child), "remove concurrent winner");
        check(!container->RemoveSceneNode(child), "no hidden duplicate remains");
    }
    check(static_cast<QtSceneGraph*>(foreignScene)->StructureRevision() == foreignRevision,
          "scene structure revisions remain isolated");
    auto* a = plot->CreateSceneGroup(STANDARD_GROUP);
    auto* b = plot->CreateSceneGroup(FLASH_GROUP);
    auto* c = plot->CreateSceneGroup(SCALE_GROUP);
    check(a->AddSceneNode(b) && b->AddSceneNode(c), "nested functional containers");
    check(!c->AddSceneNode(a), "reject transitive cycle");
    auto* shared = plot->CreateSceneGroup(STANDARD_GROUP);
    check(a->AddSceneNode(shared) && c->AddSceneNode(shared), "allow shared DAG child");
    check(a->RemoveSceneNode(shared) && c->ContainsSceneNode(shared), "independent DAG parent removal");
    c->RemoveSceneNode(shared);

    struct LayerObserver : IMapMessageObserver
    {
        IMap* map{};
        IMapLayer** removedHandle{};
        bool handleCleared{true};
        std::vector<std::string> added, removed;
        void AddLayer(const std::string& name) override
        {
            map->GetMapLayers(); // Reentrant read proves notification is outside the map lock.
            added.push_back(name);
        }
        void RemoveLayer(const std::string& name) override
        {
            map->GetMapLayers();
            if(removedHandle && *removedHandle) handleCleared = false;
            removed.push_back(name);
        }
    } observer;
    observer.map = map;
    map->SubMessage(&observer);
    auto* point = dynamic_cast<IMapPoint*>(plot->CreateSceneNode("IMapPoint"));
    auto* firstLayer = map->CreateLayer("shared-first");
    auto* secondLayer = map->CreateLayer("shared-second");
    check(firstLayer && secondLayer && point && foreignPoint, "layer fixtures");
    check(map->CreateLayer("shared-first") == firstLayer && observer.added.size() == 2,
          "same-name layer reuses one handle and emits no duplicate notification");
    check(!map->CreateLayer("earth-image") && !map->CreateLayer(""), "reserve built-in and empty layer names");
    check(!firstLayer->AddSceneNode(nullptr) && !firstLayer->AddSceneNode(foreignPoint),
          "layer rejects null and foreign nodes without retaining references");
    check(firstLayer->AddSceneNode(point) == 1 && !firstLayer->AddSceneNode(point),
          "layer accepts once and rejects duplicates");
    auto layerRevision = structure();
    check(secondLayer->AddSceneNode(point) == 1, "node can belong to two layers");
    firstLayer->SetVisible(false);
    check(structure() == layerRevision, "overlapping layer references preserve effective topology");
    check(!firstLayer->IsVisible() && secondLayer->IsVisible() && map->ContainsSceneNode(point),
          "hiding one layer preserves other visible membership");
    map->SetLayerVisible("shared-second", false);
    check(structure() == ++layerRevision, "last visible membership removal publishes once");
    check(!secondLayer->IsVisible() && !map->ContainsSceneNode(point), "last hidden layer detaches projection");
    map->SetLayerVisible("shared-first");
    check(structure() == ++layerRevision, "layer restoration publishes its effective edge");
    check(firstLayer->IsVisible() && map->ContainsSceneNode(point), "named toggle restores layer projection");
    check(map->AddSceneNode(point), "direct reference can coexist with layer membership");
    firstLayer->Clear();
    check(structure() == layerRevision, "direct and layer ownership do not duplicate topology changes");
    check(map->ContainsSceneNode(point), "clearing layer preserves direct reference");
    secondLayer->RemoveSceneNode(point);
    secondLayer->SetVisible(true);
    check(map->ContainsSceneNode(point), "removing hidden membership does not remove direct reference");
    check(map->RemoveSceneNode(point) && !map->ContainsSceneNode(point), "last direct reference detaches projection");
    secondLayer->SetVisible(false);
    check(secondLayer->AddSceneNode(point) == 1 && !map->ContainsSceneNode(point), "hidden insertion remains dormant");
    secondLayer->SetVisible(true);
    check(map->ContainsSceneNode(point), "restoring hidden insertion attaches projection");
    check(!map->RemoveSceneNode(point) && map->ContainsSceneNode(point), "direct removal cannot consume layer ownership");
    const std::string& aliasedName = secondLayer->GetLayerName();
    auto secondLifetime = secondLayer->GetLifetime();
    check(map->RemoveLayer(aliasedName) && !map->ContainsSceneNode(point) && secondLifetime.expired(),
          "aliased-name removal releases layer nodes and lifetime");
    check(observer.removed.size() == 1 && observer.removed.back() == "shared-second", "aliased-name notification retains copied name");
    IMapLayer* foreignLayer = foreignScene->GetMap()->CreateLayer("shared-first");
    auto* originalForeignLayer = foreignLayer;
    check(!map->RemoveLayer(foreignLayer) && foreignLayer == originalForeignLayer,
          "pointer removal checks ownership instead of matching foreign name");
    check(firstLayer->AddSceneNode(point) == 1, "reinsert layer member after clear");
    firstLayer->SetVisible(false);
    auto firstLifetime = firstLayer->GetLifetime();
    observer.removedHandle = &firstLayer;
    check(map->RemoveLayer(firstLayer) && !firstLayer && firstLifetime.expired() && observer.handleCleared,
          "pointer removal clears caller before callback and safely removes hidden layer");
    observer.removedHandle = nullptr;
    check(!map->ContainsSceneNode(point), "hidden removal leaves no node reference");
    firstLayer = map->CreateLayer("clear-first");
    secondLayer = map->CreateLayer("clear-second");
    firstLayer->AddSceneNode(point);
    secondLayer->AddSceneNode(point);
    check(map->AddSceneNode(point), "direct reference survives clear setup");
    const auto removedBeforeClear = observer.removed.size();
    map->SetLayerVisible("earth-image", false);
    map->ClearLayers();
    check(map->GetMapLayers() == MapLayers{"earth-image"} && map->ContainsSceneNode(point),
          "clear retains built-in layer and direct membership");
    check(observer.removed.size() == removedBeforeClear + 2, "clear notifies each removed layer once");
    check(map->RemoveSceneNode(point) && !map->ContainsSceneNode(point), "clear releases every former layer reference");
    map->SetLayerVisible("earth-image", true);
    map->UnSubMessage(&observer);

    // A dormant location can acquire a path back to the map; showing the
    // layer must revalidate before changing its visibility or child list.
    auto* dormant = dynamic_cast<IMapLocation*>(plot->CreateSceneNode("IMapLocation"));
    auto* dormantLayer = map->CreateLayer("dormant-cycle");
    dormantLayer->SetVisible(false);
    check(dormantLayer->AddSceneNode(dormant) == 1, "hidden location member");
    dormant->SetSceneNode(map);
    dormantLayer->SetVisible(true);
    check(!dormantLayer->IsVisible() && !map->ContainsSceneNode(dormant), "restore rejects cycle without partial state");
    dormant->SetSceneNode(nullptr);
    dormantLayer->SetVisible(true);
    check(dormantLayer->IsVisible() && map->ContainsSceneNode(dormant), "restore succeeds after cycle path removed");
    map->RemoveLayer(dormantLayer);

    auto* satellite = dynamic_cast<ISatellite*>(containers.back());
    auto* sensor = dynamic_cast<ISensor*>(plot->CreateSceneNode("IConeSensor"));
    check(satellite && sensor && foreignSensor, "sensor fixtures");
    satellite->AddSensor(1, foreignSensor);
    check(!satellite->ContainsSceneNode(foreignSensor), "sensor registration rejects foreign attachment");
    satellite->AddSensor(1, sensor);
    const auto sensorRevision = structure();
    satellite->AddSensor(2, sensor);
    check(structure() == sensorRevision, "multiple sensor IDs publish only one effective edge");
    check(satellite->ContainsSceneNode(sensor) && satellite->RemoveSceneNode(sensor), "sensor DAG registration has a single edge");
    check(!satellite->ContainsSceneNode(sensor), "sensor removal releases registered edge");
    check(manager->DeleteSceneGraph(foreignScene), "foreign scene teardown after rejected attachments");
    map->ClearLayers();
    satellite->UpdateData(61000.0);

    auto* location = dynamic_cast<IMapLocation*>(plot->CreateSceneNode("IMapLocation"));
    check(location != nullptr, "public location factory");
    if(location)
    {
        location->SetSceneNode(location);
        check(location->SceneNode() == nullptr, "location rejects self");
        location->SetSceneNode(a);
        check(location->SceneNode() == a, "location accepts valid child");
        auto locationRevision = structure();
        location->SetSceneNode(a);
        check(structure() == locationRevision, "same location edge does not publish structure");
        check(!c->AddSceneNode(location), "group rejects cycle through location");
        location->SetSceneNode(nullptr);
        check(structure() == ++locationRevision, "location detach publishes structure");
        check(c->AddSceneNode(location), "group accepts detached location");
        location->SetSceneNode(a);
        check(location->SceneNode() == nullptr, "location rejects cycle introduced after attachment");
        c->RemoveSceneNode(location);
    }
    // Opposite concurrent edges must not both win the cycle check.
    auto* left = plot->CreateSceneGroup(STANDARD_GROUP);
    auto* right = plot->CreateSceneGroup(STANDARD_GROUP);
    std::barrier ready(2);
    bool forward = false, backward = false;
    std::thread first([&] { ready.arrive_and_wait(); forward = left->AddSceneNode(right); });
    std::thread second([&] { ready.arrive_and_wait(); backward = right->AddSceneNode(left); });
    first.join(); second.join();
    check(forward != backward, "opposite concurrent attachment has one winner");
    if(forward) left->RemoveSceneNode(right);
    if(backward) right->RemoveSceneNode(left);
    map->UpdateDate(61000.0);
    std::atomic<bool> datesUpdated{false};
    std::thread dates([&]
    {
        for(int day = 1; day <= 16; ++day) map->UpdateDate(61000.0 + day);
        datesUpdated.store(true);
    });
    while(!datesUpdated.load())
    {
        const auto time = map->getSimulationTime();
        check(time >= 61000.0 && time <= 61016.0, "concurrent time read stays within requested range");
    }
    dates.join();
    check(map->getSimulationTime() == 61016.0, "explicit date remains readable after updates");
    auto* stale = scene;
    check(manager->DeleteSceneGraph(scene) && !scene, "scene teardown");
    check(!manager->DeleteSceneGraph(scene), "repeated null deletion is harmless");
    check(!manager->DeleteSceneGraph(stale), "reject stale scene identity without dereference");
    check(stale != nullptr, "rejected deletion preserves caller pointer");
    auto* ownedUntilClose = manager->CreateSceneGraph(ISceneGraph::SCENEGRAPH_USER);
    check(ownedUntilClose != nullptr, "manager owns undeleted scene");
    CloseSceneCore();
    CloseSceneCore();
    core = GetSceneCore();
    check(core != nullptr, "core can be explicitly recreated after close");
    manager = core->GetSceneGraphManager();
    scene = manager->CreateSceneGraph(ISceneGraph::SCENEGRAPH_3D);
    check(scene && scene->GetMap(), "scene recreation after manager cleanup");
    if(scene) check(manager->DeleteSceneGraph(scene), "recreated scene teardown");
    CloseSceneCore();
    if(failures) return 1;
    std::printf("PASS: scene containers, concurrent insertion, DAG reuse, cycles and location links\n");
    return 0;
}
