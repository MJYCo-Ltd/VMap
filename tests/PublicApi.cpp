#include <Detail/UtcTime.h>
#include <SceneGraph/ISceneNode.h>
#include <SceneGraph/IViewPort.h>
#include <SceneGraph/ISceneGraph.h>
#include <SceneGraph/INodeAbility.h>
#include <Plot/SceneShape/ICommonSceneNode.h>
#include <Plot/Common/ISceneCameraGroup.h>
#include <Ability/IFlashAbility.h>
#include <Ability/IFlatAbility.h>

#include <concepts>

static_assert(VMap::Detail::ToMjd(0) == 40587.0);

namespace
{
template<class T>
concept HasAsOsgSceneNode = requires { &T::AsOsgSceneNode; };
template<class T>
concept HasAsOsgViewPoint = requires { &T::AsOsgViewPoint; };
template<class T>
concept HasResouceLoader = requires { &T::ResouceLoader; };
template<class T>
concept HasSceneGraphRender = requires { &T::SceneGraphRender; };
template<class T>
concept HasCaptureFrame = requires { &T::CaptureFrame; };
template<class T>
concept HasStateBits = requires { &T::StateBits; };
template<class T>
concept HasUpdateAbility = requires { &T::UpdateAbility; };
template<class T>
concept HasBoundNode = requires { &T::BoundNode; };
template<class T>
concept HasMergeStateSet = requires { &T::MergeStateSet; };
template<class T>
concept HasRemoveStateSet = requires { &T::RemoveStateSet; };
template<class T>
concept HasStateSet = requires { &T::StateSet; };
template<class T>
concept HasAbilityChanged = requires { &T::AbilityChanged; };
template<class T>
concept HasOpenLight = requires { &T::OpenLight; };
template<class T>
concept HasIsOpenLight = requires { &T::IsOpenLight; };
template<class T>
concept HasOpenCull = requires { &T::OpenCull; };
template<class T>
concept HasisOpenCull = requires { &T::isOpenCull; };
template<class T>
concept HasSetRenderIndex = requires { &T::SetRenderIndex; };

template<class T>
concept HasFrameState = requires { typename T::FrameState; };

template<class T>
constexpr bool BusinessInterfaceOnly =
    !HasAsOsgSceneNode<T> &&
    !HasAsOsgViewPoint<T> &&
    !HasResouceLoader<T> &&
    !HasSceneGraphRender<T> &&
    !HasCaptureFrame<T> &&
    !HasStateBits<T> &&
    !HasUpdateAbility<T> &&
    !HasBoundNode<T> &&
    !HasMergeStateSet<T> &&
    !HasRemoveStateSet<T> &&
    !HasStateSet<T> &&
    !HasAbilityChanged<T> &&
    !HasOpenLight<T> &&
    !HasIsOpenLight<T> &&
    !HasOpenCull<T> &&
    !HasisOpenCull<T> &&
    !HasSetRenderIndex<T> &&
    !HasFrameState<T>;

static_assert(BusinessInterfaceOnly<ISceneNode>);
static_assert(BusinessInterfaceOnly<IViewPort>);
static_assert(BusinessInterfaceOnly<ISceneGraph>);
static_assert(BusinessInterfaceOnly<INodeAbility>);
static_assert(BusinessInterfaceOnly<ICommonSceneNode>);
static_assert(BusinessInterfaceOnly<ISceneCameraGroup>);
static_assert(BusinessInterfaceOnly<IFlashAbility>);
static_assert(BusinessInterfaceOnly<IFlatAbility>);

static_assert(requires(ISceneNode& node)
{
    node.SetVisible(true);
    { node.IsVisible() } -> std::same_as<bool>;
    node.GetBoundSceneGraph();
    node.AsSceneGroup();
    node.AsCommonSceneNode();
});

static_assert(requires(ICommonSceneNode& node, ABILITY_TYPE type)
{
    node.SetVisible(true);
    node.SetCanPick(true);
    { node.CanPick() } -> std::same_as<bool>;
    node.PickID();
    { node.MatchesPickID(1u) } -> std::same_as<bool>;
    node.AlwasOnTop(true);
    { node.IsAlwasOnTop() } -> std::same_as<bool>;
    { node.GetOrCreateAbility(type) } -> std::same_as<INodeAbility*>;
    { node.RemoveAbility(type) } -> std::same_as<bool>;
});

static_assert(requires(ISceneCameraGroup& group, ISceneNode* child)
{
    { group.AsSceneCameraGroup() } -> std::same_as<ISceneCameraGroup*>;
    group.AddSceneNode(child);
    group.SetVisible(true);
    group.AlwasOnTop(true);
});

static_assert(requires(INodeAbility& ability)
{
    { ability.AsFlashAbility() } -> std::same_as<IFlashAbility*>;
    { ability.AsFlatAbility() } -> std::same_as<IFlatAbility*>;
});

static_assert(requires(IFlashAbility& ability)
{
    ability.GetFlashColor();
});

static_assert(requires(IFlatAbility& ability, const FlatArea& area)
{
    { ability.AddHole(area) } -> std::same_as<int>;
    { ability.RemoveHole(0) } -> std::same_as<bool>;
});

static_assert(requires(IViewPort& view, ISceneNode* node, const SceneViewPoint& point)
{
    view.SetTrackNode(node);
    view.GetTrackNode();
    view.GetHud();
    view.SetViewPoint(point, 0u);
    view.GetViewPoint();
    view.SetTrackViewPoint(point);
    view.HomeViewPoint();
    view.BeginCapture();
    view.EndCapture();
});

static_assert(requires(ISceneGraph& graph, QQuickItem* item)
{
    graph.GetMainWindow();
    graph.GetMap();
    graph.GetRoot();
    graph.GetPlot();
    graph.GetTool();
    graph.SetQuickItem(item);
    graph.IsQuickItem(item);
    graph.IsUnderQML();
    graph.Run();
});
}
