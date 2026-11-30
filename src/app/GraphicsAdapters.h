#pragma once

#include <QList>
#include <QString>

namespace fv {

struct GraphicsAdapter {
    QString name;
    bool software = false;
};

struct AdapterInventory {
    QList<GraphicsAdapter> adapters;
    QString error;
};

// Devices exposed by the OS, independent of the renderer chosen by the viewport.
AdapterInventory graphicsAdapters();

} // namespace fv
