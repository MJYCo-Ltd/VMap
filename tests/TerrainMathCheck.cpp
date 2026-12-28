#include "TerrainMath.h"
#include "TerrainGeometryMath.h"
#include "TerrainHeight.h"
#include "LocalGeometry.h"
#include <cmath>
#include <iostream>
#include <limits>
#include <vector>

int main()
{
    int failures = 0;
    const auto check = [&](bool success, const char* name)
    {
        if(!success) { std::cerr << name << '\n'; ++failures; }
    };
    const auto near = [](double a, double b) { return std::abs(a-b) < 1e-9; };
    const float heights[]{0,10,20,30,40,50,60,70,80};
    TerrainHeightGridView grid{heights,3,3,-180,90,180,90};
    check(near(TerrainMath::SampleHeightGrid(grid,-90,45),20),"bilinear interior");
    check(near(TerrainMath::SampleHeightGrid(grid,270,45),20),"longitude wrap");
    check(near(TerrainMath::SampleHeightGrid(grid,180,0),30),"positive seam uses west");
    check(near(TerrainMath::SampleHeightGrid(grid,75,90),0),"north pole collapses longitude");
    check(near(TerrainMath::SampleHeightGrid(grid,75,-90),60),"south pole collapses longitude");
    check(near(TerrainMath::SampleHeightGrid(grid,-180,-95),60),"latitude clamps");
    check(TerrainMath::Wrap(-1,64)==63 && near(TerrainMath::Longitude(-540),-180),"negative wrap");
    check(std::isnan(TerrainMath::Bilinear(1,2,std::numeric_limits<double>::quiet_NaN(),4,.5,.5)),"missing NaN remains missing");
    // Missing sentinels are resolved by each data-source caller before interpolation.
    check(near(TerrainMath::Bilinear(5,10,20,30,.5,.5),16.25),"caller fallback interpolates");
    TerrainMath::Cache<int,int,3> fifo;
    fifo.Insert(1,10);fifo.Insert(2,20);fifo.Insert(3,30);
    check(fifo.Find(1) && *fifo.Find(1)==10,"FIFO hit");
    fifo.Insert(4,40);
    check(!fifo.Find(1) && fifo.Find(2),"FIFO hit does not refresh");
    fifo.Insert(2,25);fifo.Insert(5,50);
    check(!fifo.Find(2) && fifo.Find(3),"FIFO replacement does not duplicate order");
    TerrainMath::Cache<int,int,4,true> lru;
    for(int i=0;i<4;++i) lru.Insert(i,i);
    lru.Find(0);lru.Insert(4,4);
    check(lru.Find(0) && !lru.Find(1),"LRU hit refreshes");
    int count=0;
    TerrainMath::SampleNeighborhood(0,0,4,4,false,[&](int,int){++count;return true;});
    check(count==1,"primary hit avoids neighbors");
    std::vector<std::pair<int,int>> visited;
    TerrainMath::SampleNeighborhood(0,0,4,4,true,[&](int x,int y){visited.emplace_back(x,y);return false;});
    check(visited.size()==6 && visited[1]==std::pair<int,int>(3,0),"wrapped seam neighborhood");
    count=0;
    TerrainMath::SampleNeighborhood(0,0,4,4,false,[&](int x,int y){check(x>=0 && y>=0,"bounded neighbor");++count;return false;});
    check(count==4,"bounded corner neighborhood");
    const std::vector<vsg::vec3> points{{0,1,0},{1,1,0},{0,0,0},{1,0,0}};
    check(TerrainMath::GridCross(points,0,0,2,2).z>0,"north south grid normal");
    struct Sphere { vsg::dvec3 center; double radius; } sphere;
    TerrainMath::Bound(points,sphere);
    check(near(sphere.center.x,.5) && near(sphere.center.y,.5) && near(sphere.radius,std::sqrt(.5)+1),"padded bound");

    LocalGeometry::Segment segment;
    const vsg::dvec3 ecef(4123456.123, 4234567.234, 2345678.345);
    const vsg::dvec3 end = ecef + vsg::dvec3(.012, -.034, .056);
    check(LocalGeometry::MakeSegment(ecef,end,.002f,segment),"civil centimetre segment retained");
    check(vsg::length(segment.origin-vsg::dvec3(segment.delta)*.5-ecef)<1e-8 &&
          vsg::length(segment.origin+vsg::dvec3(segment.delta)*.5-end)<1e-8,"double origin preserves centimetre endpoints");
    check(std::abs(vsg::length(segment.across)-.002)<1e-9 &&
          std::abs(vsg::length(segment.up)-.002)<1e-9 &&
          std::abs(vsg::dot(segment.up,segment.across))<1e-12,"cylinder has independent local width axes");
    check(!LocalGeometry::MakeSegment(ecef,ecef,1,segment),"coincident segment rejected");
    check(!LocalGeometry::MakeSegment(ecef,end,0,segment),"zero width rejected");
    check(!LocalGeometry::MakeSegment(ecef,end,-1,segment),"negative width rejected");
    check(!LocalGeometry::MakeSegment(ecef,vsg::dvec3(std::numeric_limits<double>::quiet_NaN(),0,0),1,segment),"nonfinite segment rejected");
    check(LocalGeometry::MakeSegment(ecef,ecef*2.0,1,segment) &&
          std::abs(vsg::dot(vsg::normalize(segment.delta),vsg::normalize(segment.up)))<1e-6,"radial segment fallback remains perpendicular");
    check(LocalGeometry::MakeSegment(vsg::dvec3(-6378137,0,0),vsg::dvec3(6378137,0,0),10,segment),"earth scale line retained");

    // A six-vertex concave L in a vertical ECEF plane exercises dominant-axis
    // projection as well as the exact production triangulator used by CreateFill.
    const auto at = [](double x,double y) { return vsg::dvec3(6378137.123,4123456.234+x,2345678.345+y); };
    std::vector<vsg::dvec3> ring{at(0,0),at(3,0),at(3,1),at(1,1),at(1,3),at(0,3)};
    const auto verifyL = [&](const std::vector<vsg::dvec3>& input,const char* name)
    {
        LocalGeometry::Polygon polygon;
        if(!LocalGeometry::Triangulate(input,polygon)) { check(false,name); return; }
        check(polygon.indices.size()==12,"concave ring yields n minus two triangles");
        double area=0, winding=0;
        bool notchFilled=false;
        const auto cross2 = [](const vsg::dvec3& a,const vsg::dvec3& b,const vsg::dvec3& c)
        {
            return (b.y-a.y)*(c.z-a.z)-(b.z-a.z)*(c.y-a.y);
        };
        for(size_t i=0;i<polygon.indices.size();i+=3)
        {
            const auto a=vsg::dvec3(polygon.vertices[polygon.indices[i]]);
            const auto b=vsg::dvec3(polygon.vertices[polygon.indices[i+1]]);
            const auto c=vsg::dvec3(polygon.vertices[polygon.indices[i+2]]);
            const double signedArea=cross2(a,b,c);
            if(i==0) winding=signedArea>0 ? 1 : -1;
            check(signedArea*winding>0,"triangle winding is consistent");
            area+=vsg::length(vsg::cross(b-a,c-a))*.5;
            for(const auto& p : {at(1.5,1.5),at(2.5,1.5),at(1.5,2.5),at(2.5,2.5)})
            {
                const auto q=p-polygon.origin;
                if(cross2(a,b,q)*winding>=0 && cross2(b,c,q)*winding>=0 && cross2(c,a,q)*winding>=0) notchFilled=true;
            }
        }
        check(std::abs(area-5.0)<1e-6,"actual concave triangle area equals polygon area");
        check(!notchFilled,"concave notch remains empty");
        check(vsg::length(polygon.origin+vsg::dvec3(polygon.vertices.front())-input.front())<1e-8,"polygon retains double ECEF origin");
    };
    verifyL(ring,"counterclockwise concave ring");
    std::reverse(ring.begin(),ring.end());
    verifyL(ring,"clockwise concave ring");
    ring.push_back(ring.front());
    ring.insert(ring.begin()+1,ring.front()+vsg::dvec3(0,1e-8,0));
    verifyL(ring,"closed concave ring with near duplicate");
    LocalGeometry::Polygon polygon;
    check(LocalGeometry::Triangulate({at(0,0),at(.001,0),at(.001,.002),at(0,.002)},polygon) &&
          std::abs(vsg::length(vsg::dvec3(polygon.vertices[1]-polygon.vertices[0]))-.001)<1e-8,"millimetre polygon dimensions preserved at ECEF scale");
    check(LocalGeometry::Triangulate({at(0,0),at(1,0),at(2,0),at(2,2),at(0,2),at(0,0)},polygon) &&
          polygon.indices.size()==6,"intermediate collinear vertices removed");
    check(!LocalGeometry::Triangulate({at(0,0),at(3,3),at(0,3),at(2,0)},polygon),"self crossing ring rejected");
    check(!LocalGeometry::Triangulate({at(0,0),at(3,0),at(1,0),at(3,3),at(0,3)},polygon),"adjacent backtracking edge rejected");
    check(!LocalGeometry::Triangulate({at(0,0),at(1,0),at(2,0)},polygon),"collinear ring rejected");
    check(!LocalGeometry::Triangulate({at(0,0),at(0,0),at(0,0)},polygon),"coincident ring rejected");
    check(!LocalGeometry::Triangulate({at(0,0),at(1,1)},polygon),"short ring rejected");
    check(!LocalGeometry::Triangulate({at(0,0),at(1,0),vsg::dvec3(0,0,std::numeric_limits<double>::infinity())},polygon),"nonfinite ring rejected");
    check(polygon.vertices.empty() && polygon.indices.empty(),"invalid geometry does not retain stale output");
    return failures ? 1 : 0;
}
