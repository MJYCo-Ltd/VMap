#include "LocalTerrain.h"
#include "TiandituGround.h"
#include "TerrainHeight.h"
#include "GeoMath.h"
#include "TerrainMath.h"
#include "TerrainGeometryMath.h"
#include "SceneConstants.h"
#include "RenderData.h"
#include <QDir>
#include <QPainter>
#include <QDebug>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <limits>
#include <optional>
#include <thread>

namespace
{
constexpr double kTileDegrees = 5.625, kPatchDegrees = 33.75;
constexpr double kPi = VMapConstants::Pi;
using TerrainMath::Wrap;
double East(double longitude, double west)
{
    double x = std::remainder(longitude - west, 360.0);
    if(x < -180.0) x += 360.0;
    return x;
}
struct RequestData
{
    uint64_t generation{};
    std::string dir;
    bool imagery{};
    int x{}, y{};
    std::shared_ptr<TiandituGround> native;
};
struct BasePoint
{
    vsg::vec3 position, normal;
    float height{};
};
struct TextureMesh
{
    std::shared_ptr<const LocalTerrainGeometry> geometry;
    std::vector<std::array<double,2>> coordinates;
    std::vector<uint32_t> triangles;
};
BasePoint SampleBase(const LocalTerrainGeometry& g, double x, double y)
{
    const auto cell = [](const std::vector<double>& axis, double value)
    {
        const auto found = std::upper_bound(axis.begin(), axis.end(), value);
        return std::min(static_cast<size_t>(std::max<ptrdiff_t>(1, found-axis.begin())-1), axis.size()-2);
    };
    const size_t cx = cell(g.x,x), cy = cell(g.y,y), w = g.x.size();
    const double fx = std::clamp((x-g.x[cx])/(g.x[cx+1]-g.x[cx]),0.0,1.0);
    const double fy = std::clamp((y-g.y[cy])/(g.y[cy+1]-g.y[cy]),0.0,1.0);
    const size_t a = cy*w+cx, b = a+1, c = a+w, d = c+1;
    const size_t indices[3] = {fx+fy<=1.0 ? a : d, b, c};
    const double weights[3] = {std::abs(1.0-fx-fy), fx+fy<=1.0 ? fx : 1.0-fy, fx+fy<=1.0 ? fy : 1.0-fx};
    BasePoint p;
    for(int i=0;i<3;++i)
    {
        p.position += g.vertices[indices[i]]*static_cast<float>(weights[i]);
        p.normal += g.normals[indices[i]]*static_cast<float>(weights[i]);
        p.height += g.heights[indices[i]]*static_cast<float>(weights[i]);
    }
    p.normal = vsg::normalize(p.normal);
    return p;
}
bool Intersects(const LocalTerrainGeometry& g, std::array<double,4> bounds)
{
    if(bounds[0] == bounds[2] || bounds[1] == bounds[3]) return false;
    const double west = East(bounds[0],g.west), east = west+bounds[2]-bounds[0];
    return east >= 0.0 && west <= g.x.back() && bounds[1] >= g.north-g.y.back() && bounds[3] <= g.north;
}
int TerrainDensity(const TiandituGround& native)
{
    return native.TerrainCount() ? std::max((1<<std::max(1,native.MaximumLoadedTerrainLevel()))*149,1<<native.TerrainLevel()) : 0;
}
void RefineAxis(std::vector<double>& axis, double origin, double start, double end, double step)
{
    if(step<=0.0 || end<=start) return;
    const double baseStep = axis.size()>1 ? (axis.back()-axis.front())/(axis.size()-1) : step;
    if(step >= baseStep*0.95) return;
    std::vector<double> extra;
    const double first = std::max(axis.front(),start-origin), last = std::min(axis.back(),end-origin);
    if(last<=first) return;
    for(double value = start+std::ceil((first+origin-start)/step)*step-origin;value<last;value+=step)
    {
        if(value<=axis.front()+1e-10 || value>=axis.back()-1e-10) continue;
        const auto next = std::lower_bound(axis.begin(),axis.end(),value);
        const double distance = std::min(next==axis.end()?1e9:std::abs(*next-value),
            next==axis.begin()?1e9:std::abs(*std::prev(next)-value));
        if(distance>std::min(step,baseStep)*0.15) extra.push_back(value);
    }
    axis.insert(axis.end(),extra.begin(),extra.end());
    std::sort(axis.begin(),axis.end());
}
}

