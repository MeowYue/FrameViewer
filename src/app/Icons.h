#pragma once
#include "ThemeColors.h"
#include <QIcon>

namespace fv {
enum class Glyph {
    Brand,
    Open,
    Plus,
    Save,
    More,
    Play,
    Pause,
    Back,
    Forward,
    Reverse,
    First,
    Last,
    Loop,
    Sound,
    Mute,
    Tiles,
    Single,
    Wipe,
    Overlay,
    Film,
    Remove,
    Fit,
    Link,
    Expand,
    Scrub,
    Select,
    Pencil,
    Marker,
    Text,
    Eraser,
    Marquee,
    Undo,
    Inbox,
    Sidebar
};
QIcon icon(Glyph kind, QColor color = theme::ink, int size = 20);
QIcon brandIcon();
} // namespace fv
