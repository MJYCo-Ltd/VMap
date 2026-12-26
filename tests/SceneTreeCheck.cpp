#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <ISceneCore.h>
#include <Plot/IPlot.h>
#include <Plot/Map/IMap.h>
#include <Plot/Map/IMapLocation.h>
#include <Plot/Map/SpaceEnv/ISpaceEnv.h>
#include <Plot/SatelliteShow/ISatellite.h>
#include <array>
#include <atomic>
#include <barrier>
#include <cstdio>
#include <thread>
#include <vector>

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
    for(auto* container : containers)
    {
        check(container != nullptr, "public factory container");
        if(!container) continue;
        auto* child = plot->CreateSceneGroup(STANDARD_GROUP);
        check(!container->AddSceneNode(nullptr), "reject null");
        check(!container->AddSceneNode(container), "reject self");
        check(container->ContainsSceneNode(container), "contains self compatibility");
        check(!container->ContainsSceneNode(nullptr), "null is not a child");
        check(container->AddSceneNode(child), "first attach");
        check(container->ContainsSceneNode(child), "query attached child");
        check(!container->AddSceneNode(child), "reject duplicate");
        check(!child->AddSceneNode(container), "reject reverse edge cycle");
        check(container->RemoveSceneNode(child), "remove attached child");
        check(!container->ContainsSceneNode(child), "query removed child");
        check(!container->RemoveSceneNode(child), "remove absent child");

        // All nodes are factory-initialized on the owner thread. Exercise only
        // the synchronized child-list mutation from simultaneous callers.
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
        check(container->RemoveSceneNode(child), "remove concurrent winner");
        check(!container->RemoveSceneNode(child), "no hidden duplicate remains");
    }
    auto* a = plot->CreateSceneGroup(STANDARD_GROUP);
    auto* b = plot->CreateSceneGroup(FLASH_GROUP);
    auto* c = plot->CreateSceneGroup(SCALE_GROUP);
    check(a->AddSceneNode(b) && b->AddSceneNode(c), "nested functional containers");
    check(!c->AddSceneNode(a), "reject transitive cycle");
    auto* shared = plot->CreateSceneGroup(STANDARD_GROUP);
    check(a->AddSceneNode(shared) && c->AddSceneNode(shared), "allow shared DAG child");
    check(a->RemoveSceneNode(shared) && c->ContainsSceneNode(shared), "independent DAG parent removal");
    c->RemoveSceneNode(shared);

    auto* location = dynamic_cast<IMapLocation*>(plot->CreateSceneNode("IMapLocation"));
    check(location != nullptr, "public location factory");
    if(location)
    {
        location->SetSceneNode(location);
        check(location->SceneNode() == nullptr, "location rejects self");
        location->SetSceneNode(a);
        check(location->SceneNode() == a, "location accepts valid child");
        check(!c->AddSceneNode(location), "group rejects cycle through location");
        location->SetSceneNode(nullptr);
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
    check(manager->DeleteSceneGraph(scene) && !scene, "scene teardown");
    CloseSceneCore();
    if(failures) return 1;
    std::printf("PASS: scene containers, concurrent insertion, DAG reuse, cycles and location links\n");
    return 0;
}
