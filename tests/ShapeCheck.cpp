#include <Inner/OsgExtern/NodeAbilityManager.h>
#include <Inner/GisInitialization.h>
#include <ISceneCore.h>
#include <Plot/NodeCreate.h>
#include <Plot/SceneShape/IPoint.h>
#include <Plot/SceneShape/ILine.h>
#include <Plot/SceneShape/IPolygon.h>
#include <Plot/SceneShape/IPolygon3D.h>
#include <Plot/SceneShape/ILabel.h>
#include <Plot/Hud/IHudLayout.h>
#include <Plot/Hud/IHudText.h>
#include <Plot/Map/IMap.h>
#include <Plot/Map/IMapLayer.h>
#include <Plot/Map/SpaceEnv/ISpaceEnv.h>
#include <Plot/SatelliteShow/ISatellite.h>
#include <Plot/SceneShape/ISensor.h>
#include <SceneGraph/IWindow.h>
#include <SceneGraph/IViewPort.h>
#include <Hud/IViewHud.h>
#include <Inner/IOsgSceneNode.h>
#include <ExternShape/MapExternLine.h>
#include <ExternShape/MapArc.h>
#include <ExternShape/MapCircle.h>
#include <GisMath/GisMath.h>
#include <QApplication>
#include <atomic>
#include <cmath>
#include <iostream>
#include <thread>
#include <vector>
#include <type_traits>

static_assert(sizeof(CNodeAbilityManager) > 0,
              "NodeAbilityManager header must be independently usable");
static int failures = 0;
static void Check(bool ok, const char* message)
{
    if(!ok) { ++failures; std::cerr << message << '\n'; }
}
static ScenePos Pos(double x) { ScenePos p; p.dX = x; return p; }

static void CheckReclamation(ISceneGraphManager* manager)
{
    auto* scene = manager->CreateSceneGraph(ISceneGraph::SCENEGRAPH_3D);
    auto* plot = scene->GetPlot();
    auto life = [](ISceneNode* node) { return dynamic_cast<IOsgSceneNode*>(node)->GetLifetime(); };
    auto point = [&] { return PlotCreate::Node<IPoint>(plot, "IPoint"); };
    auto* orphan = point();
    const auto orphanLife = life(orphan);
    auto* first = plot->CreateSceneGroup(STANDARD_GROUP);
    auto* second = plot->CreateSceneGroup(STANDARD_GROUP);
    auto* shared = point();
    const auto sharedLife = life(shared);
    first->AddSceneNode(shared); second->AddSceneNode(shared);
    scene->GetRoot()->AddSceneNode(first); scene->GetRoot()->AddSceneNode(second);
    auto* hidden = PlotCreate::Node<IMapLine>(plot, "IMapLine");
    const auto hiddenLife = life(hidden);
    auto* layer = scene->GetMap()->CreateLayer("reclamation-hidden");
    layer->AddSceneNode(hidden); layer->SetVisible(false);
    auto* spaceChild = point();
    const auto spaceLife = life(spaceChild);
    scene->GetMap()->GetSpaceEnv()->AddSceneNode(spaceChild);
    auto* satellite = PlotCreate::Node<ISatellite>(plot, "ISatellite");
    auto* sensor = PlotCreate::Node<ISensor>(plot, "IConeSensor");
    const auto sensorLife = life(sensor);
    satellite->AddSensor(1, sensor); scene->GetRoot()->AddSceneNode(satellite);
    auto* tracked = point();
    const auto trackedLife = life(tracked);
    auto* view = scene->GetMainWindow()->GetMainViewPoint();
    view->SetTrackNode(tracked);
    auto* label = PlotCreate::Node<ILabel>(plot, "ILabel");
    auto* target = point();
    const auto targetLife = life(target);
    label->SetAttachNode(target); scene->GetRoot()->AddSceneNode(label);
    auto* layout = PlotCreate::Node<IHudLayout>(plot, "IHudLayout");
    auto* nested = PlotCreate::Node<IHudText>(plot, "IHudText");
    const auto nestedLife = life(nested);
    layout->AddHudNode(nested); view->GetHud()->AddHudNode(layout);
    auto* proxyOwner = PlotCreate::Node<IMapLine>(plot, "IMapLine");
    auto* proxy = proxyOwner->GetDrawLine();
    const auto ownerLife = life(proxyOwner), proxyLife = life(proxy);
    scene->GetRoot()->AddSceneNode(proxy);
    plot->FreeNoUseSceneNode();
    Check(orphanLife.expired(), "unattached factory object actually destroyed");
    Check(!sharedLife.expired() && !hiddenLife.expired() && !trackedLife.expired() &&
          !targetLife.expired() && !nestedLife.expired() && !ownerLife.expired() && !proxyLife.expired() &&
          !spaceLife.expired() && !sensorLife.expired(),
          "shared subtree, hidden layer, space, satellite sensor, tracking, label, HUD and draw owner retained");
    scene->GetRoot()->RemoveSceneNode(first);
    plot->FreeNoUseSceneNode();
    Check(!sharedLife.expired(), "another DAG parent retains shared child");
    scene->GetRoot()->RemoveSceneNode(second);
    scene->GetRoot()->RemoveSceneNode(label);
    scene->GetRoot()->RemoveSceneNode(proxy);
    scene->GetRoot()->RemoveSceneNode(satellite);
    scene->GetMap()->GetSpaceEnv()->RemoveSceneNode(spaceChild);
    view->SetTrackNode(nullptr); view->GetHud()->Clear(); layer->Clear();
    plot->FreeNoUseSceneNode();
    Check(sharedLife.expired() && hiddenLife.expired() && trackedLife.expired() &&
          targetLife.expired() && nestedLife.expired() && ownerLife.expired() && proxyLife.expired() &&
          spaceLife.expired() && sensorLife.expired(),
          "last business references removed: owners and private proxies actually destroyed");
    Check(manager->DeleteSceneGraph(scene) && !scene, "reclaimed scene closes");
}

