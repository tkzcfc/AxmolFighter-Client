#include "LoadingBack.h"

#include "Screen.h"
#include "ScreenManager.h"
#include "UIManager.h"

namespace gameui
{

void installLoadingBack(fairygui::GComponent& root, Screen& screen)
{
    auto* package = fairygui::UIPackage::getByName("Common_Base");
    if (!package || !package->getItemByName("ButtonBack"))
    {
        AXLOGE("LoadingBack: Common_Base/ButtonBack is missing");
        return;
    }
    auto* button = dynamic_cast<fairygui::GButton*>(fairygui::UIPackage::createObject("Common_Base", "ButtonBack"));
    if (!button)
    {
        AXLOGE("LoadingBack: Common_Base/ButtonBack is not a button");
        return;
    }

    button->name = "loadingBack";
    button->setPosition(24, 22);
    root.addChild(button);
    screen.getScreenManager()->getUIManager()->bindScreenBack(*button);
}

}  // namespace gameui