bool LocalTerrainBase::Covers(double longitude, double latitude, double eyeHeight) const
{
    const double horizon = std::acos(6371000.0/(6371000.0+std::clamp(eyeHeight,0.0,35000.0)))*180.0/kPi;
    const double x = East(longitude,west), y = north-latitude;
    const double marginX = horizon/std::max(0.5,std::cos(latitude*kPi/180.0))+0.02;
    return x>=marginX && x<=kPatchDegrees-marginX && y>=horizon+0.02 && y<=kPatchDegrees-horizon-0.02;
}

struct LocalTerrainWorker::State
{
    std::mutex mutex;
    std::condition_variable wake;
    std::atomic<uint64_t> generation{0};
    bool stopping{};
    std::optional<RequestData> pending;
    std::optional<std::pair<int,int>> prefetch;
    RequestData last;
    std::shared_ptr<const LocalTerrainResult> ready;
    TerrainMath::Cache<int,std::shared_ptr<std::vector<float>>,64> dem;
    TerrainMath::Cache<std::string,std::shared_ptr<LocalTerrainBase>,3> bases;
    TerrainMath::Cache<std::string,std::vector<std::shared_ptr<const LocalTerrainGeometry>>,4,true> focus;
    TerrainMath::Cache<std::string,QImage,96> localImages;
    TerrainMath::Cache<std::string,std::shared_ptr<TextureMesh>,4,true> textureMeshes;
    struct Texture
    {
        QImage source;
        vsg::ref_ptr<vsg::Data> pixels;
    };
    // At most three complete views' worth of pixel buffers. Retaining the
    // immutable QImage also keeps its identity alive until eviction.
    TerrainMath::Cache<std::string,Texture,12,true> textures;
    std::thread worker;

    State() : worker([this]{ Run(); }) {}
    ~State()
    {
        generation.fetch_add(1,std::memory_order_relaxed);
        { std::lock_guard<std::mutex> lock(mutex); stopping=true; }
        wake.notify_one();
        worker.join();
    }
    bool Cancelled(uint64_t id) const { return generation.load(std::memory_order_relaxed)!=id; }
    std::string Key(const RequestData& r) const
    { return r.dir+"|"+std::to_string(r.imagery)+"|"+std::to_string(r.x)+"/"+std::to_string(r.y); }

    vsg::ref_ptr<vsg::Data> TexturePixels(const QImage& source,VkFormat format)
    {
        if(source.isNull()) return {};
        const std::string key=std::to_string(source.cacheKey())+"|"+std::to_string(static_cast<int>(format));
        if(auto cached=textures.Find(key)) return cached->pixels;
        auto pixels=MapRendererDetail::ConvertRgbaImage(source,format);
        if(pixels) textures.Insert(key,{source,pixels});
        return pixels;
    }

    std::shared_ptr<std::vector<float>> DemTile(int x,int y)
    {
        x=Wrap(x,64);
        y=std::clamp(y,0,31);
        const int key=y*64+x;
        if(auto found=dem.Find(key)) return *found;
        constexpr int intervals=338;
        constexpr double tileMinutes=kTileDegrees*60.0;
        const double originX=std::floor(x*tileMinutes),originY=std::floor(y*tileMinutes);
        auto values=std::make_shared<std::vector<float>>();
        // Cache original global one-arcminute samples, including the border
        // around a tile whose 337.5-minute origin falls between samples.
        if(!ReadTerrainWindow(-180.0+originX/60.0,90.0-originY/60.0,
            1.0/60.0,intervals+1,intervals+1,*values)) return {};
        dem.Insert(key,values);
        return values;
    }
    float DemHeight(double longitude,double latitude)
    {
        constexpr double tileMinutes=kTileDegrees*60.0;
        const double globalX=TerrainMath::Wrap((longitude+180.0)*60.0,21600.0);
        const double globalY=std::clamp((90.0-latitude)*60.0,0.0,10800.0);
        const int x=static_cast<int>(std::floor(globalX/tileMinutes));
        const int y=std::min(static_cast<int>(std::floor(globalY/tileMinutes)),31);
        const auto values=DemTile(x,y);
        if(!values) return std::numeric_limits<float>::quiet_NaN();
        constexpr int intervals=338,w=339;
        const double sx=globalX-std::floor(x*tileMinutes),sy=globalY-std::floor(y*tileMinutes);
        const int ix=std::min(static_cast<int>(sx),intervals-1),iy=std::min(static_cast<int>(sy),intervals-1);
        const double fx=sx-ix,fy=sy-iy;
        const auto at=[&](int a,int b){return (*values)[static_cast<size_t>(b)*w+a];};
        return static_cast<float>(TerrainMath::Bilinear(at(ix,iy),at(ix+1,iy),at(ix,iy+1),at(ix+1,iy+1),fx,fy));
    }
    QImage LocalImage(const std::string& dir,int x,int y)
    {
        x=Wrap(x,64);
        const std::string key=dir+"|"+std::to_string(x)+"/"+std::to_string(y);
        if(auto found=localImages.Find(key)) return *found;
        QImage result(256,256,QImage::Format_RGBA8888);
        result.fill(QColor(20,60,120));
        QPainter painter(&result);
        for(int level=5;level>=0;--level)
        {
            const int divisions=1<<(5-level);
            const QImage source(QString::fromStdString(dir)+QString("/%1/%2/%3.jpg").arg(level).arg(x/divisions).arg(y/divisions));
            if(source.isNull()) continue;
            const double w=static_cast<double>(source.width())/divisions,h=static_cast<double>(source.height())/divisions;
            painter.drawImage(QRectF(0,0,256,256),source,
                QRectF((x%divisions)*w,(divisions-1-y%divisions)*h,w,h));
            break;
        }
        painter.end();
        localImages.Insert(key,result);
        return result;
    }