template<class T> static void CheckPoints(IPlot* plot, const char* name)
{
    auto* points = PlotCreate::Node<T>(plot, name);
    Check(points != nullptr, name);
    if(!points) return;
    Check(!points->RemovePoint(0) && !points->UpdatePoint(-1, Pos(9)), "empty mutation");
    Check(points->GetPoint(0) == ScenePos{}, "empty read");
    points->AddPoint(-1, Pos(1));
    points->AddPoint(-5, Pos(2));
    points->AddPoint(0, Pos(3));
    points->AddPoint(1, Pos(4));
    points->AddPoint(999, Pos(5));
    Check(points->GetCount() == 5 && points->GetPoint(0) == Pos(3) &&
          points->GetPoint(1) == Pos(4) && points->GetPoint(3) == Pos(2) &&
          points->GetPoint(4) == Pos(5), "ordinary insertion indices");
    Check(!points->UpdatePoint(5, Pos(6)) && !points->RemovePoint(-1), "invalid mutation");
    Check(points->UpdatePoint(1, Pos(6)) && points->GetPoint(1) == Pos(6), "replace");
    Check(points->RemovePoint(1) && points->GetCount() == 4, "erase once");
    points->Clear();
    Check(points->GetCount() == 0 && points->GetPoint(-1) == ScenePos{}, "clear");
}

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    if(!CheckPC(argv)) { std::cerr << "CheckPC failed\n"; return 1; }
    auto* core = GetSceneCore();
    if(!core) { std::cerr << "GetSceneCore failed\n"; return 1; }
    auto* manager = core->GetSceneGraphManager();
    if(!manager) { CloseSceneCore(); return 1; }
    CheckReclamation(manager);
    // Separate scenes avoid sharing mutable plot objects between worker threads.
    std::vector<ISceneGraph*> scenes;
    for(int i = 0; i < 8; ++i) scenes.push_back(manager->CreateSceneGraph(ISceneGraph::SCENEGRAPH_USER));
    for(auto* scene : scenes) if(!scene || !scene->GetPlot())
    {
        for(auto*& item : scenes) if(item) manager->DeleteSceneGraph(item);
        CloseSceneCore(); return 1;
    }
    std::atomic<bool> good{true};
    std::atomic<int> arrived{0};
    std::vector<std::thread> workers;
    for(auto* scene : scenes) workers.emplace_back([&, scene]() {
        arrived.fetch_add(1);
        while(arrived.load() != static_cast<int>(scenes.size())) std::this_thread::yield();
        CMapCircle circle(scene);
        CMapArc arc(scene);
        if(!circle.GetMapSceneNode() || !circle.GetMapSceneNode()->GetDrawPolygon() ||
           !arc.GetMapSceneNode() || !arc.GetMapSceneNode()->GetDrawLine()) { good.store(false); return; }
        for(int i = 0; i < 20; ++i)
        {
            if(i % 2) { circle.SetRadius(1000.0f + i); arc.SetRadius(2000.0f + i); }
            else { VMapGis::EnsureWgs84(); arc.SetRadius(2000.0f + i); circle.SetRadius(1000.0f + i); }
            double x = 0, y = 0, z = 0;
            GisMath::LBH2XYZ(0, 0, 0, x, y, z);
            if(std::abs(x - 6378137.0) > 0.01 || std::abs(y) > 0.01 || std::abs(z) > 0.01)
                good.store(false);
        }
        if(circle.GetMapSceneNode()->GetDrawPolygon()->GetCount() < 3 ||
           arc.GetMapSceneNode()->GetDrawLine()->GetCount() < 2) good.store(false);
    });
    for(auto& worker : workers) worker.join();
    Check(good.load(), "concurrent shared WGS84 initialization and shape generation");
    auto* scene = scenes.front();
    auto* plot = scene->GetPlot();
    CheckPoints<IPoint>(plot, "IPoint");
    CheckPoints<ILine>(plot, "ILine");
    CheckPoints<IPolygon>(plot, "IPolygon");
    CheckPoints<IPolygon3D>(plot, "IPolygon3D");
    CMapExternLine line(scene);
    Check(!line.DelPoint(0) && !line.UpdatePoint(-1, Pos(1)), "external empty");
    line.AddPoint(-1, Pos(1)); line.AddPoint(-2, Pos(2));
    line.AddPoint(0, Pos(3)); line.AddPoint(1, Pos(4)); line.AddPoint(99, Pos(5));
    auto* mapLine = static_cast<IMapLine*>(line.getNode());
    auto* draw = mapLine ? mapLine->GetDrawLine() : nullptr;
    if(!draw) { for(auto*& item : scenes) manager->DeleteSceneGraph(item); CloseSceneCore(); return 1; }
    Check(line.GetPoint(0) == Pos(3) && line.GetPoint(1) == Pos(4) &&
          line.GetPoint(2) == Pos(2) && line.GetPoint(3) == Pos(1) &&
          draw->GetCount() == 5 && draw->GetPoint(4) == Pos(5), "external insertion and PointUpdate");
    Check(line.UpdatePoint(1, Pos(6)) && draw->GetPoint(1) == Pos(6), "external replace sync");
    Check(line.DelPoint(1) && draw->GetCount() == 4 && line.GetPoint(1) == Pos(2), "external erase once sync");
    Check(!line.DelPoint(99) && !line.UpdatePoint(-1, Pos(9)) && line.GetPoint(99) == ScenePos{}, "external invalid");
    CMapExternLine absent(nullptr);
    Check(!absent.AddPoint(0, Pos(1)) && !absent.DelPoint(0), "missing plot");
    for(auto*& item : scenes) manager->DeleteSceneGraph(item);
    CloseSceneCore();
    std::cout << "ShapeCheck failures: " << failures << '\n';
    return failures ? 1 : 0;
}
