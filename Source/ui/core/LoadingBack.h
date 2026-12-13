#pragma once

namespace fairygui
{
class GComponent;
}

namespace gameui
{
class Screen;

void installLoadingBack(fairygui::GComponent& root, Screen& screen);
}  // namespace gameui