    std::shared_ptr<TextureMesh> ImageMesh(const std::shared_ptr<const LocalTerrainGeometry>& source,
        const std::shared_ptr<TiandituGround>& native)
    {
        if(!native) return {};
        bool availableImage=false;
        for(int layer=0;layer<TiandituGround::ImageLayerCount;++layer)
            availableImage|=!native->Image(layer).isNull();
        if(!availableImage) return {};
        const auto& g=*source;
        std::string key=std::to_string(reinterpret_cast<std::uintptr_t>(source.get()));
        std::vector<double> cutX,cutY;
        std::vector<std::array<double,4>> regions;
        for(int layer=0;layer<TiandituGround::ImageLayerCount;++layer)
        {
            const bool available=!native->Image(layer).isNull();
            key+=available?"|image":"|empty";
            const auto bounds=native->ImageBounds(layer);
            for(double value:bounds) key+="|"+std::to_string(value);
            if(!available || !Intersects(g,bounds)) continue;
            const int side=layer?4:6;
            const double west=East(bounds[0],g.west),span=bounds[2]-bounds[0];
            regions.push_back({west,g.north-bounds[1],west+span,g.north-bounds[3]});
            const auto mercator=[](double latitude)
            {return std::asinh(std::tan(latitude*kPi/180.0));};
            const double north=mercator(bounds[1]),south=mercator(bounds[3]);
            for(int i=0;i<=side;++i)
            {
                cutX.push_back(west+span*i/side);
                cutY.push_back(g.north-std::atan(std::sinh(north+(south-north)*i/side))*180.0/kPi);
            }
        }
        if(auto cached=textureMeshes.Find(key)) return *cached;
        const auto filter=[](std::vector<double>& cuts,const std::vector<double>& axis)
        {
            std::erase_if(cuts,[&](double value)
            {
                if(value<=axis.front()+1e-9 || value>=axis.back()-1e-9) return true;
                const auto next=std::lower_bound(axis.begin(),axis.end(),value);
                return (next!=axis.end() && std::abs(*next-value)<1e-9)
                    || (next!=axis.begin() && std::abs(*std::prev(next)-value)<1e-9);
            });
            std::sort(cuts.begin(),cuts.end());
            cuts.erase(std::unique(cuts.begin(),cuts.end(),[](double a,double b){return std::abs(a-b)<1e-9;}),cuts.end());
        };
        filter(cutX,g.x);filter(cutY,g.y);
        if(cutX.empty() && cutY.empty()) return {};
        auto mesh=std::make_shared<TextureMesh>();
        auto clipped=std::make_shared<LocalTerrainGeometry>(g);
        clipped->surfaceSource=g.surfaceSource?g.surfaceSource:source;
        mesh->geometry=clipped;
        const size_t w=g.x.size(),h=g.y.size();
        for(size_t y=0;y<h;++y)
            for(size_t x=0;x<w;++x) mesh->coordinates.push_back({g.x[x],g.y[y]});
        struct Point
        {
            double x,y;
            vsg::vec3 position,normal;
            vsg::vec2 uv;
            float height;
        };
        for(size_t y=0;y+1<h;++y)
            for(size_t x=0;x+1<w;++x)
            {
                const uint32_t a=static_cast<uint32_t>(y*w+x),b=a+1,c=a+static_cast<uint32_t>(w),d=c+1;
                const bool intersects=std::any_of(regions.begin(),regions.end(),[&](const auto& region)
                {return g.x[x+1]>=region[0] && g.x[x]<=region[2] && g.y[y+1]>=region[1] && g.y[y]<=region[3];});
                if(!intersects) {mesh->triangles.insert(mesh->triangles.end(),{a,c,b,b,c,d});continue;}
                const auto beginX=std::upper_bound(cutX.begin(),cutX.end(),g.x[x]+1e-9);
                const auto endX=std::lower_bound(cutX.begin(),cutX.end(),g.x[x+1]-1e-9);
                const auto beginY=std::upper_bound(cutY.begin(),cutY.end(),g.y[y]+1e-9);
                const auto endY=std::lower_bound(cutY.begin(),cutY.end(),g.y[y+1]-1e-9);
                if(beginX==endX && beginY==endY)
                {mesh->triangles.insert(mesh->triangles.end(),{a,c,b,b,c,d});continue;}
                for(const auto triangle:std::array<std::array<uint32_t,3>,2>{{{a,c,b},{b,c,d}}})
                {
                    std::vector<std::vector<Point>> polygons(1);
                    for(auto i:triangle)
                        polygons[0].push_back({g.x[i%w],g.y[i/w],g.vertices[i],g.normals[i],g.localUv[i],g.heights[i]});
                    const auto split=[&](double boundary,bool vertical)
                    {
                        std::vector<std::vector<Point>> next;
                        for(const auto& polygon:polygons)
                        {
                            std::vector<Point> halves[2];
                            for(size_t i=0;i<polygon.size();++i)
                            {
                                const auto& p=polygon[i];const auto& q=polygon[(i+1)%polygon.size()];
                                const double dp=(vertical?p.x:p.y)-boundary,dq=(vertical?q.x:q.y)-boundary;
                                if(dp<=1e-12) halves[0].push_back(p);
                                if(dp>=-1e-12) halves[1].push_back(p);
                                if((dp< -1e-12 && dq>1e-12)||(dp>1e-12 && dq< -1e-12))
                                {
                                    const double t=dp/(dp-dq);const float f=static_cast<float>(t);
                                    Point edge{p.x+(q.x-p.x)*t,p.y+(q.y-p.y)*t,
                                        p.position+(q.position-p.position)*f,p.normal+(q.normal-p.normal)*f,
                                        p.uv+(q.uv-p.uv)*f,p.height+(q.height-p.height)*f};
                                    halves[0].push_back(edge);halves[1].push_back(edge);
                                }
                            }
                            for(auto& half:halves) if(half.size()>=3) next.push_back(std::move(half));
                        }
                        polygons=std::move(next);
                    };
                    for(auto at=beginX;at!=endX;++at) split(*at,true);
                    for(auto at=beginY;at!=endY;++at) split(*at,false);
                    for(const auto& polygon:polygons)
                    {
                        const auto first=static_cast<uint32_t>(clipped->vertices.size());
                        for(const auto& p:polygon)
                        {
                            clipped->vertices.push_back(p.position);clipped->normals.push_back(vsg::normalize(p.normal));
                            clipped->heights.push_back(p.height);clipped->localUv.push_back(p.uv);
                            mesh->coordinates.push_back({p.x,p.y});
                        }
                        for(uint32_t i=1;i+1<polygon.size();++i)
                            mesh->triangles.insert(mesh->triangles.end(),{first,first+i,first+i+1});
                    }
                }
            }
        return textureMeshes.Insert(key,mesh);
    }

