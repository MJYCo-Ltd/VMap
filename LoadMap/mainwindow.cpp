#include "mainwindow.h"
#include <Detail/UtcTime.h>
#include <QToolBar>
#include <QAction>
#include <QStatusBar>
#include <QDateTime>
#include <QTimer>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <SceneGraph/ISceneGraph.h>
#include <SceneGraph/ViewType.h>
#include <Plot/Map/IMap.h>
#include <Plot/Map/IMapLayer.h>
#include <Plot/Map/IMapObserver.h>
#include <Plot/Map/MapType.h>
#include <Plot/IPlot.h>
#include <Plot/NodeCreate.h>
#include <Plot/Map/IMapPoint.h>
#include <Plot/Map/IMapLine.h>
#include <Plot/Map/IMapPolygon.h>
#include <Plot/SceneShape/ILabel.h>
#include <Plot/SceneShape/IImage.h>
#include <Plot/SceneShape/IConeSensor.h>
#include <Plot/Map/IMapCoverImage.h>
#include <Plot/Map/IMapPolygon3D.h>
#include <Plot/Map/IMapLocation.h>
#include <Plot/Common/ISceneScaleGroup.h>
#include <ExternShape/MapCircle.h>
#include <ExternShape/MapPlaceNode.h>
#include <Plot/Common/ISceneFlashGroup.h>
#include <Plot/Common/ISceneVisualGroup.h>
#include <Plot/Common/ISceneAttitudeGroup.h>
#include <Plot/Common/ISceneLodGroup.h>
#include <Plot/Common/ISceneCameraGroup.h>
#include <Plot/Common/ISceneScreenGroup.h>
#include <Plot/Map/IMapPoint.h>
#include <Plot/Hud/IHudButton.h>
#include <Plot/Hud/IHudLayout.h>
#include <Plot/Hud/IHudText.h>
#include <Plot/SatelliteShow/ISatellite.h>
#include <Plot/Map/SpaceEnv/ISpaceEnv.h>
#include <Hud/IViewHud.h>
#include <SceneGraph/IWindow.h>
#include <SceneGraph/IViewPort.h>
#include <Tool/ITool.h>
#include <Satellite/CoorSys.h>
#include <Satellite/SGP4.h>
#include <VersionMathCommon.h>

struct LoadMapOrbit
{
    void Update(IMap* map, ISatellite* satellite)
    {
        const qint64 utcMs = QDateTime::currentMSecsSinceEpoch();
        const double simulation = map->getSimulationTime();
        const double mjd = simulation > 1.0 ? simulation
            : VMap::Detail::ToMjd(utcMs);
        if(!std::isfinite(mjd))
        {
            return;
        }
        if(center == 0.0 || std::abs(mjd - center) > 60.0 * SECDAY)
        {
            // Keep a day of orbit, with denser interpolation near the current time.
            std::vector<double> times;
            std::vector<Math::CVector> samples;
            times.reserve(313);
            samples.reserve(313);
            for(int seconds = -43200; seconds <= 43200; seconds += 300)
            {
                times.push_back(mjd + seconds * SECDAY);
            }
            for(int seconds = -120; seconds <= 120; seconds += 10)
            {
                if(seconds != 0)
                {
                    times.push_back(mjd + seconds * SECDAY);
                }
            }
            std::sort(times.begin(), times.end());
            for(const double time : times)
            {
                const Math::CVector teme = sgp4.CalPV(time);
                Math::CVector j2000;
                if(teme.Size() < 6 || !Aerospace::CCoorSys::TEME2J2000(time, teme, j2000) || j2000.Size() < 6)
                {
                    break;
                }
                bool finite = true;
                for(int i = 0; i < 6; ++i)
                {
                    finite = finite && std::isfinite(j2000(i));
                }
                if(!finite)
                {
                    break;
                }
                samples.push_back(j2000);
            }
            if(samples.size() != times.size())
            {
                if(!failed)
                {
                    qWarning("LoadMap orbit: propagation failed; waiting for a valid time");
                    satellite->SetJ2000Oribit({}, {});
                }
                failed = true;
                center = 0.0;
                return;
            }
            satellite->SetJ2000Oribit(times, samples);
            center = mjd;
            begin = times.front();
            end = times.back();
            failed = false;
        }
        satellite->UpdateData(mjd);
        if(trace)
        {
            const auto& ecef = satellite->GetSatelliteWgs84PV();
            if(ecef.Size() >= 3)
            {
                std::fprintf(stderr, "LoadMap orbit: utc_ms=%lld mjd=%.10f begin=%.10f end=%.10f x=%.3f y=%.3f z=%.3f\n",
                             static_cast<long long>(utcMs), mjd, begin, end, ecef(0), ecef(1), ecef(2));
                std::fflush(stderr);
            }
        }
    }

