#pragma once

#include <QColor>
#include <array>

namespace fv::theme {
// Keep the desktop chrome in sync with the iOS review library and workspace.
inline constexpr QColor paper{247, 242, 235};
inline constexpr QColor card{254, 251, 246};
inline constexpr QColor ink{40, 32, 27};
inline constexpr QColor muted{102, 92, 82};
inline constexpr QColor accent{171, 56, 35};
inline constexpr QColor wash{242, 225, 212};
inline constexpr QColor line{211, 199, 186};
inline constexpr QColor white{255, 255, 255};

struct TrackColor {
    QColor ink;
    QColor wash;
};
// Each source uses the same identifying colors in the Inspector and timeline.
inline constexpr std::array<TrackColor, 4> tracks{{
    {accent, wash},
    {{57, 85, 115}, {221, 230, 236}},
    {{124, 85, 30}, {241, 226, 195}},
    {{108, 70, 97}, {237, 223, 231}}
}};
} // namespace fv::theme