    std::shared_ptr<LocalTerrainChunk> TextureChunk(const std::shared_ptr<const LocalTerrainGeometry>& geometry,
        const std::shared_ptr<TiandituGround>& native)
    {
        auto chunk=std::make_shared<LocalTerrainChunk>();
        const auto mesh=ImageMesh(geometry,native);
        chunk->geometry=mesh?mesh->geometry:geometry;
        const auto& g=*chunk->geometry;
        const size_t w=g.x.size(),h=g.y.size(),count=g.vertices.size();
        std::vector<uint8_t> image(count,0);
        bool availableImage=false;
        std::array<std::array<double,4>,TiandituGround::ImageLayerCount> regions{};
        for(int layer=0;layer<TiandituGround::ImageLayerCount && native;++layer)
        {
            if(native->Image(layer).isNull()) continue;
            availableImage=true;chunk->imageUv[layer].resize(count);
            const auto bounds=native->ImageBounds(layer);
            const double west=East(bounds[0],g.west);
            regions[layer]={west,g.north-bounds[1],west+bounds[2]-bounds[0],g.north-bounds[3]};
        }
        if(availableImage)
        for(size_t i=0;i<count;++i)
            {
                const double x=mesh?mesh->coordinates[i][0]:g.x[i%w],y=mesh?mesh->coordinates[i][1]:g.y[i/w];
                const auto inside=[&](int layer)
                {
                    const auto& bounds=regions[layer];
                    return x>=bounds[0]-1e-9 && x<=bounds[2]+1e-9 && y>=bounds[1]-1e-9 && y<=bounds[3]+1e-9;
                };
                for(int layer=0;layer<TiandituGround::ImageLayerCount;++layer)
                {
                    auto& uv=chunk->imageUv[layer];
                    if(uv.empty() || !inside(layer)) continue;
                    if(native->ImageCoordinates(g.west+x,g.north-y,uv[i].x,uv[i].y,layer)) image[i]|=1u<<layer;
                }
            }
        const auto sourceAt=[&](uint8_t common,double longitude,double latitude)
        {
            int source=0,bestLevel=0;
            // A fine tile may have fallen back farther than an available
            // middle tile. Preserve the old two-layer order when no middle
            // tier is requested, and otherwise compare true source levels.
            for(int layer: {0,2,1})
            {
                if(!(common&(1u<<layer))) continue;
                float u{},v{};int level=0;
                if(!native->ImageCoordinates(longitude,latitude,u,v,layer,&level)) continue;
                if(!native->ImageLevel(2)) return (layer+1)*2;
                if(level>bestLevel) {bestLevel=level;source=(layer+1)*2;}
            }
            return source;
        };
        if(mesh)
        {
            for(size_t i=0;i<mesh->triangles.size();i+=3)
            {
                const auto a=mesh->triangles[i],b=mesh->triangles[i+1],c=mesh->triangles[i+2];
                const uint8_t common=image[a]&image[b]&image[c];
                int source=0;
                if(common)
                {
                    const double lon=g.west+(mesh->coordinates[a][0]+mesh->coordinates[b][0]+mesh->coordinates[c][0])/3.0;
                    const double lat=g.north-(mesh->coordinates[a][1]+mesh->coordinates[b][1]+mesh->coordinates[c][1])/3.0;
                    source=sourceAt(common,lon,lat);
                }
                const int land=g.heights[a]+g.heights[b]+g.heights[c]>0.0f?1:0;
                auto& indices=chunk->indices[source+land];indices.insert(indices.end(),{a,b,c});
            }
            return chunk;
        }
        for(size_t y=0;y+1<h;++y)
            for(size_t x=0;x+1<w;++x)
            {
                const uint32_t a=static_cast<uint32_t>(y*w+x),b=a+1,c=a+static_cast<uint32_t>(w),d=c+1;
                const uint8_t common=image[a]&image[b]&image[c]&image[d];
                int source=0;
                if(common)
                {
                    const double lon=g.west+(g.x[x]+g.x[x+1])*0.5,lat=g.north-(g.y[y]+g.y[y+1])*0.5;
                    source=sourceAt(common,lon,lat);
                }
                const int land=g.heights[a]+g.heights[b]+g.heights[c]+g.heights[d]>0.0f?1:0;
                auto& indices=chunk->indices[source+land];
                indices.insert(indices.end(),{a,c,b,b,c,d});
            }
        return chunk;
    }