    // TLE uses fixed columns; preserve all spaces in these 69-character lines.
    Satellite::CSGP4 sgp4{
        "1 24792U 97020A   15295.80870870  .00000395  00000-0  13414-3 0  9995",
        "2 24792  86.4009 210.8757 0002055  81.6361 278.5068 14.34222478966712"};
    double center{};
    double begin{};
    double end{};
    bool failed{};
    const bool trace = qEnvironmentVariable("VMAP_TEST_LIVE_ORBIT") == QStringLiteral("1");
};

struct LoadMapObserver : public IMapMessageObserver
{
    explicit LoadMapObserver(QLabel* label): m_label(label) {}
    void MousePos(double lon, double lat, double height) override
    {
        if(m_label)
        {
            m_label->setText(QString("经度 %1  纬度 %2  高度 %3 m")
                             .arg(lon, 0, 'f', 6)
                             .arg(lat, 0, 'f', 6)
                             .arg(height, 0, 'f', 2));
        }
    }
    QLabel* m_label{};
};

struct LoadMapHudObserver : public IHudButtonObserver
{
    explicit LoadMapHudObserver(QLabel* label): m_label(label) {}
    void ButtonOnClick(const IHudButton*) override
    {
        if(m_label)
        {
            m_label->setText("HUD 按钮已点击");
        }
    }
    QLabel* m_label{};
};

struct LoadMapPickObserver : public PickMessage
{
    explicit LoadMapPickObserver(QLabel* label): m_label(label) {}
    void PickID(unsigned int unID, unsigned int type) override
    {
        if(!m_label)
        {
            return;
        }
        if(unID == 0)
        {
            m_label->setText(type == 2 ? "双击未选中目标" : "未选中目标");
            return;
        }
        m_label->setText(QString("%1目标 ID %2")
                         .arg(type == 2 ? "双击选中" : "选中")
                         .arg(unID));
    }
    QLabel* m_label{};
};

MainWindow::MainWindow(QWidget* parent):
    QMainWindow(parent)
{
    setWindowTitle("VMap LoadMap");
    resize(1280, 800);
    auto* toolBar = addToolBar("main");
    auto* toggle = toolBar->addAction("切换 2D/3D");
    connect(toggle, &QAction::triggered, this, &MainWindow::ToggleMapType);
    m_status = new QLabel("移动鼠标查看经纬高");
    statusBar()->addWidget(m_status);
}

MainWindow::~MainWindow()
{
    SetSecenGraph(nullptr);
}

