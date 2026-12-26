#ifndef VMAP_TERRAIN_VIEW_H
#define VMAP_TERRAIN_VIEW_H

#include "EarthSurface.h"
#include "GeoMath.h"
#include "TiandituGround.h"
#include "TerrainViewMath.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <unordered_map>

// Render-thread-only view selection. Acceleration retains the same immutable
// vertex arrays as collision/rendering, and is rebuilt only for changed grids.
struct TerrainViewState
{
    struct Box
    {
        vsg::dvec3 minimum{std::numeric_limits<double>::infinity(),std::numeric_limits<double>::infinity(),std::numeric_limits<double>::infinity()};
        vsg::dvec3 maximum{-std::numeric_limits<double>::infinity(),-std::numeric_limits<double>::infinity(),-std::numeric_limits<double>::infinity()};
        size_t x{},y{},endX{},endY{};
        void Add(const vsg::vec3& point)
        {
            for(int axis=0;axis<3;++axis)
            {minimum[axis]=std::min(minimum[axis],double(point[axis]));maximum[axis]=std::max(maximum[axis],double(point[axis]));}
        }
        bool Intersects(const vsg::dvec3& eye,const vsg::dvec3& ray,double nearest) const
        {
            double first=0.0,last=nearest;
            for(int axis=0;axis<3;++axis)
            {
                if(std::abs(ray[axis])<1.0e-14)
                {if(eye[axis]<minimum[axis] || eye[axis]>maximum[axis]) return false;continue;}
                double a=(minimum[axis]-eye[axis])/ray[axis],b=(maximum[axis]-eye[axis])/ray[axis];
                if(a>b) std::swap(a,b);
                first=std::max(first,a);last=std::min(last,b);
                if(first>last) return false;
            }
            return true;
        }
    };
    struct Grid
    {
        std::weak_ptr<TerrainSurfaceGrid> source;
        Box bounds;
        std::vector<Box> boxes;
        explicit Grid(const std::shared_ptr<TerrainSurfaceGrid>& grid):source(grid)
        {
            const size_t width=grid->xAxis.size(),height=grid->yAxis.size();
            for(size_t y=0;y+1<height;y+=8)
                for(size_t x=0;x+1<width;x+=8)
                {
                    Box box;box.x=x;box.y=y;box.endX=std::min(x+8,width-1);box.endY=std::min(y+8,height-1);
                    for(size_t row=y;row<=box.endY;++row)
                        for(size_t column=x;column<=box.endX;++column) box.Add((*grid->vertices)[row*width+column]);
                    bounds.Add(vsg::vec3(box.minimum));bounds.Add(vsg::vec3(box.maximum));boxes.push_back(box);
                }
        }
        void Intersect(const vsg::dvec3& eye,const vsg::dvec3& ray,double& nearest) const
        {
            if(!bounds.Intersects(eye,ray,nearest)) return;
            const auto grid=source.lock();
            if(!grid) return;
            const size_t width=grid->xAxis.size();
            const auto triangle=[&](const vsg::vec3& va,const vsg::vec3& vb,const vsg::vec3& vc)
            {
                TerrainViewMath::IntersectTriangle(eye,ray,vsg::dvec3(va),vsg::dvec3(vb),vsg::dvec3(vc),nearest);
            };
            for(const auto& box:boxes)
                if(box.Intersects(eye,ray,nearest))
                    for(size_t y=box.y;y<box.endY;++y)
                        for(size_t x=box.x;x<box.endX;++x)
                        {
                            const size_t first=y*width+x;
                            const auto& vertices=*grid->vertices;
                            triangle(vertices[first],vertices[first+width],vertices[first+1]);
                            triangle(vertices[first+1],vertices[first+width],vertices[first+width+1]);
                        }
        }
    };
    std::unordered_map<const TerrainSurfaceGrid*,std::shared_ptr<Grid>> grids;
    std::vector<std::shared_ptr<Grid>> activeGrids;
    std::shared_ptr<TerrainSurfaceGrid> surface;
    vsg::dvec3 previousEye{},previousForward{},previousUp{};
    vsg::dvec3 observedEye{},observedForward{};
    double previousX{},previousY{},sampleTime{-1.0},requestTime{-1.0};
    int previousPixels{},hits{},imageLevel{};
    double motionTime{-1.0},focusDistance{};
    bool valid{},sampled{},abrupt{},urgent{};
    TiandituView view;

