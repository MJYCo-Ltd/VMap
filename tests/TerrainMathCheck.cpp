#include "TerrainMath.h"
#include "TerrainGeometryMath.h"
#include "TerrainHeight.h"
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
    return failures ? 1 : 0;
}
