#include "LoadingLayer.h"

#include <algorithm>

namespace gameui
{

LoadingLayer::LoadingLayer()
{
    auto* object = UIPackage::createObject("Common_Base", "LoadingLayer");
    m_root       = object ? object->as<GComponent>() : nullptr;
    if (m_root)
    {
        m_root->setSize(GRoot::getInstance()->getWidth(), GRoot::getInstance()->getHeight());
        if (auto* child = m_root->getChild("progressBar"))
            m_progressBar = child->as<GProgressBar>();
        auto* statusText = m_root->getChild("loadingStatus");
        AXASSERT(statusText, "LoadingLayer: loadingStatus text field is missing from Common_Base.fui");
        m_statusText = statusText->as<GTextField>();
        AXASSERT(m_statusText, "LoadingLayer: loadingStatus is not a text field");
        if (m_progressBar)
            m_progressBar->setValue(0.0);
        m_root->setOpaque(true);
    }
}

void LoadingLayer::setMessage(const std::string& message)
{
    m_statusText->setText(message);
}

void LoadingLayer::setTarget(float progress01)
{
    m_target = std::clamp(progress01, 0.0f, 1.0f);
}

void LoadingLayer::finish()
{
    m_finished = true;
}

void LoadingLayer::update(float dt)
{
    m_smoother.update(dt, m_target, m_finished);
    if (m_progressBar)
        m_progressBar->setValue(m_smoother.getDisplay() * m_progressBar->getMax());
}

}  // namespace gameui
