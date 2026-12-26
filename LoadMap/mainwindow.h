#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include <QMainWindow>
#include <QLabel>
#include <ExternShape/MapCircle.h>
#include <ExternShape/MapPlaceNode.h>
#include <ExternShape/MapRectange.h>
#include <ExternShape/MapArc.h>
#include <ExternShape/MapExternLine.h>
#include <memory>

class ISceneGraph;
class QTimer;
struct IMapMessageObserver;
struct PickMessage;
struct LoadMapHudObserver;

class MainWindow : public QMainWindow
{
    Q_OBJECT
public:
    explicit MainWindow(QWidget* parent = nullptr);
    ~MainWindow() override;
    void SetSecenGraph(ISceneGraph* scene);

private slots:
    void ToggleMapType();

private:
    ISceneGraph* m_scene{};
    QTimer* m_orbitTimer{};
    QLabel* m_status{};
    std::unique_ptr<IMapMessageObserver> m_observer;
    std::unique_ptr<PickMessage> m_pickObserver;
    std::unique_ptr<LoadMapHudObserver> m_hudObserver;
    std::unique_ptr<CMapCircle> m_circle;
    std::unique_ptr<CPlaceNode> m_place;
    std::unique_ptr<CMapRectange> m_rect;
    std::unique_ptr<CMapArc> m_arc;
    std::unique_ptr<CMapExternLine> m_externLine;
};

#endif
