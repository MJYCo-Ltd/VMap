#ifndef OSGEXTERN_HEADER_H
#define OSGEXTERN_HEADER_H
#include <vsg/threading/OperationThreads.h>
#include <vsg/nodes/Group.h>
#include <algorithm>
#include <functional>

class CRenderThreadCall : public vsg::Inherit<vsg::Operation, CRenderThreadCall>
{
public:
    explicit CRenderThreadCall(std::function<void()> fn):m_fn(std::move(fn)){}
    void run() override { if(m_fn) m_fn(); }
private:
    std::function<void()> m_fn;
};

class CModifyNode : public vsg::Inherit<vsg::Operation, CModifyNode>
{
public:
    CModifyNode(vsg::Group* parent, vsg::Node* child, bool add)
        : m_parent(parent), m_child(child), m_add(add) {}
    void run() override
    {
        if(!m_parent || !m_child) return;
        if(m_add) m_parent->addChild(m_child);
        else m_parent->children.erase(
            std::remove(m_parent->children.begin(), m_parent->children.end(), m_child),
            m_parent->children.end());
    }
private:
    vsg::ref_ptr<vsg::Group> m_parent;
    vsg::ref_ptr<vsg::Node> m_child;
    bool m_add{true};
};

#endif
