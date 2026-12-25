#ifndef INTERFACE_OSG_VIEW_Point_H
#define INTERFACE_OSG_VIEW_Point_H

#include <vsg/app/Viewer.h>
#include <Plot/Map/MapType.h>
class IOsgViewPoint
{
public:
    enum ViewPointType
    {
        View_2DMap,
        View_3DMap,
        View_Osg,
        View_User,
        View_Node
    };

    virtual ~IOsgViewPoint(){}
    virtual void ViewPointTypeChanged(ViewPointType emType){}
    virtual void SetLockView(bool){};
    virtual vsg::Viewer* GetOsgView()=0;
};
#endif