    std::shared_ptr<LocalTerrainBase> Base(const RequestData& r,bool& hit)
    {
        const auto key=Key(r);
        if(auto found=bases.Find(key)) {hit=true;return *found;}
        hit=false;
        auto base=std::make_shared<LocalTerrainBase>();
        base->tileX=r.x; base->tileY=r.y;
        base->west=-180.0+(r.x-3)*kTileDegrees;
        base->north=-90.0+(r.y+3)*kTileDegrees;
        std::vector<double> axis;
        for(int i=0;i<=2025;++i)
        {
            const double offset=std::abs(i-1012.5);
            const int stride=offset<=270?1:offset<=360?4:offset<=600?10:20;
            if(i==0 || i==2025 || i%stride==0) axis.push_back(i/60.0);
        }
        const size_t size=axis.size(),count=size*size;
        std::vector<vsg::vec3> vertices(count),normals(count);
        std::vector<float> heights(count);
        for(size_t y=0;y<size;++y)
        {
            if(Cancelled(r.generation)) return {};
            for(size_t x=0;x<size;++x)
            {
                const size_t i=y*size+x;
                const double lon=base->west+axis[x],lat=base->north-axis[y];
                const float raw=DemHeight(lon,lat);
                if(!std::isfinite(raw)) return {};
                heights[i]=raw;
                vertices[i]=vsg::vec3(GeoMath::GeodeticToEcef(std::remainder(lon,360.0),lat,std::max(0.0f,raw)));
            }
        }
        for(size_t y=0;y<size;++y)
            for(size_t x=0;x<size;++x)
            {
                normals[y*size+x]=vsg::normalize(TerrainMath::GridCross(vertices,x,y,size,size));
            }
        for(size_t by=0;by+1<size;by+=64)
            for(size_t bx=0;bx+1<size;bx+=64)
            {
                if(Cancelled(r.generation)) return {};
                const size_t ex=std::min(bx+64,size-1),ey=std::min(by+64,size-1);
                auto g=std::make_shared<LocalTerrainGeometry>();
                g->west=base->west+axis[bx];g->north=base->north-axis[by];
                for(size_t x=bx;x<=ex;++x) g->x.push_back(axis[x]-axis[bx]);
                for(size_t y=by;y<=ey;++y) g->y.push_back(axis[y]-axis[by]);
                for(size_t y=by;y<=ey;++y)
                    for(size_t x=bx;x<=ex;++x)
                    {
                        const size_t i=y*size+x;
                        g->vertices.push_back(vertices[i]);g->normals.push_back(normals[i]);g->heights.push_back(heights[i]);
                        g->localUv.emplace_back(static_cast<float>(axis[x]/kPatchDegrees),static_cast<float>(axis[y]/kPatchDegrees));
                    }
                Bound(*g);
                base->chunks.push_back(TextureChunk(g,{}));
            }
        if(r.imagery)
        {
            base->image=QImage(1536,1536,QImage::Format_RGBA8888);
            QPainter painter(&base->image);
            for(int y=0;y<6;++y)
                for(int x=0;x<6;++x)
                {
                    if(Cancelled(r.generation)) return {};
                    painter.drawImage(x*256,y*256,LocalImage(r.dir,r.x-3+x,r.y+2-y));
                }
        }
        bases.Insert(key,base);
        return base;
    }
    static void Bound(LocalTerrainGeometry& g)
    {
        TerrainMath::Bound(g.vertices,g.bound);
    }

