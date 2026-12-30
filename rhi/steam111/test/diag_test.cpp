// The diagnostic switches of f4rhi.ini, tried on the built f4rhi.dll with a hidden window: diag_test.exe <folder with f4rhi.dll>
// makes a device, has Direct3D object to something, loses the device on purpose. build.ps1 then reads f4rhi.log.
#include <windows.h>
#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <stdio.h>
#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "user32.lib")
int main(int argc, char** argv)
{
    if (argc < 2) return 2;
    char dll[MAX_PATH]; sprintf_s(dll, "%s\\f4rhi.dll", argv[1]);
    HMODULE m = LoadLibraryA(dll); if (!m) { printf("no DLL (%lu)\n", GetLastError()); return 1; }
    auto make = (decltype(&D3D11CreateDeviceAndSwapChain))GetProcAddress(m, "F4RHI_CreateDeviceAndSwapChain"); if (!make) return 1;
    HWND w = CreateWindowA("STATIC", "diag", WS_OVERLAPPEDWINDOW, 0, 0, 640, 360, nullptr, nullptr, nullptr, nullptr);
    DXGI_SWAP_CHAIN_DESC d = {}; d.BufferDesc.Width = 640; d.BufferDesc.Height = 360; d.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; d.SampleDesc.Count = 1; d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; d.BufferCount = 2; d.OutputWindow = w; d.Windowed = TRUE;
    IDXGISwapChain* s = nullptr; ID3D11Device* dev = nullptr; ID3D11DeviceContext* c = nullptr; D3D_FEATURE_LEVEL got;
    HRESULT hr = make(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &d, &s, &dev, &got, &c);
    printf("device 0x%08lx\n", hr); if (FAILED(hr)) return 1;
    // Direct3D 12 has one device for each card: asking for it gives the layer's own
    IDXGIFactory6* f = nullptr; IDXGIAdapter1* a = nullptr; CreateDXGIFactory1(IID_PPV_ARGS(&f)); f->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&a));
    ID3D12Device5* d12 = nullptr; hr = D3D12CreateDevice(a, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&d12)); if (FAILED(hr)) return 1;
    D3D12_DESCRIPTOR_HEAP_DESC bad = {}; bad.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV; bad.NumDescriptors = 1; bad.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE; ID3D12DescriptorHeap* h = nullptr;
    d12->CreateDescriptorHeap(&bad, IID_PPV_ARGS(&h)); d12->RemoveDevice();
    printf("lost: 0x%08lx\n", dev->GetDeviceRemovedReason()); fflush(stdout); TerminateProcess(GetCurrentProcess(), 0);
}