void MainWindow::SetSecenGraph(ISceneGraph* scene)
{
    delete m_orbitTimer;
    m_orbitTimer = nullptr;
    if(m_scene && m_scene->GetMap() && m_observer)
    {
        m_scene->GetMap()->UnSubMessage(m_observer.get());
    }
    if(m_scene && m_scene->GetTool() && m_pickObserver)
    {
        m_scene->GetTool()->UnSubPickMessage(m_pickObserver.get());
        m_scene->GetTool()->UnSelecteTool();
    }
    m_observer.reset();
    m_pickObserver.reset();
    m_hudObserver.reset();
    m_scene = scene;
    if(m_scene && m_scene->GetMap())
    {
        m_observer = std::make_unique<LoadMapObserver>(m_status);
        m_scene->GetMap()->SubMessage(m_observer.get());
        m_scene->GetMap()->SetEarthSelfRotate(false);
        if(m_scene->GetMainWindow() && m_scene->GetMainWindow()->GetMainViewPoint())
        {
            SceneViewPoint vp;
            vp.stPos.dX = 18.0;
            vp.stPos.dY = 22.0;
            vp.fDistance = 4200000.0f;
            vp.fElev = 70.0f;
            m_scene->GetMainWindow()->GetMainViewPoint()->SetViewPoint(vp, 0);
        }
        auto* plot = m_scene->GetPlot();
        auto* layer = m_scene->GetMap()->CreateLayer("demo-plot");
        if(plot && layer)
        {
            if(auto* point = PlotCreate::Node<IMapPoint>(plot, "IMapPoint"))
            {
                ScenePos pos;
                pos.dX = 20.0;
                pos.dY = 8.0;
                pos.dZ = 180000.0;
                point->GetDrawPoint()->SetPointSize(2.0f);
                point->GetDrawPoint()->SetColor(SceneColor(1.0f, 0.15f, 0.1f, 1.0f));
                point->GetDrawPoint()->SetCanPick(true);
                point->GetDrawPoint()->AddPoint(pos);
                layer->AddSceneNode(point);
            }
            if(auto* line = PlotCreate::Node<IMapLine>(plot, "IMapLine"))
            {
                line->GetDrawLine()->SetColor(SceneColor(1.0f, 0.9f, 0.1f, 1.0f));
                line->GetDrawLine()->SetLineWidth(2);
                line->GetDrawLine()->SetCanPick(true);
                ScenePos a; a.dX = 5.0; a.dY = -8.0; a.dZ = 160000.0;
                ScenePos b; b.dX = 20.0; b.dY = 8.0; b.dZ = 160000.0;
                ScenePos c; c.dX = 32.0; c.dY = -2.0; c.dZ = 160000.0;
                line->GetDrawLine()->AddPoint(a);
                line->GetDrawLine()->AddPoint(b);
                line->GetDrawLine()->AddPoint(c);
                layer->AddSceneNode(line);
            }
            if(auto* polygon = PlotCreate::Node<IMapPolygon>(plot, "IMapPolygon"))
            {
                polygon->GetDrawPolygon()->SetColor(SceneColor(0.1f, 0.7f, 1.0f, 0.45f));
                polygon->GetDrawPolygon()->ShowOutLine(true);
                polygon->GetDrawPolygon()->SetCanPick(true);
                ScenePos p0; p0.dX = 8.0; p0.dY = 22.0; p0.dZ = 140000.0;
                ScenePos p1; p1.dX = 22.0; p1.dY = 22.0; p1.dZ = 140000.0;
                ScenePos p2; p2.dX = 22.0; p2.dY = 14.0; p2.dZ = 140000.0;
                ScenePos p3; p3.dX = 8.0; p3.dY = 14.0; p3.dZ = 140000.0;
                polygon->GetDrawPolygon()->AddPoint(p0);
                polygon->GetDrawPolygon()->AddPoint(p1);
                polygon->GetDrawPolygon()->AddPoint(p2);
                polygon->GetDrawPolygon()->AddPoint(p3);
                layer->AddSceneNode(polygon);
            }
            if(auto* label = PlotCreate::Node<ILabel>(plot, "ILabel"))
            {
                ScenePos pos;
                pos.dX = 18.0;
                pos.dY = 28.0;
                pos.dZ = 260000.0;
                label->SetPos(pos);
                label->SetText("VMap");
                label->SetFontFillColor(SceneColor(1.0f, 1.0f, 1.0f, 1.0f));
                label->SetCanPick(true);
                m_scene->GetMap()->AddSceneNode(label);
            }
            if(auto* image = PlotCreate::Node<IImage>(plot, "IImage"))
            {
                image->SetImagePath("Image/ship.png");
                SceneImageSize size;
                size.unWidth = 80;
                size.unHeight = 80;
                image->SetImageSize(size);
                if(auto* location = PlotCreate::Node<IMapLocation>(plot, "IMapLocation"))
                {
                    ScenePos pos;
                    pos.dX = 24.0;
                    pos.dY = 18.0;
                    pos.dZ = 180000.0;
                    location->SetGeoPos(pos);
                    location->SetSceneNode(image);
                    layer->AddSceneNode(location);
                }
            }
            if(auto* cover = PlotCreate::Node<IMapCoverImage>(plot, "IMapCoverImage"))
            {
                ScenePos left;
                left.dX = 4.0;
                left.dY = 20.0;
                left.dZ = 80000.0;
                ScenePos right;
                right.dX = 9.0;
                right.dY = 15.0;
                right.dZ = 80000.0;
                cover->SetBound(left, right, "Image/ship.png");
                cover->SetMaxValueColor(SceneColor(1.0f, 0.45f, 0.1f, 0.45f));
                layer->AddSceneNode(cover);
            }
            if(auto* polygon3d = PlotCreate::Node<IMapPolygon3D>(plot, "IMapPolygon3D"))
            {
                polygon3d->GetDrawPolygon()->SetColor(SceneColor(0.9f, 0.3f, 0.9f, 0.45f));
                polygon3d->GetDrawPolygon()->SetHeight(180000.0);
                ScenePos a; a.dX = 26.0; a.dY = 24.0; a.dZ = 40000.0;
                ScenePos b; b.dX = 30.0; b.dY = 24.0; b.dZ = 40000.0;
                ScenePos c; c.dX = 30.0; c.dY = 20.0; c.dZ = 40000.0;
                ScenePos d; d.dX = 26.0; d.dY = 20.0; d.dZ = 40000.0;
                polygon3d->GetDrawPolygon()->AddPoint(a);
                polygon3d->GetDrawPolygon()->AddPoint(b);
                polygon3d->GetDrawPolygon()->AddPoint(c);
                polygon3d->GetDrawPolygon()->AddPoint(d);
                layer->AddSceneNode(polygon3d);
            }
            if(auto* model = plot->LoadSceneNode("Model/SJ-2/out.osgt"))
            {
                auto* modelScale = PlotCreate::Group<ISceneScaleGroup>(plot, SCALE_GROUP);
                auto* location = PlotCreate::Node<IMapLocation>(plot, "IMapLocation");
                if(modelScale && location)
                {
                    modelScale->AddSceneNode(model);
                    modelScale->SetScal(20000.0);
                    ScenePos pos;
                    pos.dX = 15.0;
                    pos.dY = 18.0;
                    pos.dZ = 220000.0;
                    location->SetGeoPos(pos);
                    location->SetSceneNode(modelScale);
                    layer->AddSceneNode(location);
                }
            }
            m_circle = std::make_unique<CMapCircle>(m_scene);
            ScenePos center;
            center.dX = 22.0;
            center.dY = 8.0;
            center.dZ = 160000.0;
            m_circle->SetCenter(center);
            m_circle->SetRadius(280000.0f);
            m_circle->SetColor(SceneColor(0.2f, 1.0f, 0.4f, 0.8f));
            if(m_circle->GetMapSceneNode())
            {
                layer->AddSceneNode(m_circle->GetMapSceneNode());
            }
            m_place = std::make_unique<CPlaceNode>(m_scene);
            m_place->SetPos(28.0, 16.0, 180000.0);
            m_place->SetText("Place");
            m_place->SetImagePath("Image/ship.png");
            SceneImageSize placeSize;
            placeSize.unWidth = 48;
            placeSize.unHeight = 48;
            m_place->SetImageSize(placeSize);
            if(m_place->GetLocationNode())
            {
                layer->AddSceneNode(m_place->GetLocationNode());
            }
            m_rect = std::make_unique<CMapRectange>(m_scene);
            ScenePos rectA; rectA.dX = 2.0; rectA.dY = 6.0; rectA.dZ = 160000.0;
            ScenePos rectB; rectB.dX = 7.0; rectB.dY = 2.0; rectB.dZ = 160000.0;
            m_rect->SetPos1(rectA);
            m_rect->SetPos2(rectB);
            m_rect->SetColor(SceneColor(1.0f, 0.55f, 0.1f, 0.55f));
            if(m_rect->GetMapSceneNode())
            {
                layer->AddSceneNode(m_rect->GetMapSceneNode());
            }
            m_arc = std::make_unique<CMapArc>(m_scene);
            ScenePos arcCenter; arcCenter.dX = 32.0; arcCenter.dY = 8.0; arcCenter.dZ = 160000.0;
            m_arc->SetCenter(arcCenter);
            m_arc->SetRadius(350000.0f);
            m_arc->SetAngle(0.2, 2.4);
            m_arc->SetColor(SceneColor(0.2f, 0.85f, 1.0f, 1.0f));
            if(m_arc->GetMapSceneNode())
            {
                layer->AddSceneNode(m_arc->GetMapSceneNode());
            }
            m_externLine = std::make_unique<CMapExternLine>(m_scene);
            ScenePos lineA; lineA.dX = 4.0; lineA.dY = 12.0; lineA.dZ = 160000.0;
            ScenePos lineB; lineB.dX = 10.0; lineB.dY = 4.0; lineB.dZ = 160000.0;
            m_externLine->AddPoint(0, lineA);
            m_externLine->AddPoint(1, lineB);
            m_externLine->SetColor(SceneColor(1.0f, 1.0f, 0.2f, 1.0f));
            m_externLine->SetLineWidth(3.0f);
            if(m_externLine->getNode())
            {
                layer->AddSceneNode(m_externLine->getNode());
            }
            if(auto* scale = PlotCreate::Group<ISceneScaleGroup>(plot, SCALE_GROUP))
            {
                if(auto* scalePoint = PlotCreate::Node<IMapPoint>(plot, "IMapPoint"))
                {
                    ScenePos pos;
                    pos.dX = 26.0;
                    pos.dY = 12.0;
                    pos.dZ = 180000.0;
                    scalePoint->GetDrawPoint()->SetPointSize(1.2f);
                    scalePoint->GetDrawPoint()->SetColor(SceneColor(1.0f, 0.85f, 0.1f, 1.0f));
                    scalePoint->GetDrawPoint()->AddPoint(pos);
                    scale->AddSceneNode(scalePoint);
                    scale->SetScal(1.0);
                    m_scene->GetMap()->AddSceneNode(scale);
                }
            }
            if(auto* lod = PlotCreate::Group<ISceneLodGroup>(plot, LOD_GROUP))
            {
                if(auto* nearPoint = PlotCreate::Node<IMapPoint>(plot, "IMapPoint"))
                {
                    ScenePos pos;
                    pos.dX = 8.0;
                    pos.dY = 10.0;
                    pos.dZ = 180000.0;
                    nearPoint->GetDrawPoint()->SetColor(SceneColor(0.2f, 0.9f, 1.0f, 1.0f));
                    nearPoint->GetDrawPoint()->AddPoint(pos);
                    lod->AddSceneNode(nearPoint);
                }
                if(auto* farPoint = PlotCreate::Node<IMapPoint>(plot, "IMapPoint"))
                {
                    ScenePos pos;
                    pos.dX = 8.0;
                    pos.dY = 10.0;
                    pos.dZ = 180000.0;
                    farPoint->GetDrawPoint()->SetColor(SceneColor(0.9f, 0.9f, 0.9f, 1.0f));
                    farPoint->GetDrawPoint()->AddPoint(pos);
                    lod->AddSceneNode(farPoint);
                }
                lod->SetLevelsInfo({2500000.0f});
                m_scene->GetMap()->AddSceneNode(lod);
            }
            if(auto* camera = PlotCreate::Group<ISceneCameraGroup>(plot, CAMERA_GROUP))
            {
                if(auto* cameraPoint = PlotCreate::Node<IMapPoint>(plot, "IMapPoint"))
                {
                    ScenePos pos;
                    pos.dX = 30.0;
                    pos.dY = 10.0;
                    pos.dZ = 180000.0;
                    cameraPoint->GetDrawPoint()->SetColor(SceneColor(1.0f, 0.45f, 0.1f, 1.0f));
                    cameraPoint->GetDrawPoint()->AddPoint(pos);
                    camera->AddSceneNode(cameraPoint);
                    m_scene->GetMap()->AddSceneNode(camera);
                }
            }
            if(auto* screen = PlotCreate::Group<ISceneScreenGroup>(plot, SCREEN_GROUP))
            {
                if(auto* image = PlotCreate::Node<IImage>(plot, "IImage"))
                {
                    image->SetImagePath("Image/ship.png");
                    SceneImageSize size;
                    size.unWidth = 64;
                    size.unHeight = 64;
                    image->SetImageSize(size);
                    screen->AddSceneNode(image);
                }
                if(auto* location = PlotCreate::Node<IMapLocation>(plot, "IMapLocation"))
                {
                    ScenePos pos;
                    pos.dX = 12.0;
                    pos.dY = 14.0;
                    pos.dZ = 200000.0;
                    location->SetGeoPos(pos);
                    location->SetSceneNode(screen);
                    layer->AddSceneNode(location);
                }
            }
            if(auto* flash = PlotCreate::Group<ISceneFlashGroup>(plot, FLASH_GROUP))
            {
                if(auto* flashPoint = PlotCreate::Node<IMapPoint>(plot, "IMapPoint"))
                {
                    ScenePos pos;
                    pos.dX = 12.0;
                    pos.dY = 18.0;
                    pos.dZ = 180000.0;
                    flashPoint->GetDrawPoint()->SetColor(SceneColor(1.0f, 0.2f, 0.8f, 1.0f));
                    flashPoint->GetDrawPoint()->AddPoint(pos);
                    flash->AddSceneNode(flashPoint);
                    flash->SetFlash(true);
                    flash->SetFlashFreq(1.0f);
                    m_scene->GetMap()->AddSceneNode(flash);
                }
            }
            if(auto* attitude = PlotCreate::Group<ISceneAttitudeGroup>(plot, ATTITUDE_GROUP))
            {
                ScenePos pos;
                pos.dX = 16.0;
                pos.dY = 22.0;
                pos.dZ = 220000.0;
                attitude->SetPos(pos);
                SceneAttitude att;
                att.dYaw = 45.0;
                attitude->SetAttitude(att);
                if(auto* image = PlotCreate::Node<IImage>(plot, "IImage"))
                {
                    image->SetImagePath("Image/ship.png");
                    SceneImageSize size;
                    size.unWidth = 72;
                    size.unHeight = 72;
                    image->SetImageSize(size);
                    attitude->AddSceneNode(image);
                }
                m_scene->GetMap()->AddSceneNode(attitude);
            }
            if(auto* visual = PlotCreate::Group<ISceneVisualGroup>(plot, VISUAL_GROUP))
            {
                SceneViewPoint view;
                view.stPos.dX = 22.0;
                view.stPos.dY = 12.0;
                view.stPos.dZ = 200000.0;
                view.fDistance = 400000.0f;
                visual->SetPosIsGeo(true);
                visual->SetViewPoint(view);
                m_scene->GetMap()->AddSceneNode(visual);
            }
        }
        if(auto* tool = m_scene->GetTool())
        {
            m_pickObserver = std::make_unique<LoadMapPickObserver>(m_status);
            tool->SubPickMessage(m_pickObserver.get());
            tool->SelecteTool("IPointPick");
        }
        if(plot && m_scene->GetMainWindow() && m_scene->GetMainWindow()->GetMainViewPoint())
        {
            if(auto* hud = m_scene->GetMainWindow()->GetMainViewPoint()->GetHud())
            {
                if(auto* layout = PlotCreate::Node<IHudLayout>(plot, "IHudLayout"))
                {
                    layout->SetLayoutType(IHudLayout::LAYOUT_VERTICAL);
                    layout->SetPosType(HUD_UP_LEFT);
                    layout->SetFillColor(SceneColor(0.05f, 0.08f, 0.12f, 0.72f));
                    if(auto* title = PlotCreate::Node<IHudText>(plot, "IHudText"))
                    {
                        title->SetText("VMap HUD");
                        title->SetFontSize(22);
                        title->SetColor(SceneColor(1.0f, 1.0f, 1.0f, 1.0f));
                        layout->AddHudNode(title);
                    }
                    if(auto* button = PlotCreate::Node<IHudButton>(plot, "IHudButton"))
                    {
                        button->SetText("HUD");
                        button->SetFontSize(18);
                        button->SetColor(SceneColor(1.0f, 0.92f, 0.35f, 1.0f));
                        m_hudObserver = std::make_unique<LoadMapHudObserver>(m_status);
                        button->SubObserver(m_hudObserver.get());
                        layout->AddHudNode(button);
                    }
                    hud->AddHudNode(layout);
                }
            }
        }
        if(auto* spaceEnv = m_scene->GetMap()->GetSpaceEnv())
        {
            if(auto* satellite = PlotCreate::Node<ISatellite>(plot, "ISatellite"))
            {
                satellite->SetName("卫星");
                satellite->SetScale(10000.0);
                satellite->SetPicPath("Image/ship.png");
                satellite->SetModelPath("Model/SJ-2/shixian-2.flt");
                satellite->SetOribitColor(SceneColor(0.15f, 1.0f, 0.25f, 1.0f));
                satellite->SetOribitWidth(4);
                auto orbit = std::make_shared<LoadMapOrbit>();
                if(orbit->sgp4)
                {
                    const auto updateOrbit = [this, satellite, orbit]
                    {
                        orbit->Update(m_scene->GetMap(), satellite);
                    };
                    if(auto* sensor = PlotCreate::Node<IConeSensor>(plot, "IConeSensor"))
                    {
                        sensor->SetDistance(800000.0);
                        sensor->SetAngle(18.0);
                        sensor->SetColor(SceneColor(0.2f, 0.7f, 1.0f, 0.35f));
                        satellite->AddSensor(1, sensor);
                    }
                    spaceEnv->AddSceneNode(satellite);
                    m_orbitTimer = new QTimer(this);
                    m_orbitTimer->setInterval(500);
                    connect(m_orbitTimer, &QTimer::timeout, this, updateOrbit);
                    m_orbitTimer->start();
                    updateOrbit();
                }
            }
        }
    }
}

void MainWindow::ToggleMapType()
{
    if(!m_scene || !m_scene->GetMap())
    {
        return;
    }
    auto* map = m_scene->GetMap();
    map->ChangeMapType(map->GetMapType() == MAP_2D ? MAP_3D : MAP_2D);
}