    std::shared_ptr<LocalTerrainGeometry> RefineAxes(const LocalTerrainGeometry& source,
        const RequestData& r,double outerScale)
    {
        auto g=std::make_shared<LocalTerrainGeometry>();
        g->west=source.west;g->north=source.north;g->x=source.x;g->y=source.y;
        const auto fine=r.native->TerrainBounds(),coarse=r.native->TerrainBounds(true);
        const double spacing=360.0/TerrainDensity(*r.native);
        const auto add=[&](std::array<double,4> bounds,double step)
        {
            if(!Intersects(source,bounds)) return;
            const double west=source.west+East(bounds[0],source.west);
            RefineAxis(g->x,source.west,west,west+bounds[2]-bounds[0],step);
            RefineAxis(g->y,-source.north,-bounds[1],-bounds[3],step);
        };
        const int outerLevel=r.native->MaximumLoadedTerrainLevel(true);
        if(!r.native->View().overviewTerrainLevel)
        {
            // Preserve the established near-vertical outer transition. Giving
            // both nested rectangles 447 samples per axis multiplies their
            // combined Cartesian grid, even though their areas are bounded.
            if(outerLevel>0) add(coarse,spacing*16.0);
            add(fine,spacing);
        }
        else
        {
            // Keep every fine sample; only the distant overview can be thinned
            // by the whole-request planning pass below.
            add(fine,spacing);
            if(outerLevel>0 && outerScale>0.0) add(coarse,outerScale*360.0/((1<<outerLevel)*149.0));
        }
        return g;
    }

