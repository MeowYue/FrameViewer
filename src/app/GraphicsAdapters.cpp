#include "GraphicsAdapters.h"

#ifdef Q_OS_WIN
#include <dxgi.h>
#include <wrl/client.h>

namespace fv {

AdapterInventory graphicsAdapters() {
    using Microsoft::WRL::ComPtr;
    AdapterInventory inventory;
    ComPtr<IDXGIFactory1> factory;
    HRESULT status = CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf()));
    for (UINT index = 0; SUCCEEDED(status); ++index) {
        ComPtr<IDXGIAdapter1> adapter;
        status = factory->EnumAdapters1(index, adapter.GetAddressOf());
        if (status == DXGI_ERROR_NOT_FOUND)
            return inventory;
        if (FAILED(status))
            break;
        DXGI_ADAPTER_DESC1 desc{};
        status = adapter->GetDesc1(&desc);
        if (SUCCEEDED(status))
            inventory.adapters.append(GraphicsAdapter{QString::fromWCharArray(desc.Description),
                                                       (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0});
    }
    inventory.error = QStringLiteral("DXGI 查询失败 (0x%1)").arg(quint32(status), 8, 16, QLatin1Char('0'));
    return inventory;
}

} // namespace fv
#elif !defined(Q_OS_MACOS)
namespace fv {

AdapterInventory graphicsAdapters() {
    return {{}, QStringLiteral("此平台未提供显示适配器查询")};
}

} // namespace fv
#endif
