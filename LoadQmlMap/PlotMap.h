#ifndef CPLOTMAP_H
#define CPLOTMAP_H

class ISceneGraph;
class IMap;
class IPlot;
class IMapLayer;

class CPlotMap
{
public:
    CPlotMap() = default;
    void SetSceneGraph(ISceneGraph* scene);
    void PlotLine();
    void ClearLayer();

private:
    ISceneGraph* m_pSceneGraph{};
    IMap* m_pMap{};
    IPlot* m_pPlot{};
    IMapLayer* m_pLayer{};
};

#endif