    std::shared_ptr<LocalTerrainGeometry> Refine(const LocalTerrainBase& base,const LocalTerrainGeometry& source,
        const RequestData& r,std::shared_ptr<LocalTerrainGeometry> g)
    {
        const size_t w=g->x.size(),h=g->y.size();
        g->vertices.reserve(w*h);g->heights.reserve(w*h);g->localUv.reserve(w*h);g->normals.resize(w*h);
        for(size_t y=0;y<h;++y)
        {
            if(Cancelled(r.generation)) return {};
            for(size_t x=0;x<w;++x)
            {
                const double lon=g->west+g->x[x],lat=g->north-g->y[y];
                const auto old=SampleBase(source,g->x[x],g->y[y]);
                const float height=r.native->Height(std::remainder(lon,360.0),lat,old.height);
                const double change=std::abs(height-old.height);
                if(change>0.01) ++g->changedSamples;
                g->maxHeightChange=std::max(g->maxHeightChange,change);
                g->heights.push_back(height);
                g->vertices.push_back(change<0.001?old.position:vsg::vec3(GeoMath::GeodeticToEcef(
                    std::remainder(lon,360.0),lat,std::max(0.0f,height))));
                g->localUv.emplace_back(static_cast<float>((East(lon,base.west))/kPatchDegrees),
                    static_cast<float>((base.north-lat)/kPatchDegrees));
            }
        }
        for(size_t y=0;y<h;++y)
            for(size_t x=0;x<w;++x)
            {
                const auto cross=TerrainMath::GridCross(g->vertices,x,y,w,h);
                g->normals[y*w+x]=vsg::length2(cross)>1e-12f?vsg::normalize(cross):SampleBase(source,g->x[x],g->y[y]).normal;
            }
        Bound(*g);
        return g;
    }

    std::shared_ptr<LocalTerrainResult> Build(const RequestData& r)
    {
        auto result=std::make_shared<LocalTerrainResult>();result->generation=r.generation;result->native=r.native;
        result->base=Base(r,result->baseCacheHit);
        if(!result->base || Cancelled(r.generation)) return result;
        const auto& base=*result->base;
        if(!r.native)
        {
            result->chunks=base.chunks;
            for(const auto& chunk:base.chunks) result->totalVertices+=static_cast<uint32_t>(chunk->geometry->vertices.size());
            return result;
        }
        const std::string key=Key(r)+"|"+std::to_string(r.native->TerrainRevision())+"|"+std::to_string(TerrainDensity(*r.native));
        // Progressive snapshots remain fully renderable, but must not evict
        // completed views from the four-entry geometry history. Compatibility
        // still requires the exact terrain revision and sampling density.
        std::vector<std::shared_ptr<const LocalTerrainGeometry>> transientGeometry;
        auto found=focus.Find(key);
        result->geometryCacheHit=found!=nullptr;
        if(!found)
        {
            std::vector<std::shared_ptr<const LocalTerrainGeometry>> geometries;
            std::vector<std::shared_ptr<LocalTerrainGeometry>> plans(base.chunks.size());
            double outerScale=1.0;
            size_t plannedVertices=0;
            for(;;)
            {
                plannedVertices=0;
                for(size_t i=0;i<base.chunks.size();++i)
                {
                    if(Cancelled(r.generation)) return {};
                    const auto& source=*base.chunks[i]->geometry;
                    if(r.native->TerrainCount() && (Intersects(source,r.native->TerrainBounds()) || Intersects(source,r.native->TerrainBounds(true))))
                    {
                        plans[i]=RefineAxes(source,r,outerScale);
                        plannedVertices+=plans[i]->x.size()*plans[i]->y.size();
                    }
                }
                if(plannedVertices<=800000 || !r.native->View().overviewTerrainLevel || outerScale==0.0) break;
                // Axis planning is cheap: no DEM resampling, ECEF conversion
                // or normal generation is repeated when the outer grid grows.
                outerScale=outerScale<64.0?outerScale*2.0:0.0;
            }
            if(plannedVertices>800000)
            {
                // A very broad overview can include the entire existing base.
                // If even its original axes exhaust the remaining budget, keep
                // the farthest outer blocks unchanged rather than drop the
                // whole result or reduce the fine camera-area precision.
                std::vector<size_t> outer;
                for(size_t i=0;i<plans.size();++i)
                    if(plans[i] && !Intersects(*base.chunks[i]->geometry,r.native->TerrainBounds())) outer.push_back(i);
                const auto distance=[&](size_t i)
                {
                    const auto& g=*base.chunks[i]->geometry;
                    const double dx=East(g.west+g.x.back()*0.5,r.native->View().coarseLon);
                    const double dy=g.north-g.y.back()*0.5-r.native->View().coarseLat;
                    return dx*dx+dy*dy;
                };
                std::sort(outer.begin(),outer.end(),[&](size_t a,size_t b){return distance(a)>distance(b);});
                for(auto i:outer)
                {
                    if(plannedVertices<=800000) break;
                    plannedVertices-=plans[i]->x.size()*plans[i]->y.size();
                    plans[i].reset();
                }
            }
            for(size_t i=0;i<base.chunks.size();++i)
            {
                if(Cancelled(r.generation)) return {};
                if(plans[i])
                {
                    auto refined=Refine(base,*base.chunks[i]->geometry,r,std::move(plans[i]));
                    if(!refined) return {};
                    geometries.push_back(refined);
                }
                else geometries.push_back(base.chunks[i]->geometry);
            }
            if(r.native->Ready()) found=&focus.Insert(key,std::move(geometries));
            else
            {
                transientGeometry=std::move(geometries);
                found=&transientGeometry;
            }
        }
        for(size_t i=0;i<base.chunks.size();++i)
        {
            if(Cancelled(r.generation)) return {};
            const auto& geometry=(*found)[i];
            bool image=false;
            for(int layer=0;layer<TiandituGround::ImageLayerCount;++layer)
                image|=!r.native->Image(layer).isNull() && Intersects(*geometry,r.native->ImageBounds(layer));
            if(geometry==base.chunks[i]->geometry && !image) result->chunks.push_back(base.chunks[i]);
            else {result->chunks.push_back(TextureChunk(geometry,r.native));++result->rebuiltChunks;}
            result->totalVertices+=static_cast<uint32_t>(result->chunks.back()->geometry->vertices.size());
        }
        return result;
    }