    void Select(const vsg::dvec3& eye,const vsg::dvec3& forward,const vsg::dvec3& right,const vsg::dvec3& up,
        double xScale,double yScale,double vfov,int pixels,double now,double longitude,double latitude,int nadirLevel,int terrainLevel,int previousImage,
        const std::shared_ptr<TerrainSurfaceGrid>& currentSurface)
    {
        // Eight samples/second during motion; stable cameras reuse their hits.
        // A changed displayed mesh gets one fresh sample after the same budget.
        if(!sampled || vsg::length(eye-observedEye)>0.02 || vsg::dot(forward,observedForward)<0.9999999)
        {motionTime=now;observedEye=eye;observedForward=forward;}
        abrupt=sampled && (vsg::length(eye-previousEye)>100.0 || vsg::dot(forward,previousForward)<0.9848);
        urgent=urgent || abrupt;
        const bool changed=!sampled || surface!=currentSurface || vsg::length(eye-previousEye)>0.5
            || vsg::dot(forward,previousForward)<0.99998 || vsg::dot(up,previousUp)<0.99998
            || std::abs(xScale-previousX)>1.0e-5 || std::abs(yScale-previousY)>1.0e-5 || pixels!=previousPixels;
        if(sampled && (!changed || (!abrupt && now-sampleTime<0.125))) return;
        sampled=true;sampleTime=now;previousEye=eye;previousForward=forward;previousUp=up;
        previousX=xScale;previousY=yScale;previousPixels=pixels;
        if(surface!=currentSurface)
        {
            surface=currentSurface;
            activeGrids.clear();
            for(auto it=grids.begin();it!=grids.end();)
                if(it->second->source.expired()) it=grids.erase(it);else ++it;
            if(surface)
                for(const auto& patch:surface->patches)
                {
                    auto found=grids.find(patch.get());
                    if(found==grids.end()) found=grids.emplace(patch.get(),std::make_shared<Grid>(patch)).first;
                    activeGrids.push_back(found->second);
                }
        }
        struct Hit { double longitude,latitude,distance,x,y; };
        std::vector<Hit> points;
        points.reserve(65);
        const auto probe=[&](double x,double y)->std::optional<Hit>
        {
            const auto ray=vsg::normalize(forward+right*(x*xScale)+up*(y*yScale));
            double nearest=1200000.0;
            for(const auto& grid:activeGrids) grid->Intersect(eye,ray,nearest);
            // The switch hides the entire global mesh while local terrain
            // is visible; hidden geometry must never supply a focus hit.
            if(!surface)
                if(const auto global=EarthSurfaceIntersection(eye,ray,nearest)) nearest=vsg::length(*global-eye);
            if(nearest>=1200000.0) return std::nullopt;
            double lon,lat,h;GeoMath::EcefToGeodetic(eye+ray*nearest,lon,lat,h);
            return Hit{lon,lat,nearest,x,y};
        };
        // Below-centre rows remain useful when the centre ray sees sky. Lateral
        // probes also keep wide views and rotations from selecting only a strip.
        constexpr std::array<double,5> columns{-0.85,-0.4,0.0,0.4,0.85};
        constexpr std::array<double,5> rows{-0.85,-0.4,0.0,0.45,0.85};
        for(double y:rows)
            for(double x:columns)
                if(const auto hit=probe(x,y)) points.push_back(*hit);
        valid=!points.empty();
        if(!valid) return;
        const double down=-vsg::dot(forward,vsg::normalize(eye));
        const size_t focusCount=points.size();
        // At grazing angles distant terrain can occupy only a few pixels
        // below the skyline, between every fixed row. Search the actual
        // ground/sky boundary in five columns, including the viewport edges.
        // Only real nearest-triangle hits enlarge the outer footprints; these
        // extra far hits never take over the foreground focus or its LOD.
        if(surface && down<0.65 && down>-0.4)
        {
            constexpr std::array<double,5> horizonColumns{-0.98,-0.4,0.0,0.4,0.98};
            for(double x:horizonColumns)
            {
                double low=-0.98,high=0.98;
                for(size_t index=0;index<focusCount;++index)
                    if(points[index].x==x) low=std::max(low,points[index].y);
                const auto lower=probe(x,low);
                if(!lower) continue;
                points.push_back(*lower);
                if(const auto upper=probe(x,high)) {points.push_back(*upper);continue;}
                for(int step=0;step<6;++step)
                {
                    const double middle=(low+high)*0.5;
                    if(const auto hit=probe(x,middle)) {low=middle;points.push_back(*hit);}
                    else high=middle;
                }
            }
        }
        hits=int(points.size());
        // Preserve near-nadir LOD, but anchor tilted views at their actual
        // centre hit. Only within one degree of vertical is eye focus exact.
        if(down>0.999847695)
        {
            view={longitude,latitude,longitude,latitude,(nadirLevel>=14 || terrainLevel>=10)?std::max(1,nadirLevel-3):0,0};
            focusDistance=points.front().distance;
            for(const auto& point:points)
                if(point.x==0.0 && point.y==0.0) {focusDistance=point.distance;break;}
            imageLevel=nadirLevel;return;
        }
        auto fine=std::min_element(points.begin(),points.begin()+focusCount,[](const Hit& a,const Hit& b)
        {
            const double sa=a.distance*(1.0+std::abs(a.x)*2.0+(a.y>0.0?2.0:0.0));
            const double sb=b.distance*(1.0+std::abs(b.x)*2.0+(b.y>0.0?2.0:0.0));
            return sa<sb;
        });
        if(down>0.8)
        {
            const auto centre=std::find_if(points.begin(),points.end(),[](const Hit& point){return point.x==0.0 && point.y==0.0;});
            if(centre!=points.end()) fine=centre;
        }
        view.fineLon=fine->longitude;view.fineLat=fine->latitude;
        focusDistance=fine->distance;
        if(down>0.8) imageLevel=nadirLevel;
        else imageLevel=TiandituGround::Levels(fine->distance,fine->latitude,vfov,pixels,previousImage,0).first;
        double west=0.0,east=0.0,north=TerrainViewMath::MercatorY(fine->latitude),south=north;
        for(const auto& point:points)
        {
            const double dx=std::remainder(point.longitude-fine->longitude,360.0)/360.0;
            west=std::min(west,dx);east=std::max(east,dx);
            north=std::min(north,TerrainViewMath::MercatorY(point.latitude));south=std::max(south,TerrainViewMath::MercatorY(point.latitude));
        }
        view.coarseLon=std::remainder(fine->longitude+(west+east)*180.0,360.0);
        view.coarseLat=std::atan(std::sinh(TerrainViewMath::Pi*(1.0-north-south)))/TerrainViewMath::Radians;
        // Reserve a margin for gaps between rays and the request hysteresis.
        const double span=std::max(east-west,south-north);
        view.coarseLevel=std::clamp(int(std::floor(std::log2(2.5/std::max(span,1.0e-9)))),1,std::max(1,imageLevel-1));
        double minLatitude=fine->latitude,maxLatitude=fine->latitude;
        for(const auto& point:points)
        {minLatitude=std::min(minLatitude,point.latitude);maxLatitude=std::max(maxLatitude,point.latitude);}
        // The 3x3 native geodetic batch retains at least half a tile of margin
        // on each side around its rounded centre. Its centre uses the same
        // coarse focus, so account for Mercator/geodetic centre displacement.
        const double extent=std::max({std::abs(minLatitude-view.coarseLat),std::abs(maxLatitude-view.coarseLat),
            (east-west)*180.0});
        view.overviewTerrainLevel=std::clamp(int(std::floor(std::log2(360.0/std::max(extent,1.0e-9)))),1,terrainLevel);
    }
};
#endif