    void Run()
    {
        for(;;)
        {
            RequestData request;bool prefetchOnly=false;
            {
                std::unique_lock<std::mutex> lock(mutex);
                wake.wait(lock,[&]{return stopping || pending || prefetch;});
                if(stopping) return;
                if(pending) {request=std::move(*pending);pending.reset();last=request;last.native.reset();}
                else
                {
                    request=last;request.generation=generation.load(std::memory_order_relaxed);request.native.reset();
                    request.x=prefetch->first;request.y=prefetch->second;prefetch.reset();prefetchOnly=true;
                }
            }
            if(prefetchOnly)
            {
                bool hit=false;const auto base=Base(request,hit);
                if(base && !Cancelled(request.generation)) TexturePixels(base->image,VK_FORMAT_R8G8B8A8_UNORM);
                continue;
            }
            auto result=Build(request);
            if(Cancelled(request.generation)) continue;
            if(result && result->base)
            {
                result->textures[0]=TexturePixels(result->base->image,VK_FORMAT_R8G8B8A8_UNORM);
                for(int layer=0;layer<TiandituGround::ImageLayerCount && result->native;++layer)
                {
                    if(Cancelled(request.generation)) break;
                    result->textures[layer+1]=TexturePixels(result->native->Image(layer),VK_FORMAT_R8G8B8A8_SRGB);
                }
                if(Cancelled(request.generation)) continue;
            }
            if(!result) {result=std::make_shared<LocalTerrainResult>();result->generation=request.generation;}
            if(!result || !result->base)
                qWarning()<<"Local terrain worker: unavailable/cancelled staging"<<request.x<<request.y<<request.generation;
            std::lock_guard<std::mutex> lock(mutex);
            if(!Cancelled(request.generation)) ready=std::move(result);
        }
    }
};

LocalTerrainWorker::LocalTerrainWorker() : m_state(std::make_unique<State>()) {}
LocalTerrainWorker::~LocalTerrainWorker()=default;
uint64_t LocalTerrainWorker::Request(const std::string& dir,bool imagery,int x,int y,std::shared_ptr<TiandituGround> native)
{
    const uint64_t id=m_state->generation.fetch_add(1,std::memory_order_relaxed)+1;
    {std::lock_guard<std::mutex> lock(m_state->mutex);m_state->pending=RequestData{id,dir,imagery,x,y,std::move(native)};m_state->ready.reset();}
    m_state->wake.notify_one();return id;
}
void LocalTerrainWorker::Cancel()
{
    m_state->generation.fetch_add(1,std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(m_state->mutex);m_state->pending.reset();m_state->ready.reset();m_state->prefetch.reset();
}
std::shared_ptr<const LocalTerrainResult> LocalTerrainWorker::TakeReady()
{
    std::lock_guard<std::mutex> lock(m_state->mutex);auto result=std::move(m_state->ready);return result;
}
void LocalTerrainWorker::Prefetch(int x,int y)
{
    {std::lock_guard<std::mutex> lock(m_state->mutex);m_state->prefetch=std::make_pair(Wrap(x,64),std::clamp(y,3,29));}
    m_state->wake.notify_one();
}
